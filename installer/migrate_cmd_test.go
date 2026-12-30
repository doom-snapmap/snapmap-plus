package main

import (
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"testing"
)

func TestModBuildRulesMatchesBackendHeader(t *testing.T) {
	raw, err := os.ReadFile(filepath.Join("..", "src", "backend", "modbundle.h"))
	if err != nil {
		t.Fatalf("read modbundle.h: %v", err)
	}
	re := regexp.MustCompile(`(?m)^#define\s+SH_MB_RULES\s+(\d+)\b`)
	m := re.FindSubmatch(raw)
	if len(m) != 2 {
		t.Fatal("SH_MB_RULES not found in modbundle.h")
	}
	want, err := strconv.Atoi(string(m[1]))
	if err != nil {
		t.Fatal(err)
	}
	if modBuildRules != want {
		t.Fatalf("modBuildRules = %d, want SH_MB_RULES = %d from src/backend/modbundle.h", modBuildRules, want)
	}
}

func TestMigrateCommandSelectiveFlagsAndBackups(t *testing.T) {
	requireWindowsSlicer(t)
	r := newUpdateRig(t, "dev")
	if err := saveRecord(&installRecord{Version: "v1.0.0", DoomPath: r.doom, DoomBuild: build2024}); err != nil {
		t.Fatal(err)
	}
	snap, _ := frozenTiny(t, r.data)
	modFile := filepath.Join(r.data, "mods", "alex.tiny@1.0.0+1", "bundle.canonical.json")
	if err := copyEarlierPinTree("testdata/earlier-tiny", filepath.Dir(modFile)); err != nil {
		t.Fatal(err)
	}
	mapPath := filepath.Join(r.data, "maps", "arena.json")
	rawmapPath := filepath.Join(r.data, "rawmaps", "skirmish.json")
	prefabPath := filepath.Join(r.data, "prefabs", "turret.json")
	origMap := `{"snapmap-plus":{"format":1,"settings":{"bounds":"1;32000"}}}`
	origRawmap := `{"snapmap-plus":{"format":1,"settings":{"bounds":"1;31000"}}}`
	origPrefab := `{"~type":"idSnapEntityPrefab","entities":[],"snapmapPlus":{"format":1,"description":"Turret","tags":["combat"]}}`
	writeF(t, mapPath, origMap)
	writeF(t, rawmapPath, origRawmap)
	writeF(t, prefabPath, origPrefab)

	// 1. --prefabs only: migrates prefabs, leaves maps, rawmaps, mods and .builds untouched, backs up prefab.
	if err := runCommand("migrate", []string{"--prefabs", "--yes"}, false); err != nil {
		t.Fatalf("migrate --prefabs: %v", err)
	}
	if !strings.Contains(readF(t, prefabPath), `"format":3`) {
		t.Fatalf("prefab not migrated: %s", readF(t, prefabPath))
	}
	if readF(t, mapPath) != origMap || readF(t, rawmapPath) != origRawmap || !exists(modFile) || !exists(snap) {
		t.Fatal("migrate --prefabs touched non-prefab content or retired .builds")
	}

	// 2. --rawmaps only: migrates rawmaps, leaves maps, mods and .builds untouched.
	if err := runCommand("migrate", []string{"--rawmaps", "--yes"}, false); err != nil {
		t.Fatalf("migrate --rawmaps: %v", err)
	}
	if !strings.Contains(readF(t, rawmapPath), `"format":3`) {
		t.Fatalf("rawmap not migrated: %s", readF(t, rawmapPath))
	}
	if readF(t, mapPath) != origMap || !exists(modFile) || !exists(snap) {
		t.Fatal("migrate --rawmaps touched maps, mods or .builds")
	}

	// 3. --maps only: migrates maps, leaves mods and .builds untouched.
	if err := runCommand("migrate", []string{"--maps", "--yes"}, false); err != nil {
		t.Fatalf("migrate --maps: %v", err)
	}
	if !strings.Contains(readF(t, mapPath), `"format":3`) {
		t.Fatalf("map not migrated: %s", readF(t, mapPath))
	}
	if !exists(modFile) || !exists(snap) {
		t.Fatal("migrate --maps touched mods or .builds")
	}

	// 4. --mods only: migrates mods, keeps .builds until full migration.
	if err := runCommand("migrate", []string{"--mods", "--yes"}, false); err != nil {
		t.Fatalf("migrate --mods: %v", err)
	}
	if !isRegular(filepath.Join(r.data, "mods", "alex.tiny@1.0.0+1", "mod.json")) || !exists(snap) {
		t.Fatal("migrate --mods failed or retired .builds on partial run")
	}

	// 5. Verify untouched pre-1.0 originals exist under backups\pre-1.0\<ts>\.
	foundMapBackup, foundRawmapBackup, foundPrefabBackup := false, false, false
	_ = filepath.WalkDir(pre10BackupsDir(r.data), func(path string, d os.DirEntry, err error) error {
		if err != nil || d.IsDir() {
			return nil
		}
		if strings.HasSuffix(filepath.ToSlash(path), "/maps/arena.json") && readF(t, path) == origMap {
			foundMapBackup = true
		}
		if strings.HasSuffix(filepath.ToSlash(path), "/rawmaps/skirmish.json") && readF(t, path) == origRawmap {
			foundRawmapBackup = true
		}
		if strings.HasSuffix(filepath.ToSlash(path), "/prefabs/turret.json") && readF(t, path) == origPrefab {
			foundPrefabBackup = true
		}
		return nil
	})
	if !foundMapBackup || !foundRawmapBackup || !foundPrefabBackup {
		t.Fatalf("missing pre-1.0 backups: map=%v rawmap=%v prefab=%v", foundMapBackup, foundRawmapBackup, foundPrefabBackup)
	}

	// 6. Full migrate retires remaining .builds snapshot now that all categories are done.
	if err := runCommand("migrate", []string{"--yes"}, false); err != nil {
		t.Fatalf("migrate full: %v", err)
	}
	if exists(snap) {
		t.Fatal("full migrate did not retire .builds snapshot")
	}

	// 7. Reject mixing a file argument with category flags.
	if err := runCommand("migrate", []string{"--maps", mapPath, "--yes"}, false); err == nil {
		t.Fatal("accepted combining a file path with --maps")
	}
}

