#!/usr/bin/env python3
"""Draft one CHANGELOG.md entry locally or in the read-only workflow job.
Use --dry-run to print a local preview without writing files. A separate workflow
job opens the pull request. validate() enforces content and length
limits before rendering; contributor-controlled text must not introduce Markdown
structure. Uses the Python standard library only so offline tests and CI need no
third-party packages."""

import argparse
import concurrent.futures
import dataclasses
import datetime
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request

MODEL = "gemini-4-neon"
API_BASE = "https://generativelanguage.googleapis.com/v1beta/models"
API_TIMEOUT_SECONDS = 180
LOCAL_CLI_TIMEOUT_SECONDS = 600
MAX_TOKENS = 16000
MAX_BODY_CHARS = 800       # one commit body; git permits megabyte messages
MAX_PROMPT_CHARS = 240000  # single-pass prompt cap; --deep lifts this via slicing
MAX_INPUT_TOKENS = 160000  # counted before spending
AUTO_DEEP_COMMITS = 150    # auto-enable map-reduce fan-out on huge releases
DEEP_SLICE_CHARS = 80000   # target commit text per map worker slice
DEEP_MAX_WORKERS = 6       # concurrent map workers in --deep mode

# Include changed feature documentation so drafts can describe how users reach a
# feature.
DOC_PATHS = ["docs/capabilities.md", "installer/README.md", "README.md"]
MAX_DOC_CHARS = 60000

# Require interface-location words to appear in the inputs. This catches invented
# UI surfaces, but it does not establish that every drafted claim is true.
UI_NOUNS = ("tab", "panel", "button", "menu", "dialog", "checkbox", "slider",
            "toolbar", "sidebar", "window", "dropdown", "wizard", "toggle")

MAX_HEADLINE = 60
# The bullet and summary budgets grow with the release. A small release keeps
# the six-bullet ceiling; a release with many user-facing commits earns more
# room so that its work is described rather than collapsed into a count.
MAX_SUMMARY = 320          # the floor, for releases up to SMALL_RELEASE commits
MAX_SUMMARY_LARGE = 600    # the ceiling, reached at LARGE_RELEASE commits
MAX_ITEMS = 6              # the floor
MAX_ITEMS_CEILING = 30
SMALL_RELEASE = 12         # user-facing commits that fit the floor budgets
ITEMS_PER_EXTRA_COMMITS = 5  # one more bullet for every N commits past SMALL_RELEASE
LARGE_RELEASE = 60         # user-facing commits at which the summary ceiling applies
PROMPT_MARGIN = 2          # bullets held back from the prompt so a one-over draft still validates
MAX_SKELETON_SUBJECTS = 60

# Canonical user-facing commit filter; keep contributing.md aligned.
INTERNAL_PREFIX_RE = re.compile(
    r"^(ci|chore|scrub|docs|tests?|release|refactor|build|style|meta): ", re.I
)
TRAILER_RE = re.compile(
    r"^co-authored-by:|^signed-off-by:|generated with claude"
    r"|claude\.com/claude-code|noreply@anthropic",
    re.I,
)
SHA_RE = re.compile(r"^[0-9a-f]{7,40}$")

# Rejected outright in any model-authored string. "[" and "]" cover markdown
# links; "<" and ">" cover inline HTML; the backtick covers code spans.
FORBIDDEN = ("\n", "\r", "[", "]", "<", ">", "`")

