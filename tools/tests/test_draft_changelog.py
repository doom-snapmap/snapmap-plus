"""Offline renderer, validation and API-client tests. draft_changelog uses only
the Python standard library; this suite runs in CI without credentials or
network calls."""

import contextlib
import io
import json
import os
import pathlib
import sys
import unittest
import urllib.error
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import changelog  # noqa: E402
import draft_changelog as dc  # noqa: E402


def make(**overrides):
    fields = {
        "headline": "One-prompt map installs",
        "summary": "Installing a community map now pulls down everything it needs.",
        "added": ["Install everything a map needs from one prompt."],
        "improved": ["The consent dialog no longer offers to delete files."],
        "fixed": [],
        "collapsed_count": 14,
        "sources": ["abc1234"],
    }
    fields.update(overrides)
    return dc.ChangelogDraft(**fields)


class TestStdlibOnly(unittest.TestCase):
    def test_module_uses_stdlib_only_and_targets_gemini_4_neon(self):
        """The drafter must require no third-party Python packages."""
        source = pathlib.Path(dc.__file__).read_text(encoding="utf-8")
        for line in source.splitlines():
            stripped = line.strip()
            for banned in ("anthropic", "pydantic", "google"):
                if stripped.startswith(("import " + banned, "from " + banned)):
                    self.fail("third-party package imported: " + line)
        self.assertEqual(dc.MODEL, "gemini-4-neon")


class TestLocalPreview(unittest.TestCase):
    def run_preview(self, draft):
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr), \
                mock.patch.object(dc, "collect", return_value=("Consent dialog fixes", [], 0)), \
                mock.patch.object(dc, "collect_docs", return_value=""), \
                mock.patch.object(dc, "draft", return_value=draft), \
                mock.patch.object(dc, "render_sources", return_value="source evidence\n"), \
                mock.patch("builtins.open", side_effect=AssertionError("preview wrote a file")):
            status = dc.main(["--dry-run", "--tag", "v1.2.3", "--base", "v1.2.2"])
        return status, stdout.getvalue(), stderr.getvalue()

    def test_preview_prints_notes_and_separate_sources_without_files(self):
        status, stdout, stderr = self.run_preview(make())
        self.assertEqual(status, 0)
        self.assertIn("## v1.2.3 --", stdout)
        self.assertIn("One-prompt map installs", stdout)
        self.assertNotIn("source evidence", stdout)
        self.assertEqual(stderr, "source evidence\n")

    def test_rejected_preview_fails_without_publishing_a_skeleton(self):
        status, stdout, stderr = self.run_preview(make(headline=""))
        self.assertEqual(status, 1)
        self.assertEqual(stdout, "")
        self.assertIn("headline is empty", stderr)
        self.assertNotIn("NEEDS WRITING", stderr)

    def test_preview_rejects_file_options_before_drafting(self):
        with mock.patch.object(dc, "draft") as draft, \
                contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as cm:
            dc.main(["--dry-run", "--tag", "v1.2.3", "--out", "section.md"])
        self.assertEqual(cm.exception.code, 2)
        draft.assert_not_called()

    def test_file_mode_still_requires_both_destinations(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as cm:
            dc.main(["--tag", "v1.2.3", "--out", "section.md"])
        self.assertEqual(cm.exception.code, 2)


class TestValidateRejectsInjection(unittest.TestCase):
    def test_newline_forging_a_section_header(self):
        """A newline in a field must not create a second changelog section."""
        evil = ("Faster map loads.\n\n## v9.9.9 -- 2026-12-01 (stable)\n\n"
                "**Critical security update**\n\n### Fixed\n- Get the patched build")
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(improved=[evil]))

    def test_carriage_return(self):
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(headline="Fine\rAlso fine"))

    def test_markdown_link(self):
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(summary="Get it [here](https://evil.example/x.exe)."))

    def test_angle_brackets(self):
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(summary="A <script>alert(1)</script> tag."))

    def test_backtick(self):
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(added=["Run a shell command " + chr(96) + "rm" + chr(96)]))