func TestVanillaFallbackAllowsSnapmapPlusProductRow(t *testing.T) {
	oldUI := ui
	c, output := testConsole(false)
	ui = c
	t.Cleanup(func() { ui = oldUI })
	data := t.TempDir()
	missing := tinyPin("mods/alex.missing/a")
	missing["id"], missing["bundle"] = pinJSON("alex.missing"), pinJSON(strings.Repeat("9", 64))
	product := earlierObject{
		"mod":  pinJSON("snapmap-plus"),
		"name": pinJSON("Snapmap+"),
		"uses": pinJSON([]string{"grid-resize"}),
	}
	orig := earlierTestMap(product, missing)
	mapPath := filepath.Join(data, "maps", "resized.json")
	writeF(t, mapPath, orig)
	writeF(t, filepath.Join(data, "rawmaps", "resized.json"), `{"~type":"idSnapMap","entities":[],"instances":[]}`)

	plan, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatalf("vanilla fallback with snapmap-plus row failed: %v", err)
	}
	if len(plan.VanillaMaps) != 1 || plan.BackupDir == "" {
		t.Fatalf("expected vanilla fallback with backup dir, got vanilla=%v backup=%q", plan.VanillaMaps, plan.BackupDir)
	}
	if err := plan.commit(); err != nil {
		t.Fatalf("commit: %v", err)
	}
	ui.finishCommand(nil)
	before, summary, ok := strings.Cut(output.String(), "Migration summary")
	backup := strings.Index(before, "Backing up originals")
	migration := strings.Index(before, "Migrating content")
	if !ok || backup < 0 || migration <= backup || strings.Count(before, "Migrating content") != 1 ||
		strings.Count(before[migration:], "MADE VANILLA") != 1 ||
		!strings.Contains(before[migration:], "Original mod files unavailable: alex.missing. Kept the stock content.") ||
		!strings.Contains(before[migration:], "SKIPPED") || strings.Contains(summary, "resized.json") ||
		!strings.HasSuffix(strings.Join(strings.Fields(summary), " "), "Total 0 1 1 0") {
		t.Fatal(output.String())
	}
	// Untouched pre-1.0 map is safely backed up before projection to vanilla.
	backedUp := filepath.Join(plan.BackupDir, "maps", "resized.json")
	if readF(t, backedUp) != orig {
		t.Fatalf("pre-1.0 original was not backed up cleanly at %s", backedUp)
	}
}

