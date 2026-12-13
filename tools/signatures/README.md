# Signatures

## Purpose

Every engine function Snapmap+ calls or detours is found by a signature: a byte
pattern plus the address it has in each executable of DOOM 2016 build 13954591
(the April 2024 update, the only build Snapmap+ supports). The signatures live
in JSON tables; this folder holds the tools that check them, generate the C
tables from them, and derive new ones. None of it ships in the DLLs.

## Contents

| File | Responsibility |
|---|---|
| `sigdb.js` | Loads and validates the tables in `src/sdk/sigs`, and writes their canonical form. Other tools (the script API generator's `needs` gate) read the tables through it. |
| `gen_signatures.js` | Writes `src/backend/signatures.gen.h` (the `SH_SIG_<Name>` ids) and `src/backend/signatures_table.gen.h` (the tables). `--check` fails when they are stale or a table is not canonical; `--format` rewrites the tables canonically. |
| `legacy-tables.json` | The old per-feature arrays, generated as copies until no source uses them. |
| `extract_sig.py` | Grow a masked function signature and check uniqueness on two images. |
| `derive_callee.py` | Identify a function through signed callers and decoded call targets. |
| `derive_global.py` | Find signed RIP-relative references to a data global. |
| `gen_globals_table.py` | Regenerate the engine-global table from the committed rows plus an update file (`globals-13954591.json`). |
| `globals-13954591.json` | Build 13954591 anchors and Vulkan/OpenGL RVAs for every global. |
| `sigscan.py` | An independent Python cross-check of every table entry and global anchor against images. |

## The tables

`src/sdk/sigs/<module>.json` holds the signatures of one script-API module
(core, entity, anim, physics, render, audio, ui, player, weapon, ai, game,
snapmap, net); `src/sdk/sigs/backend/<feature>.json` holds the product
backend's own. A table is `{ "doc": [lines], "signatures": [entries] }`. An
entry:

```json
{
  "name": "CreateNewDecl",
  "doc": "idDeclManager::CreateNewDecl, slot 14 of the decl manager's vtable.",
  "pattern": "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 C8 DC FF FF",
  "rva_vk": "0x155A430",
  "rva_gl": "0x155B700",
  "detours": [ { "in": "backend/example.c", "steal": 15 } ],
  "checks": [ { "call_at": "0xB3", "target": "Md6EventsQueryWindow" } ]
}
```

- `name` is a C identifier, unique across every table; the code uses
  `SH_SIG_<name>`.
- `pattern` is hex bytes and `??` wildcards, at most 256 bytes, starting with a
  fixed byte; a long one is a list of lines of at most 24 bytes.
- `rva_vk` and `rva_gl` are the function's RVA in `DOOMx64vk.exe` and in
  `DOOMx64.exe`, upper-case hex strings. Both keys are required; `null` marks a
  renderer that has no such function, and its pattern must then match nowhere
  in that executable.
- `detours` lists each detour placed on the function: `in` (the file that
  installs it, relative to `src/`), `steal` (the bytes it overwrites) or
  `"decoded": true` (the length is decoded at install), optional `at` (offset
  into the function) and `call_at` (the detour is on the callee of the E8 call
  at that offset), and one optional policy: `"replay": "never"` (the trampoline
  never runs), `"relocates": "0x9"` (the hook relocates the one relative
  instruction at that offset), or `"stub_ret": "0x6"` (a stub replaced whole).
  An entry with exactly one fixed detour also gets `SH_SIG_STEAL_<name>`.
- `checks` tell an entry's match apart when its bytes also match elsewhere,
  and are applied at boot: `{ "call_at", "target" }` (the E8 at that offset
  calls the named signature's function), `{ "lea_at", "string" }` (the
  `lea r64,[rip]` at that offset loads that string), and
  `{ "call_at", "callee_loads" }` (that call's callee loads that string with
  its first `lea rdx,[rip]`).

At boot the backend checks each entry only at its recorded RVA for the running
renderer (`sh_sigs_resolve`, well under a millisecond for every entry); nothing
scans the image. The offline check is what proves each recorded RVA is the
pattern's one match.

## Adding a signature

1. Find the function in both renderers (the `ghidra-dual-renderer` skill's
   `signature` step gives a unique pattern and both RVAs).
2. Add the entry to its module's table, then run
   `node tools/signatures/gen_signatures.js` (add `--format` first if the
   check says the table is not canonical).
3. Use `SH_SIG_<name>` in the code: `sh_sig_available(id)` and
   `sh_sig_address(id)` after boot, or `sh_sig_resolve_id(module_base, id, &r)`.
4. Run the two-image check from `tests`:
   `.\run-tests.ps1 -Only sig_test,sig_test_alt -Doom <DOOMx64vk.exe> -DoomAlt <DOOMx64.exe>`.
   These diagnostics came from an isolated `SysDllUnload` example on build 13954591.
   The first pattern was shortened to seven bytes. The second check used the Vulkan RVA
   for OpenGL. The third check used a six-byte window.

   ```text
   FAIL src/sdk/sigs/backend/engine.json "SysDllUnload": the pattern matches 2 places (0x17EB220, 0x1B11970); add bytes until it matches only at rva_vk 0x17EB220
   FAIL src/sdk/sigs/backend/engine.json "SysDllUnload": recorded rva_gl 0x17EB220, but the pattern matches at 0x17EBEA0; fix rva_gl
   FAIL src/sdk/sigs/backend/engine.json "SysDllUnload": its 6-byte detour window (in backend/dllmain.c, at 0x17EB220) is unsafe: the 6-byte window ends inside an instruction; the next instruction boundary is at 7 bytes, so set "steal" to 7
   ```

Do not treat a unique byte match alone as proof that it names the intended
operation, and do not translate an RVA from one renderer to the other: the two
executables are separate links.

## Commands

```text
node gen_signatures.js [--check | --format] [--root <checkout>]
python extract_sig.py <reference.exe> <target.exe> <rva> [...]
python derive_callee.py <reference.exe> <target.exe> <rva> [...]
python derive_global.py <reference.exe> <target.exe> <rva> [...]
python gen_globals_table.py [--header H] [--update globals-13954591.json] [--out OUT]
python sigscan.py <image> [<image> ...] [--json <out.json>]
```

The Python tools need Python 3.10 or later with `capstone` and `numpy`. The
build 13954591 executables are not SteamStub-wrapped, so the shipped files are
scanned directly. Do not commit the images or extracted game bytes.

The native two-image suite (`tests/run-tests.ps1 -Doom <DOOMx64vk.exe> -DoomAlt
<DOOMx64.exe>`) is the required gate; `sigscan.py` is a cross-check. Confirm
calling conventions and field layouts separately. See
[contributing](../../docs/contributing.md#7-run-the-tests).