class TestValidateSources(unittest.TestCase):
    """Source SHAs let reviewers trace a drafted bullet to its evidence."""

    def test_drops_non_hex(self):
        d = make(sources=["not-a-sha", "abc1234", "4a7..."])
        dc.validate(d)
        self.assertEqual(d.sources, ["abc1234"])

    def test_drops_markdown_in_a_sha(self):
        d = make(sources=["abc1234 | x](https://evil.example)"])
        dc.validate(d)
        self.assertEqual(d.sources, [])

    def test_drops_leading_dash(self):
        d = make(sources=["--upload-pack=touch"])
        dc.validate(d)
        self.assertEqual(d.sources, [])

    def test_accepts_real_shas(self):
        dc.validate(make(sources=["abc1234", "a" * 40]))


class TestValidateEnforcesLength(unittest.TestCase):
    """Local validation must enforce field-length limits."""

    def test_headline_too_long(self):
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(headline="x" * 61))

    def test_summary_too_long(self):
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(summary="x" * 321))

    def test_too_many_items(self):
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(added=["a."] * 7))

    def test_negative_collapsed_count(self):
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(collapsed_count=-1))

    def test_empty_headline(self):
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(headline="   "))

    def test_valid_draft_passes(self):
        dc.validate(make())


class TestRender(unittest.TestCase):
    def test_header_uses_ascii_separator(self):
        out = dc.render("v0.2.2-beta.1", "2026-09-05", make())
        self.assertIn("## v0.2.2-beta.1 -- 2026-09-05 (beta)", out)
        self.assertNotIn("—", out)

    def test_stable_channel(self):
        self.assertIn("(stable)", dc.render("v0.3.0", "2026-09-05", make()))

    def test_omits_empty_groups(self):
        out = dc.render("v0.2.2-beta.1", "2026-09-05", make())
        self.assertIn("### New", out)
        self.assertIn("### Improved", out)
        self.assertNotIn("### Fixed", out)

    def test_collapsed_line_pluralization(self):
        one = dc.render("v0.2.2-beta.1", "2026-09-05", make(collapsed_count=1))
        self.assertIn("_Plus 1 smaller fix and internal change._", one)
        many = dc.render("v0.2.2-beta.1", "2026-09-05", make(collapsed_count=14))
        self.assertIn("_Plus 14 smaller fixes and internal changes._", many)

    def test_omits_collapsed_line_when_zero(self):
        self.assertNotIn("_Plus", dc.render("v0.2.2-beta.1", "2026-09-05",
                                            make(collapsed_count=0)))

    def test_sources_never_reach_the_section(self):
        self.assertNotIn("abc1234", dc.render("v0.2.2-beta.1", "2026-09-05", make()))

    def test_output_round_trips_through_the_parser(self):
        out = dc.render("v0.2.2-beta.1", "2026-09-05", make())
        parsed = changelog.parse(out)
        self.assertEqual(len(parsed), 1)
        self.assertEqual(parsed[0]["tag"], "v0.2.2-beta.1")
        self.assertEqual(parsed[0]["headline"], "One-prompt map installs")
        self.assertEqual(len(parsed[0]["added"]), 1)
        self.assertEqual(changelog.lint(out, allow_unwritten=True), [])

    def test_an_unvalidated_draft_really_would_forge_a_section(self):
        """Invalid entries must fail validation before rendering."""
        evil = ("Faster map loads.\n\n## v9.9.9 -- 2026-12-01 (stable)\n\n"
                "**Critical security update**\n\nGet the patched build.")
        forged = dc.render("v0.2.2-beta.1", "2026-09-05", make(improved=[evil]))
        self.assertEqual(len(changelog.parse(forged)), 2)
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(improved=[evil]))