SYSTEM = """\
You write the release notes for Snapmap+, a free open-source mod for DOOM (2016) \
that unlocks its SnapMap editor. You are given the commits in one release. Produce \
the entry a player reads.

Rules:
- At most {MAX_ITEMS} named bullets in TOTAL across New, Improved and Fixed, one \
sentence each, present tense. That number is a ceiling, not a target: combine \
related changes and use fewer bullets when there are fewer distinct \
player-visible outcomes. It was computed from the size of this release, so a \
large release is expected to use most of it rather than collapse its work into \
the unnamed count.
- When the ceiling is above 8, start every bullet with a short bold theme label \
of one or two words followed by a colon, for example **Mods:** or **Editor:**, \
and give bullets about the same theme the same label so the list reads in groups. \
Below that ceiling, use no labels.
- Name a fix only if a user could have hit it and remembered it. Everything a user \
could never have noticed is counted in collapsed_count and never described.
- Plain language. No symbol names, addresses, file paths, test counts, commit \
subjects copied verbatim, or internal jargon.
- headline: at most 60 characters, the one thing this release is about.
- summary: at most {MAX_SUMMARY} characters, one to three sentences on what changed \
and what it means for someone using Snapmap+.
- sources: the short commit hashes backing your named bullets, copied exactly from \
the "commit" lines you were given (seven lowercase hex characters, never abbreviated \
or shortened with dots), for maintainer review.
- Never use newlines, square brackets, angle brackets, or backticks inside any \
string. Text containing them is rejected and your draft is discarded.

ELI5 policy -- make the headline, summary and every bullet easy to understand:
- Write for a player who knows SnapMap but has no programming or modding expertise. Use a friendly, respectful tone without baby talk.
- Describe the visible outcome, not the machinery producing it. Each bullet should answer "What can I do now?" or "What problem will I stop seeing?" using only outcomes supported by the sources.
- Use literal, specific headlines, not slogans or metaphors. Keep the summary to one or two short sentences about the main outcome; leave secondary details to the bullets.
- Aim for 25 words or fewer per bullet, with one main idea in active voice. Remove secondary details instead of squeezing them into a long sentence with several clauses. Keep a necessary factual limit even if it needs a few more words.
- Do not turn implementation work into a standalone bullet. Compiler repairs, list counts, indices, serialized bytes, field ownership, served output, and similar mechanisms belong out of the notes. If the sources do not establish a clear player-visible outcome, omit the detail rather than inventing one.
- Translate developer terms into the supported behavior. Do not leave phrases such as "semantic collection entries" or "input actions and output listeners" for players to decode. Keep exact feature names only when players need them to recognize what changed; briefly explain an unavoidable unfamiliar term.
- Release notes are not troubleshooting instructions. Omit diagnostic commands and repair procedures unless users must take that action for this release; do not add them just because the documentation describes them.
- Make fixes concrete: name the situation and the visible problem that no longer happens. Avoid vague claims such as "various improvements" or "better stability" when the sources support a more specific description.
- Preserve important limits, affected modes and required user actions. Never invent a benefit, cause or guarantee. Do not turn an example involving two packages into a rule that exactly two packages are affected, or turn "compatible edits combine" into "every change works together". Name the affected group without inventing its size.
- Examples of style only, not facts to include: "Preserve serialized prop transforms" becomes "Props keep their saved position and rotation when you reopen the map." "Isolate conflicting contributors" becomes "Packages with conflicting changes are skipped while unrelated packages keep working." Use either claim only when the release sources support it.
- Before returning the entry, check EVERY sentence, including the headline and summary: can a new player understand the change without knowing the code, and does the source support its scope? Remove jargon, repeated outcomes and unsupported words such as "all", "always", "only" or "never". Source documentation is evidence, not a writing style to imitate.

Grounding -- this is what makes the entry TRUE rather than merely plausible:
- You are given the commits AND the diff of the user-facing documentation. A behaviour change is required to update those docs in the same pull request, so the docs diff is the account of what a user actually sees.
- Say only what those sources support. If they tell you a capability changed but not how it is reached, describe the capability and stop.
- NEVER invent where something lives. Do not name a tab, panel, button, menu, dialog, checkbox, window or any other place in the interface unless that exact word appears in the sources. A draft naming a UI surface the sources never mention is rejected and discarded.
- Use the docs diff to establish what a feature is and where it lives, then explain it under the ELI5 policy. Preserve exact feature names and factual limits.
"""


@dataclasses.dataclass
class ChangelogDraft:
    """The drafted entry."""

    headline: str
    summary: str
    added: list
    improved: list
    fixed: list
    collapsed_count: int
    sources: list


class DraftRejected(Exception):
    """The model's output is not safe or not short enough to render."""


def _git(*args):
    return subprocess.run(["git", *args], capture_output=True, text=True,
                          check=True).stdout.strip()


def _one_line(text, limit=200):
    return " ".join(text.split())[:limit]


def channel_for(tag):
    return "beta" if "-" in tag else "stable"


def is_user_facing(subject):
    return not INTERNAL_PREFIX_RE.match(subject)


def scrub_body(body):
    kept = [ln for ln in body.splitlines() if not TRAILER_RE.search(ln.strip())]
    return "\n".join(kept).strip()[:MAX_BODY_CHARS]


def _reject_forbidden(where, value):
    for ch in FORBIDDEN:
        if ch in value:
            raise DraftRejected(
                "%s contains %r, which could forge markup or a section header"
                % (where, ch)
            )


def item_budget(user_facing_commits):
    """How many named bullets a release of this size may carry."""
    n = max(0, int(user_facing_commits))
    if n <= SMALL_RELEASE:
        return MAX_ITEMS
    extra = (n - SMALL_RELEASE + ITEMS_PER_EXTRA_COMMITS - 1) // ITEMS_PER_EXTRA_COMMITS
    return min(MAX_ITEMS + extra, MAX_ITEMS_CEILING)


def summary_budget(user_facing_commits):
    """How long the summary may be for a release of this size."""
    n = max(0, int(user_facing_commits))
    if n <= SMALL_RELEASE:
        return MAX_SUMMARY
    if n >= LARGE_RELEASE:
        return MAX_SUMMARY_LARGE
    span = LARGE_RELEASE - SMALL_RELEASE
    return MAX_SUMMARY + (MAX_SUMMARY_LARGE - MAX_SUMMARY) * (n - SMALL_RELEASE) // span


