# Installer

## Purpose

Builds `snapmap-plus.exe`, the Windows CLI that installs, updates and removes
the Snapmap+ DLL bundle. It detects DOOM, verifies downloads, keeps the DOOM
folder and its data folder to one layout contract and preserves player data.
The installer links the backend's C unit slicer and Lua compiler into its Windows executable.

## Contents

| Files | Responsibility |
|---|---|
| `main.go`, `interactive.go` | CLI dispatch and the double-click interactive prompt. |
| `doom.go`, `bundle.go`, `install.go` | Game discovery, bundle validation, install, update and uninstall. |
| `doomclean.go` | The DOOM folder contract: which files are ours, the other build's pair, backups. |
| `state.go` | `install.json`, the installer's only record, and the retirement of earlier records. |
| `legacy.go`, `legacyinstall.go`, `userdata.go` | The original SnapHak, the 2018 build's release, and player data. |
| `internal/slicer/`, `../src/migrator/` | In-process access to the same offline builder and unit slicer used by the native CLI. |
| `selfinstall*.go`, `selfupdate*.go`, `webview2.go` | Installer copies, self-updates and WebView2 runtime setup. |
| `changelog*.go` | Release-note retrieval and terminal rendering. |
| `subscribe*.go` | The `snapmapplus://` link handler: registration, the `url` command and the mods record write. |
| `*_test.go`, `testdata/` | Installer and rendering regressions. |
| `sim/` | The simulation harness: `run.ps1` and its helper (never shipped). |
| `build.ps1`, `versioninfo.json`, `snapmap-plus.manifest` | Windows build metadata. |
| `install.ps1` | Download-and-launch bootstrap script. |

On install or update to a backend with per-mod build manifests, the installer preserves existing mod IDs and moves each generated build record to `.build/manifest.json`. Shared map content moves to `cache/content/` and engine-ready files to `cache/served/` beside `mods/`. The move preserves offline maps and interrupted downloads and can resume after an interrupted update.

## Working here

From this directory:

```powershell
gofmt -l .
.\native-env.ps1
go vet ./...
go test -count=1 ./...
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
```

`gofmt -l .` should print nothing. `-count=1` runs each test once and avoids
Go's expensive test result cache checks on Windows temporary trees. Compiled
packages still use the build cache. `build.ps1 -Version v1.2.3` stamps the version
resource and executable. CI passes the release tag. The script reuses
`goversioninfo` when its Go command and module version match the pin,
and installs the pinned build tool otherwise. Generated
`resource.syso` is ignored. Do not bump the placeholder version in
`versioninfo.json` for each release.

`build.ps1` prepares the native compiler and packages the slicer, Windows version
resource, application manifest and Go debug symbols in one executable. Run
`native-env.ps1` as shown above before Go development commands and after changing
native sources. On first use it downloads a SHA-256-pinned x64 LLVM-MinGW
toolchain into `build/tools/`. Its subsequent builds use that local copy.

## Commands

```text
snapmap-plus install   [--doom <path>] [--local <dist-dir>] [--release <tag>] [--beta] [--force] [--yes]
snapmap-plus update    [--doom <path>] [--release <tag>] [--beta] [--no-self] [--force] [--yes]
snapmap-plus uninstall [--doom <path>] [--yes]
snapmap-plus migrate   [--mods] [--maps] [--rawmaps] [--prefabs] [--doom <path>] [--yes]
snapmap-plus migrate   <map or prefab.json|map.rawmap|export.zip|folder>... [--doom <path>] [--yes]
snapmap-plus convert   <map or prefab.json|map.rawmap|export.zip|folder>... [--doom <path>] [--yes]
snapmap-plus changelog [<version>|latest|all]
snapmap-plus status
snapmap-plus version
snapmap-plus set-token <token>
snapmap-plus url "snapmapplus://subscribe/<id>"
snapmap-plus help
```

