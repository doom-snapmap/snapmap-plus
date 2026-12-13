package main

import (
	"archive/zip"
	"bytes"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
)

// A DOOM folder with both of DOOM's own catalogs: SnapMap's and the campaign's.
func prefabTestDoom(t *testing.T, snap, campaign []testResource) string {
	t.Helper()
	doom := t.TempDir()
	writeResourceIndex(t, doom, snap...)
	if err := os.Rename(filepath.Join(doom, "base", "gameresources.pindex"), filepath.Join(doom, "base", "snap_gameresources.pindex")); err != nil {
		t.Fatal(err)
	}
	writeResourceIndex(t, doom, campaign...)
	return doom
}

func prefabTestStockDoom(t *testing.T) string {
	return prefabTestDoom(t,
		[]testResource{
			{"entityDef", "snapmaps/doors/wc_large_door", "e1", 1, 1, 1, 0},
			{"md6Def", "zion/objects/props_set/doors/bc_door_a.md6", "m1", 2, 1, 1, 0},
		},
		[]testResource{
			{"md6Def", "zion/objects/props_set/doors/bc_door_a.md6", "m1", 2, 1, 1, 0},
			{"animWeb", "designsystems/bc_door_a", "a1", 3, 1, 1, 0},
			{"model", "models/mapobjects/prop/marquee/marquee.lwo", "l1", 4, 1, 1, 0},
			{"model", "models/mapobjects/empty.lwo", "l2", 5, 0, 0, 0},
		})
}

func prefabTestPins(t *testing.T, data, doom string) *earlierPins {
	t.Helper()
	p := tinyResolver(t, data, nil)
	p.doom = doom
	return p
}

type prefabTestBlock struct {
	Format      int             `json:"format"`
	Description *string         `json:"description"`
	Tags        []string        `json:"tags"`
	Mods        []earlierObject `json:"mods"`
}

func prefabTestRead(t *testing.T, body []byte) (prefabTestBlock, earlierObject) {
	t.Helper()
	var root earlierObject
	if err := json.Unmarshal(earlierJSONText(body), &root); err != nil {
		t.Fatalf("converted prefab is unreadable: %v\n%s", err, body)
	}
	if root[carrierKeyEarlier] != nil {
		t.Fatalf("the earlier block stayed: %s", body)
	}
	var block prefabTestBlock
	if err := json.Unmarshal(root[carrierKey], &block); err != nil || block.Format != carrierFormat || block.Description == nil || block.Tags == nil || block.Mods == nil {
		t.Fatalf("not a format 3 prefab block (%v): %s", err, root[carrierKey])
	}
	if documentEvidence(body, nil) {
		t.Fatalf("the converted prefab still reads as earlier content: %s", body)
	}
	return block, root
}

// The shape the engine writes: block comments outside strings, as Caliban's hand-edited prefabs keep them.
const prefabTestCommented = `{/*camera yaw*/
   "cameraYaw" : 88.5,/*entities*/
   "entities" : [
      {/*in editor display name*/
         "displayName" : "a /*not a comment*/ door",/*definition of the entity placed*/
         "entityDef" : {
            "className" : "idDoor",
            "inherit" : "snapmaps/doors/wc_large_door",
            "state" : {
               "edit" : {
                  "animWeb" : "designsystems/bc_door_a",
                  "renderModelInfo" : { "model" : "zion/objects/props_set/doors/bc_door_a.md6" }
               }
            }
         },
         "uniqueId" : 0,
         "~type" : "idSnapEntity"
      }
   ],
   "~type" : "idSnapEntityPrefab",
   "~version" : 0
BLOCK}
`