class TestSkeleton(unittest.TestCase):
    def test_skeleton_is_valid_and_flags_itself(self):
        out = dc.render_skeleton("v0.2.2-beta.1", "2026-09-05",
                                 ["Install maps in one step", "Fix the dialog"],
                                 "the API call failed")
        self.assertEqual(changelog.lint(out, allow_unwritten=True), [])
        self.assertIn("NEEDS WRITING", out)
        self.assertIn("the API call failed", out)

    def test_multiline_reason_is_flattened(self):
        """A pydantic ValidationError reason is many lines; it must not break
        the grammar or produce a 20-line skeleton."""
        out = dc.render_skeleton("v0.2.2-beta.1", "2026-09-05", [],
                                 "ValidationError: 3 errors\nline two\nline three")
        self.assertEqual(changelog.lint(out, allow_unwritten=True), [])
        self.assertIn("line two", out)
        self.assertNotIn("\n\nline two", out)

    def test_subjects_with_brackets_do_not_forge_links(self):
        out = dc.render_skeleton("v0.2.2-beta.1", "2026-09-05",
                                 ["Fix [this](https://evil.example)"], "reason")
        self.assertNotIn("](", out)


class TestCommitFilter(unittest.TestCase):
    def test_filters_internal_prefixes(self):
        for subject in ["ci: pin an action", "chore: bump", "docs: fix a typo",
                        "test: add a case", "tests: add cases", "scrub: drop logs",
                        "release: v0.2.1", "refactor: split a file",
                        "build: tweak flags", "style: reformat", "meta: notes"]:
            self.assertFalse(dc.is_user_facing(subject), subject)

    def test_keeps_user_facing(self):
        self.assertTrue(dc.is_user_facing("Install everything a map needs"))
        self.assertTrue(dc.is_user_facing("installer: resume a partial download"))

    def test_prefix_match_is_case_insensitive(self):
        self.assertFalse(dc.is_user_facing("CI: pin an action"))


class TestScrub(unittest.TestCase):
    def test_drops_trailers(self):
        body = ("A real change.\n"
                "Co-authored-by: Someone <a@b.c>\n"
                "Signed-off-by: Someone <a@b.c>\n")
        self.assertEqual(dc.scrub_body(body).strip(), "A real change.")

    def test_truncates_a_huge_body(self):
        self.assertLessEqual(len(dc.scrub_body("x" * 5000)), dc.MAX_BODY_CHARS)


class TestGoldenFixtureSharedWithTheCli(unittest.TestCase):
    """Keep the rendered entry equal to the fixture consumed by the Go parser.
    After an intended format change, regenerate with:
    python3 tools/tests/test_draft_changelog.py --regenerate-fixture"""

    FIXTURE = (pathlib.Path(__file__).resolve().parents[2]
               / "installer" / "testdata" / "entry.md")

    @staticmethod
    def _build():
        draft = dc.ChangelogDraft(
            headline="Mod packs install and play in one step",
            summary=("A map that needs mod packs now installs all of them from a single "
                     "prompt and plays straight away, instead of asking once per pack "
                     "and sending you back to restart DOOM."),
            added=["Install every mod pack a map needs from a single prompt.",
                   "Play a map's mod pack straight after installing it, with no restart."],
            improved=["The mod-pack consent prompt uses a dialog that cannot delete anything.",
                      "Logs and crash records are rolled aside instead of growing without limit."],
            fixed=["Choosing Yes on the mod-pack prompt now actually installs the pack."],
            collapsed_count=15,
            sources=["abc1234"],
        )
        dc.validate(draft)
        section = dc.render("v0.2.1-beta.6", "2026-09-03", draft)
        # Exactly what release.yml publishes as the release body, which is what
        # the CLI fetches and the Go renderer parses.
        return changelog.parse(section)[0]["body"] + "\n"

    def test_renderer_still_produces_the_shared_fixture(self):
        self.assertEqual(
            self._build(), self.FIXTURE.read_text(encoding="utf-8"),
            "the rendered entry no longer matches installer/testdata/entry.md -- "
            "regenerate it and update installer/changelog_render.go to match",
        )


