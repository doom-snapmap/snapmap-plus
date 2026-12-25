# Runtime regression tests

## Purpose

Checks native helpers, engine-interface contracts, frontend JavaScript and optional resolution against local DOOM executables.

## Contents

- `run-tests.ps1` builds and runs the native and JavaScript suites. `-Only`
  accepts complete native test names, including `_test`, and rejects every
  unknown selection instead of reporting success for an empty or partial run.
  `-Skip` omits explicitly named native suites, reports each omission, and still
  runs JavaScript when `-Only` is absent. Unknown names or conflicting selectors
  fail; the default continues to run every suite.
- `*_test.c` and `*_test.cpp` exercise runtime helpers and source contracts.
- `*_test.js` checks page behavior, browser modules and the feedback relay.
- `signature_metadata_test.c` checks generated patterns and detour windows
  offline alongside `gen_signatures.js --check`. Masked bytes are representative.
  Real addresses, operands, call targets and padding still require both images.
- `script_pose_test.c` is shared by the generated animation API suites. Run
  `run-tests.ps1 -Only script_api_anim_pose_test` to select the pose cases.
- `publishing_key_dispatch_test.cpp` drives every publishing key request of
  the Settings page (status, Not now, backup, restore, a closed picker, a
  wrong passphrase) end to end: `publishing_key.js` runs in node
  (`publishing_key_page_driver.js`), each message goes through the host's own
  routing, file request and answer envelope (`mods_message.h`), the worker's
  part through the real Mods slot (`modui.c`) to modclaim, and the answer back
  to the page, with the saved offer and the backup file checked on disk. A
  page test against a stand-in bridge accepts what the real host drops; this
  one does not (R-LB1: the page sent its route as `kind`).
- Bind-time byte checks. Every check an install makes on the game's code
  before it patches or detours (expected bytes at an offset, a call's target,
  a decoded global) is one product function the install calls, and a test
  given `-Doom`/`-DoomAlt` runs that same function on both executables, so a
  check that cannot match the shipped code fails the suite instead of turning
  a feature off in every session (R-LB1: the co-op lobby's check). A test
  never holds its own copy of the expected bytes. `image_sites.h` maps an
  executable, resolves a signature at its recorded RVA and runs one
  subprocess per image (`IMAGE_TEST_MAIN`). The image-backed bind tests are
  `modlobby_sites_test`, `modpub_sites_test` (the published-map gates and the
  publish hooks), `fault_shield_sites_test` (Frame, FatalError, EventLink,
  InteractableSpawn, StaticModelUpdate and IncRef, the serialized-entity
  index write), `commands_sites_test`, `nav_preview_sites_test`, and the
  image parts of `boot_pacing_test`, `object_entry_test`,
  `world_area_cell_test`, `place_anywhere_test`, `map_payload_test`,
  `editor_zoom_test`, `nav_menu_test`, `nav_play_test`, `settings_tab_test`,
  `timeline_tile_test`, `grid_room_native_test`, `map_render_native_test`,
  `editor_undo_test`, `editor_delete_test`, `module_prefab_test`,
  `overrides_internal_test`, `strids_test`, `rawmap_paths_test`,
  `swf_textedit_test`, `modhud_test`, `companion_test`, `script_node_test`
  and `script_ai_sigs_test`, beside the decoder tests that already ran the
  product's code (`modswf_test`, `modsound_test`, `modvt_test` and the
  per-feature signature tests).
- `nav_menu_test.c` checks native action ordering, progress and completion,
  repeated requests, cancellation, and rollback after a partial installation.
  `nav_bake_test.c` collects background builds without preview drawing.
  `apply_dispatch_test.c` checks Start-menu scheduling and worker completion.
- Installer tests cover earlier mod folders, rawmaps, prefabs, ZIP exports and converted native
  saves. They check exact pinned content, preservation of originals, and recovery after interruption.
  The installer simulator exercises install, update and uninstall on isolated profiles.