func TestPrefabAbsentModRowIsDroppedWhenDoomProvidesItsNames(t *testing.T) {
	doom := prefabTestStockDoom(t)
	block := `,"snapmapPlus":{"format":1,"description":"door set","tags":["doors","sp"],"mods":[{"id":"doors","version":"0.0.0","bundle":"` +
		strings.Repeat("1", 64) + `","size":240257,"names":["designsystems/bc_door_a","zion/objects/props_set/doors/bc_door_a.md6"]}]}`
	raw := []byte(strings.Replace(prefabTestCommented, "BLOCK", block, 1))
	p := prefabTestPins(t, t.TempDir(), doom)
	res, err := p.migrateDocument(raw, nil, "Prefabs")
	if err != nil {
		t.Fatalf("a prefab whose absent mod only carried DOOM's own files was refused: %v", err)
	}
	if !res.changed || res.vanilla || len(res.stockMods) != 1 || res.stockMods[0] != "doors" || len(res.missingMods) != 0 {
		t.Fatalf("outcome: changed=%v vanilla=%v stock=%v missing=%v", res.changed, res.vanilla, res.stockMods, res.missingMods)
	}
	got, _ := prefabTestRead(t, res.body)
	if len(got.Mods) != 0 || *got.Description != "door set" || len(got.Tags) != 2 || got.Tags[0] != "doors" {
		t.Fatalf("block: %+v", got)
	}
	// Everything before the block is the author's bytes: the comments and each name the entities spell.
	before := bytes.TrimRight(raw[:bytes.Index(raw, []byte(`,"snapmapPlus"`))], " \r\n")
	if !bytes.HasPrefix(res.body, before) {
		t.Fatalf("the prefab's own text changed:\n%s", res.body)
	}
	// A second pass has nothing to do.
	again, err := p.migrateDocument(res.body, nil, "Prefabs")
	if err != nil || again.changed {
		t.Fatalf("second pass: changed=%v err=%v", again.changed, err)
	}
}

func TestPrefabAbsentModRowStaysWithoutUnitsWhenItsContentWasItsOwn(t *testing.T) {
	doom := prefabTestStockDoom(t)
	rows := []earlierObject{
		// One name DOOM provides, one only the mod had, one whose campaign row is empty, one under its namespace.
		{"id": pinJSON("gone.mod"), "version": pinJSON("1.0.0"), "bundle": pinJSON(strings.Repeat("2", 64)), "size": pinJSON(900),
			"names": pinJSON([]string{"designsystems/bc_door_a", "props/custom_gate.md6", "models/mapobjects/empty.lwo"})},
		{"id": pinJSON("sp-swf"), "bundle": pinJSON(strings.Repeat("3", 64)), "size": pinJSON(0),
			"names": pinJSON([]string{"models/mapobjects/prop/marquee/marquee.lwo"})},
	}
	raw := pinJSON(map[string]any{
		"~type": "idSnapEntityPrefab",
		"entities": []any{
			vanillaTestEntity(0, "snapmaps/doors/wc_large_door", map[string]any{"renderModelInfo": map[string]any{"model": "props/custom_gate.md6"}}),
			vanillaTestEntity(1, "mods/gone.mod/gate", nil),
		},
		"snapmapPlus": map[string]any{"format": 1, "description": "", "tags": []string{}, "mods": rows},
	})
	p := prefabTestPins(t, t.TempDir(), doom)
	res, err := p.migrateDocument(raw, nil, "Prefabs")
	if err != nil {
		t.Fatalf("migrateDocument: %v", err)
	}
	if len(res.stockMods) != 1 || res.stockMods[0] != "sp-swf" || len(res.missingMods) != 1 || res.missingMods[0] != "gone.mod" {
		t.Fatalf("stock=%v missing=%v", res.stockMods, res.missingMods)
	}
	got, _ := prefabTestRead(t, res.body)
	if len(got.Mods) != 1 {
		t.Fatalf("rows: %s", res.body)
	}
	row := got.Mods[0]
	salt := earlierSalt("gone.mod")
	var unavailable []string
	if json.Unmarshal(row["unavailable"], &unavailable) != nil || pinString(row, "mod") != salt || pinString(row, "name") != "gone.mod" ||
		string(row["units"]) != "{}" || string(row["size"]) != "0" || row["id"] != nil || row["bundle"] != nil || row["names"] != nil {
		t.Fatalf("row: %s", pinJSON(row))
	}
	// The namespace is spelled as the prefab's entities now spell it.
	want := []string{"models/mapobjects/empty.lwo", "mods/" + salt + "/gate", "props/custom_gate.md6"}
	slices.Sort(unavailable)
	slices.Sort(want)
	if strings.Join(unavailable, "|") != strings.Join(want, "|") {
		t.Fatalf("unavailable = %v, want %v", unavailable, want)
	}
	// Nothing the prefab places is removed; the mod's namespace takes the salt its row now names.
	for _, kept := range []string{`"uniqueId":0`, `"uniqueId":1`, `"props/custom_gate.md6"`, `"mods/` + salt + `/gate"`} {
		if !bytes.Contains(res.body, []byte(kept)) {
			t.Fatalf("lost %s: %s", kept, res.body)
		}
	}
	if !p.partialRecovery {
		t.Fatal("a recovery without the original build was not marked partial")
	}
}