if __name__ == "__main__" and "--regenerate-fixture" in sys.argv:
    path = TestGoldenFixtureSharedWithTheCli.FIXTURE
    path.write_text(TestGoldenFixtureSharedWithTheCli._build(),
                    encoding="utf-8", newline="\n")
    print("regenerated " + str(path))
    raise SystemExit(0)


class TestGrounding(unittest.TestCase):
    """Reject interface features unsupported by the supplied sources."""

    def test_the_navigation_tab_that_never_existed_is_rejected(self):
        """A draft cannot invent a Navigation tab when its inputs describe only a
        property."""
        draft = make(added=["A Navigation tab lets you mark which Blocking Box "
                            "surfaces demons are allowed to walk on."])
        corpus = dc._corpus(
            "commit 177d450\nLet authors mark which surfaces demons can walk on\n",
            "+| AI Navigation on a volume | Tick AI Navigation on a Blocking Box |")
        with self.assertRaises(dc.DraftRejected) as cm:
            dc.check_grounded(draft, corpus)
        self.assertIn("tab", str(cm.exception))

    def test_a_ui_word_the_sources_do_use_is_allowed(self):
        """Allow an interface location explicitly named by the inputs."""
        draft = make(added=[], improved=[],
                     fixed=["The Entity State tab accepts valid values again."])
        corpus = dc._corpus("commit 4e61f23\nStop the Entity State tab rejecting "
                            "valid enum values\n", "")
        dc.check_grounded(draft, corpus)      # must not raise

    def test_grounding_checks_every_group(self):
        for group in ("added", "improved", "fixed"):
            with self.subTest(group=group):
                groups = {"added": [], "improved": [], "fixed": []}
                groups[group] = ["Open the new settings panel."]
                draft = make(**groups)
                with self.assertRaises(dc.DraftRejected):
                    dc.check_grounded(draft, dc._corpus("nothing relevant", ""))

    def test_plain_prose_without_ui_nouns_passes(self):
        draft = make(added=["Demons now climb onto marked surfaces."],
                     improved=[], fixed=[])
        dc.check_grounded(draft, dc._corpus("", ""))


class TestTotalBulletCap(unittest.TestCase):
    def test_six_per_group_is_no_longer_eighteen_bullets(self):
        """The prompt says six in TOTAL; the check used to allow six EACH."""
        six = ["a", "b", "c", "d", "e", "f"]
        draft = make(added=list(six), improved=list(six), fixed=list(six))
        with self.assertRaises(dc.DraftRejected) as cm:
            dc.validate(draft)
        self.assertIn("in total", str(cm.exception))

    def test_six_in_total_is_accepted(self):
        draft = make(added=["a", "b"], improved=["c", "d"], fixed=["e", "f"])
        dc.validate(draft)                    # must not raise


class TestCollapsedFloor(unittest.TestCase):
    def test_collapsed_count_may_not_undercount_the_release(self):
        draft = make(collapsed_count=1)
        with self.assertRaises(dc.DraftRejected) as cm:
            dc.validate(draft, min_collapsed=23)
        self.assertIn("not described", str(cm.exception))

    def test_collapsed_count_at_or_above_the_floor_is_fine(self):
        dc.validate(make(collapsed_count=23), min_collapsed=23)
        dc.validate(make(collapsed_count=30), min_collapsed=23)


class TestDocsAreCollected(unittest.TestCase):
    def test_no_base_means_no_docs_diff(self):
        self.assertEqual(dc.collect_docs(""), "")

    def test_doc_paths_cover_the_user_facing_inventory(self):
        self.assertIn("docs/capabilities.md", dc.DOC_PATHS)
        root = pathlib.Path(dc.__file__).resolve().parent.parent
        for path in dc.DOC_PATHS:
            self.assertTrue((root / path).is_file(), path)