def validate(draft, min_collapsed=0, max_items=MAX_ITEMS, max_summary=MAX_SUMMARY):
    """Raise DraftRejected unless every field is safe and short enough."""
    groups = {"added": draft.added, "improved": draft.improved, "fixed": draft.fixed}

    for name, value in [("headline", draft.headline), ("summary", draft.summary)]:
        _reject_forbidden(name, value)
    for name, items in groups.items():
        for item in items:
            _reject_forbidden(name + " item", item)

    if not draft.headline.strip():
        raise DraftRejected("headline is empty")
    if not draft.summary.strip():
        raise DraftRejected("summary is empty")
    if len(draft.headline) > MAX_HEADLINE:
        raise DraftRejected("headline is %d characters (max %d)"
                            % (len(draft.headline), MAX_HEADLINE))
    if len(draft.summary) > max_summary:
        raise DraftRejected("summary is %d characters (max %d)"
                            % (len(draft.summary), max_summary))
    # Enforce the item limit across all groups combined.
    total = sum(len(items) for items in groups.values())
    if total > max_items:
        raise DraftRejected("%d named bullets across New, Improved and Fixed "
                            "(max %d in total)" % (total, max_items))
    for name, items in groups.items():
        for item in items:
            if not item.strip():
                raise DraftRejected(name + " contains an empty item")
    if draft.collapsed_count < 0:
        raise DraftRejected("collapsed_count is negative")
    # The collapsed count includes both omitted inputs and commits the draft leaves
    # unnamed.
    if draft.collapsed_count < min_collapsed:
        raise DraftRejected(
            "collapsed_count is %d but at least %d commits are not described"
            % (draft.collapsed_count, min_collapsed))

    # sources reaches the pull-request description, and reaches git as argv. It is
    # advisory, so an entry that is not a plain commit hash is dropped rather than
    # discarding the whole draft; the renderer never sees it.
    draft.sources = [sha for sha in draft.sources
                     if isinstance(sha, str) and SHA_RE.match(sha)
                     and not any(ch in sha for ch in FORBIDDEN)]


def render(tag, date, draft):
    """Render the full section. Never called before validate()."""
    lines = ["## %s -- %s (%s)" % (tag, date, channel_for(tag)), "",
             "**%s**" % draft.headline, "", draft.summary, ""]
    for title, items in [("New", draft.added), ("Improved", draft.improved),
                         ("Fixed", draft.fixed)]:
        if not items:
            continue
        lines.append("### " + title)
        lines.extend("- " + item for item in items)
        lines.append("")
    if draft.collapsed_count > 0:
        if draft.collapsed_count == 1:
            lines.append("_Plus 1 smaller fix and internal change._")
        else:
            lines.append("_Plus %d smaller fixes and internal changes._"
                         % draft.collapsed_count)
        lines.append("")
    return "\n".join(lines).rstrip() + "\n"


def render_skeleton(tag, date, subjects, reason):
    """A valid, obviously-unfinished section for when drafting fails.
    A drafting failure must never block a release."""
    safe = []
    for subject in subjects[:MAX_SKELETON_SUBJECTS]:
        safe.append(_one_line(subject.replace("[", "(").replace("]", ")"), 120))
    lines = ["## %s -- %s (%s)" % (tag, date, channel_for(tag)), "",
             "**NEEDS WRITING**", "",
             "Automatic drafting did not run (%s), so this entry is the raw "
             "commit list and must be rewritten before merging." % _one_line(reason),
             ""]
    if safe:
        lines.append("### New")
        lines.extend("- " + s for s in safe)
        lines.append("")
    return "\n".join(lines).rstrip() + "\n"


def render_sources(draft):
    """The bullet-to-SHA table, for the pull-request description ONLY.
    It never enters CHANGELOG.md. Every sha is hex-validated by validate()."""
    if not draft.sources:
        return "_The drafter cited no commits._\n"
    lines = ["Commits backing the named bullets, for spot-checking:", "",
             "| Commit | Subject |", "| --- | --- |"]
    for sha in draft.sources[:40]:
        try:
            subject = _git("show", "-s", "--format=%s", sha)
        except subprocess.CalledProcessError:
            subject = "(unknown commit)"
        lines.append("| `%s` | %s |" % (sha, subject.replace("|", "\\|")))
    return "\n".join(lines) + "\n"


def _git_commits(base):
    """Return list of (sha, subject, body) tuples for non-merge commits in base..HEAD."""
    rev_range = "HEAD" if not base else base + "..HEAD"
    raw = subprocess.run(
        ["git", "log", "--no-merges", "--format=%H%x1f%s%x1f%b%x1e", rev_range],
        capture_output=True, text=True, encoding="utf-8", errors="replace", check=True,
    ).stdout
    rows = []
    for record in raw.split("\x1e"):
        record = record.strip("\r\n")
        if not record:
            continue
        parts = record.split("\x1f", 2)
        if len(parts) < 2:
            continue
        sha = parts[0].strip()
        subject = parts[1].strip()
        body = parts[2] if len(parts) > 2 else ""
        rows.append((sha, subject, body))
    return rows


def collect(base):
    """Return (prompt_block, user_facing_subjects, omitted_count) for base..HEAD.
    The release tag does not exist yet. Count internal commits and prompt-cap
    omissions."""
    blocks, subjects, omitted, used = [], [], 0, 0
    for sha, subject, raw_body in _git_commits(base):
        if not is_user_facing(subject):
            omitted += 1
            continue
        body = scrub_body(raw_body)
        block = "commit %s\n%s\n%s" % (sha[:7], subject, body)
        if used + len(block) > MAX_PROMPT_CHARS:
            omitted += 1          # user-facing, but did not fit
            continue
        used += len(block)
        blocks.append(block)
        subjects.append(subject)
    return "\n\n".join(blocks), subjects, omitted