func TestPrefabRecoveryReadsFormat2RowsAndSidecarMetadata(t *testing.T) {
	doom := prefabTestStockDoom(t)
	salt := "kqzv0a1b"
	build := strings.Repeat("4", 64)
	// Format 2: a pinned "<salt>@<build>" row in the shape an unreleased build wrote.
	raw := pinJSON(map[string]any{
		"~type":    "idSnapEntityPrefab",
		"entities": []any{vanillaTestEntity(0, "snapmaps/doors/wc_large_door", nil)},
		"snapmap-plus": map[string]any{"format": 2, "description": "two", "tags": []string{"x"}, "mods": []any{
			map[string]any{"mod": salt + "@" + build, "name": "SP doors", "size": 12, "names": []string{"designsystems/bc_door_a"},
				"objects": map[string]string{"designsystems/bc_door_a": strings.Repeat("5", 64)}},
			map[string]any{"mod": "zzab12cd@" + build, "name": "Lost kit", "size": 12, "names": []string{"mods/zzab12cd/thing"},
				"whole": strings.Repeat("6", 64), "attached": true},
		}},
	})
	p := prefabTestPins(t, t.TempDir(), doom)
	res, err := p.migrateDocument(raw, nil, "Prefabs")
	if err != nil {
		t.Fatalf("format 2 prefab: %v", err)
	}
	got, _ := prefabTestRead(t, res.body)
	if len(got.Mods) != 1 || pinString(got.Mods[0], "mod") != "zzab12cd" || pinString(got.Mods[0], "name") != "Lost kit" ||
		string(got.Mods[0]["unavailable"]) != `["mods/zzab12cd/thing"]` || *got.Description != "two" {
		t.Fatalf("format 2 block: %s", res.body)
	}
	if len(res.stockMods) != 1 || res.stockMods[0] != "SP doors" || len(res.missingMods) != 1 || res.missingMods[0] != "Lost kit" {
		t.Fatalf("stock=%v missing=%v", res.stockMods, res.missingMods)
	}

	// The oldest form: a plain prefab beside a .meta.json that holds its description, tags and rows.
	plain := pinJSON(map[string]any{"~type": "idSnapEntityPrefab", "entities": []any{vanillaTestEntity(0, "snapmaps/doors/wc_large_door", nil)}})
	side := pinJSON(map[string]any{"desc": "from the sidecar", "tags": []string{"old"}, "mods": []any{
		map[string]any{"id": "doors", "bundle": strings.Repeat("7", 64), "names": []string{"designsystems/bc_door_a"}},
	}})
	res, err = p.migrateDocument(plain, side, "Prefabs")
	if err != nil {
		t.Fatalf("sidecar prefab: %v", err)
	}
	got, _ = prefabTestRead(t, res.body)
	if len(got.Mods) != 0 || *got.Description != "from the sidecar" || len(got.Tags) != 1 || got.Tags[0] != "old" {
		t.Fatalf("sidecar block: %s", res.body)
	}
}