- `parity_test.c` drives one map through every mode (the editor, Play, a My
  Maps play, the published map on the author's and on a player's machine, both
  kept copies) through the product's own listing, save, pin and composition,
  and requires each file the placed objects reach to be served alike in all of
  them. With `mods=<folder> placed=<names> doom=<install>` it checks a real mod
  set, copied to a scratch folder first.
- `nav_heap_test.c` checks full path-search queues, repeated route improvements,
  allocation canaries and the subtree metadata consumed by native removal.
- `nav_heap_hook_test.c` checks queue hook publication, rollback and bounded
  insertion through the installed detour with an authored native-code fixture.
- `hook_test.c` executes hook publication and restoration, including explicit
  RIP-relative LEA, RIP-relative 64-bit load and relative-call relocation with
  positive and negative displacements, preserved call arguments and return flow,
  and the refused load destinations.
- `rawmap_paths_test.c` checks save destinations, live exports and read-only
  snapshots that leave no save side effects.
- `config_json_test.c` separates strict UTF-8 documents from native byte strings,
  preserving every high byte and mixed text while rejecting invalid syntax,
  escapes, duplicate keys, raw controls and excess nesting.
- `sig_test.c` and `globals_test.c` use optional local game images. `sig_test` checks
  every entry of `src/sdk/sigs` in one pass over each image's code, names the table
  file and entry of each failure with what to change, and prints the time of that
  pass and of the recorded-RVA resolution the backend uses; `--synthetic N` adds N
  synthetic signatures to time both at scale.
- `feature_health_test.c` checks the features-off list, its one line and the
  refusal sentence.
- `serialized_entities_guard_test.c` executes the serialized-list cleanup guard
  with valid and empty handles, checking CPU state and patch rollback ownership.
- `config_json_test.c` checks rejection reasons and byte offsets as well as
  strict validation.
- `map_payload_test.c` executes authored native save/read length-check fixtures
  before and after repair, including signed boundaries, signature refusal and
  rollback of both sites after a partial failure. Rawmap path tests also read
  a file over 64 MiB.
- `rawmap_paths_test.c` also drives the load and save detours: a local save, a
  published map and a staged rawmap in an earlier shape (`smpkg.`, `smpbind.`,
  `smpref.` and the other retired variable families) are refused with the plain
  sentence and the engine's buffer left as it was, lookalike names stay, and a
  save keeps the engine's own bytes.
- `modlook_mod_test.c` runs the Graphics SDK look compiler where it is hooked in: a fixture mod folder (`fixtures/mods/looks-good`, and `looks-bad` with one misspelled field) built into a bundle with the look compiler set, then served through the provider's material filter. With `doom=<install>` and `tyrant=<folder>` it also copies that converted Tyrant folder and builds it (as `tyrant-pg1-after`); without both it says the folder is absent and skips.
- `play_view_test.c` runs a placed mod and a whole-map mod through Editor, Play,
  save, pinning and cached Play. It checks a stock edit, CVar, entry script,
  card visibility, legacy selection cleanup, deletion and undo. `modunit_test.c`
  checks the support and map closures. `modui_test.c` checks eligibility and choices
  for declaration fields, binary files, CVars and script hooks across the two kinds.
  Run `node tests/mods_tab_test.js`, `node tests/mods_inmap_test.js` and
  `node tests/prefab_mods_test.js` for the corresponding page flows. The installer
  tests cover obsolete roots in map and prefab carriers and the native slicer.
