package main

import (
	"archive/zip"
	"bytes"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func placedBetaDoc(typ, actor string) string {
	return string(pinJSON(map[string]any{"~type": typ, "entities": []any{map[string]any{"~type": "idSnapEntity", "displayName": "boss", "entityDef": map[string]any{"~type": "idDeclEntityDef", "targetType": "idDeclEntityDef", "inherit": actor, "className": "idAI2", "state": map[string]any{"edit": map[string]any{"spawnPosition": map[string]any{"x": 10}}}}}}}))
}

func TestUnembeddedEarlierPlacedEntity(t *testing.T) {
	requireWindowsSlicer(t)
	r := newUpdateRig(t, "dev")
	oneStockRequest(t, r.doom, "generated/decls/entitydef/stock/actor.decl")
	// The beta.19 old-boss fixture supplied a global decls/entitydef/boss.decl.
	src := filepath.Join(r.data, "overrides", "old-boss")
	writeF(t, filepath.Join(src, "package.json"), "{\"id\":\"old-boss\",\"name\":\"Older actor\"}")
	writeF(t, filepath.Join(src, "decls/entitydef/boss.decl"), "{ class = \"idAI2\"; edit = {} }")
	writeF(t, filepath.Join(src, "decls/entitydef/stock/actor.decl"), "{ class = \"idAI2\"; edit = {} }")
	writeF(t, filepath.Join(r.data, "overrides/generated/decls/entitydef/member/loose.decl"), "{ class = \"idAI2\"; edit = {} }")
	raw := filepath.Join(r.data, "rawmaps", "BetaBoss.json")
	body := placedBetaDoc("idSnapMap", "boss")
	writeF(t, raw, body)
	prefab := filepath.Join(r.data, "prefabs", "Loose.json")
	writeF(t, prefab, placedBetaDoc("idSnapEntityPrefab", "member/loose"))
	noChange := map[string]string{}
	stamp := time.Unix(1600100000, 0)
	for k, val := range map[string]string{"stock": placedBetaDoc("idSnapMap", "stock/actor"), "lookalike": placedBetaDoc("idSnapMap", "boss-extra"), "untyped": strings.ReplaceAll(body, "idSnapEntity", "customPlayerMetadata"), "current": strings.Replace(body, "{", "{\"snapmap-plus\":{\"format\":2,\"mods\":[]},", 1)} {
		f := filepath.Join(r.data, "rawmaps", k+".json")
		writeF(t, f, val)
		noChange[f] = val
		if err := os.Chtimes(f, stamp, stamp); err != nil {
			t.Fatal(err)
		}
	}
	root, err := nativeSaveRoot()
	if err != nil {
		t.Fatal(err)
	}
	slot := filepath.Join(root, "701", "SNAPMAPS00000000000000000321", "map.decl")
	original := slotBody(t, slot, body)
	writeF(t, slot+".verify", "unaltered")
	published := filepath.Join(os.Getenv("LOCALAPPDATA"), "id Software", "DOOM", "base", "doomsnapmaps", "published-maps", "Early.decl")
	writeF(t, published, body)
	earlyDrop := filepath.Join(t.TempDir(), "first-drop.json")
	writeF(t, earlyDrop, body)
	selection, clean, e := preparePlayerMigration(r.doom, r.data, earlyDrop)
	if e != nil {
		t.Fatal(e)
	}
	if e = selection.commit(); e != nil {
		t.Fatal(e)
	}
	clean()
	if !exists(filepath.Join(src, "decls/entitydef/boss.decl")) || exists(filepath.Join(r.data, "mods/old-boss")) || !strings.Contains(readF(t, earlyDrop), earlierSalt("old-boss")) {
		t.Fatal("first drop changed the library or missed the actor")
	}
	plan, done, err := preparePlayerMigration(r.doom, r.data, "")
	defer done()
	if err != nil {
		t.Fatal(err)
	}
	if err = plan.commit(); err != nil {
		t.Fatal(err)
	}
	check := func(text, kind, id, leaf string) {
		t.Helper()
		var doc earlierObject
		if err := json.Unmarshal([]byte(text), &doc); err != nil {
			t.Fatal(err)
		}
		var b struct {
			Format int
			Mods   []earlierObject
		}
		if err := json.Unmarshal(doc[kind], &b); err != nil || len(b.Mods) != 1 {
			t.Fatalf("unexpected member: %s", text)
		}
		var objects map[string]string
		r := b.Mods[0]
		if err := json.Unmarshal(r["units"], &objects); err != nil || !pinHash(objects["entities/"+leaf]) || len(objects) > 2 || len(objects) == 2 && !pinHash(objects["support"]) || pinString(r, "mod") != earlierSalt(id) || r["unavailable"] != nil || b.Format != 3 {
			t.Fatalf("unexpected pin: %s", pinJSON(r))
		}
		if !strings.Contains(text, "\"inherit\":\"mods/"+earlierSalt(id)+"/"+leaf+"\"") || !strings.Contains(text, "\"displayName\":\"boss\"") {
			t.Fatal(text)
		}
	}
	check(readF(t, raw), "snapmap-plus", "old-boss", "boss")
	check(readF(t, prefab), "snapmap-plus", "my-overrides", "member/loose")
	if text := readF(t, prefab); strings.Contains(text, "snapmapPlus") || !strings.Contains(text, `"description":`) || !strings.Contains(text, `"tags":`) {
		t.Fatalf("the prefab's member is not a prefab block: %s", text)
	}
	if text := readF(t, raw); strings.Contains(text, `"description":`) {
		t.Fatalf("a map's member got a prefab part: %s", text)
	}
	check(readF(t, filepath.Join(r.data, "rawmaps", "Updated saves", "Map 321.json")), "snapmap-plus", "old-boss", "boss")
	if exists(filepath.Join(r.data, "rawmaps", "Updated saves", "Early.json")) {
		t.Fatal("imported a published service-cache file")
	}
	if !bytes.Equal([]byte(readF(t, slot)), original) || readF(t, slot+".verify") != "unaltered" || readF(t, published) != body {
		t.Fatal("native source changed")
	}
	for f, v := range noChange {
		st, e := os.Stat(f)
		if e != nil || !st.ModTime().Equal(stamp) || readF(t, f) != v {
			t.Fatalf("unrelated file changed %s", f)
		}
	}
	if !exists(filepath.Join(r.data, "mods/old-boss/native/generated/decls/entitydef/stock/actor.decl")) {
		t.Fatal("genuine game shadow moved")
	}
	// A stale mapping cannot take a currently installed game name away from a vanilla placement.
	inv := filepath.Join(r.data, "cache/legacy-placements.json")
	originalInv := readF(t, inv)
	var cat struct {
		Format int
		Owners []earlierOwner
	}
	if err = json.Unmarshal([]byte(originalInv), &cat); err != nil {
		t.Fatal(err)
	}
	for i := range cat.Owners {
		if cat.Owners[i].Salt == earlierSalt("old-boss") {
			cat.Owners[i].Entities["stock/actor"] = "entities/boss"
		}
	}
	writeF(t, inv, string(pinJSON(cat)))
	vanilla := filepath.Join(t.TempDir(), "vanilla.json")
	writeF(t, vanilla, placedBetaDoc("idSnapMap", "stock/actor"))
	st, _ := os.Stat(vanilla)
	ctrl, finish, e := preparePlayerMigration(r.doom, r.data, vanilla)
	if e != nil || ctrl.ready() {
		t.Fatalf("stale mapping changed a stock placement: %v", e)
	}
	finish()
	end, _ := os.Stat(vanilla)
	if !end.ModTime().Equal(st.ModTime()) {
		t.Fatal("rewrote vanilla source")
	}
	writeF(t, inv, originalInv)
	for _, kind := range []string{"idSnapMap", "idSnapEntityPrefab"} {
		file := filepath.Join(t.TempDir(), "late.zip")
		writeF(t, file, string(zipFiles(t, map[string]string{"object.json": placedBetaDoc(kind, "boss")})))
		later, close, e := preparePlayerMigration(r.doom, r.data, file)
		if e != nil {
			t.Fatal(e)
		}
		if e = later.commit(); e != nil {
			t.Fatal(e)
		}
		close()
		z, e := zip.OpenReader(file)
		if e != nil {
			t.Fatal(e)
		}
		found := false
		content := 0
		for _, entry := range z.File {
			if entry.Name == "object.json" {
				v, e := earlierEntry(entry)
				if e != nil {
					t.Fatal(e)
				}
				check(string(v), "snapmap-plus", "old-boss", "boss")
				found = true
			}
			if strings.HasPrefix(entry.Name, "units/") || strings.HasPrefix(entry.Name, "files/") {
				content++
			}
		}
		z.Close()
		if !found || content < 2 {
			t.Fatalf("incomplete portable zip: %d", content)
		}
		again, stop, e := preparePlayerMigration(r.doom, r.data, file)
		if e != nil || again.ready() {
			t.Fatalf("second archive changed: %v", e)
		}
		stop()
	}
	later := filepath.Join(t.TempDir(), "late.json")
	writeF(t, later, body)
	again, close, e := preparePlayerMigration(r.doom, r.data, later)
	if e != nil {
		t.Fatal(e)
	}
	if e = again.commit(); e != nil {
		t.Fatal(e)
	}
	close()
	check(readF(t, later), "snapmap-plus", "old-boss", "boss")
	steady, stop, e := preparePlayerMigration(r.doom, r.data, "")
	if e != nil || steady.ready() {
		t.Fatalf("second pass has changes: %v %+v", e, steady)
	}
	stop()
}

func TestAmbiguousUnembeddedPlacementRetainsBothOwners(t *testing.T) {
	requireWindowsSlicer(t)
	r := newUpdateRig(t, "dev")
	oneStockRequest(t, r.doom, "generated/decls/entitydef/stock/actor.decl")
	writeF(t, filepath.Join(r.doom, "base/snap_gameresources.pindex"), readF(t, filepath.Join(r.doom, "base/gameresources.pindex")))
	for _, id := range []string{"owner-1", "owner-2"} {
		d := filepath.Join(r.data, "overrides", id)
		writeF(t, filepath.Join(d, "package.json"), "{\"name\":\"Old\"}")
		writeF(t, filepath.Join(d, "decls/entitydef/boss.decl"), "{ class = \"idAI2\"; edit = {} }")
	}
	goodOwner := filepath.Join(r.data, "overrides", "good-owner")
	writeF(t, filepath.Join(goodOwner, "package.json"), `{"id":"good-owner","name":"Good Owner"}`)
	writeF(t, filepath.Join(goodOwner, "decls/entitydef/good_actor.decl"), `{ class = "idAI2"; edit = {} }`)

	// A map with both a unique valid placement and an ambiguous placement migrates the valid owner and skips the ambiguous one.
	mixed := filepath.Join(r.data, "rawmaps", "mixed_boss.json")
	mixedBody := string(pinJSON(map[string]any{
		"~type": "idSnapMap",
		"entities": []any{
			map[string]any{"~type": "idSnapEntity", "uniqueId": 1, "entityDef": map[string]any{"~type": "idDeclEntityDef", "inherit": "good_actor"}},
			map[string]any{"~type": "idSnapEntity", "uniqueId": 2, "entityDef": map[string]any{"~type": "idDeclEntityDef", "inherit": "boss"}},
		},
	}))
	writeF(t, mixed, mixedBody)

	plan, done, err := preparePlayerMigration(r.doom, r.data, "")
	defer done()
	if err != nil {
		t.Fatalf("ambiguous placement aborted profile migration: %v", err)
	}
	if err = plan.commit(); err != nil {
		t.Fatalf("commit: %v", err)
	}
	gotMixed := readF(t, mixed)
	if !strings.Contains(gotMixed, `"inherit":"mods/`+earlierSalt("good-owner")+`/good_actor"`) {
		t.Fatalf("expected valid owner placement to migrate despite ambiguous sibling: %s", gotMixed)
	}
	if !strings.Contains(gotMixed, `"inherit":"boss"`) {
		t.Fatalf("expected ambiguous entity left untouched rather than crashing: %s", gotMixed)
	}
}

func TestReadPlacementsTolerantAndMergeExistingRow(t *testing.T) {
	requireWindowsSlicer(t)
	r := newUpdateRig(t, "dev")
	oneStockRequest(t, r.doom, "generated/decls/entitydef/stock/actor.decl")

	// 1. readPlacements returns empty inventory on corrupt JSON.
	invPath := filepath.Join(r.data, "cache", "legacy-placements.json")
	writeF(t, invPath, `{not json`)
	p0 := &migrationPlan{data: r.data}
	if inv, err := p0.readPlacements(); err != nil || len(inv.owners) != 0 {
		t.Fatalf("corrupt legacy-placements.json should return empty inventory: inv=%+v err=%v", inv, err)
	}

	// 2. readPlacements skips invalid owners/entities while keeping valid ones.
	validSalt := earlierSalt("valid-mod")
	writeF(t, invPath, string(pinJSON(map[string]any{
		"format": 1,
		"owners": []map[string]any{
			{"mod": "bad-salt!", "folder": "bad", "entities": map[string]string{"x": "entities/x"}},
			{"mod": validSalt, "folder": "valid-mod", "entities": map[string]string{
				"../escape": "entities/escape",
				"bad_ref":   "not_entities/x",
				"good_ent":  "entities/good_ent",
			}},
		},
	})))
	inv, err := p0.readPlacements()
	if err != nil {
		t.Fatalf("readPlacements with mixed invalid/valid entries: %v", err)
	}
	if inv.owners[validSalt] == nil || inv.owners[validSalt].Entities["good_ent"] != "entities/good_ent" || len(inv.owners[validSalt].Entities) != 1 {
		t.Fatalf("unexpected filtered inventory: %+v", inv.owners)
	}

	// 3. translatePlacements merges new units into an existing row with the same mod salt.
	modDir := filepath.Join(r.data, "mods", "valid-mod")
	writeF(t, filepath.Join(modDir, "mod.json"), fmt.Sprintf(`{"name":"Valid Mod","snapmap-plus":{"format":2,"salt":%q}}`, validSalt))
	writeF(t, filepath.Join(modDir, "entities", "first_ent.decl"), `entityDef entities/first_ent { inherit = "stock/actor"; }`)
	writeF(t, filepath.Join(modDir, "entities", "second_ent.decl"), `entityDef entities/second_ent { inherit = "stock/actor"; }`)

	pins := newEarlierPins(r.data, r.doom, nil)
	defer pins.close()
	pins.placements = &earlierPlacements{
		plan: &migrationPlan{data: r.data, work: t.TempDir()},
		owners: map[string]*earlierOwner{
			validSalt: {Salt: validSalt, Folder: "valid-mod", Entities: map[string]string{"second_ent": "entities/second_ent"}},
		},
		byName: map[string][]string{"second_ent": {validSalt}},
		staged: map[string]string{},
	}
	original := []byte(placedBetaDoc("idSnapMap", "second_ent"))
	existingHash := strings.Repeat("a", 64)
	outWithRow := pinJSON(map[string]any{
		"~type": "idSnapMap",
		"entities": []any{
			map[string]any{"~type": "idSnapEntity", "entityDef": map[string]any{"~type": "idDeclEntityDef", "inherit": "second_ent"}},
		},
		"snapmap-plus": map[string]any{
			"format": 3,
			"mods": []any{
				map[string]any{
					"mod":   validSalt,
					"name":  "Valid Mod",
					"size":  10,
					"units": map[string]string{"entities/first_ent": existingHash},
				},
			},
		},
	})
	merged, err := pins.translatePlacements(original, outWithRow)
	if err != nil {
		t.Fatalf("translatePlacements failed instead of merging existing salt row: %v", err)
	}
	var parsed struct {
		Block struct {
			Mods []earlierObject `json:"mods"`
		} `json:"snapmap-plus"`
	}
	if err := json.Unmarshal(merged, &parsed); err != nil || len(parsed.Block.Mods) != 1 {
		t.Fatalf("expected single merged mod row, got %s (%v)", merged, err)
	}
	units, err := rowUnits(parsed.Block.Mods[0])
	if err != nil || units["entities/first_ent"] != existingHash || !pinHash(units["entities/second_ent"]) {
		t.Fatalf("expected merged units containing both first_ent and second_ent, got %v (%v)", units, err)
	}
}

func TestMissingExactBuildMakesMapsVanilla(t *testing.T) {
	r := newUpdateRig(t, "dev")
	rows := []earlierObject{
		{"id": pinJSON("one.old"), "version": pinJSON("1"), "bundle": pinJSON(strings.Repeat("1", 64))},
		{"id": pinJSON("two.old"), "version": pinJSON("2"), "bundle": pinJSON(strings.Repeat("2", 64))},
	}
	var vars []map[string]any
	for i, row := range rows {
		vars = append(vars, map[string]any{"info": map[string]any{"~type": "snapVarInfo_t", "name": fmt.Sprintf("smpmod1.%d.2", i)}, "initialValue": string(pinJSON(row))})
	}
	missing := string(pinJSON(map[string]any{"~type": "idSnapMap", "variables": map[string]any{"string": vars}}))
	healthy := "{\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":1,\"settings\":{\"bounds\":\"1;90000\"}}}"
	stock := placedBetaDoc("idSnapMap", "ai/demon/baron_coop")
	root, err := nativeSaveRoot()
	if err != nil {
		t.Fatal(err)
	}
	for id, doc := range map[string]string{"aaa": missing, "bbb": healthy, "ccc": stock} {
		source := filepath.Join(root, "701", "SNAPMAPS00000000000000000"+id, "map.decl")
		slotBody(t, source, doc)
		writeF(t, source+".verify", "game verification")
	}
	raw := filepath.Join(r.data, "rawmaps", "Unavailable.json")
	writeF(t, raw, missing)
	archive := filepath.Join(r.data, "rawmaps", "Unavailable.zip")
	migrationZip(t, archive, missing)
	neighbor := filepath.Join(r.data, "rawmaps", "Neighbor.json")
	writeF(t, neighbor, healthy)
	before := map[string]string{}
	times := map[string]time.Time{}
	slot := filepath.Join(root, "701", "SNAPMAPS00000000000000000aaa")
	for _, f := range []string{filepath.Join(slot, "map.decl"), filepath.Join(slot, "map.decl.verify"), filepath.Join(root, "701", "SNAPMAPS00000000000000000ccc", "map.decl")} {
		before[f] = readF(t, f)
		st, _ := os.Stat(f)
		times[f] = st.ModTime()
	}
	plan, done, err := preparePlayerMigration(r.doom, r.data, "")
	defer done()
	if err != nil {
		t.Fatal(err)
	}
	if len(plan.Deferred) != 0 || len(plan.VanillaMaps) != 3 || plan.Maps != 5 {
		t.Fatalf("wrong summary: %v vanilla, %d maps, %v skipped", plan.VanillaMaps, plan.Maps, plan.Deferred)
	}
	if readF(t, raw) != missing || exists(filepath.Join(r.data, "rawmaps", "Updated saves")) {
		t.Fatal("preview changed player data")
	}
	if err = plan.commit(); err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(readF(t, neighbor), "\"format\":3") || !exists(filepath.Join(r.data, "rawmaps", "Updated saves", "Map bbb.json")) {
		t.Fatal("healthy neighbors blocked")
	}
	for f, old := range before {
		st, e := os.Stat(f)
		if e != nil || !st.ModTime().Equal(times[f]) || readF(t, f) != old {
			t.Fatalf("mutated %s", f)
		}
	}
	dir := filepath.Join(r.data, "rawmaps", "Updated saves")
	if !exists(filepath.Join(dir, "Map aaa.json")) || exists(filepath.Join(dir, "Map ccc.json")) || strings.Contains(readF(t, raw), "smpmod1.") {
		t.Fatal("wrong disposition for vanilla and modded maps")
	}
	names := archiveNames(t, archive)
	if len(names) != 2 || !names["Room.json"] || !names["thumbnail.txt"] {
		t.Fatalf("wrong vanilla archive: %v", names)
	}
	source := journalHash([]byte(missing))
	if found, err := plan.knownVanillaSlot(slot, source); err != nil || !found {
		t.Fatalf("native slot not recognized: %v", err)
	}
	if err := os.RemoveAll(filepath.Join(r.data, "cache")); err != nil {
		t.Fatal(err)
	}
	repeat, finish, err := preparePlayerMigration(r.doom, r.data, "")
	defer finish()
	if err != nil || repeat.Maps != 0 || len(repeat.VanillaMaps) != 0 {
		t.Fatalf("cache reset requeued maps: %v, %v", repeat, err)
	}
	otherAccount := filepath.Join(root, "702", filepath.Base(slot))
	for _, other := range [][2]string{{slot, journalHash([]byte(healthy))}, {otherAccount, source}} {
		if ok, err := plan.knownVanillaSlot(other[0], other[1]); err != nil || ok {
			t.Fatalf("conversion matched a different native source: %v", err)
		}
	}
	converted := filepath.Join(dir, "Map aaa.json")
	writeF(t, converted, stock)
	if ok, err := plan.knownVanillaSlot(slot, source); err != nil || ok {
		t.Fatalf("accepted an edited conversion: %v", err)
	}
	repair, finishRepair, err := preparePlayerMigration(r.doom, r.data, "")
	defer finishRepair()
	if err != nil || len(repair.VanillaMaps) != 1 {
		t.Fatalf("repair plan: %v, %v", repair, err)
	}
	if err = repair.commit(); err != nil || readF(t, converted) != stock || !exists(filepath.Join(dir, "Map aaa (2).json")) {
		t.Fatalf("edited export was not preserved during repair: %v", err)
	}
	for _, name := range []string{"Selected.json", "Selected.zip"} {
		f := filepath.Join(t.TempDir(), name)
		if filepath.Ext(name) == ".zip" {
			writeF(t, f, string(zipFiles(t, map[string]string{"old.json": missing})))
		} else {
			writeF(t, f, missing)
		}
		if err := convertEarlierExport(r.data, f); err != nil {
			t.Fatal(err)
		}
		one, close, err := preparePlayerMigration(r.doom, r.data, f)
		close()
		if err != nil || one.ready() {
			t.Fatalf("explicit export did not finish on the first pass: %s: %v", name, err)
		}
	}
}