func TestPrefabRecoveryKeepsAnAvailableModAndLeavesOutAStockOne(t *testing.T) {
	requireWindowsSlicer(t)
	data := t.TempDir()
	doom := prefabTestStockDoom(t)
	frozenTiny(t, data)
	raw := pinJSON(map[string]any{
		"~type":    "idSnapEntityPrefab",
		"entities": []any{vanillaTestEntity(0, "mods/alex.tiny/a", nil), vanillaTestEntity(1, "snapmaps/doors/wc_large_door", map[string]any{"animWeb": "designsystems/bc_door_a"})},
		"snapmapPlus": map[string]any{"format": 1, "description": "mixed", "tags": []string{}, "mods": []earlierObject{
			tinyPin("mods/alex.tiny/a"),
			{"id": pinJSON("doors"), "bundle": pinJSON(strings.Repeat("8", 64)), "names": pinJSON([]string{"designsystems/bc_door_a"})},
		}},
	})
	p := prefabTestPins(t, data, doom)
	res, err := p.migrateDocument(raw, nil, "Prefabs")
	if err != nil {
		t.Fatalf("migrateDocument: %v", err)
	}
	got, _ := prefabTestRead(t, res.body)
	if len(got.Mods) != 1 || pinString(got.Mods[0], "mod") != earlierSalt("alex.tiny") || got.Mods[0]["unavailable"] != nil {
		t.Fatalf("rows: %s", res.body)
	}
	units, err := rowUnits(got.Mods[0])
	if err != nil || len(units) == 0 {
		t.Fatalf("the available mod's row names no unit: %s", res.body)
	}
	if !bytes.Contains(res.body, []byte(`"mods/`+earlierSalt("alex.tiny")+`/a"`)) || len(res.stockMods) != 1 || len(res.missingMods) != 0 {
		t.Fatalf("stock=%v missing=%v body=%s", res.stockMods, res.missingMods, res.body)
	}
}

func TestPrefabRecoveryWaitsWhenDoomCatalogsCannotBeRead(t *testing.T) {
	raw := pinJSON(map[string]any{
		"~type":       "idSnapEntityPrefab",
		"entities":    []any{},
		"snapmapPlus": map[string]any{"format": 1, "mods": []any{map[string]any{"id": "doors", "bundle": strings.Repeat("9", 64), "names": []string{"designsystems/bc_door_a"}}}},
	})
	p := prefabTestPins(t, t.TempDir(), t.TempDir())
	_, err := p.migrateDocument(raw, nil, "Prefabs")
	var catalog prefabCatalogError
	var missing *missingEarlierPins
	if !errors.As(err, &catalog) || !errors.As(err, &missing) || !strings.Contains(err.Error(), "resource catalogs could not be read") {
		t.Fatalf("want the catalog reason over the missing build, got %v", err)
	}
	plan := &migrationPlan{needed: map[string]bool{}}
	if !plan.keepMissingPins("doors.json", err) || len(plan.Deferred) != 1 || !strings.Contains(plan.Deferred[0], "resource catalogs could not be read") ||
		!strings.Contains(plan.itemNotices()[0].Reason, "Original mod files unavailable: doors") {
		t.Fatalf("deferred=%v", plan.itemNotices())
	}
	// A row that names only its own namespace needs no catalog: DOOM has nothing there.
	own := pinJSON(map[string]any{
		"~type":       "idSnapEntityPrefab",
		"entities":    []any{},
		"snapmapPlus": map[string]any{"format": 1, "mods": []any{map[string]any{"id": "gone.mod", "bundle": strings.Repeat("9", 64), "names": []string{"mods/gone.mod/x"}}}},
	})
	res, err := p.migrateDocument(own, nil, "Prefabs")
	if err != nil || len(res.missingMods) != 1 {
		t.Fatalf("namespace-only row: %v %v", res.missingMods, err)
	}
}

