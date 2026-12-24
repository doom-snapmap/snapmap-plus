# Contributing to Snapmap+

Snapmap+ (repo `snapmap-plus`) is an open-source, clean-room reimplementation of **SnapHak** &mdash; Chrispy's closed-source modding
tool for DOOM 2016's in-game **SnapMap** level editor. It builds to two drop-in Windows DLLs (a backend
`XINPUT1_4.dll` and a WebView2/HTML frontend `snapmap-plus-ui.dll`) plus a Go installer (`snapmap-plus.exe`). This guide takes you
from a **fresh Windows machine** all the way to a built, tested change and an open pull request.

If anything here is wrong, missing, or unclear, fixing it is itself a welcome PR.

## Contents

1. [Ground rules](#1-ground-rules)
2. [Prerequisites (fresh Windows machine)](#2-prerequisites-fresh-windows-machine)
3. [Get the source](#3-get-the-source)
4. [Build the DLLs](#4-build-the-dlls)
5. [Package the overlay](#5-package-the-overlay)
6. [Deploy and test in DOOM](#6-deploy-and-test-in-doom)
7. [Run the tests](#7-run-the-tests)
8. [The pull-request workflow](#8-the-pull-request-workflow)
9. [Keep the docs in sync (required)](#9-keep-the-docs-in-sync-required)
10. [Generated headers &mdash; don't hand-edit](#10-generated-headers--dont-hand-edit)
11. [Reporting security issues](#11-reporting-security-issues)
12. [Repository layout](#12-repository-layout)
13. [Glossary](#13-glossary)

## 1. Ground rules

- **Clean-room only.** Contribute your **own** reverse-engineering and implementation. Never paste decompiled,
  disassembled, or copyrighted DOOM or original-SnapHak content into this repo. This repo ships no DOOM or
  SnapHak bytes, and it must stay that way.
- **No binaries &mdash; ever.** `.dll`, `.exe`, `.obj`, `.lib`, `.pdb`, `.zip`, &hellip; are gitignored, and CI **rejects
  any PR that adds one**. The source is the only deliverable; CI builds the binaries.
- **Pure ASCII source.** The PowerShell build reads BOM-less UTF-8 as Windows-1252, so keep `.c` / `.h` /
  `.cpp` / `.ps1` files ASCII-only (no smart quotes, em dashes, or accented characters in source).
- **Match the surrounding code.** The backend is plain C; the frontend is C++ (the WebView2 host) + HTML/CSS/JS
  in the WebView page and its local modules; the installer is Go (run `gofmt`).
- **Supply-chain awareness.** Because the tool loads into DOOM, releases are a supply-chain target. PR CI runs
  in a secretless sandbox (it can't publish or touch signing keys), a maintainer reviews every diff, and a scan
  flags any new network / process-spawn / persistence code &mdash; the tool has no legitimate reason for any of that.

## 2. Prerequisites (fresh Windows machine)

You need 64-bit **Windows 10 or 11** and the tools below. Install them in this order.

| # | Tool | Version | Get it from |
|---|---|---|---|
| 1 | **Git** | any recent | <https://git-scm.com/download/win> |
| 2 | **Visual Studio 2022 Build Tools** | 2022 (v17) | <https://aka.ms/vs/17/release/vs_BuildTools.exe> |
| 3 | **Node.js** | 22.13+ | <https://nodejs.org/> |
| 4 | **Go** | 1.26+ | <https://go.dev/dl/> |
| 5 | **DOOM 2016** | Steam (app 379720) | required to actually run/test the mod |

The frontend renders in the Microsoft Edge **WebView2 runtime**, preinstalled on Windows 11 and on most
Windows 10 (via Edge) &mdash; nothing to install to build or run. (Its SDK headers + static loader are fetched
from NuGet at build time; there is nothing else to install.)

**Visual Studio 2022 Build Tools.** Run the installer and tick the **"Desktop development with C++"**
workload. That installs the MSVC x64 compiler (`cl.exe`) and the Windows 10/11 SDK the build needs. The build
locates the toolchain with `vswhere`, requiring the `Microsoft.VisualStudio.Component.VC.Tools.x86.x64`
component &mdash; included in that workload. You do **not** need the full Visual Studio IDE; the Build Tools suffice.

**Node.js** (22.13+) is required by `tests\run-tests.ps1` for the JavaScript test suites and the `tools/gen_*.js` generators.

**Go** builds the installer (`snapmap-plus.exe`). Its build script fetches a pinned x64 LLVM-MinGW
toolchain into `build/tools/` on first use and links the offline mod slicer into the executable.

**DOOM 2016** (Steam app `379720`) is required to deploy and test a build in the game.

> PowerShell tip: the build scripts are run with `-ExecutionPolicy Bypass` (shown below), so you don't need to
> change your machine's execution policy.

## 3. Get the source

Fork the repo on GitHub (the **Fork** button) unless you have write access, then:

```powershell
git clone https://github.com/<your-username>/snapmap-plus.git
cd snapmap-plus
```

## 4. Build the DLLs

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
```

This compiles both DLLs into **`build/`**: the backend `XINPUT1_4.dll` and the frontend
`build/webview/snapmap-plus-ui.dll` (the WebView2 SDK is auto-fetched from NuGet on the first build). `build/`
is gitignored. (`build.ps1` first builds the backend, then the frontend, so the two never drift out of ABI
sync; their shared ABI is declared in `src/common/snapmap_plus_iface.h`.)

`build.ps1` is the one top-level build script (used above, by CI and by the release workflow); build
the product only through it or the component scripts it calls. Pass `-BackendOnly` to skip the frontend
when iterating on backend code alone; any extra args (e.g. `-Diag`) forward through to
`src\backend\build.ps1`, and `-Diag` also reaches `src\ui\build.ps1`, whose diagnostic page opens
Chromium's remote debugging port named by `%LOCALAPPDATA%\snapmap-plus\devtools-port` for the development
daemon (a release page never does, and `tools/bundle_guard.ps1` refuses a package that would). Frontend
sources are in `src/ui/webview/`.

For isolated live tests, launch DOOM with `-snapmap-plus-bench "D:\research\test profile"` using an absolute path on a local drive. The test profile holds Snapmap+ settings, mods, prefabs, caches and publishing credentials. DOOM still uses its own saves and renderer settings.

The build is incremental. Each component script compiles its sources to objects under `build/obj/`
with `cl /c /MP` (one compiler process per core) and then links them, all through the shared helpers
in `tools/cbuild.ps1`. Staleness is decided by content, not file times: each object has a key beside
it (`<obj>.key`, a SHA-256 over the flags, the MSVC toolset, and the path and text of the source and
of every project file it includes, quoted `#include` followed recursively). A later build recompiles
only a source whose object or key is missing or whose key changed, and relinks only when the link
command or an input's key changed. The Windows SDK resource compiler (`rc.exe`) builds each
DLL's version resource in its object directory. Its key includes the `.rc` file, shared
template and version tag, so a fresh checkout over a kept or restored `build/obj/`
recompiles nothing that did not change. Clean and incremental builds write byte-identical DLLs (`/Brepro`, and the previous
PDB is removed before each link). To force a clean build, delete `build/obj/`.

## 5. Package the overlay

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File package.ps1
```

This assembles the bundle into **`dist/`**: the **2-file overlay** (the two clone DLLs, laid out exactly
as they drop into a DOOM install; the frontend renders in the system-installed WebView2 runtime) with its
`MANIFEST.sha256`. `dist/` is gitignored. No game assets or per-user
data are bundled. `tools/bundle_guard.ps1` checks that layout; CI and the release run it.

A release build stamps its tag into the DLLs: `build.ps1 -Version v1.2.3` passes it to every compile as
`SNAPMAP_PLUS_VERSION` (a local build is `dev`). Both DLLs use that string in reports and
in the file and product version fields shown in Windows Properties. Their numeric versions
use the tag's major, minor and patch numbers with a zero fourth component, or `0.0.0.0` for `dev`.

## 6. Deploy and test in DOOM

Build the installer once, then deploy your fresh `dist/` into your own DOOM with its **local** mode:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File installer\build.ps1
installer\snapmap-plus.exe install --local dist
```

It auto-detects your DOOM via Steam (or pass `--doom <path>` to your DOOM 2016 folder, the one holding
`DOOMx64vk.exe` and `DOOMx64.exe`), installs only the two files for your DOOM build, removes any file of
an earlier release, and records the install in `%LOCALAPPDATA%\snapmap-plus\install.json` so
**`installer\snapmap-plus.exe uninstall`** restores vanilla exactly. (You can also drop `dist\*` into the DOOM root by hand &mdash; `dist/` mirrors the overlay tree.)

Launch DOOM and enter the SnapMap editor; the **Snapmap+** window opens (run `sh` in the in-game
console if it doesn't). Either renderer will do &mdash; the backend attaches to whichever process image it was
loaded into, so `DOOMx64vk.exe` and `DOOMx64.exe` are both fine (see `-DoomAlt` below). When you're done,
`snapmap-plus.exe uninstall` returns DOOM to vanilla and leaves your modding data
(`%LOCALAPPDATA%\snapmap-plus`) untouched.

## 7. Run the tests

**Release signature verification.** On Windows with the SDK installed, run
`powershell -NoProfile -ExecutionPolicy Bypass -File tests\verify_signatures_test.ps1`.
The test uses signed and unsigned local fixtures and needs no Azure account.

**The installer (Go):**

```powershell
cd installer
gofmt -l .            # must print nothing (format with: gofmt -w .)
.\native-env.ps1      # prepare the native slicer and select the C compiler for this shell
go vet ./...
go test -count=1 ./...
cd ..
```

**The native unit tests:**

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run-tests.ps1
```

The runner builds and executes the self-contained native suites and the
JavaScript suites (Node 22.13 or newer). No game is needed for these checks.
It batches changed sources per set of flags in `build/obj/tests/<flags-hash>/`,
shares the pure Lua and zstd libraries and relinks only affected suites. Native
and JavaScript suites run in parallel with output in manifest order. `-Only` and
`-Skip` select native suites by name. The default run checks all signature tables,
their generated headers and the detour windows visible in the patterns.
They cover patch ownership and rollback, edit dispatch, resource lifetimes,
navigation, crash records, previews, frontend contracts and Worker
request handling. The current test manifest is `tests/run-tests.ps1`.

Run the Worker runtime suite as well when changing the feedback relay. It files
a synthetic report against a GitHub mock. See [tests/README.md](../tests/README.md)
for the pinned dependencies and commands, including the two Studio browser
checks that CI runs against local pages with headless Edge.

More tests scan a **real DOOM image** (`sig_test` and `globals_test`, plus `build_identity_test`, `x64_len_test` and the other image-backed suites [tests/README.md](../tests/README.md) lists) &mdash; the executables of the supported build (the April 2024
update, Steam build 13954591; they are not DRM-wrapped, so use the shipped files). **Running these is
REQUIRED if you add or change any entry in a signature table** in `src/sdk/sigs` **or
in the engine-globals table** &mdash; they are the only thing that checks a recorded RVA, and CI cannot run them
(it has no game image), so a green CI does not cover you:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run-tests.ps1 -Doom C:\path\to\DOOMx64vk.exe
#   sig_test     -- every signature matches only at its recorded RVA for this renderer (or its checks tell
#                   that match apart), and every detour window is safe
#   globals_test -- every engine data global resolves, and its layout invariants hold
```

### `-DoomAlt`: the two-executable portability gate

**DOOM 2016 ships two executables, and Snapmap+ has to work in both.** `DOOMx64vk.exe` (Vulkan) and
`DOOMx64.exe` (OpenGL) are built from one source tree and linked one second apart; their import tables are
identical except for `vulkan-1.dll` vs `OPENGL32.dll`, both import `XINPUT1_4.dll`, and the game
*relaunches itself into the other one* when the `r_renderAPI` cvar changes (`0` = OpenGL, `1` = Vulkan).
There is no separate launcher binary and no Steam launch option that picks a renderer, so a player can land
in either from a single launch and we get loaded into whichever it is. Verify structure layouts in both
images as well as addresses: the render-model list, for example, begins 64 bytes earlier in OpenGL.
Code and data addresses also move by different amounts, with no uniform delta between executables.

So: **a resolver that works on one image is not finished until it works on the other.** Point `-DoomAlt` at
the second executable and the suite re-runs `sig_test` and `globals_test` against it, requiring uniqueness
and that renderer's own recorded RVA:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tests\run-tests.ps1 `
  -Doom C:\path\to\DOOMx64vk.exe -DoomAlt C:\path\to\DOOMx64.exe
```

The runner reports the current signature and engine-global counts and requires
each entry to resolve uniquely on both images.

**Why uniqueness on both images is the actual bar.** A pattern that matches exactly once on one image tells
you almost nothing: with a few thousand functions to miss, plenty of byte strings are unique by accident.
A pattern that matches exactly once on *two independently linked images of the same code* is far more
likely to be describing the function itself rather than an accident of one link. A signature unique on only
one image is a coincidence, not an identity, and `-DoomAlt` is the only thing in the tree that can tell the
difference.

The real example is already in the source. `RenderLogStub`'s pattern is `mov [rsp+0x20],r9; ret` plus
padding &mdash; that is a *shape*, not an identity, and any number of tiny stub functions could have it. It
happens to resolve uniquely on both images, so it passes, but it passes by luck. If you find yourself
writing a pattern that short, get more bytes or anchor on something the function actually does.

### Which DOOM build addresses must come from

This matters more than it looks, and it is easy to get wrong without noticing.

Every `rva_vk`/`rva_gl` in the signature tables and the engine-globals table comes from the two
executables of build 13954591 &mdash; `DOOMx64vk.exe` (SHA256
`3D8B4393649F80BDAE85C19AE2C985C45EC9AC54F74AB04A18816E30EAD63C21`) and `DOOMx64.exe` (SHA256
`1BDDECAA4E86850412F96E3117978BCE1EC7BB701AE1B5A33120C21E4421E51E`), each for its own column. If your
Ghidra project, your debugger, or your image is anything else (the 2018 build, for example), every raw
address you read is for a different image and must be re-derived before it goes into the table or a call
site. There is no single offset that converts between them: a
different build is a cluster-wise re-link, so different functions move by different &mdash; and sometimes
opposite-signed &mdash; amounts.

At run time a signature resolves only at its recorded RVA, in the column for the renderer whose SHA-256
matches `SH_KNOWN_BUILDS` in `host_image.c`, and only when its whole pattern holds there. A function
resolves through a global's RIP-relative code anchor the same way only after that anchor is found. An
unverified file cannot authorize any RVA.

So a wrong recorded RVA is not invisible: the feature that needs the function is off for every player.
`sig_test` catches it before that, by scanning each image for the pattern and comparing the one match
with the recorded RVA -- hence "required" above.

If you deliberately want to record an address from another build or the other executable (useful &mdash; we do
it), label it as such in the comment rather than putting it in a field that means "the pinned image".

An entry whose `rva_vk` or `rva_gl` is `null` does not exist on that renderer: it never resolves there, and
`sig_test` requires its pattern to match nowhere in that executable. How to add a signature, and how to read a
`sig_test` failure, is in [tools/signatures](../tools/signatures/README.md#adding-a-signature).

**A bind-time byte check needs an image test too.** An install that checks the game's code before it patches or
detours (expected bytes at an offset, the target of a call, a decoded global) puts that check in one product function
the install itself calls, and an image-backed test runs that same function on both executables (see "Bind-time byte
checks" in [tests/README.md](../tests/README.md)). A signature that resolves says nothing about the offsets an install
reads past it: a check that cannot match the shipped code turns its feature off for every player, and only the image
test sees it before a player does. Never copy the expected bytes into the test.

A third test, `xinput_ordinal_test.c`, is a **runtime** cross-check of the XInput ordinal invariant &mdash; it loads
a built DLL and calls its exports by ordinal. CI verifies that same invariant *statically* with `dumpbin` (the
"XInput ordinal parity" step), so you normally don't need to run it by hand.

CI runs the self-contained native, JavaScript and installer tests on code changes.
The DOOM-image tests are local only.

After the normal test run has built its executables, contributors with DOOM installed can also
exercise catalog parsing and metadata compaction against their own installed files:

```powershell
tests\obj\imgpreview_index_test.exe --catalog-root "C:\path\to\DOOM\base"
tests\obj\megapreview_test.exe --virtualtextures-root "C:\path\to\DOOM\virtualtextures"
```

These optional checks print recognized-record counts, streamed and retained metadata sizes, and the
Mega2 table bytes left on disk. They read the indexes, Wwise manifest, VMTR tables, and Mega2 headers
in place; they do not write to the game directory.

### The website changelog

The website's changelog page, in the [snapmap-web](https://github.com/doom-snapmap/snapmap-web)
repository, reads this repository's published GitHub Releases in the browser. A
release's body is the `CHANGELOG.md` entry that `release.yml` extracts for its tag,
so a published release is visible on the site without any change here. Entries
that are merged but not yet tagged do not appear.

## 8. The pull-request workflow

1. **Branch:** `git switch -c fix/steam-path-detection` (or `feature/<thing>`).
2. **Change** code under `src/` (or `installer/`). Keep each PR focused on one thing.
3. **Build + package + test in DOOM:** `build.ps1` &rarr; `package.ps1` &rarr; `snapmap-plus.exe install --local dist`.
   A local round-trip is much faster than waiting on CI, and lets you actually see it working in DOOM rather
   than just "the build didn't fail." Always deploy both DLLs from the same build because their
   interface layouts must match.
4. **Run the tests** (section 7) &mdash; both the Go and C suites.
5. **Update the docs** your change affects (section 9).
6. **Commit** with a clear, imperative subject; a simple area prefix such as `installer:` or `backend:` is
   fine. Follow it with a body of **one to three short sentences** -- see
   [Writing the commit body](#writing-the-commit-body) below, which is a hard requirement, not a style
   preference. Do not add agent/tool attribution or generated-by trailers.
7. **Push** to your fork and open a **pull request against `main`**.
8. The **CI gate** runs automatically, as three parallel jobs: a security scan (no-new-binaries &middot;
   capability-surface scan &middot; gitleaks); the build (`build.ps1` / `package.ps1`, `tools/bundle_guard.ps1`,
   which asserts the bundle is the 2-file overlay, XInput ordinal parity, `tests/run-tests.ps1` and the
   Worker runtime and Studio browser suites) and the installer's `gofmt` / `vet` / `test` / `build`.
   Both Windows jobs report success after checking the diff if a PR or main push changes only
   `CHANGELOG.md`, `README.md`, root `LICENSE*` files or `docs/**`. Security checks still run.
   Missing bases, empty diffs, manual runs and release calls get the full gate. CI caches toolchains,
   dependencies, objects, test binaries and link records. Fork PRs get a read-only token and zero
   repo secrets.
9. A **maintainer reviews** and merges (changes under `.github/`, `*.ps1`, `installer/` and `tools/` are
   CODEOWNERS-gated). Releases are cut from reviewed, tagged commits &mdash; see the README's
   ["Versioning & releases"](../README.md#versioning--releases).

### Writing the commit body

**Your commit body is read by the next maintainer, and by the tool that drafts the changelog.** It is no
longer published verbatim: the release notes users read live in [`CHANGELOG.md`](../CHANGELOG.md), written
once per release and reviewed before it ships. That frees a commit body to explain a change properly.

Still keep it short -- **one to three sentences, about 60 words, never more than 80.** A body that says what
changed and why is what makes a good changelog entry possible; an engineering write-up buries it.

> Prefab previews now keep a prop's saved rotation and a block's real dimensions instead of resetting them.
> Logic hexagons stay full size while I/O circles and filter diamonds render smaller, so a graph is easier to
> read at a glance.

Keep out of it: "what changed / why / status" headings, checklists, and any restatement of the subject line.
Symbol names and file paths are fine when they are what the sentence is actually about -- the body is not
published, so write it for a reader who has the diff open. Longer rationale, evidence and alternatives belong
in the pull-request description or in `docs/`, neither of which is published.

Commits whose subject starts with an internal prefix (`ci:`, `chore:`, `scrub:`, `docs:`, `test:`/`tests:`,
`release:`, `refactor:`, `build:`, `style:`, `meta:`) are filtered out of the changelog entirely and are free
to say whatever is useful. The canonical list is `INTERNAL_PREFIX_RE` in
[`tools/draft_changelog.py`](../tools/draft_changelog.py); if you change one, change both.

### Cutting a release (maintainer)

For a local preview, supply `GEMINI_API_KEY` through your local environment or secret manager (no extra Python
packages are needed). Do not put the key in tracked files.
Run `python tools/draft_changelog.py --dry-run --tag v1.0.1 --base <previous-tag>`
from the repository root. This reads local commits and documentation through `HEAD`, including local
prompt edits but not uncommitted product changes. It prints notes to stdout and supporting commits
to stderr, without creating files or contacting GitHub. It still calls the paid drafting API.
For large releases (more than 150 user-facing commits, or when `--deep` is passed), the drafter automatically
slices every commit by area, summarizes slices in parallel, and synthesizes the final entry with no prompt truncation.
To draft locally with an installed subscription CLI instead of the API, pass `--local claude`, `--local codex`, or
`--local gemini`. To drive drafting with external subagents, export the un-truncated brief with
`--export-brief <dir>`, then validate and render the resulting JSON with `--from-json <file> --dry-run`.
A failed or rejected draft exits nonzero rather than printing a fallback as a successful preview.

For a GitHub-hosted preview, run `gh workflow run prepare-release.yml -f version=v1.0.1 -F dry_run=true`.
This uses the same paid drafting API and saves `section.md` and `sources.md` in the run's
`changelog-draft` artifact, available for one day. It skips the proposal job, so it does not create
a changelog branch or pull request, edit `CHANGELOG.md`, or publish a release. Download the artifact
with `gh run download <run-id> -n changelog-draft` and review both files. The normal version checks
still apply, so choose a version that has no tag, changelog entry or draft branch yet.

1. `gh workflow run prepare-release.yml -f version=v1.0.1` -- drafts that release's `CHANGELOG.md`
   entry and opens a pull request. It refuses a version that is already tagged, already has an entry, or
   already has an open branch, and it refuses a malformed version string before spending anything.
2. Review the pull request. Its description lists which commit backs each bullet, so a claim can be
   spot-checked without reading the whole range. Edit the entry directly on the branch if a sentence is
   wrong -- the pull-request gate re-checks the grammar.

   **Apply the ELI5 policy to the headline, summary and every bullet.** Write for a player who knows
   SnapMap but has no programming or modding expertise. Lead with what they can do or the visible problem
   that is fixed, using familiar words and short, active sentences with one main idea. Keep recognizable
   feature names, explain unavoidable technical terms, and preserve important limits and required actions.
   Be respectful, avoid baby talk, and never invent a benefit to make an explanation simpler. The drafter's
   prompt in `tools/draft_changelog.py` follows this policy and does not use older notes as a style example.
   The bullet ceiling scales with the release: six bullets for a release of up to twelve user-facing
   commits, one more for every five commits past that, up to thirty, and the summary grows from 320 to 600
   characters over the same range (`item_budget` and `summary_budget` in `tools/draft_changelog.py`; the
   workflow log prints the budgets it used). A ceiling is not a target: combine related changes and aim for
   25 words or fewer per bullet, but a large release should describe its work rather than collapse it into
   the unnamed count. Above eight bullets every bullet starts with a short bold theme label such as
   **Mods:** so the list reads in groups; the website renders the bold and the installer strips it.
   Describe visible outcomes, leaving out implementation mechanics and optional troubleshooting commands.
   Keep headlines literal, and check that simplification has not turned an example into a general rule or
   broadened a limited fix into a guarantee, including in the summary.
   Review readability by hand; the automated checks do not establish that an explanation is easy to understand.

   **Read every bullet as a claim about the product, not as prose.** The drafter is given the commits and
   the diff of the user-facing docs, and it is told never to name a part of the interface those sources do
   not name; a draft that does is rejected outright. That guard exists because it happened: one early
   draft opened with "A Navigation tab lets you mark which Blocking Box surfaces demons are
   allowed to walk on" when no Navigation tab was ever built -- the feature is a property in DOOM's own
   object settings, and the word appeared in no commit. Nothing downstream can tell a plausible sentence
   from a true one. This review is the only place that happens, which is also why section 9's rule that a
   behaviour change updates the docs in the SAME pull request matters here: those docs are what the drafter
   is grounded on, and a release whose docs were not updated gives it nothing to be right from.
3. Merge it.
4. Tag the merged commit on `main`: `git tag v1.0.1 && git push origin v1.0.1`. The website's
   changelog reads published releases only, so the entry appears there when `release.yml` publishes it.
5. `release.yml` refuses a tag with no entry, a `NEEDS WRITING` entry or a commit off `main`, so step 4
   cannot silently ship notes-free.
6. After a signed release publishes, check the downloaded installer and the two DLLs in
   `snapmap-plus-bundle.zip` for Defender detections. For a false positive, select **Software developer**
   in the submission portal, choose the product that flagged the file and the incorrect detection type.
   Upload the exact affected binary from the release. Include its SHA-256, the release URL and the
   detection name, and retain the submission ID to track Microsoft's determination.
   [Microsoft Security Intelligence submission portal](https://www.microsoft.com/en-us/wdsi/filesubmission)

If drafting fails -- an outage, a rate limit, a declined request -- the pull request still opens, carrying the
raw commit list marked `NEEDS WRITING`. Rewrite it by hand on the branch; the pull-request lint refuses to
merge it until then. A drafting failure never blocks a release.

If the pull request itself cannot be opened -- "Allow GitHub Actions to create and approve pull requests" is
off, possibly locked by an organisation policy -- the draft is still pushed to `changelog/<version>` and the
job log prints a compare link. Open it by hand; nothing is lost.

Correcting a past entry: edit it in `CHANGELOG.md`, then run
`python3 tools/sync_release_notes.py --apply` to push the corrected text onto the already-published GitHub
Release. Without that, `CHANGELOG.md` is the source of truth only for releases cut after it existed. The tool
is a dry run by default and saves the current bodies before changing anything.

The first stable release is a special case: there is no earlier stable tag to compare against, and the
workflow refuses to draft from the entire history. Pass the last beta as the base:
`gh workflow run prepare-release.yml -f version=v1.0.0 -f base=v0.2.1-beta.26` (any tag can be given as
`base` when the default comparison is not the one wanted).

`release.yml` checks the tag before building: it must be `vMAJOR.MINOR.PATCH` or
`vMAJOR.MINOR.PATCH-beta.N`, point at a commit on `main`, and have a written changelog entry (the
`NEEDS WRITING` draft is refused here and by the pull-request lint). The full CI gate and versioned
build run in parallel on the tag. Both must succeed before signing and packaging. The release is
created as a draft, every asset is uploaded and read back unchanged, and only then is
it published, so the newest release never lacks its downloads.

With signing configured, the release verifies Authenticode signatures and timestamps on the installer
and both DLLs before creating the bundle manifest. It attests the final installer and bundle ZIP.
The environment setup and required-signing switch are in [External services](services.md#code-signing-microsoft-artifact-signing).

Before merging, the maintainer reads the complete pull request: its description, every commit message, the
full diff, review discussion, linked issues, and reported validation. Coherent commits are rebased and
preserved. Fixup-heavy history may be squashed, and the maintainer then writes a **fresh** subject and body for
the whole pull request under the rule above -- never the individual commit bodies pasted end to end, which is
exactly how a release ends up with kilobyte-long notes. A merge commit is reserved for cases where retaining
the original commit IDs or branch topology has concrete value. Every merge method must preserve the
contributor's authorship and credit.

## 9. Keep the docs in sync (required)

Update the instructions affected by a behavior change in the same contribution.
Player workflows belong in the website guide in the snapmap-web repository
(https://www.snapmapplus.com/snapmap-plus-guide.html); installation belongs in the root
and installer READMEs; build, test and release procedures belong here; service
or credential changes belong in [services.md](services.md).

Retain contributor guides and cross-component contracts in `docs/`. Update
[architecture](architecture.md) when boundaries, ownership or threading change;
[WebView UI](webview-ui.md) when frontend development changes; and
[packaging](packaging.md) when the shipped layout changes. The
[capabilities inventory](capabilities.md), [compatibility guide](fidelity.md) and
[feedback pipeline](feedback.md) explain supported workflows and shared behavior.

Explain narrow backend algorithms in source and concise comments. Their detailed
investigations and historical evidence belong in snaphak-re's findings system.
External contributors can include evidence and rationale in their pull request;
the product must build and remain understandable without a research checkout.

Signature and engine-global changes still require the two-image portability
gate above. Report its result because CI cannot access those game images.

### Documentation and comment style

Keep `docs/` focused on contribution, operation and larger component boundaries.
Do not duplicate a backend implementation in its own feature document. Put
release history in `CHANGELOG.md`. Use focused directory READMEs and comments
for responsibilities, limits and non-obvious decisions.

Main directories such as `src/`, `tests/` and `tools/` have a `README.md` using
this opening structure. Keep nested guides only where they explain a separate
workflow; do not add a README to every subdirectory.

```markdown
# Directory or component name

## Purpose

One short paragraph explaining what this directory owns.

## Contents

A short list or table of the important files and subdirectories.

## Working here

Entry points, relevant commands, constraints, and links to detailed guidance.
```

Add focused sections when a component needs setup or usage instructions. Keep
file lists selective and responsibilities precise; avoid repeating full feature
inventories in several READMEs. Generated build outputs and dependency caches
do not need repository documentation.

Comments should explain a non-obvious decision, contract, limit or failure mode.
Keep ABI offsets, ownership, thread requirements and porting clues that a reader
cannot infer from the code. Remove stale investigation history, decorative
banners and line-by-line narration. Preserve license notices, generated content,
build directives and analyzer annotations. Do not reduce comments to meet a
percentage target.

## 10. Generated headers &mdash; don't hand-edit

A few committed headers are **generated data tables**, not hand-authored source: `src/ui/sh_*.h` (entity
descriptions, the event catalog/docs, asset lists), `src/backend/class_universe.h`, and
`src/backend/engine_globals_table.gen.h` (the engine data-global anchors, each verified to match exactly once
on both shipped executables). They're checked in so the repo builds standalone &mdash; treat them as **vendored**.
Don't hand-edit them in a PR; open an issue describing the change you need instead.

`src/backend/programs/programs_layered.c`, `src/backend/programs/programs_particles.c`,
`src/backend/programs/programs_hair.c` and `tests/modprog_fixture.c` are generated too, from sources in this
repository: edit the render program sources in `src/backend/programs/shaders/` (`layered.rp`, `particles.rp`,
`hair.rp`, `ribbon.rp`, `modelframes.rp`, `softsurface.rp`, `refraction.rp`, each one source for both renderers;
or `tests/fixtures/modprog/lit.frag`, `particle.frag` or `hair.frag`) and run `node tools/gen_programs.js`, which
needs glslangValidator from the Vulkan SDK on `PATH` (or named by `GLSLANG_VALIDATOR`). The JavaScript tests fail
when the generated files are out of date.

`src/backend/script/script_sdk_lua.c` is generated from `src/sdk/lua/*.lua`: edit the Lua file and run
`node tools/gen_script_sdk.js` (`--check` exits 1 when the generated file is stale).

`src/backend/signatures.gen.h` (the `SH_SIG_<name>` ids) and `src/backend/signatures_table.gen.h` are generated
from the signature tables in `src/sdk/sigs` ([how to add one](../tools/signatures/README.md#adding-a-signature)):
edit the table, run `node tools/signatures/gen_signatures.js` and commit both. The backend build stops on a stale
file (`--check`). Both are marked `merge=binary`; after a merge, run the generator rather than merging them by hand.

Every call a mod script can make is a row of the script API table, `src/sdk/api/<module>/<part>.json`
([how to add one](../src/sdk/api/README.md)). A part's C lives in `src/backend/script/api/<module>/`.
`node tools/gen_script_api.js` generates from the table each part's `script_api_<module>[_<part>].gen.h` beside its
C, `src/backend/script/script_api_table.gen.[ch]`, `script_api_policy.gen.c` and `script_api_sites.gen.c`, the
reference index between the markers in [engine-api.md](engine-api.md), one page per module in
[docs/api/](api/) and one stubs file per module in `src/sdk/lua/types/<module>.d.lua`: edit the row, run the
generator and commit both. The backend build and the JavaScript tests stop on a stale file (`--check`), and the
generator refuses a table that fails one of the gates G1 to G9
([the gates](../src/sdk/api/README.md#the-gates)). The generated files are marked `merge=binary`; after a merge,
run the generator rather than merging them by hand. The backend build compiles every `.c` under
`src/backend/script/api/` and `tests/run-tests.ps1` runs every `tests/script_api_<module>_<part>_test.c`, so a new
part or module test needs no list edit.

## 11. Reporting security issues

This tool injects into DOOM, so a vulnerability here is a supply-chain risk for everyone who installs a
release. **Do not open a public issue for a security problem.** Use GitHub's **private vulnerability reporting**
(the repo's **Security** tab &rarr; **Report a vulnerability**) so it can be fixed before disclosure.

## 12. Repository layout

| Path | What |
|---|---|
| `src/backend/` | the backend DLL (`XINPUT1_4.dll`): the hook layer, console commands, cvars, persistent configuration, cvar-unlock, the resident fault-shield |
| `src/ui/` | the frontend DLL (`snapmap-plus-ui.dll`): the WebView2 host, HTML page, styles, declaration module and native message codecs |
| `src/fault_shield/` | the recover-in-place vectored-exception fault shield (compiled into the backend) |
| `src/common/` | the shared backend&harr;frontend interface ABI (`snapmap_plus_iface.h`) |

| `installer/` | `snapmap-plus.exe` &mdash; the Go install / update / uninstall CLI |
| `tests/` | the native unit tests + `run-tests.ps1` |
| `tools/` | the changelog parser (`changelog.py`), the release-notes drafter (`draft_changelog.py`), the published-release sync (`sync_release_notes.py`) and their tests, the package check (`bundle_guard.ps1`), the table generators (`gen_programs.js`, `gen_script_sdk.js`, `gen_script_api.js`) and the signature tools; see [tools/README.md](../tools/README.md) |
| `CHANGELOG.md` | the user-facing release notes -- the single source every consumer reads |
| `docs/` | contributor guides and cross-component contracts, indexed in [README.md](README.md) |
| `build.ps1` | compile the DLLs &rarr; `build/` (backend + frontend; `-BackendOnly` for backend alone) |
| `package.ps1` | assemble the deployable overlay &rarr; `dist/` (the two clone DLLs and their manifest) |
| `.github/workflows/` | `ci.yml` (the PR gate) &middot; `prepare-release.yml` (drafts a release's notes) &middot; `release.yml` (tag-triggered release) |
| `LICENSE` | MIT |

## 13. Glossary

- **SnapMap** &mdash; DOOM 2016's in-game level editor. **Snapmap+** extends it.
- **The original SnapHak / "OG"** &mdash; Chrispy's closed-source tool that this project reimplements clean-room.
  **"The clone"** &mdash; this project's reimplementation.
- **The overlay** &mdash; the two files that deploy into a DOOM install (the backend + frontend DLLs).
- **Backend / frontend** &mdash; the backend `XINPUT1_4.dll` (the engine-side hook layer) and the frontend
  `snapmap-plus-ui.dll` (the WebView2/HTML UI); they talk over the interface ABI in `src/common/`.
- **`XINPUT1_4.dll` / ordinals** &mdash; the backend ships as an XInput proxy DLL DOOM already loads. It must export
  `XInputGetState` / `XInputSetState` at ordinals **2 / 3** (DOOM imports them *by ordinal*) and forwards every
  XInput call through to the real `System32` DLL, so the controller keeps working.
- **RVA** &mdash; relative virtual address: an offset into the DOOM image. **Signature ("sig") resolve** &mdash; locating
  an engine function by a masked byte-pattern instead of a hardcoded RVA, so the clone survives DOOM patches
  that shift addresses.
- **decl** &mdash; a DOOM engine declaration (an entity or resource definition). **cvar** &mdash; an engine console
  variable. **cvar-unlock** &mdash; re-enabling editor cvars the engine hides by default.
- **The fault-shield** &mdash; a vectored-exception handler that recovers in place from certain faults instead of
  letting the process die. Recovery is limited to the cases implemented in `src/fault_shield/`.