- `modmanifest_test.c` checks the map manifest's rows: grammar, the value
  round trip, the rows in the map's `snapmap-plus` member (the author's variables
  and `allocCount` left as the engine wrote them), rows in an earlier shape
  refused, that a long row keeps every name (there is no row budget), placed names,
  the save closure and the load step against serving-layer doubles, and the
  spawn-type pins a save keeps for a row whose content is not here (a local
  row's stand-ins, a pinned row composed with stand-ins) or gives up when the
  listing decides. `modregistry_test.c` runs the same rule through real registry
  generation: a two-port mod saved with its folder absent while another port
  is added, then reopened with the folder back, keeps every type.
- `modpublished_test.c` checks the published-map and offline-play gates with
  the real manifest and engine doubles: return-address classification, vanilla
  and installed maps passing through, the hold and the question on a later
  tick, Yes fetching on a worker thread then activating and resuming with the
  retained text, No, a failed fetch, a bundle that will not install, another
  load or a newer launch abandoning the hold mid-fetch, the joiner's host
  re-check, the warm-cache joiner branch and My Maps play.

- `modnet_test.c` covers the store client (base URL and argument rules, a unit's archive request,
  injected failures, cancel and the job helper) against a loopback stub (`mod_store_stub.h`); no real
  network is used.
  `modexport_test.c` covers the map and prefab ZIP exports, which carry each mod as its installed
  folder, and their import as the ordinary install of each folder, with pure file work.
- `modpublish_test.c` checks the publish side against the loopback stub with
  engine doubles: a save without rows passing through, the over-bound refusal,
  the first-time question (No cancels and leaves the setting, Yes sets it,
  uploads and resumes, the toast route agrees on the next publish), a failed
  upload cancelling, the editor leaving and another save, the claim at the
  feed post with and without a stored secret, a republish replacing the set,
  release on a republish without mods and on unpublish, the `mods` search tag
  written into the armed publish's own local save only (not a plain save,
  another slot, a second write or an expired arm; a held publish whose save
  was not tagged logs it; a tag that cannot be written does not stop the
  publish), the delete check (no link, no cloud-saved id, still published, a
  failed, late or unstarted answer all keep the claim; an item missing from
  the answer is released and its link forgotten), the copy gate on both sides
  of the bound, and the launch step settling provisional refs and retrying the
  queue.
- `mod_seam_stub.c` stands in for the serving layer in tests that link the
  map manifest without it.
- `modbundle_test.c` builds `fixtures\mods\alex.r2-imp` and pins its bundle
  hash against `alex.r2-imp.canonical.json`; it also checks logical names, the
  needs scan, build numbering and each refusal rule, and the render-program
  checks on small synthetic cooked programs and SPIR-V files (MD5fold, stage
  texts, SPIR-V names, checksum, header, closure, quoting and refused files).
  The fixture files are
  hashed byte for byte, so their line endings are never converted.
- `modmodule_test.c` covers SnapMap modules served from a bundle over a
  synthetic install: snapModule typing, the pointer-only kinds (`.sbsp`,
  `.ambientsh`, `.tome`, `.pages`) refused as carried bytes, stock restores
  outside the namespace, a module without its snapModuleInfo, serving and the
  activation plan. Set `SH_MODMODULE_SOURCE` to a source mod folder (and
  `SH_MODMODULE_DOOM` to the install) to build it against the real game and
  write its `bundle.json`; `SH_MODMODULE_PREFAB` adds a check of a module
  prefab that names its module, `SH_MODMODULE_MERGE_INTO` and
  `SH_MODMODULE_MERGE_OUT` merge it into a map as Load / Place does and write
  that map with its `smpmod1.` row, and `SH_MODMODULE_SLOTS_FROM` names a map
  whose entities give the reference slot counts the merged entities must match
  (the map validator refuses a mismatch with result 4).
- `modlibrary_test.c` installs the fixture into a temporary store: blobs, hard
  links and the copy fallback, verification and corruption, in-place builds,
  need lookup among installed bundles, and the store lock (an installer
  waits for a holder instead of failing, two installers at once both succeed,
  the lock is recursive).