func TestPrefabBoundToAPrototypePackageKeepsItsStockContentAndBlock(t *testing.T) {
	alias := "smp/" + strings.Repeat("a", 64)
	raw := pinJSON(map[string]any{
		"~type":   "idSnapMap",
		"version": 7,
		"variables": map[string]any{
			"allocCount": []int{0, 0, 0, 0, 2},
			"string": []any{
				vanillaTestVariable("smpbind.0.2.0123456789abcdef", "corrupt-truncated-binding"),
				vanillaTestVariable("author_var", "keep"),
			},
		},
		"instances":        []any{},
		"instanceEntities": vanillaTestTable([]int{}, []int{}),
		"entities": []any{
			vanillaTestEntity(10, alias, nil),
			vanillaTestEntity(11, "stock/base", map[string]any{"health": 50}),
		},
		"snapmapPlus": map[string]any{"format": 1, "description": "hall", "tags": []string{"rooms"}},
	})
	p := prefabTestPins(t, t.TempDir(), prefabTestStockDoom(t))
	res, err := p.migrateDocument(raw, nil, "Prefabs")
	if err != nil {
		t.Fatalf("prototype-bound module prefab: %v", err)
	}
	if !res.vanilla || !strings.Contains(res.vanillaReason, "binding") {
		t.Fatal("a prefab that lost a prototype package's content was not marked for the summary")
	}
	got, _ := prefabTestRead(t, res.body)
	if len(got.Mods) != 0 || *got.Description != "hall" || len(got.Tags) != 1 {
		t.Fatalf("block: %s", res.body)
	}
	for _, banned := range []string{"smpbind.", "smp/", `"uniqueId":10`} {
		if bytes.Contains(res.body, []byte(banned)) {
			t.Fatalf("%s stayed: %s", banned, res.body)
		}
	}
	if !bytes.Contains(res.body, []byte(`"stock/base"`)) || !bytes.Contains(res.body, []byte(`"author_var"`)) {
		t.Fatalf("lost stock content: %s", res.body)
	}
}