AREA_PREFIX_RE = re.compile(r"^([a-z0-9_-]{2,20}):\s+", re.I)


def _commit_area(subject):
    m = AREA_PREFIX_RE.match(subject)
    return m.group(1).lower() if m else "general"


def collect_all(base):
    """Collect every user-facing commit without prompt-cap truncation.
    Returns (entries, subjects, internal_omitted_count)."""
    entries, subjects, omitted = [], [], 0
    for sha, subject, raw_body in _git_commits(base):
        if not is_user_facing(subject):
            omitted += 1
            continue
        body = scrub_body(raw_body)
        entries.append({
            "sha": sha[:7],
            "subject": subject,
            "area": _commit_area(subject),
            "block": "commit %s\n%s\n%s" % (sha[:7], subject, body),
        })
        subjects.append(subject)
    return entries, subjects, omitted


def partition_entries(entries, slice_chars=None):
    """Group user-facing commits by area and pack them into bounded worker slices."""
    if slice_chars is None:
        slice_chars = DEEP_SLICE_CHARS
    by_area = {}
    for entry in entries:
        by_area.setdefault(entry["area"], []).append(entry)

    ordered_areas = sorted(by_area.keys(), key=lambda a: (-len(by_area[a]), a))
    slices = []
    cur_areas, cur_blocks, cur_len = [], [], 0

    def flush():
        nonlocal cur_areas, cur_blocks, cur_len
        if cur_blocks:
            slices.append({
                "index": len(slices) + 1,
                "areas": list(dict.fromkeys(cur_areas)),
                "commit_count": len(cur_blocks),
                "text": "\n\n".join(cur_blocks),
            })
            cur_areas, cur_blocks, cur_len = [], [], 0

    for area in ordered_areas:
        for entry in by_area[area]:
            block = entry["block"]
            if cur_blocks and cur_len + len(block) + 2 > slice_chars:
                flush()
            cur_areas.append(area)
            cur_blocks.append(block)
            cur_len += len(block) + 2
    flush()
    return slices


def collect_docs(base):
    """Return the bounded user-facing documentation diff for this release range.
    Use changes rather than complete files to focus the draft on this release."""
    if not base:
        return ""
    try:
        out = _git("diff", "--unified=1", base + "..HEAD", "--", *DOC_PATHS)
    except subprocess.CalledProcessError:
        return ""
    keep = [ln for ln in out.splitlines()
            if ln.startswith(("diff --git", "+", "-"))]
    return "\n".join(keep)[:MAX_DOC_CHARS]


def _corpus(commits, docs):
    """Everything the model was actually shown, lowercased, for grounding."""
    return (commits + "\n" + docs).lower()


def check_grounded(draft, corpus):
    """Reject interface-location words absent from the supplied sources.
    This vocabulary check cannot verify the truth of a sentence."""
    for name, items in (("added", draft.added), ("improved", draft.improved),
                        ("fixed", draft.fixed)):
        for item in items:
            low = item.lower()
            for noun in UI_NOUNS:
                if re.search(r"\b%s\b" % noun, low) and noun not in corpus:
                    raise DraftRejected(
                        "%s item names a %r that appears nowhere in the commits or "
                        "the docs diff -- the drafter invented where the feature "
                        "lives: %s" % (name, noun, _one_line(item, 120)))


def prompt_items(max_items):
    """The ceiling told to the model: a little under the validated one, so a draft
    that runs one or two bullets over is still accepted instead of discarded."""
    return max(MAX_ITEMS, int(max_items) - PROMPT_MARGIN)


def system_prompt(max_items=MAX_ITEMS, max_summary=MAX_SUMMARY):
    """SYSTEM with this release's budgets filled in."""
    return (SYSTEM.replace("{MAX_ITEMS}", str(prompt_items(max_items)))
                  .replace("{MAX_SUMMARY}", str(int(max_summary))))


RESPONSE_SCHEMA = {
    "type": "OBJECT",
    "properties": {
        "headline": {"type": "STRING"},
        "summary": {"type": "STRING"},
        "added": {"type": "ARRAY", "items": {"type": "STRING"}},
        "improved": {"type": "ARRAY", "items": {"type": "STRING"}},
        "fixed": {"type": "ARRAY", "items": {"type": "STRING"}},
        "collapsed_count": {"type": "INTEGER"},
        "sources": {"type": "ARRAY", "items": {"type": "STRING"}},
    },
    "required": [
        "headline",
        "summary",
        "added",
        "improved",
        "fixed",
        "collapsed_count",
        "sources",
    ],
}


def _api_post(endpoint, payload, api_key):
    """POST JSON to a Gemini API model endpoint and return the decoded response."""
    url = "%s/%s:%s" % (API_BASE, MODEL, endpoint)
    body = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        url,
        data=body,
        headers={
            "Content-Type": "application/json",
            "x-goog-api-key": api_key,
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=API_TIMEOUT_SECONDS) as resp:
            raw = resp.read().decode("utf-8")
    except urllib.error.HTTPError as exc:
        detail = ""
        try:
            err_body = exc.read().decode("utf-8", errors="replace")
            err_json = json.loads(err_body)
            detail = err_json.get("error", {}).get("message") or err_body
        except Exception:
            detail = exc.reason or ""
        raise RuntimeError(
            "API %s HTTP %d: %s" % (endpoint, exc.code, _one_line(str(detail), 180))
        ) from None
    return json.loads(raw)