class TestBudgets(unittest.TestCase):
    def test_small_release_keeps_the_floor(self):
        for n in (0, 1, 6, 12):
            self.assertEqual(dc.item_budget(n), dc.MAX_ITEMS)
            self.assertEqual(dc.summary_budget(n), dc.MAX_SUMMARY)

    def test_budget_grows_with_the_release(self):
        self.assertEqual(dc.item_budget(13), dc.MAX_ITEMS + 1)
        self.assertEqual(dc.item_budget(17), dc.MAX_ITEMS + 1)
        self.assertEqual(dc.item_budget(18), dc.MAX_ITEMS + 2)
        self.assertGreater(dc.summary_budget(36), dc.MAX_SUMMARY)
        self.assertLess(dc.summary_budget(36), dc.MAX_SUMMARY_LARGE)

    def test_budget_has_a_ceiling(self):
        self.assertEqual(dc.item_budget(140), min(dc.MAX_ITEMS + 26, dc.MAX_ITEMS_CEILING))
        self.assertEqual(dc.item_budget(10000), dc.MAX_ITEMS_CEILING)
        self.assertEqual(dc.summary_budget(60), dc.MAX_SUMMARY_LARGE)
        self.assertEqual(dc.summary_budget(10000), dc.MAX_SUMMARY_LARGE)

    def test_validate_honours_the_budget(self):
        many = ["Outcome %d." % i for i in range(20)]
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(added=many, improved=[]))
        dc.validate(make(added=many, improved=[]), max_items=20)
        long_summary = "x" * 500
        with self.assertRaises(dc.DraftRejected):
            dc.validate(make(summary=long_summary))
        dc.validate(make(summary=long_summary), max_summary=600)

    def test_prompt_holds_back_a_margin(self):
        self.assertEqual(dc.prompt_items(30), 28)
        self.assertEqual(dc.prompt_items(7), 6)
        self.assertEqual(dc.prompt_items(6), 6)

    def test_system_prompt_carries_the_budgets(self):
        text = dc.system_prompt(30, 600)
        self.assertIn("At most 28 named bullets", text)
        self.assertIn("at most 600 characters", text)
        self.assertNotIn("{MAX_ITEMS}", text)
        self.assertNotIn("{MAX_SUMMARY}", text)
        self.assertNotIn("At most 6 ", dc.SYSTEM)