func TestPrefabLibraryMigrationConvertsEveryEarlierPrefabAndSaysWhatEachNeeds(t *testing.T) {
	data := t.TempDir()
	doom := prefabTestStockDoom(t)
	bundle := strings.Repeat("a", 64)
	stockBlock := `,"snapmapPlus":{"format":1,"description":"","tags":[],"mods":[{"id":"doors","bundle":"` + bundle + `","names":["designsystems/bc_door_a"]}]}`
	commented := strings.Replace(prefabTestCommented, "BLOCK", stockBlock, 1)
	// A hand-commented prefab with no block is not earlier content: it stays byte for byte and is not an error.
	plain := strings.Replace(prefabTestCommented, "BLOCK", "", 1)
	lost := string(pinJSON(map[string]any{
		"~type":       "idSnapEntityPrefab",
		"entities":    []any{vanillaTestEntity(0, "mods/kit.mod/crate", nil)},
		"snapmapPlus": map[string]any{"format": 1, "mods": []any{map[string]any{"id": "kit.mod", "bundle": bundle, "names": []string{"mods/kit.mod/crate"}}}},
	}))
	// A module prefab saved as a map with earlier rows and none of a prefab's marks: the folder says what it is.
	module := string(pinJSON(map[string]any{
		"~type": "idSnapMap", "version": 7, "instances": []any{}, "entities": []any{}, "instanceEntities": vanillaTestTable([]int{}, []int{}),
		"snapmap-plus": map[string]any{"format": 1, "mods": []any{map[string]any{"id": "doors", "bundle": bundle, "names": []string{"designsystems/bc_door_a"}}}},
	}))
	files := map[string]string{
		"Doors/door.json": commented, "TriggerDoor.json": plain, "Kits/crate.json": lost, "hall.json": module,
	}
	for name, body := range files {
		writeF(t, filepath.Join(data, "prefabs", filepath.FromSlash(name)), body)
	}
	plan, cleanup, err := preparePlayerMigrationWithScope(doom, data, "", migrationScope{Prefabs: true})
	defer cleanup()
	if err != nil {
		t.Fatal(err)
	}
	if len(plan.Deferred) != 0 || len(plan.Skipped) != 0 || plan.Prefabs != 3 {
		t.Fatalf("deferred=%v skipped=%v prefabs=%d", plan.Deferred, plan.Skipped, plan.Prefabs)
	}
	stock, missing := strings.Join(plan.PrefabStock, "|"), strings.Join(plan.PrefabMissing, "|")
	if len(plan.PrefabStock) != 2 || !strings.Contains(stock, "door.json (was doors)") || !strings.Contains(stock, "hall.json (was doors)") ||
		len(plan.PrefabMissing) != 1 || plan.PrefabMissing[0] != "crate.json (needs kit.mod)" {
		t.Fatalf("stock=%q missing=%q", stock, missing)
	}
	if err = plan.commit(); err != nil {
		t.Fatal(err)
	}
	if readF(t, filepath.Join(data, "prefabs", "TriggerDoor.json")) != plain {
		t.Fatal("a commented prefab with no earlier content was rewritten")
	}
	door := readF(t, filepath.Join(data, "prefabs", "Doors", "door.json"))
	if !strings.Contains(door, "/*camera yaw*/") || !strings.Contains(door, `"a /*not a comment*/ door"`) {
		t.Fatalf("comments were lost: %s", door)
	}
	for name := range files {
		if name == "TriggerDoor.json" {
			continue
		}
		prefabTestRead(t, []byte(readF(t, filepath.Join(data, "prefabs", filepath.FromSlash(name)))))
	}
	// Nothing is left for a second run, so no prefab can be sent back to the installer again.
	again, cleanupAgain, err := preparePlayerMigrationWithScope(doom, data, "", migrationScope{Prefabs: true})
	defer cleanupAgain()
	if err != nil || again.ready() || len(again.Deferred) != 0 {
		t.Fatalf("second run: ready=%v deferred=%v err=%v", again.ready(), again.Deferred, err)
	}
}

func TestPrefabSidecarPresenceAndBackup(t *testing.T) {
	for _, tc := range []struct{ name, side, desc string }{
		{"empty", "", ""}, {"object", "{}", ""}, {"null", "null", ""}, {"array", "[]", ""},
		{"malformed", `{"desc":"unfinished"`, ""}, {"unknown", `{"note":"unrelated third-party file"}`, ""},
		{"mixed", `{"tags":42,"description":{},"desc":"usable","mods":false}`, "usable"},
		{"valid", `{"desc":"old","tags":["tag"],"mods":[]}`, "old"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			data := t.TempDir()
			dir := filepath.Join(data, "prefabs")
			const body = `{"~type":"idSnapEntityPrefab","entities":[]}`
			file, side := filepath.Join(dir, "room.json"), filepath.Join(dir, "room.meta.json")
			writeF(t, file, body)
			writeF(t, side, tc.side)
			archive := filepath.Join(dir, "module.zip")
			original := zipFiles(t, map[string]string{"module.json": `{"~type":"idSnapMap","entities":[]}`, "module.meta.json": tc.side, "other.meta.json": "keep"})
			writeF(t, archive, string(original))
			plan, done, err := preparePlayerMigration("", data, "")
			defer done()
			if err != nil || plan.Prefabs != 2 || plan.BackupDir == "" {
				t.Fatalf("preflight: %+v, %v", plan, err)
			}
			if err = plan.commit(); err != nil {
				t.Fatal(err)
			}
			backup := filepath.Join(plan.BackupDir, "prefabs")
			if exists(side) || readF(t, filepath.Join(backup, "room.meta.json")) != tc.side ||
				readF(t, filepath.Join(backup, "room.json")) != body || readF(t, filepath.Join(backup, "module.zip")) != string(original) {
				t.Fatal("did not retire the sidecar with intact backups")
			}
			got, root := prefabTestRead(t, []byte(readF(t, file)))
			if *got.Description != tc.desc || len(got.Mods) != 0 || tc.name == "unknown" && !bytes.Contains(root[carrierKey], []byte(`"summary":`+tc.side)) {
				t.Fatalf("wrong metadata: %s", root[carrierKey])
			}
			if names := archiveNames(t, archive); !names["module.json"] || !names["other.meta.json"] || names["module.meta.json"] {
				t.Fatalf("wrong archive entries: %v", names)
			}
			again, cleanup, err := preparePlayerMigration("", data, "")
			defer cleanup()
			if err != nil || again.ready() || len(again.Skipped)+len(again.Deferred) != 0 {
				t.Fatalf("second migration: %+v, %v", again, err)
			}
		})
	}
}