- `modserve_test.c` checks the serving index: admission and failure isolation,
  lookups in every spelling, provider precedence against the real `overrides.c`,
  probe claims, registration plans and their order, the rescan and the lookup
  cost, and the conflicts between mods: the winner rules (needs, shared bytes,
  installed over delivered, recency), the composition of list decls (the boss
  packs' conductor and whitelist), the animWebs a registration pass withdraws
  for a model nothing provides, and the Play-time requirements check.
  To measure startup, copy a library to a temporary profile's `mods/` folder,
  create an empty `.index-bench` beside that folder and run
  `tests\obj\modserve_test.exe --index-bench <temporary-profile>` twice.
  Optionally append the salt of an enabled pack to time disabling and
  re-enabling it. This changes the disposable copy's preferences. The
  commit timing excludes the game's native refresh callbacks.
  Each invocation builds the serving index, prunes that profile's derived
  files and reports the inventory timings and preview and palette plan sizes.
- `modledger_test.c` checks the served-bytes ledger: identities, records and
  their updates under any spelling, binding, the bound and its overflow,
  concurrent serves from eight threads, and the KEEP / REFRESH / GAME decision;
  then, against a fixture of one key at two hashes, that a scope switch marks
  the anim whose bytes differ (as an anim) and not the one both builds carry,
  that the ledger's record matches what the index serves until another build is
  declared, and that a rescan counts a changed anim as a map-load reload and a
  changed skeleton as a restart.
- `mod_pipeline_test.c` links the builder, the serving index and the manifest
  together: a built fixture is admitted, saved as one row and activated on the
  next load; a bundle with non-stock shadows builds and registers only its new
  names; skins decls pass by their mesh path; a cut-content bundle's
  requirements are set before its first registration. It takes the fixture
  folder as its argument (the manifest supplies it) and asserts on the captured
  log lines.

- `modstock_test.c` covers stock pointers end to end over two synthetic
  installs (`mod_stock_fixture.h` writes `gameresources` and
  `snap_gameresources` indexes with `.resources` and `.patch` slices, stored
  and raw-DEFLATE, and loose files under `base\` and the install root; the
  second install is another game revision): the bridge's match at the file's
  own path, of a renamed copy, in the `.patch` store and of a loose file, its
  identify, verify and read; the builder turning carried copies into pointers
  (no blob or size, outside the size total, a `.tome` admitted only because it
  is installed content), the descriptor's `stock` object and its refusals,
  the manifest grammar; the store (nothing stored or laid out for a pointer,
  verification, the first cause on the other revision); the store client
  against the loopback stub (an upload sends only carried blobs, a download
  fetches only them and is refused before any fetch on the other revision);
  and serving (installed bytes, a carried copy of the same bytes is not a
  conflict, a pointer the install cannot answer falls through). With
  `SH_MODSTOCK_DATA` naming a mods store and `SH_MODSTOCK_DOOM` the install
  (both are needed) it measures the Imp, both cyberdemon packs and the
  doors pack: files, pointers, bytes not stored, bytes hashed and time;
  skipped otherwise.
- `parmslots_test.c` covers where a render parm asking for a parm state slot
  goes (`parmslots_rule.c`): the engine's ranges, the product's vector parms
  keeping their slots whichever order the parms arrive in, the shared slot at
  the end of the vector range, a full range of another kind. The signature and
  the detour window of `AllocParmState` are in `sig_test` and
  `detour_windows_test`.
- `modlobby_sites_test.c`, given `-Doom`/`-DoomAlt`, runs the co-op lobby's
  bind checks (`sh_modlobby_check_sites`, the function the DLL's bind runs) on
  each executable's code: the six lobby sites at their recorded RVAs, every
  byte check holding, the same with the four detours' windows written over,
  and a changed byte at the controller's lobby-parameters call refused by name.
- `clip_events_test.c` covers clip events' pure half (`clip_events_rule.c`):
  the `md6/mods/` and own-namespace tests, the md6Def reader, the registries
  rows a build records and the warning for every entry or clip it leaves out,
  the per-Play registry (a stock or another mod's clip never registered, first
  rows kept, found in any case) and the chain rule on fake models.
  `clip_events_sigs_test.c`, given `-Doom`/`-DoomAlt`, checks the three event
  lookups at their recorded RVAs, the filtered pair told apart by their first
  query call, the parent walk and merge they share, and their windows.
- `attach_tags_test.c` covers attachment tags' pure half (`attach_tags_rule.c`):
  the `mods/` and own-namespace tests, the md6Def `props` reader, the registries
  rows a build records and the warning for every entry or prop it leaves out,
  the per-Play registry (a stock or another mod's prop never registered, first
  rows kept, found in any case) and the chain rule it reuses from clip events.
  `attach_tags_sigs_test.c`, given `-Doom`/`-DoomAlt`, checks the tag-info
  lookup at its recorded RVA, its pattern's uniqueness, its prologue and its
  window.
- `sync_clock_test.c` covers the sync clock's pure half (`sync_clock_rule.c`):
  the `mods/` decl test, a mod demon's sync (every participant's animator, once,
  on the player's clock), a stock target never, and one re-anchor's precision
  in each mode. `sync_clock_sigs_test.c`, given `-Doom`/`-DoomAlt`, checks the
  re-anchor at its recorded RVA, its pattern's uniqueness, the relocated jz of
  its window and its eight callers in the adaptive-tick loop.
- `modprog_test.c` covers the layered render programs (`modprog.h`): the
  decl and stage-text patches, the SPIR-V splice of the generated blend into a
  stand-in lit program (`fixtures/modprog/lit.frag`, compiled into
  `modprog_fixture.c` by `tools/gen_programs.js`), and the derivation over a
  stand-in install: every closure file of both programs and their
  permutations, each `.bin` carrying its decl's MD5fold and each SPIR-V
  header its stage text's, the product render-parm decls, and a damaged base
  stopping with a sentence that names the program. With `-Doom` it derives
  both programs from the installed game and checks the same. The particle
  program the same way: its decl and stage-text patches and its splice into a
  stand-in particle stage (`fixtures/modprog/particle.frag`), and with `-Doom`
  its variant of the installed `uberparticles` and its permutation. It also
  checks the parameter image (a 4 x 4 RGBA16F image byte for byte against the
  research writer's file, the 8 x 4 layout, half rounding), the registered
  images, and the rewrite of old material keys over the copies in
  `fixtures/modprog/legacy_*.decl` (`fixtures=<dir>`). The JavaScript `multilayer_gen_test.js` fails when the generated files are out of
  date, and `programs_rp_test.js` checks that the `.rp` sources translate and compile
  and that each call block loads what the SPIR-V splice loads. `modprog_test`
  takes `dump=<dir>` to write the derived decls (to read them with another compiler).
- `modswf_test.c` drives the cooked-movie Load replacement against synthetic
  engine functions (a served `generated/swf/...bswf` takes the engine's below-2
  open; anything else, a failed open or a failed allocation goes to the
  original), checks that the builder admits `.bswf` only under `generated/swf/`
  with the shadow and `mods/<id>/` rules, and, with the executables, that
  `FileResourceLoad` decodes to the recorded engine calls, its open-into helper
  calls `+0x148`, and one read-only qword (the idFileResource vtable `+0x40`)
  holds it.
- `modsound_test.c` checks mod sound banks (`modsound.c`) and the builder's
  bank and sound rules: the served request to Wwise file name rule, the
  `s_loadBanks` decode, the bank table (stock pointers, duplicates and the cap
  refused), the open-by-name replacement against a real temporary file (the
  `AkFileDesc` the engine's default hook fills, another name, a write open or
  a changed size going to the original), the submit pass (nothing before
  Wwise is up, once per sound-system lifetime, again after LoadBanks, a new
  bank after a rebuilt table), and the builder (FNV-1 bank ids, the stem,
  folder and filter rules, the BKHD version and id, no bank shadows, a
  `mods/` `soundShader` as a `sound` need and a stock one as none). With the
  executables, the four signatures resolve at their recorded RVAs, the
  console function decodes to `soundSystem` and its `+0x140`, and exactly
  two read-only slots hold the open by name and one the LoadBanks.
  `SH_MODSOUND_FIXTURE` names a source mod folder (snaphak-re's `p6probe`)
  to build and print.
- `modvt_test.c` checks mod virtual-texture boards: the builder's member
  rule (`virtualtextures/mods/<id>/<family>_sq<N>.mega2`, N 1 to 16, no
  `_vmtr`, the mod's own id), the boards the real serving index yields (two
  per bundle, members folded), then registration against a fake 32-slot
  record table with record memory: first free records, each pointed at the
  material-format cache, rescan idempotence, release only at the frame
  boundary (pending at a pass), a changed build released and registered
  again, a record the engine took back registered again in the same slot, a
  name another record holds never taken or released, a full table refused
  once with one player notice and the stock records and record 31 untouched,
  a cache that cannot be adopted, a refused SetSource retried, and a VT
  system that is not up. Shared records: with one record free, a second board
  is placed in the first's family (its squares to the lowest free ones), the
  lookup answers the record for both names, the binder moves the placed
  board's material mappings to its new squares once (a second bind does not
  move them again) and leaves the host's alone, the record stays while a
  placed board is served and is released with it after, and a board with no
  record and no free squares, or whose members do not load, is refused once;
  the pure square map, mapping shift, page-source move (header level table,
  page table last, counts on both sides) and parm-block read. With the
  executables, the mega2 loader decoded from inside SetSource on both
  renderers with its idStr and checked against the loader's constants.
  The detours with a fake binder and parameter set:
  the lookup returns a board for its own name only, two boards' materials get
  their own page table and feedback word, a stock material's parameters and
  record 1 are byte-identical with and without boards, and a board served
  again binds its earlier materials again. With the executables, VtSetSource,
  VtForMaterial, VtMaterialBind, VtMaterialRebind, VtViewPageTable,
  VtViewFeedback, JobsWaitAll and VtFrameCall resolve at their recorded addresses and the
  VT system, its synchronisation, Release, the record table, the binder's
  setters, the rebind's copy, the per-view handle globals and record 1, and the
  job manager decode to the recorded values and cross-check. `MODVT_ECHO=1` prints the log lines.
- `vt_harness_test.c` checks the `sh_vt` decoder's page-header swap and member
  cell lookup; with `SH_VT_RCTEST` naming the reference family bundle (built
  by snaphak-re's lane RC `make_family.py`; it holds stock page bytes, so it is
  not in the repository) it builds, admits and serves it, collects its board
  as `modvt.c` registers it, and checks the editor plan's order.
- `modhud_test.c` checks the `hud` ammo-display grammar, conflicts across
  bundles, the tree read of admitted installed and legacy bundles, and the
  call-site relay on an owned synthetic caller under a concurrent thread; with
  the executables, that the HUD call decodes to the predicate at an aligned
  rel32 with the widget in RBX.
- `modshadow_test.c` measures those rules on a player's real mod store in the
  one shape: `SH_MODSHADOW_DATA` names a data root holding `mods\` (in the
  current shape; it is only read), `SH_MODSHADOW_GAME_NAMES` a
  `type<TAB>name` list of `snap_gameresources` and `SH_MODSHADOW_DOOM` the
  install (default `D:\SteamLibrary\steamapps\common\DOOM`); the index
  resolves its conflicts, the boss mods' encounters are checked to reach the
  generated conductor, and the editor plan and every bundle's gameplay plan run
  against a registry that knows those names. It prints each conflict and, per
  bundle, every animWeb withdrawn. Skipped without the two variables (the store
  holds game files); `SH_MODSHADOW_DUMP` names a folder for the composed texts.
- `webview_profile_test.cpp` checks where the companion window's WebView2
  profile goes (`webview_profile.h`): created under `cache\webview2`, an older
  top-level `webview2` folder renamed into it with the same files, an old
  folder beside an existing new one left alone, and a failed rename keeping
  the old folder.
- `modui_test.c` runs the Mods tab's backend against a temporary store, the
  real serving index and the map manifest: the document on an empty store,
  install through the tab, a hand-made folder salted at Refresh, the
  same-files hint, the plain causes of a failed build and of earlier shapes,
  a downloaded map's place, the open map's rows by salt, Use in this map,
  Remove from map and Uninstall with their dry runs, the console verbs, the
  Files view, New mod, the doctor, and the vocabulary rule over every
  sentence a player reads. It also checks that every key in
  `fixtures\mods_tab_payload_v4.json` is one the backend writes.
- `mods_tab_test.js` renders the Mods tab from that fixture with a minimal DOM:
  the two kinds of groups, the details sections, the vocabulary rule, the
  map modal and its confirmations, the Files view, New mod, the stand-in host,
  and the page, host and interface contract.
- `startup_dirs_test.c` runs the startup folder creation and settings
  initialization against a temporary root and checks that only the root and
  `prefabs\` appear, through a base whose name is outside the ANSI code page and
  longer than `MAX_PATH`, and again over an existing tree.
- `strids_test.c` checks user-document precedence over the built-in strings,
  escapes, refusal of invalid documents, rearm after native sorting, retirement
  of removed keys, sort-hook recovery and native table limits.
- `decl_scroll_probe.html` is a manual declaration-editor probe.

## Working here

From the repository root, run `powershell -NoProfile -ExecutionPolicy Bypass -File tests/run-tests.ps1` with Node 22.13 or newer installed. Objects are cached per set of defines in ignored `build/obj/tests/`; suite executables and their build and run logs go to ignored `tests/obj/`. Suites run in parallel, so a suite must name any temporary folder it creates uniquely (the process id, as `mod_test_util.h` does). A suite that asserts on wall-clock timing is marked `serial = $true` in the manifest and runs alone after the others.

The Worker runtime suite runs the feedback relay under Miniflare against a GitHub mock. To install its
pinned dependencies and Playwright Core, copy `tools/worker-tests/package.json` and `package-lock.json` into
`build/worker-tests/` and run `npm ci --prefix build/worker-tests --no-audit --no-fund`, then run
`node tests/worker_runtime_test.js build/worker-tests/node_modules/miniflare`.

CI also exercises Studio with the installed Edge browser. Run these in PowerShell from the root.

```powershell
$env:NODE_PATH = (Resolve-Path build/worker-tests/node_modules).Path
node tests/studio_authoring_browser_test.js
node tests/studio_controls_browser_test.js
```

The optional long-values flow needs a separate `snapmap-web` checkout with its own locked
Miniflare 4 installation. Build `claim_roundtrip` with `tests/run-tests.ps1 -Only claim_roundtrip`.
Run `node tests/long_values_worker_test.js ../snapmap-web/node_modules/miniflare ../snapmap-web`
with both paths adjusted to that checkout. This serves `api/worker.js` on loopback
and builds, publishes, saves, downloads and installs a mod
with a 2,000-character name and author, a 10,000-character homepage and a 60-folder, 5,000-byte path under a long mods folder.
Tests read a heap result into their own buffers through `heap_out.h`.

Changes to signatures or engine-global anchors require `-Doom <DOOMx64vk.exe> -DoomAlt <DOOMx64.exe>` (the build 13954591 executables, no unpacking needed). See [contributing](../docs/contributing.md#7-run-the-tests) for the full requirements. Installer and release-tool tests live with those components. Preserve fixture data unless intentionally changing the case it represents.