SLICE_SCHEMA = {
    "type": "OBJECT",
    "properties": {
        "slice_summary": {"type": "STRING"},
        "outcomes": {
            "type": "ARRAY",
            "items": {
                "type": "OBJECT",
                "properties": {
                    "category": {"type": "STRING"},
                    "theme": {"type": "STRING"},
                    "description": {"type": "STRING"},
                    "sources": {"type": "ARRAY", "items": {"type": "STRING"}},
                },
                "required": ["category", "theme", "description", "sources"],
            },
        },
        "minor_count": {"type": "INTEGER"},
    },
    "required": ["slice_summary", "outcomes", "minor_count"],
}

SLICE_SYSTEM = """\
You are one explorer worker analyzing a slice of commits from a large Snapmap+ \
(DOOM 2016 SnapMap mod) release. Distill only distinct, player-visible outcomes \
supported by these commits.

Rules:
- category must be one of: added, improved, fixed.
- theme: one or two words such as Mods, Workshop, Editor, Co-op, Scripting, Installer.
- description: one plain-language sentence describing the visible outcome, not internal mechanics.
- sources: exact 7-character lowercase hex commit hashes from the "commit" lines supporting that outcome.
- Count internal repairs, tiny fixes, or implementation-only commits in minor_count instead of listing them.
- Never invent UI locations (tab, panel, button, menu, dialog, window, etc.) not present in the commits.
- Never use newlines, square brackets, angle brackets, or backticks in any string.
"""


def _extract_json_text(raw):
    """Strip optional markdown code fences around a JSON object."""
    text = raw.strip()
    if text.startswith("```"):
        lines = text.splitlines()
        if len(lines) >= 2 and lines[-1].strip() == "```":
            text = "\n".join(lines[1:-1]).strip()
    if text and not text.startswith("{"):
        start = text.find("{")
        end = text.rfind("}")
        if start != -1 and end > start:
            text = text[start:end + 1]
    return text


def _parse_draft_payload(text):
    """Decode and type-check the model's JSON draft payload."""
    cleaned = _extract_json_text(text)
    try:
        data = json.loads(cleaned)
    except json.JSONDecodeError as exc:
        raise DraftRejected("model output is not valid JSON: %s" % exc) from None
    if not isinstance(data, dict):
        raise DraftRejected("model output is not a JSON object")

    for field in ("headline", "summary"):
        if not isinstance(data.get(field), str):
            raise DraftRejected("%s must be a string" % field)
    for field in ("added", "improved", "fixed", "sources"):
        value = data.get(field)
        if not isinstance(value, list) or not all(isinstance(x, str) for x in value):
            raise DraftRejected("%s must be a list of strings" % field)
    collapsed = data.get("collapsed_count")
    if isinstance(collapsed, bool) or not isinstance(collapsed, int):
        raise DraftRejected("collapsed_count must be an integer")

    return ChangelogDraft(
        headline=data["headline"],
        summary=data["summary"],
        added=list(data["added"]),
        improved=list(data["improved"]),
        fixed=list(data["fixed"]),
        collapsed_count=collapsed,
        sources=list(data["sources"]),
    )


def _extract_candidate_parts(response):
    """Validate a Gemini generateContent response and return (parts, output_text)."""
    feedback = response.get("promptFeedback") or {}
    if feedback.get("blockReason"):
        raise DraftRejected("the model declined this request (%s)"
                            % feedback["blockReason"])
    candidates = response.get("candidates") or []
    if not candidates:
        raise DraftRejected("no candidate returned in the response")
    candidate = candidates[0]
    finish_reason = candidate.get("finishReason")
    if finish_reason == "MAX_TOKENS":
        raise DraftRejected("the response hit the token cap and is incomplete")
    if finish_reason and finish_reason != "STOP":
        raise DraftRejected("the model declined this request (%s)" % finish_reason)

    parts = (candidate.get("content") or {}).get("parts") or []
    output_text = "".join(
        part.get("text", "")
        for part in parts
        if isinstance(part, dict) and not part.get("thought")
    ).strip()
    if not output_text:
        raise DraftRejected("no structured output in the response")
    return parts, output_text