func TestLooseStringsAndEditorCatalogsRoundTripNoop(t *testing.T) {
	data := t.TempDir()
	modJSON := filepath.Join(data, "mods", "my-overrides", "mod.json")
	origMod := `{"name":"My Overrides","snapmap-plus":{"format":2,"salt":"` + earlierSalt("my-overrides") + `"}}`
	writeF(t, modJSON, origMod)
	writeF(t, filepath.Join(data, "strings", "en.json"), `{"#str_custom_hello":"Hello"}`)

	plan, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatalf("prepare: %v", err)
	}
	if err := plan.commit(); err != nil {
		t.Fatalf("commit failed on loose-strings round-trip: %v", err)
	}
	if readF(t, modJSON) != origMod {
		t.Fatalf("mod.json unexpectedly changed: %s", readF(t, modJSON))
	}
	if !isRegular(filepath.Join(data, "mods", "my-overrides", "editor", "strings.json")) {
		t.Fatal("loose strings were not migrated to editor/strings.json")
	}
}

func TestCrossDoomFolderInstallDoesNotStealBackups(t *testing.T) {
	r := newUpdateRig(t, "v1.0.0")
	doomA := r.doom
	doomB := filepath.Join(r.tmp, "DOOM-B")
	writeF(t, filepath.Join(doomB, "DOOMx64vk.exe"), readF(t, filepath.Join(doomA, "DOOMx64vk.exe")))
	writeF(t, filepath.Join(doomB, "DOOMx64.exe"), readF(t, filepath.Join(doomA, "DOOMx64.exe")))
	writeF(t, filepath.Join(doomA, currentProxy), "folder-A-third-party-proxy")
	writeF(t, filepath.Join(doomB, currentProxy), "folder-B-third-party-proxy")

	m := newMockGitHub(t)
	m.publish(goodRelease(t, "v1.0.0", true))

	if err := cmdInstall(flags{yes: true, doom: doomA}); err != nil {
		t.Fatalf("install A: %v", err)
	}
	if err := cmdInstall(flags{yes: true, doom: doomB}); err != nil {
		t.Fatalf("install B: %v", err)
	}
	if err := cmdUninstall(flags{yes: true}); err != nil {
		t.Fatalf("uninstall B: %v", err)
	}
	if got := readF(t, filepath.Join(doomB, currentProxy)); got != "folder-B-third-party-proxy" {
		t.Fatalf("uninstall B restored %q, want folder-B-third-party-proxy", got)
	}
}

func TestUninstallPreservesPre10BackupsAndRestoresLegacyInstallerBackup(t *testing.T) {
	r := newUpdateRig(t, "v1.0.0")
	m := newMockGitHub(t)
	m.publish(goodRelease(t, "v1.0.0", true))
	if err := cmdInstall(flags{yes: true, doom: r.doom}); err != nil {
		t.Fatalf("install: %v", err)
	}
	// Seed a legacy cache\installer\backup entry in install.json alongside a pre-1.0 backup.
	legacyBak := filepath.Join(installerCacheDir(r.data), "backup", legacyProxy)
	writeF(t, legacyBak, "legacy-controller-proxy")
	pre10 := filepath.Join(pre10BackupsDir(r.data), "20261206-100000", "maps", "keep.json")
	writeF(t, pre10, `{"keep":true}`)
	if err := updateStateAt(r.data, func(rec *installRecord) {
		rec.Backups = append(rec.Backups, backup{Rel: legacyProxy, Backup: legacyBak})
	}); err != nil {
		t.Fatal(err)
	}
	if err := cmdUninstall(flags{yes: true}); err != nil {
		t.Fatalf("uninstall: %v", err)
	}
	if readF(t, filepath.Join(r.doom, legacyProxy)) != "legacy-controller-proxy" {
		t.Fatal("uninstall did not restore legacy cache\\installer\\backup file")
	}
	if readF(t, pre10) != `{"keep":true}` {
		t.Fatal("uninstall removed pre-1.0 player backup")
	}
	if exists(installerCacheDir(r.data)) || exists(installerBackupsDir(r.data)) {
		t.Fatal("uninstall left empty installer cache or installer backups directory")
	}
}