Any command also takes `--plain` (see [Output](#output)).

With no arguments, the executable opens an interactive command prompt.
At every `[Y/N]` question, a fresh **Y** or **y** confirms. Any other answer
or an unavailable keyboard declines. Unattended commands can pass `--yes` or `-y`.
Both DOOM executables
must be closed before changing installed DLLs: the check looks for any running
`DOOMx64vk.exe` or `DOOMx64.exe` process by name, wherever it was started from.
The Go lifecycle tests use temporary game and profile directories with a controlled
process check; they can run while your real game is open.

`--doom` overrides Steam discovery. `--local` reads the repository's packaged
`dist/` directory. Releases are chosen by version, not by publication order:
by default the newest stable release (the newest beta while none is stable),
with `--beta` the newest release of either kind, and with `--release` that tag.
Install and update never move to an older version than the one recorded for
that DOOM folder unless `--release` names it; they say so and change nothing.
`--token <token>` supplies a GitHub token for one command; `set-token` saves one.
Every Releases API request has a 30-second limit and a download a 15-minute one.
A stale installer
refreshes itself before it touches the game: at start, every run except
`version`, `help`, `status`, `set-token`, `url`, `uninstall`, `migrate`, `convert`,
a dropped JSON or ZIP file, an offline `--local` run and
`--no-self` resolves the release, replaces `snapmap-plus.exe` when the release
is a newer version (never an older one, `--release` included), and starts the new image with the same arguments, so the mod
work is always done by the current installer. `update` still refreshes the
installer at its end for a run that started current and found a newer release
meanwhile.

The installer identifies the DOOM build from the executables' SHA-256 before it
downloads anything. On the 2018 build (Steam build 2642713) install, update and
reinstall download v0.2.1-beta.19's own `snapmap-plus.exe` and verify it. The
current installer asks once before starting the 2018 installation, which includes
WebView2 when it is missing. After confirmation it runs the verified installer's
`install` under the name `snapmap-plus-v0.2.1-beta.19.exe`, so that release's own
steps happen; its copy of itself is then removed from `%LOCALAPPDATA%\snapmap-plus`
and the current installer remains the stable copy (see
[packaging](../docs/packaging.md#supported-build-and-the-final-2018-release)).
Before and after that run the installer brings the folders to the contract below
for the 2018 pair. In the interactive prompt, a 2018 install whose record names
another release is offered the update that restores it.

Release bundles carry the April 2024 pair only. A bundle of an earlier release
also carried v0.2.1-beta.19's two files; the installer installs only the pair for
the detected build from any bundle, so an old bundle cannot put the other build's
files back, and it names each file it skipped.

Every downloaded release asset must match the size and `sha256:` digest GitHub
publishes for it; a short, failed or altered download is refused and its temporary
files are removed before anything is installed or replaced. A release ZIP may
contain up to 64 entries and expand to 256 MiB in total. Each path in
`MANIFEST.sha256` must be unique and stay inside the bundle. The installer
then checks each listed file against its recorded digest.

For testing, `SNAPMAP_PLUS_API_BASE` replaces `https://api.github.com` with a local
mock of the Releases API. Only a loopback URL (`127.0.0.1`, `localhost` or `[::1]`)
is accepted; any other value is ignored with a notice. `install.ps1` honours the same
variable. The Go suite runs install, update, self-update and uninstall against such a
mock, including corrupt, mismatched and interrupted downloads, and
[the simulation harness](#simulation-harness) runs the real executables against one.

## Website Subscribe links

Install and update register the `snapmapplus://` scheme for the current user
(`HKCU\Software\Classes\snapmapplus`, no administrator needed), whose open
command is `"<data folder>\snapmap-plus.exe" url "%1"`. A release install
registers the stable copy it verified. If another program's file occupies that
path, its file and the existing registration are preserved. A local install
can register its running executable when it is already at the stable location.
Uninstall removes the key only while the command matches the recorded executable
and its bytes, or the currently running installer.

`snapmap-plus url "<link>"` accepts exactly `snapmapplus://subscribe/<id>`,
with one optional trailing `/`, where `<id>` is a lowercase letter and seven
lowercase letters or digits. Any other link is refused with a sentence and a
non-zero exit, before any network request or dialog. A valid link then:

1. Reads the store address: `SNAPMAP_PLUS_STORE` when set (tests and a local
   Worker), else the `mods.store` setting in `config.json`, else
   `https://api.snapmapplus.com`. HTTP is allowed only for `127.0.0.1`,
   `localhost` and IPv6 loopback (`[::1]` or bare `::1`). For a port, use
   brackets, as in `http://[::1]:8787`. Other addresses require HTTPS.
2. Asks `GET <store>/workshop/mods/<id>` (10-second limit, no redirects). A 404,
   or a state other than `listed` or `unlisted`, is "This mod is not on the
   Workshop."; a 451 or the `removed` state is "This mod was removed from the
   Workshop."; any other failure is a sentence. None of these writes anything.
3. Shows a Windows Yes/No dialog naming the mod (control characters removed, at
   most 100 characters). Only **Yes** continues.
4. Under the mods folder's named lock (the one `src/common/store_lock.h`
   describes), sets `subscriptions.<id>` in `mods\snapmap-plus.json` to
   `"state":"subscribed"`, `"changed_at"` (Unix milliseconds) and `"name"`,
   clears stale release and takedown fields on resubscription and keeps other
   fields and sections. An entry already subscribed is not rewritten.
   A record that is not a JSON object is refused and left as it is. The new record
   is written beside the old one, flushed and moved over it in one step.

Snapmap+ downloads a new subscription at startup or while DOOM runs. If the
same mod is in `mods\`, Snapmap+ uses that copy and skips the download. For
installed Workshop mods, choose **Update** in the Workshop to get a new release.

## Output

Everything the installer prints goes through `out.go`. Each phase (detecting DOOM,
the earlier install it found, tidying the data folder,
cleaning the DOOM folder, installing files, updating,
uninstalling, status) opens with a title and a rule, details are aligned
`Label:  value` lines, and each step ends in one result line marked `ok` (done),
`--` (skipped or unchanged), `!!` (warning, written to stderr) or `xx` (error,
written to stderr). Phases with nothing to report print nothing. Colour is used
only when the stream is a console that accepts virtual-terminal processing;
redirected output never carries escape codes. `--plain`, accepted with any command
or on its own for the interactive prompt, and a non-empty `NO_COLOR` turn colour
off. The changelog renderer stays colourless.

Before confirmation, the installer counts the items it plans to update. It names
maps and prefabs that will lose mod content so the player can decide whether to
continue. **Migrating content** then lists each item's outcome and the reason
for any stock-only conversion, skip or failure. The final **Migration summary**
contains only counts by category and a total.

## Layout contract

After any install, update or migration:

- **The DOOM folder** holds exactly the pair for the detected build and nothing
  else of ours. On the April 2024 build (Steam build 13954591) that is
  `XINPUT1_4.dll` and `snapmap-plus\snapmap-plus-ui-13954591.dll`; on the 2018
  build, `XINPUT1_3.dll` and `snapmap-plus\snapmap-plus-ui.dll`. A file of ours
  found anywhere else in the folder is removed: the other build's pair, a file an
  earlier release placed and the record lists, any other file under
  `snapmap-plus`, and the `<file>.snapmap-plus-bak` (or `.snaphak-bak`) backups
  earlier installers kept of our own DLLs. The original SnapHak's files are removed
  as before (see [Migration paths](#migration-paths)). The runtime folders the DLLs
  write while the game runs, `snapmap-plus\logs` and `snapmap-plus\crash`, stay
  until uninstall.
- **A file is ours** when the install record for this DOOM folder lists it, when its
  bytes are a file of the bundle being installed, or when it carries the string
  `snapmap-plus` (ASCII or UTF-16), which every Snapmap+ DLL does because it loads
  and logs to `snapmap-plus` paths; neither the original SnapHak nor an unrelated
  XInput proxy does. A file at one of our names that is not ours, a file under
  `snapmap-plus` that is not ours, and the proxy-shaped names of other tools at the
  top level (`dinput8.dll*`, `xinput*`, `winmm.dll*`, `snaphak*`) stay where they are
  and are listed under "Other programs' files (left in place)".
- **The pair goes in as one change.** Both files are written beside their targets
  under `.snapmap-plus-new-*` names and checked against the manifest; then each
  target is renamed aside (`.snapmap-plus-old-*`) and the new file renamed in. A
  failure puts back every target already replaced, so the folder never holds one
  release's backend beside another's frontend. Leftovers of a stopped install are
  removed by the next one.
- **Single backups folder (`backups\`).** Neither XInput name exists in a vanilla DOOM
  folder, so uninstall restores vanilla by deleting the pair. A third-party file replaced
  by the pair (another tool's `XINPUT1_4.dll`, say) is kept under `backups\installer`,
  never in DOOM, and uninstall puts it back (existing `cache\installer\backup` entries in
  older `install.json` files continue to restore cleanly). Pre-1.0 data migration copies
  untouched originals into `backups\pre-1.0\<timestamp>\` before overwriting or projecting
  any file; `uninstall` leaves `backups\pre-1.0` untouched.
- **The data folder**, `%LOCALAPPDATA%\snapmap-plus`, holds `snapmap-plus.exe`,
  `install.json` and `config.json`. Player data lives in `mods`, `workshop`,
  `prefabs`, `rawmaps`, `publishing`, `cache` and `backups` as needed.
  Install, update and full migration fold earlier `pinned.json` favorites into
  `settings["assets.pins"]` in `config.json`. Existing favorites take priority.
  The default map and companion are `rawmaps\rawmap.json` and `rawmaps\rawmap.zip`.
  Migration moves old root files together, drops identical copies and keeps
  conflicts under `rawmap (previous)` or a numbered name. It removes an empty
  placeholder only when there is no companion. `migrate --rawmaps` includes
  these files, the rest of `rawmaps`, and any external rawmap folders recorded
  in `config.json` under `dialogs.rawmap_load` and `dialogs.rawmap_save`. The backend also handles old root
  files on startup.
  Recognized earlier `overrides` packages become mod folders during install, update or `migrate`.
  Migration matches string references to catalog keys regardless of capitalization.
  [Updating earlier maps, prefabs and mods](#updating-earlier-mods-maps-and-prefabs)
  Empty `override-backups`, `package-cache` and `package-staging` folders are
  removed; one that holds files is kept and listed.
- **Uninstall** removes every file of ours from DOOM, restores any backup from
  `backups\installer` (or legacy `cache\installer\backup`), removes the runtime log and crash folders, the
  data folder's installer copy, `install.json` and the saved `token`, and leaves
  the player's data (including `backups\pre-1.0`). An installer copy that is the one running cannot be removed: it
  stays, and `install.json` then records that copy alone. Without an install
  record, `uninstall --doom <path>` cleans that folder by content: it removes the
  files whose bytes show they are Snapmap+'s (the rule above) and nothing else. A
  backup that cannot be put back stays in `backups\installer`, and the
  warning names its path.
- **An unreadable `install.json`** (not valid JSON) is renamed to
  `install.json.unreadable` with a warning, and a new record is started, so the
  next `update` runs instead of failing every time.

### install.json

`install.json` is the installer's only record. The bookkeeping files of earlier
releases, `installer-files.json`, `installer-versions.json` and
`<installer>.updates.json`, are removed after their executable ownership records are no longer needed. `"version"` stays the first key while the backend and the frontend
still read the first `"version"` in the file for their reports; release builds also
carry the version in the DLLs themselves (`SNAPMAP_PLUS_VERSION`, see
[packaging](../docs/packaging.md)).

```json
{
  "version": "v0.3.0",
  "doom_path": "D:\\SteamLibrary\\steamapps\\common\\DOOM",
  "doom_build": "13954591",
  "installed_at": "2026-10-31T12:00:00Z",
  "files": ["XINPUT1_4.dll", "snapmap-plus\\snapmap-plus-ui-13954591.dll"],
  "backups": [{"rel": "XINPUT1_4.dll", "backup": "C:\\Users\\me\\AppData\\Local\\snapmap-plus\\backups\\installer\\XINPUT1_4.dll"}],
  "executables": {
    "snapmap-plus.exe": {"sha256": "<hex>", "version": "v0.3.0"}
  },
  "self_update": {
    "release": "v0.3.0",
    "checked_at": "2026-10-31T12:00:00Z",
    "placed_sha256": "<hex>",
    "set_aside": [{"path": "...\\cache\\installer\\snapmap-plus.exe.old", "sha256": "<hex>", "for": "...\\snapmap-plus.exe"}]
  }
}
```

`files` lists the pair placed; `backups` the files that were not ours and were
replaced.
`executables` ties each executable in the data folder to the bytes this installer
placed, with the release it is when known: an update replaces, and uninstall
removes, only a recorded copy whose bytes are unchanged, an installer older than
the stable copy refuses to replace it unless `--force` is given, and a copy the
player replaced is left alone. An executable earlier releases placed and this
release does not ship (`earlierFiles` in `leftovers.go`: the store migration tool
`snapmap-plus-store.exe`) is removed at every start while its bytes are the
recorded ones, and its entry is dropped; a copy whose bytes changed, or one no
install recorded, is kept and listed under "Tidying the data folder".
`self_update` records the last release checked, the
hash of the `snapmap-plus.exe` a self-update placed, and the replaced images still
to remove. A record with no `doom_path` holds only the installer's own state and
means "not installed".

A self-update stages and verifies the new image beside the old one, moves the old
image into `cache\installer` (beside it when the data folder is on another
volume), puts the new one in its place and removes the old one at once. A
running image cannot be removed, so the one that started the update is recorded in
`set_aside` and removed at the next start while its bytes are unchanged and its
replacement exists; one that is still locked is retried at the start after. The
`snapmap-plus.exe.old` images earlier releases kept at the top of the data folder
are removed at every start while `snapmap-plus.exe` exists beside them. A failed
rollback reports the recovery path of the original, which is never removed.

## Migration paths

Each path prints what it found under "Earlier install", then a section for each
step that has something to report.

1. **From Chrispy's original SnapHak** (`dinput8.dll`, `snaphak_algo.dll` and the
   other files `legacy.go` recognises in DOOM; player data under
   `%USERPROFILE%\snaphak`). Detection needs one of its own marker files, so an
   unrelated proxy DLL alone never triggers it. "Removing the original SnapHak"
   lists the removed files. Migration checks `%LOCALAPPDATA%\open-snaphak`
   first, then `%USERPROFILE%\snaphak`. It copies recognized vanilla prefab
   JSON and default rawmap files into `prefabs\` and `rawmaps\` when missing and leaves the originals
   intact. When the current profile has no `config.json`, it adopts a cleaned
   copy of the first supported legacy config. The originals stay in place.
   After backup, the installer combines loose `strings\*.json` files, including `strids.json`,
   into `mods\my-overrides\editor\strings.json`. Each key has one text in every game language.
   `en.json` supplies keys first, followed by remaining filenames in case-insensitive order.
   Existing editor catalogs remain readable. Mods without an `editor` folder can keep a flat
   `strings` object in `mod.json`.
2. **From v0.2.1-beta.19** (its 2018 pair in an April 2024 folder, recorded or not,
   and packages under `overrides`). "Cleaning the DOOM folder" removes the 2018
   pair. The installer places the April 2024 pair and updates recognized override packages. On the
   2018 build itself v0.2.1-beta.19's own installer runs, and the 2018 pair stays.
3. **From v0.2.1-beta.20** (both pairs, backups of our own DLLs in DOOM,
   `installer-files.json`, `installer-versions.json`, `snapmap-plus.exe.updates.json`,
   `snapmap-plus.exe.old`). "Tidying the data folder" lists the retired records and
   images removed, "Cleaning the DOOM folder" the other build's pair and the backups,
   with any backup of a file that was not ours moved into `cache\installer\backup`.
   Then the pair is installed.
4. **From the current release**: a plain update. The pair is replaced and nothing
   else changes.
5. **A fresh machine**: the pair is installed and the data folder created.

## Installation and player data

The installer verifies every manifest-listed bundle file before changing DOOM.
There is one record, so installing into a second DOOM folder replaces the record of
the first; uninstall the first folder before installing into another.

The installer creates the current prefabs folder. Current installer state and
the saved token live under `%LOCALAPPDATA%\snapmap-plus`. The installer checks
for WebView2 and offers Microsoft's runtime bootstrapper when needed. Windows
must validate its Authenticode signature and identify Microsoft Corporation as
the signer before setup runs. If verification fails, the installer prints the
manual runtime installation link. See
[packaging](../docs/packaging.md) for the installed file contract.

## Updating earlier mods, maps and prefabs

Install or update first checks the library and its pinned dependencies. After the
player confirms, the installer copies and verifies the originals it will replace
or remove before applying changes. If it cannot back up a player item, it reports
the failure and continues with independent items.

Under **Migrating content**, green **MIGRATED** marks a verified update. Amber
**MADE VANILLA** marks a verified conversion that kept the stock content and
removed mod content. The next line explains why and names unavailable mods when
known. Amber **SKIPPED** gives the reason an item was left in place. Red **FAILED**
identifies the item, its location and the error. These labels remain readable
with color disabled or output redirected. The command ends with a counts-only
summary with a separate column for each outcome.
If a file is locked during migration, the installer continues with independent
items and keeps its journal. Close the program holding the file and repeat the
command. Running `update` again resumes an interrupted update even when the new
release is already installed. It verifies and reuses the original backup, skips
completed items and finishes the remaining files. A fully current library needs
no migration backup.
Answer **Y** to apply the migration. Any other answer cancels it. For a manual copy of the earlier versions, copy
the listed folders before accepting. In automation, `--yes` accepts the plan.

1. **Mods.** Earlier packages and recognized loose overrides move into the
   current author layout. Disabled loose overrides stay in their original
   folder with their preference. In a recognized `config.json`, the installer
   retires `packages.embed_in_saved_maps` and `mods.upload_confirmed`. It keeps
   the active `navmesh.embed_in_saved_maps` setting and preserves unrelated
   preferences. An unsupported config stays in place. The installer reports
   disabled loose overrides only when that preference is present.
   Earlier author descriptors get a format-2 `snapmap-plus` block. The
   installer reuses the mod's namespace, derives one from the earlier ID,
   or creates one when neither exists. It retires stale build data when
   repairing an identity. For current identities it splits inline build data into
   `.build/manifest.json` and moves generated serving and content caches
   outside `mods/`. If an earlier build removed a stock file that the author
   included, the installer restores it from DOOM when its recorded hash matches.
   A file an earlier build recorded as DOOM's own bytes under another path (a
   model, an animation or a skeleton the author kept at a path of their own) is
   not carried: the mod's text names DOOM's file instead. A file the mod added
   at one of DOOM's global paths moves to the folder for its kind (a decl of any
   type, an image, a model, a skinned mesh, a skeleton, an animation, a movie
   and its atlas, a mesh's collision models). A file of a kind with no mod
   folder, and a file at a path DOOM never reads, is kept beside the mod under
   `.unused/`, which a build never enters, and the summary says so: the mod
   builds as it worked, and nothing the author had is lost. Shader files stay where they are; a build ignores
   them.
   For example, DOOM reads ribbon declarations from `generated/decls/ribbon/`.
   Migration preserves a file from `generated/ribbon/` under `.unused/` so the
   author can recover the original bytes.
   A later install recovers a material an earlier migration put under
   `.unused/generated/material/mods/<old-id>/` when that ID belongs to the current
   editable mod. An existing material takes precedence and a differing copy is
   reported and kept in place.
   The installer uses earlier build records to recover the exact units needed
   by maps and prefabs, then retires verified historical builds.
2. **Maps.** Earlier modded rawmaps and ZIP exports receive current mod units.
   When mods are missing, the installer keeps recoverable rows and removes
   unavailable placements, overrides and dependent links. A map with no
   recoverable mods can become vanilla. Both paths check SnapMap and campaign
   resources by type, keeping stock placements, surviving logic and built-in
   Grid Rooms. Resource renames in maps and prefabs preserve single-byte text
   alongside UTF-8. For a native save converted this way,
   open the same entry in **My Maps** to edit or play. Snapmap+ reads the
   verified conversion from `rawmaps/Updated saves/` after DOOM reads the original slot.
   A fully recovered modded native save also has a portable copy in that folder.
   Open its ZIP with **File > Load Rawmap** and choose **Save As** in DOOM.
3. **Prefabs.** The installer converts recognized mod pins in prefab JSON
   and ZIPs. Keep an earlier modded prefab's metadata beside its JSON so the
   conversion can carry its description, tags and scripts. A matching
   `<name>.meta.json` file marks an earlier prefab even when empty or
   malformed. Migration backs up the pair or original ZIP, folds usable
   metadata into the prefab, and retires the sidecar. Existing inline
   fields take priority. An unreadable JSON value contributes no metadata.
   Every earlier
   prefab is brought to the current format, with or without its original mod
   files. A row whose build is missing takes another build of the same mod
   when one is here. Otherwise the installer checks the names the row listed
   against DOOM's own files, SnapMap's and the campaign's:
   - When DOOM provides every name, the prefab needs no mod and keeps no row
     for it. Snapmap+ serves campaign files as stock content. The installer
     lists these prefabs under **Uses DOOM files** before migration.
   - When the mod had content of its own, the prefab keeps a row that names
     the mod and those names, with no units. The installer lists these prefabs
     under **Missing a mod**. The Prefabs tab shows the prefab with the mod
     marked as missing content, and Load / Place says which mod it needs.
   Nothing a prefab places is removed in either case. A module prefab bound
   to a prototype's external package keeps its stock content, as a map does,
   and is listed under **Make vanilla**.

Vanilla maps and prefabs, including ZIPs, retain their bytes and timestamps.
For an older map that used an installed custom entity without embedding its mod,
the installer remembers the entity's earlier name and owning mod under
`cache/legacy-placements.json`. This lets a later rawmap or prefab export
recover its placed object from the converted author folder.

The same policy applies to a single earlier map or prefab export. A prefab
waits in its earlier form only when DOOM's resource catalogs cannot be read,
because its names cannot then be checked against DOOM's own files; the
installer lists each such file with that reason, and the next run converts it.
To convert a prefab from its original mod files after they are restored, copy
the prefab back from the pre-1.0 backup and run the installer again.
If two mods claimed the same
placed entity, the installer reports the conflict and keeps the source files.
If every room came from a missing mod, the installer reports that no room survives
and preserves the source. The earlier map stored no geometry for those rooms.
Interrupted
updates resume from a temporary journal in the installer cache. The journal
is removed when the updated content passes verification.

For a single export, drop its JSON or ZIP onto `snapmap-plus.exe` or run
`snapmap-plus convert "<file>"`. The frozen installer for the 2018 game
build uses that release's content format.

## Simulation harness

`sim/run.ps1` runs the real installer through every migration path without GitHub,
so you can watch the whole flow and see the contract hold:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File installer\sim\run.ps1
```

It builds the DLLs and `dist/` (`build.ps1`, `package.ps1`; `-SkipNativeBuild`
reuses `build/`), two installers stamped `v0.3.0-sim.1` and `v0.3.0-sim.2`, and
the helper `snapmap-plus-sim.exe` (`sim/*.go`). It copies `DOOMx64vk.exe` and
`DOOMx64.exe` from your DOOM folder (`-Doom`, found through Steam when omitted;
the folder is only read), so build detection sees the real game. The helper serves a fake Releases API on a loopback port from
release folders packed from `dist/` as `release.yml` packs them, with the size and
digest fields the installer verifies, and `SNAPMAP_PLUS_API_BASE` points the
installer at it. Each scenario gets fresh scratch DOOM, data, profile and TEMP
folders under `-Scratch` (default `tests\obj\installer-sim`), with
`LOCALAPPDATA`, `USERPROFILE` and `TEMP` pointed at them:

| Scenario | Layout before | Steps |
|---|---|---|
| a | the original SnapHak in DOOM, prefabs, strings and a rawmap under `%USERPROFILE%\snaphak`, another tool's `dinput8.dll.doomforge.rollback` | install, uninstall |
| b | v0.2.1-beta.19's 2018 pair in the April 2024 folder, its record and `installer-files.json`, `tests/fixtures/store-retired` as the data folder (`overrides`, the retired `mods` layout, `removed-mods`) | update (the earlier installed mod and override become author folders), uninstall |
| c | v0.2.1-beta.20: both pairs, three backups of our DLLs, another tool's file, `installer-files.json`, `installer-versions.json`, `snapmap-plus.exe.updates.json`, `snapmap-plus.exe.old`, an empty `override-backups` | update, uninstall |
| d | none: `v0.3.0-sim.1` installs, then `v0.3.0-sim.2` is published | install, update (the installer updates itself first and relaunches), uninstall |

Stand-ins for the DLLs of earlier releases carry the `snapmap-plus` marker, as the
real ones do. After every step it prints the installer's full output and both
folders, every entry labelled, and checks the contract: the DOOM folder holds
exactly the vanilla files, the pair and the other tool's file; the data folder
holds nothing outside the contract, `install.json` starts with its version, names
the folder and the pair and records `snapmap-plus.exe` with its hash on disk and no
executable this release does not place,
`cache\installer` holds only what `install.json` records; after uninstall none of
the installer's files remain; the player's files are still there; TEMP is empty.
It ends with a summary table and exits 0 only when every step met the contract.
The full output is also written to `<scratch>\sim-output.txt` (and to `-Log`).

## Private release repositories

Public releases need no token. For a private fork, use a fine-grained token
with repository Contents read access through `SNAPMAP_PLUS_TOKEN`, `--token`,
or `snapmap-plus set-token <token>`. The last option stores it in
`%LOCALAPPDATA%\snapmap-plus\token`.