def _run_synthesis(prompt, max_items, max_summary, api_key, thinking_level="medium"):
    """Count tokens and call Gemini generateContent with the 1-retry bullet-merge loop."""
    system = system_prompt(max_items, max_summary)
    system_instruction = {"parts": [{"text": system}]}
    contents = [{"role": "user", "parts": [{"text": prompt}]}]

    counted = _api_post(
        "countTokens",
        {
            "generateContentRequest": {
                "model": "models/" + MODEL,
                "systemInstruction": system_instruction,
                "contents": contents,
            }
        },
        api_key,
    )
    input_tokens = counted.get("totalTokens")
    if not isinstance(input_tokens, int):
        raise DraftRejected("token count response omitted totalTokens")
    if input_tokens > MAX_INPUT_TOKENS:
        raise DraftRejected("input is %d tokens (max %d)"
                            % (input_tokens, MAX_INPUT_TOKENS))

    for attempt in range(2):
        response = _api_post(
            "generateContent",
            {
                "systemInstruction": system_instruction,
                "contents": contents,
                "generationConfig": {
                    "maxOutputTokens": MAX_TOKENS,
                    "thinkingConfig": {"thinkingLevel": thinking_level},
                    "responseMimeType": "application/json",
                    "responseSchema": RESPONSE_SCHEMA,
                },
            },
            api_key,
        )
        parts, output_text = _extract_candidate_parts(response)
        parsed = _parse_draft_payload(output_text)
        total = len(parsed.added) + len(parsed.improved) + len(parsed.fixed)
        if total <= max_items or attempt == 1:
            return parsed
        contents = contents + [
            {"role": "model", "parts": parts},
            {
                "role": "user",
                "parts": [{
                    "text": (
                        "That draft has %d named bullets; the ceiling is %d. Merge related bullets "
                        "until there are at most %d, keeping every player-visible outcome and the "
                        "theme labels, and return the structured entry again."
                        % (total, prompt_items(max_items), prompt_items(max_items))
                    )
                }],
            },
        ]
    return parsed


def _summarize_slice(sl, api_key):
    """Map worker: distill one commit slice into structured player-visible outcomes."""
    prompt = (
        "Slice %d (areas: %s; %d commits):\n\n%s\n"
        % (sl["index"], ", ".join(sl["areas"]), sl["commit_count"], sl["text"])
    )
    response = _api_post(
        "generateContent",
        {
            "systemInstruction": {"parts": [{"text": SLICE_SYSTEM}]},
            "contents": [{"role": "user", "parts": [{"text": prompt}]}],
            "generationConfig": {
                "maxOutputTokens": 8000,
                "thinkingConfig": {"thinkingLevel": "medium"},
                "responseMimeType": "application/json",
                "responseSchema": SLICE_SCHEMA,
            },
        },
        api_key,
    )
    _, output_text = _extract_candidate_parts(response)
    try:
        digest = json.loads(_extract_json_text(output_text))
    except json.JSONDecodeError as exc:
        raise DraftRejected("slice %d output is not valid JSON: %s" % (sl["index"], exc)) from None
    return {
        "slice": sl["index"],
        "areas": sl["areas"],
        "commit_count": sl["commit_count"],
        "digest": digest,
    }


def _editing_pass_block():
    return (
        "\nFinal editing pass before returning the structured entry:\n"
        "- Treat the material above as evidence, not prose to copy. Write for a player.\n"
        "- Keep only distinct, supported outcomes a player can understand; do not fill the "
        "slots for their own sake, but do not collapse distinct outcomes of a large release "
        "into the unnamed count either.\n"
        "- Delete bullets about compiler internals, list counts, numbering or duplicate-entry repairs.\n"
        "- Delete optional diagnostic commands and troubleshooting procedures.\n"
        "- Rewrite unfamiliar developer terms as the behavior they describe, or omit the detail "
        "if the sources do not support a clear explanation.\n"
        "- Shorten each bullet toward 25 words and one main idea without dropping factual limits.\n"
        "- Check the headline and summary too: compatible changes combining does not mean "
        "conflicting changes work together, and skipping conflicting packages does not mean "
        "only one or exactly two are skipped.\n"
    )


def draft(commits, omitted_count, docs="", max_items=MAX_ITEMS, max_summary=MAX_SUMMARY):
    """Draft the changelog entry through the Gemini REST API using stdlib only."""
    api_key = os.environ.get("GEMINI_API_KEY", "").strip()
    if not api_key:
        raise RuntimeError("GEMINI_API_KEY is not set")

    prompt = (
        "Commits in this release:\n\n" + commits
        + "\n\nCommits not shown -- internal changes, or trimmed for length. "
        "Count these in collapsed_count and do not describe them: %d\n"
        % omitted_count
    )
    if docs:
        prompt += (
            "\nThe diff of the user-facing documentation over the same range. "
            "This is what a user can now do and where; explain it under the ELI5 "
            "policy, and do not name any part of the interface it does not name:\n\n"
            + docs + "\n")
    prompt += _editing_pass_block()
    return _run_synthesis(prompt, max_items, max_summary, api_key, thinking_level="medium")