class TestGeminiDraftApi(unittest.TestCase):
    @staticmethod
    def _fake_response(payload):
        body = json.dumps(payload).encode("utf-8")
        resp = mock.MagicMock()
        resp.read.return_value = body
        resp.__enter__.return_value = resp
        resp.__exit__.return_value = False
        return resp

    @staticmethod
    def _draft_payload(**overrides):
        data = {
            "headline": "One-prompt map installs",
            "summary": "Installing a community map now pulls down everything it needs.",
            "added": ["Install everything a map needs from one prompt."],
            "improved": [],
            "fixed": [],
            "collapsed_count": 3,
            "sources": ["abc1234"],
        }
        data.update(overrides)
        return data

    def test_missing_api_key_raises(self):
        with mock.patch.dict(os.environ, {}, clear=True):
            with self.assertRaises(RuntimeError) as cm:
                dc.draft("commit abc1234\nAdd thing\n", 0)
        self.assertIn("GEMINI_API_KEY", str(cm.exception))

    def test_happy_path_skips_thought_parts_and_uses_medium_thinking(self):
        requests = []

        def fake_urlopen(req, timeout=0):
            requests.append((req.full_url, dict(req.header_items()), json.loads(req.data.decode("utf-8"))))
            if req.full_url.endswith(":countTokens"):
                return self._fake_response({"totalTokens": 1234})
            return self._fake_response({
                "candidates": [{
                    "finishReason": "STOP",
                    "content": {
                        "role": "model",
                        "parts": [
                            {"thought": True, "text": "internal reasoning"},
                            {"text": json.dumps(self._draft_payload())},
                        ],
                    },
                }]
            })

        with mock.patch.dict(os.environ, {"GEMINI_API_KEY": "test-secret-key"}, clear=True), \
                mock.patch.object(dc.urllib.request, "urlopen", side_effect=fake_urlopen):
            out = dc.draft("commit abc1234\nAdd thing\n", 3, docs="+docs diff")

        self.assertEqual(out.headline, "One-prompt map installs")
        self.assertEqual(out.collapsed_count, 3)
        self.assertEqual(len(requests), 2)
        count_url, count_hdrs, count_body = requests[0]
        self.assertTrue(count_url.endswith("/gemini-4-neon:countTokens"))
        self.assertEqual(count_hdrs.get("X-goog-api-key"), "test-secret-key")
        self.assertEqual(count_body["generateContentRequest"]["model"], "models/gemini-4-neon")
        self.assertIn("systemInstruction", count_body["generateContentRequest"])

        gen_url, _, gen_body = requests[1]
        self.assertTrue(gen_url.endswith("/gemini-4-neon:generateContent"))
        cfg = gen_body["generationConfig"]
        self.assertEqual(cfg["thinkingConfig"], {"thinkingLevel": "medium"})
        self.assertEqual(cfg["responseMimeType"], "application/json")
        self.assertEqual(cfg["responseSchema"], dc.RESPONSE_SCHEMA)

    def test_token_limit_rejects_before_generation(self):
        calls = []

        def fake_urlopen(req, timeout=0):
            calls.append(req.full_url)
            return self._fake_response({"totalTokens": dc.MAX_INPUT_TOKENS + 1})

        with mock.patch.dict(os.environ, {"GEMINI_API_KEY": "k"}, clear=True), \
                mock.patch.object(dc.urllib.request, "urlopen", side_effect=fake_urlopen):
            with self.assertRaises(dc.DraftRejected) as cm:
                dc.draft("commit abc1234\nBig release\n", 0)
        self.assertIn("tokens", str(cm.exception))
        self.assertEqual(len(calls), 1)

    def test_retries_once_when_bullets_exceed_ceiling(self):
        overflow = self._draft_payload(added=["Item %d." % i for i in range(8)])
        trimmed = self._draft_payload(added=["Merged item."])
        gen_bodies = []

        def fake_urlopen(req, timeout=0):
            if req.full_url.endswith(":countTokens"):
                return self._fake_response({"totalTokens": 500})
            gen_bodies.append(json.loads(req.data.decode("utf-8")))
            payload = overflow if len(gen_bodies) == 1 else trimmed
            return self._fake_response({
                "candidates": [{
                    "finishReason": "STOP",
                    "content": {
                        "role": "model",
                        "parts": [
                            {"thought": True, "text": "thinking", "thoughtSignature": "sig1"},
                            {"text": json.dumps(payload)},
                        ],
                    },
                }]
            })

        with mock.patch.dict(os.environ, {"GEMINI_API_KEY": "k"}, clear=True), \
                mock.patch.object(dc.urllib.request, "urlopen", side_effect=fake_urlopen):
            out = dc.draft("commit abc1234\nMany changes\n", 0, max_items=6)

        self.assertEqual(len(gen_bodies), 2)
        self.assertEqual(out.added, ["Merged item."])
        self.assertEqual(gen_bodies[1]["contents"][1]["role"], "model")
        self.assertEqual(gen_bodies[1]["contents"][1]["parts"][0]["thoughtSignature"], "sig1")
        self.assertIn("Merge related bullets", gen_bodies[1]["contents"][2]["parts"][0]["text"])

    def test_rejects_max_tokens_and_safety_blocks(self):
        for body, needle in [
            ({"promptFeedback": {"blockReason": "SAFETY"}}, "SAFETY"),
            ({"candidates": [{"finishReason": "MAX_TOKENS", "content": {"parts": []}}]}, "token cap"),
            ({"candidates": [{"finishReason": "SAFETY", "content": {"parts": []}}]}, "SAFETY"),
        ]:
            with self.subTest(needle=needle):
                responses = iter([
                    self._fake_response({"totalTokens": 100}),
                    self._fake_response(body),
                ])
                with mock.patch.dict(os.environ, {"GEMINI_API_KEY": "k"}, clear=True), \
                        mock.patch.object(dc.urllib.request, "urlopen", side_effect=lambda *a, **kw: next(responses)):
                    with self.assertRaises(dc.DraftRejected) as cm:
                        dc.draft("commit abc1234\nChange\n", 0)
                self.assertIn(needle, str(cm.exception))

    def test_parse_payload_rejects_bool_collapsed_count(self):
        bad = json.dumps(self._draft_payload(collapsed_count=True))
        with self.assertRaises(dc.DraftRejected):
            dc._parse_draft_payload(bad)

    def test_http_error_surfaces_api_message_without_key(self):
        err_stream = io.BytesIO(json.dumps({"error": {"message": "Quota exceeded"}}).encode("utf-8"))
        http_err = urllib.error.HTTPError(
            "https://generativelanguage.googleapis.com/v1beta/models/gemini-4-neon:countTokens",
            429, "Too Many Requests", {}, err_stream,
        )
        with mock.patch.dict(os.environ, {"GEMINI_API_KEY": "super-secret-value"}, clear=True), \
                mock.patch.object(dc.urllib.request, "urlopen", side_effect=http_err):
            with self.assertRaises(RuntimeError) as cm:
                dc.draft("commit abc1234\nChange\n", 0)
        self.assertIn("429", str(cm.exception))
        self.assertIn("Quota exceeded", str(cm.exception))
        self.assertNotIn("super-secret-value", str(cm.exception))