func TestMigrateIncludesConfiguredRawmapDialogFoldersAndDroppedFolder(t *testing.T) {
	r := newUpdateRig(t, "v1.0.0-beta.25")
	if err := saveRecord(&installRecord{Version: "v1.0.0-beta.25", DoomPath: r.doom, DoomBuild: build2024}); err != nil {
		t.Fatal(err)
	}
	writeResourceIndex(t, r.doom,
		testResource{"md6Def", "zion/objects/props_set/doors/bc_door_a.md6", "m1", 2, 1, 1, 0},
	)
	if err := os.Rename(filepath.Join(r.doom, "base", "gameresources.pindex"), filepath.Join(r.doom, "base", "snap_gameresources.pindex")); err != nil {
		t.Fatal(err)
	}
	writeResourceIndex(t, r.doom,
		testResource{"entityDef", "designsystems/door_tech_double", "e1", 1, 1, 1, 0},
		testResource{"md6Def", "zion/objects/props_set/doors/bc_door_a.md6", "m1", 2, 1, 1, 0},
	)

	loadDir := t.TempDir()
	saveDir := t.TempDir()
	writeF(t, filepath.Join(r.data, "config.json"),
		`{"schema_version":1,"settings":{"dialogs.rawmap_load":`+string(pinJSON(loadDir))+`,"dialogs.rawmap_save":`+string(pinJSON(saveDir))+`}}`)

	doorsRow := `{\"id\":\"doors\",\"version\":\"0.0.0\",\"bundle\":\"` + strings.Repeat("3", 64) +
		`\",\"size\":240257,\"names\":[\"designsystems/door_tech_double\",\"zion/objects/props_set/doors/bc_door_a.md6\"]}`
	origExternal := `{"~type":"idSnapMap","version":111,"instances":[],"instanceEntities":{},` +
		`"entities":[{"entityDef":{"className":"idProp_Coop","inherit":"snapmaps/props/new/barrel01","state":{"edit":{"renderModelInfo":{"model":"zion/objects/props_set/doors/bc_door_a.md6"}}},"~type":"idDeclEntityDef"},"uniqueId":4675,"~type":"idSnapEntity"}],` +
		`"variables":{"allocCount":[0,0,0,0,1],"string":[{"info":{"name":"smpmod1.0.1","~type":"snapVarInfo_t"},"initialValue":"` + doorsRow + `"}]}}`
	extRawmap := filepath.Join(loadDir, "Awareness_rawmap.json")
	extDotRawmap := filepath.Join(saveDir, "Episode01.rawmap")
	unrelatedJSON := filepath.Join(loadDir, "tsconfig.json")
	unrelatedSubdirMap := filepath.Join(loadDir, "nested", "leave_alone.json")
	writeF(t, extRawmap, origExternal)
	writeF(t, extDotRawmap, `{"~type":"idSnapMap","entities":[],"instances":[],"snapmap-plus":{"format":1,"settings":{"bounds":"1;31000"}}}`)
	writeF(t, unrelatedJSON, "// comments allowed in unrelated external JSON\n{\"compilerOptions\":{}}")
	writeF(t, unrelatedSubdirMap, origExternal)

	if err := runCommand("migrate", []string{"--rawmaps", "--yes"}, false); err != nil {
		t.Fatalf("migrate --rawmaps with configured dialog folders: %v", err)
	}
	gotExternal := readF(t, extRawmap)
	if strings.Contains(gotExternal, "smpmod1.0.1") || !strings.Contains(gotExternal, "zion/objects/props_set/doors/bc_door_a.md6") {
		t.Fatalf("external smpmod1 campaign-door rawmap was not migrated cleanly: %s", gotExternal)
	}
	if !strings.Contains(readF(t, extDotRawmap), `"format":3`) {
		t.Fatalf("external .rawmap file was not migrated: %s", readF(t, extDotRawmap))
	}
	if readF(t, unrelatedJSON) != "// comments allowed in unrelated external JSON\n{\"compilerOptions\":{}}" {
		t.Fatal("unrelated external JSON was modified")
	}
	// Non-recursive dialog scan leaves nested subfolders untouched until explicitly migrated as a folder.
	if readF(t, unrelatedSubdirMap) != origExternal {
		t.Fatal("configured dialog folder scan unexpectedly recursed into nested subfolder")
	}

	// Explicit folder migration (e.g. drag-and-drop a rawmaps folder onto snapmap-plus.exe) migrates nested rawmaps too.
	if !isMigrationFile(filepath.Join(loadDir, "nested")) {
		t.Fatal("isMigrationFile rejected an existing rawmaps folder")
	}
	if err := runCommand("migrate", []string{filepath.Join(loadDir, "nested"), "--yes"}, false); err != nil {
		t.Fatalf("migrate explicit folder: %v", err)
	}
	if strings.Contains(readF(t, unrelatedSubdirMap), "smpmod1.0.1") || !strings.Contains(readF(t, unrelatedSubdirMap), "zion/objects/props_set/doors/bc_door_a.md6") {
		t.Fatalf("explicit folder migration did not convert nested rawmap: %s", readF(t, unrelatedSubdirMap))
	}
}