def draft_deep(entries, omitted_count, docs="", max_items=MAX_ITEMS, max_summary=MAX_SUMMARY):
    """Map-reduce fan-out over every commit slice for large releases, then synthesize."""
    api_key = os.environ.get("GEMINI_API_KEY", "").strip()
    if not api_key:
        raise RuntimeError("GEMINI_API_KEY is not set")

    slices = partition_entries(entries)
    if len(slices) <= 1:
        commits = slices[0]["text"] if slices else ""
        return draft(commits, omitted_count, docs, max_items, max_summary)

    workers = min(DEEP_MAX_WORKERS, len(slices))
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        digests = list(pool.map(lambda sl: _summarize_slice(sl, api_key), slices))

    digests_json = json.dumps(digests, indent=2)
    prompt = (
        "This large release contains %d user-facing commits analyzed across %d explorer slices.\n"
        "Use the slice digests below as your complete inventory of what changed:\n\n%s\n\n"
        "Additional internal commits not shown (include these plus any unnamed minor changes "
        "in collapsed_count): %d\n"
        % (len(entries), len(slices), digests_json, omitted_count)
    )
    if docs:
        prompt += (
            "\nThe diff of the user-facing documentation over the same range. "
            "This is what a user can now do and where; explain it under the ELI5 "
            "policy, and do not name any part of the interface it does not name:\n\n"
            + docs + "\n")
    prompt += _editing_pass_block()
    return _run_synthesis(prompt, max_items, max_summary, api_key, thinking_level="high")


def export_brief(out_dir, tag, base, entries, omitted_count, docs, max_items, max_summary):
    """Write an un-truncated release brief bundle for local agent or subagent drafting."""
    root = pathlib.Path(out_dir)
    slices_dir = root / "slices"
    slices_dir.mkdir(parents=True, exist_ok=True)
    slices = partition_entries(entries)
    slice_files = []
    for sl in slices:
        rel = "slices/slice_%02d.txt" % sl["index"]
        header = "# Slice %d | areas: %s | commits: %d\n\n" % (
            sl["index"], ", ".join(sl["areas"]), sl["commit_count"]
        )
        (root / rel).write_text(header + sl["text"] + "\n", encoding="utf-8", newline="\n")
        slice_files.append({
            "path": rel,
            "areas": sl["areas"],
            "commit_count": sl["commit_count"],
        })
    (root / "docs_diff.txt").write_text(docs, encoding="utf-8", newline="\n")
    meta = {
        "tag": tag,
        "base": base,
        "user_facing_commits": len(entries),
        "internal_omitted_count": omitted_count,
        "max_items": max_items,
        "prompt_items": prompt_items(max_items),
        "max_summary": max_summary,
        "slices": slice_files,
        "docs_diff_path": "docs_diff.txt",
        "system_prompt": system_prompt(max_items, max_summary),
        "editing_pass": _editing_pass_block().strip(),
        "response_schema": RESPONSE_SCHEMA,
    }
    (root / "brief.json").write_text(
        json.dumps(meta, indent=2) + "\n", encoding="utf-8", newline="\n"
    )
    return root