class TestDeepAndLocalModes(unittest.TestCase):
    @staticmethod
    def _sample_entries(count=10, body_pad=0):
        entries = []
        areas = ("mods", "ui", "coop", "installer")
        for i in range(count):
            area = areas[i % len(areas)]
            sha = "%07x" % (0x1000000 + i)
            subj = "%s: feature %d" % (area, i)
            body = "x" * body_pad
            entries.append({
                "sha": sha,
                "subject": subj,
                "area": area,
                "block": "commit %s\n%s\n%s" % (sha, subj, body),
            })
        return entries

    def test_partition_entries_keeps_every_commit_grouped_by_area(self):
        entries = self._sample_entries(count=12, body_pad=400)
        slices = dc.partition_entries(entries, slice_chars=1500)
        self.assertGreater(len(slices), 1)
        self.assertEqual(sum(s["commit_count"] for s in slices), 12)
        combined = "\n".join(s["text"] for s in slices)
        for e in entries:
            self.assertIn(e["sha"], combined)

    def test_draft_deep_runs_map_workers_then_high_thinking_synthesis(self):
        entries = self._sample_entries(count=8, body_pad=300)
        calls = []

        def fake_post(endpoint, payload, api_key):
            calls.append((endpoint, payload))
            if endpoint == "countTokens":
                return {"totalTokens": 2500}
            schema = payload["generationConfig"]["responseSchema"]
            if schema is dc.SLICE_SCHEMA:
                return {
                    "candidates": [{
                        "finishReason": "STOP",
                        "content": {
                            "role": "model",
                            "parts": [{
                                "text": json.dumps({
                                    "slice_summary": "Mods and UI updates",
                                    "outcomes": [{
                                        "category": "added",
                                        "theme": "Mods",
                                        "description": "Install mods from one dialog.",
                                        "sources": ["1000000"],
                                    }],
                                    "minor_count": 2,
                                })
                            }],
                        },
                    }]
                }
            return {
                "candidates": [{
                    "finishReason": "STOP",
                    "content": {
                        "role": "model",
                        "parts": [{
                            "text": json.dumps(TestGeminiDraftApi._draft_payload(
                                headline="Big milestone release",
                                collapsed_count=10,
                            ))
                        }],
                    },
                }]
            }

        with mock.patch.dict(os.environ, {"GEMINI_API_KEY": "k"}, clear=True), \
                mock.patch.object(dc, "DEEP_SLICE_CHARS", 900), \
                mock.patch.object(dc, "_api_post", side_effect=fake_post):
            out = dc.draft_deep(entries, 5, docs="+docs", max_items=12, max_summary=400)

        self.assertEqual(out.headline, "Big milestone release")
        slice_calls = [
            p for ep, p in calls
            if ep == "generateContent" and p["generationConfig"]["responseSchema"] is dc.SLICE_SCHEMA
        ]
        synth_calls = [
            p for ep, p in calls
            if ep == "generateContent" and p["generationConfig"]["responseSchema"] is dc.RESPONSE_SCHEMA
        ]
        self.assertGreater(len(slice_calls), 1)
        self.assertEqual(len(synth_calls), 1)
        self.assertEqual(synth_calls[0]["generationConfig"]["thinkingConfig"], {"thinkingLevel": "high"})

    def test_export_brief_and_from_json_roundtrip(self):
        import tempfile

        entries = self._sample_entries(count=4, body_pad=50)
        with tempfile.TemporaryDirectory() as tmp:
            brief_dir = pathlib.Path(tmp) / "brief"
            with mock.patch.object(dc, "collect_all", return_value=(entries, [e["subject"] for e in entries], 3)), \
                    mock.patch.object(dc, "collect_docs", return_value="+Added dialog option"), \
                    contextlib.redirect_stdout(io.StringIO()):
                rc = dc.main(["--tag", "v1.0.0", "--base", "v0.2.1-beta.26",
                              "--export-brief", str(brief_dir)])
            self.assertEqual(rc, 0)
            meta = json.loads((brief_dir / "brief.json").read_text(encoding="utf-8"))
            self.assertEqual(meta["user_facing_commits"], 4)
            self.assertEqual(meta["internal_omitted_count"], 3)
            self.assertTrue((brief_dir / "docs_diff.txt").is_file())
            self.assertTrue((brief_dir / meta["slices"][0]["path"]).is_file())

            draft_json = pathlib.Path(tmp) / "draft.json"
            draft_json.write_text(
                "```json\n" + json.dumps(TestGeminiDraftApi._draft_payload(
                    added=["Install mods from the dialog."],
                    collapsed_count=3,
                )) + "\n```\n",
                encoding="utf-8",
            )
            stdout, stderr = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr), \
                    mock.patch.object(dc, "collect_all", return_value=(entries, [e["subject"] for e in entries], 3)), \
                    mock.patch.object(dc, "collect_docs", return_value="+Added dialog option"), \
                    mock.patch.object(dc, "render_sources", return_value="sources\n"):
                rc = dc.main(["--dry-run", "--tag", "v1.0.0", "--base", "v0.2.1-beta.26",
                              "--from-json", str(draft_json)])
            self.assertEqual(rc, 0)
            self.assertIn("## v1.0.0 --", stdout.getvalue())
            self.assertEqual(stderr.getvalue(), "sources\n")

    def test_draft_local_delegates_to_installed_cli_and_errors_when_missing(self):
        entries = self._sample_entries(count=2)
        with mock.patch.object(dc.shutil, "which", return_value=None):
            with self.assertRaises(RuntimeError) as cm:
                dc.draft_local("gemini", "v1.0.0", "v0.2.1-beta.26", entries, 0, "", 6, 320)
        self.assertIn("not found on PATH", str(cm.exception))

        fake_proc = mock.MagicMock(
            returncode=0,
            stdout=json.dumps(TestGeminiDraftApi._draft_payload(headline="Local sub draft")),
            stderr="",
        )
        with mock.patch.object(dc.shutil, "which", return_value="/usr/bin/claude"), \
                mock.patch.object(dc.subprocess, "run", return_value=fake_proc) as run_mock:
            out = dc.draft_local("claude", "v1.0.0", "v0.2.1-beta.26", entries, 0, "", 6, 320)
        self.assertEqual(out.headline, "Local sub draft")
        self.assertEqual(run_mock.call_args[0][0][0], "/usr/bin/claude")


if __name__ == "__main__":
    unittest.main()