func TestPrefabSidecarWithMixedEarlierFields(t *testing.T) {
	data := t.TempDir()
	file := filepath.Join(data, "prefabs", "mixed.json")
	side := filepath.Join(data, "prefabs", "mixed.meta.json")
	writeF(t, file, `{"~type":"idSnapEntityPrefab","entities":[]}`)
	writeF(t, side, `{"tags":["usable",false,null],"mods":[null,{"mod":"a1234567","name":"Door","size":0,"local":true,"names":["door"],"objects":{"door":"obsolete"},"whole":"obsolete"}]}`)
	if err := convertEarlierData("", data); err != nil {
		t.Fatal(err)
	}
	got, _ := prefabTestRead(t, []byte(readF(t, file)))
	if len(got.Mods) != 1 || string(got.Mods[0]["roots"]) != `["door"]` || len(got.Tags) != 1 || got.Tags[0] != "usable" || exists(side) {
		t.Fatalf("lost usable metadata or kept sidecar: %+v", got)
	}
}

func TestPrefabExportArchiveRecoversWithoutItsModFiles(t *testing.T) {
	data := t.TempDir()
	doom := prefabTestStockDoom(t)
	body := pinJSON(map[string]any{
		"~type":    "idSnapEntityPrefab",
		"entities": []any{vanillaTestEntity(0, "snapmaps/doors/wc_large_door", map[string]any{"animWeb": "designsystems/bc_door_a"})},
		"snapmapPlus": map[string]any{"format": 1, "description": "zipped", "mods": []any{
			map[string]any{"id": "doors", "bundle": strings.Repeat("b", 64), "names": []string{"designsystems/bc_door_a"}}}},
	})
	file := filepath.Join(t.TempDir(), "door.zip")
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	w, err := zw.Create("door.json")
	if err == nil {
		_, err = w.Write(body)
	}
	if err == nil {
		err = zw.Close()
	}
	if err != nil {
		t.Fatal(err)
	}
	writeF(t, file, buf.String())
	p := prefabTestPins(t, data, doom)
	var out bytes.Buffer
	res, err := p.rewriteArchive(file, "Prefabs", &out)
	if err != nil || !res.changed || len(res.stockMods) != 1 {
		t.Fatalf("rewriteArchive: changed=%v stock=%v err=%v", res.changed, res.stockMods, err)
	}
	zr, err := zip.NewReader(bytes.NewReader(out.Bytes()), int64(out.Len()))
	if err != nil || len(zr.File) != 1 {
		t.Fatalf("rewritten archive: %v", err)
	}
	converted, err := earlierEntry(zr.File[0])
	if err != nil {
		t.Fatal(err)
	}
	got, _ := prefabTestRead(t, converted)
	if len(got.Mods) != 0 || *got.Description != "zipped" {
		t.Fatalf("archive prefab: %s", converted)
	}
}