def draft_local(provider, tag, base, entries, omitted_count, docs, max_items, max_summary, deep=False):
    """Delegate changelog drafting to a locally installed subscription CLI."""
    exe = shutil.which(provider)
    if not exe:
        raise RuntimeError(
            "local CLI %r was not found on PATH; install it or use --export-brief with --from-json"
            % provider
        )
    with tempfile.TemporaryDirectory(prefix="snapmap-changelog-") as tmp:
        brief_dir = export_brief(
            tmp, tag, base, entries, omitted_count, docs, max_items, max_summary
        )
        slices = partition_entries(entries)
        subagent_hint = (
            "There are %d commit slices in slices/. Use parallel subagents to explore each slice "
            "and docs_diff.txt before synthesizing the final entry.\n" % len(slices)
            if (deep or len(slices) > 1) else ""
        )
        prompt = (
            "Read brief.json, docs_diff.txt, and every file under slices/ in %s.\n"
            "%s"
            "Follow brief.json's system_prompt and editing_pass strictly. "
            "Return ONLY one valid JSON object matching brief.json's response_schema, "
            "with no surrounding prose."
            % (str(brief_dir), subagent_hint)
        )
        if provider == "codex":
            out_file = brief_dir / "draft.json"
            cmd = [exe, "exec", "--output-last-message", str(out_file), prompt]
            proc = subprocess.run(
                cmd, capture_output=True, text=True, encoding="utf-8",
                errors="replace", timeout=LOCAL_CLI_TIMEOUT_SECONDS,
            )
            if proc.returncode != 0:
                raise RuntimeError("local codex exited %d: %s" % (
                    proc.returncode, _one_line(proc.stderr or proc.stdout, 180)))
            raw = out_file.read_text(encoding="utf-8") if out_file.is_file() else proc.stdout
        elif provider == "claude":
            cmd = [exe, "-p", prompt]
            proc = subprocess.run(
                cmd, capture_output=True, text=True, encoding="utf-8",
                errors="replace", timeout=LOCAL_CLI_TIMEOUT_SECONDS,
            )
            if proc.returncode != 0:
                raise RuntimeError("local claude exited %d: %s" % (
                    proc.returncode, _one_line(proc.stderr or proc.stdout, 180)))
            raw = proc.stdout
        elif provider == "gemini":
            cmd = [exe, "-p", prompt]
            proc = subprocess.run(
                cmd, capture_output=True, text=True, encoding="utf-8",
                errors="replace", timeout=LOCAL_CLI_TIMEOUT_SECONDS,
            )
            if proc.returncode != 0:
                raise RuntimeError("local gemini exited %d: %s" % (
                    proc.returncode, _one_line(proc.stderr or proc.stdout, 180)))
            raw = proc.stdout
        else:
            raise RuntimeError("unsupported local provider: %s" % provider)
        return _parse_draft_payload(raw)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--tag", required=True)
    ap.add_argument("--base", default="")
    ap.add_argument("--out")
    ap.add_argument("--sources-out")
    ap.add_argument("--dry-run", action="store_true",
                    help="print notes to stdout and sources to stderr; write no files")
    ap.add_argument("--deep", action="store_true", default=None,
                    help="fan out over all commit slices without truncation before synthesizing")
    ap.add_argument("--no-deep", dest="deep", action="store_false",
                    help="force single-pass drafting even on releases over %d commits"
                    % AUTO_DEEP_COMMITS)
    ap.add_argument("--local", choices=("claude", "codex", "gemini"),
                    help="delegate drafting to a locally installed subscription CLI instead of the API")
    ap.add_argument("--export-brief",
                    help="write an un-truncated release brief directory for local agent/subagent drafting")
    ap.add_argument("--from-json",
                    help="validate and render a ChangelogDraft JSON file (or '-' for stdin)")
    args = ap.parse_args(argv)

    if args.local and args.from_json:
        ap.error("--local cannot be combined with --from-json")
    if args.export_brief:
        if args.dry_run or args.out or args.sources_out or args.local or args.from_json:
            ap.error("--export-brief cannot be combined with drafting or output flags")
        entries, subjects, omitted = collect_all(args.base)
        docs = collect_docs(args.base)
        max_items, max_summary = item_budget(len(subjects)), summary_budget(len(subjects))
        out_path = export_brief(
            args.export_brief, args.tag, args.base, entries, omitted, docs, max_items, max_summary
        )
        print(str(out_path))
        return 0

    if args.dry_run:
        if args.out or args.sources_out:
            ap.error("--dry-run cannot be combined with output file options")
    elif not args.out or not args.sources_out:
        ap.error("--out and --sources-out are required unless --dry-run is used")

    date = datetime.date.today().isoformat()
    subjects = []
    try:
        # collect() is inside the try on purpose: a git failure must degrade to
        # a skeleton like every other failure, not kill the workflow.
        docs = collect_docs(args.base)
        if args.from_json or args.local or args.deep is True:
            entries, subjects, omitted = collect_all(args.base)
            commits = "\n\n".join(e["block"] for e in entries)
            max_items, max_summary = item_budget(len(subjects)), summary_budget(len(subjects))
            if not args.dry_run:
                print("::notice::%d user-facing commits in range: up to %d bullets, summary up to %d "
                      "characters" % (len(subjects), max_items, max_summary), file=sys.stderr)
            if args.from_json:
                raw_json = (
                    sys.stdin.read() if args.from_json == "-"
                    else pathlib.Path(args.from_json).read_text(encoding="utf-8")
                )
                parsed = _parse_draft_payload(raw_json)
            elif args.local:
                parsed = draft_local(
                    args.local, args.tag, args.base, entries, omitted, docs,
                    max_items, max_summary, deep=bool(args.deep),
                )
            else:
                parsed = draft_deep(entries, omitted, docs, max_items, max_summary)
        else:
            commits, subjects, omitted = collect(args.base)
            use_deep = (
                args.deep is None
                and (len(subjects) >= AUTO_DEEP_COMMITS or len(commits) >= MAX_PROMPT_CHARS - 2000)
            )
            if use_deep:
                entries, subjects, omitted = collect_all(args.base)
                commits = "\n\n".join(e["block"] for e in entries)
                max_items, max_summary = item_budget(len(subjects)), summary_budget(len(subjects))
                if not args.dry_run:
                    print("::notice::%d user-facing commits in range (deep fan-out): up to %d "
                          "bullets, summary up to %d characters"
                          % (len(subjects), max_items, max_summary), file=sys.stderr)
                parsed = draft_deep(entries, omitted, docs, max_items, max_summary)
            else:
                max_items, max_summary = item_budget(len(subjects)), summary_budget(len(subjects))
                if not args.dry_run:   # the preview's stderr carries only the sources table
                    print("::notice::%d user-facing commits in range: up to %d bullets, summary up to %d "
                          "characters" % (len(subjects), max_items, max_summary), file=sys.stderr)
                parsed = draft(commits, omitted, docs, max_items, max_summary)
        validate(parsed, omitted, max_items, max_summary)
        check_grounded(parsed, _corpus(commits, docs))
        section, sources = render(args.tag, date, parsed), render_sources(parsed)
    except Exception as exc:            # noqa: BLE001 -- file mode retains its fallback
        reason = _one_line("%s: %s" % (type(exc).__name__, exc))
        if args.dry_run or args.from_json or args.local:
            print("Draft preview failed: " + reason, file=sys.stderr)
            return 1
        print("::warning::drafting failed, falling back to a skeleton -- " + reason,
              file=sys.stderr)
        section = render_skeleton(args.tag, date, subjects, reason)
        sources = "_Drafting failed; there are no cited commits._\n"

    if args.dry_run:
        print(section, end="")
        print(sources, end="", file=sys.stderr)
        return 0

    for path, content in [(args.out, section), (args.sources_out, sources)]:
        with open(path, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(content)
    return 0


if __name__ == "__main__":
    sys.exit(main())
