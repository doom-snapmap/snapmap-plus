package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"path/filepath"
	"reflect"
	"strings"
	"testing"
)

func vanillaTestPins(t *testing.T, providers ...testResource) *earlierPins {
	t.Helper()
	return newEarlierPins("", prefabTestDoom(t, providers, nil), nil)
}

func TestMapRecoveryKeepsTypedCampaignPlacements(t *testing.T) {
	doom := prefabTestDoom(t,
		[]testResource{{"material", "campaign/door", "a", 1, 1, 1, 0}},
		[]testResource{
			{"entityDef", "CAMPAIGN/door", "b", 2, 1, 1, 0},
			{"animWeb", "campaign/web", "c", 3, 1, 1, 0},
			{"material", "campaign/wrong", "d", 4, 1, 1, 0},
			{"model", "campaign/empty", "e", 5, 0, 0, 0},
		})
	pins := newEarlierPins(t.TempDir(), doom, nil)
	defer pins.close()
	row := vanillaTestRow("lost", "campaign/door", "campaign/web", "campaign/wrong", "campaign/empty")
	doc := pinJSON(map[string]any{"~type": "idSnapMap",
		"entities": []any{
			vanillaTestEntity(1, "campaign/door", map[string]any{"animWeb": "campaign/web", "renderModel": "campaign/empty"}),
			vanillaTestEntity(2, "campaign/wrong", nil),
		},
		carrierKey: map[string]any{"format": 1, "mods": []any{row}},
	})
	check := func(out []byte, err error) {
		t.Helper()
		if err != nil || !bytes.Contains(out, []byte(`"inherit":"campaign/door"`)) ||
			!bytes.Contains(out, []byte(`"animWeb":"campaign/web"`)) ||
			bytes.Contains(out, []byte(`"inherit":"campaign/wrong"`)) || bytes.Contains(out, []byte(`"renderModel"`)) {
			t.Fatalf("wrong stock projection: %s (%v)", out, err)
		}
	}
	result, err := pins.migrateDocument(doc, nil, "Maps")
	check(result.body, err)
	if !result.changed || bytes.Contains(result.body, []byte(carrierKey)) {
		t.Fatalf("lost mod row survived: %s", result.body)
	}
	var lost earlierObject
	if err = json.Unmarshal(pinJSON(row), &lost); err != nil {
		t.Fatal(err)
	}
	check(stripUnavailableFromMap(doc, []earlierObject{lost}, nil, nil, nil, pins))

	// All three library entry points use the same projection.
	data := t.TempDir()
	files := []string{"rawmap.json", "maps/room.json", "rawmaps/room.json"}
	for _, name := range files {
		writeF(t, filepath.Join(data, name), string(doc))
	}
	if err = convertEarlierData(doom, data); err != nil {
		t.Fatal(err)
	}
	files[0] = "rawmaps/rawmap.json"
	for _, name := range files {
		check([]byte(readF(t, filepath.Join(data, name))), nil)
	}
}

func vanillaTestEntity(id int, parent string, edit any) any {
	return map[string]any{"~type": "idSnapEntity", "uniqueId": id, "entityDef": map[string]any{"~type": "idDeclEntityDef", "inherit": parent, "state": map[string]any{"edit": edit}}}
}
func vanillaTestTable(offsets, values []int) any {
	return map[string]any{"~type": "idIndexMultimap", "keyValues": offsets, "values": values}
}
func vanillaTestRow(id string, names ...string) any {
	return map[string]any{"id": id, "bundle": strings.Repeat("a", 64), "names": names}
}
func vanillaTestVariable(n, v string) any {
	return map[string]any{"info": map[string]any{"~type": "snapVarInfo_t", "name": n}, "initialValue": v}
}
func TestVanillaProjectionUsesTypedSnapMapProvidersAndRebuildsNativeGraph(t *testing.T) {
	const room = "maps/modules/smpgrid/v1/m/10000_20000_10000.decl"
	stock := vanillaTestPins(t, testResource{"entityDef", "stock/override", "x", 1, 1, 1, 0}, testResource{"material", "stock/glow", "glow", 2, 1, 1, 0}, testResource{"md6Def", "stock/door.md6", "x2", 3, 1, 1, 0}, testResource{"material", "fake/entity", "m", 4, 1, 1, 0})
	old := vanillaTestRow("old", "stock/override", "fake/entity", "other/mod", "campaign/old.lwo", "stock/glow", "stock/door.md6", "default", room)
	edit := map[string]any{"renderModelInfo": map[string]any{"model": "campaign/old.lwo", "color": 1}, "customMaterial": "stock/glow", "text": "default", "caption": "fake/entity"}
	rows := []any{
		vanillaTestEntity(0, "stock/override", edit), vanillaTestEntity(1, "fake/entity", nil),
		vanillaTestEntity(2, "snapmaps/unknown", map[string]any{"renderModelInfo": map[string]any{"model": "stock/door.md6"}}),
		vanillaTestEntity(3, "mods/other123/old", nil),
	}
	const st = 4 << 24
	const settings = "smp.bounds.v1"
	root := map[string]any{"~type": "idSnapMap", "instances": []any{map[string]any{"moduleName": room}}, "entities": rows,
		"instanceEntities": vanillaTestTable([]int{0, 3, 4}, []int{0, 1, 2, 3}),
		"references":       map[string]any{"entityEntRefs": vanillaTestTable([]int{0, 2, 3, 4, 4}, []int{1, 2, 2, 3}), "entityVarRefs": vanillaTestTable([]int{0, 3, 4, 5, 5}, []int{st | 2, 1, st | 0, 0, st | 1})},
		"targets":          map[string]any{"connections": []int{-1, 1, 2, -2, 0, -3, 3, 0}, "entitySources": vanillaTestTable([]int{}, []int{}), "entityTargets": vanillaTestTable([]int{}, []int{})},
		"doorsAndCaps":     map[string]any{"portalDoors": []int{0, 1}, "portalFrames": []int{3, -1}},
		"snapmap-plus":     map[string]any{"format": 1, "mods": []any{old, map[string]any{"mod": "other123@" + strings.Repeat("b", 64), "names": []string{"mods/other123/old"}}}},
		"variables":        map[string]any{"allocCount": []int{4, 2, 0, 0, 3}, "string": []any{vanillaTestVariable(settings, "1;32000"), vanillaTestVariable("smp.bounds.v1", "A real authored string"), vanillaTestVariable("my_variable", "mods/other123/old")}}}
	plan := func(root any) earlierObject {
		t.Helper()
		out, e := projectVanillaMap(pinJSON(root), stock)
		if e != nil {
			t.Fatal(e)
		}
		var obj earlierObject
		if e = json.Unmarshal(out, &obj); e != nil {
			t.Fatal(e)
		}
		return obj
	}
	got := plan(root)
	if got["snapmap-plus"] != nil || !bytes.Equal(got["instances"], pinJSON(root["instances"])) {
		t.Fatal("metadata or room layout")
	}
	check := func(field string, expected any) {
		t.Helper()
		var a, b any
		if json.Unmarshal(got[field], &a) != nil || json.Unmarshal(pinJSON(expected), &b) != nil || !reflect.DeepEqual(a, b) {
			t.Fatalf("%s: actual %s; expected %s", field, got[field], pinJSON(expected))
		}
	}
	delete(edit["renderModelInfo"].(map[string]any), "model")
	check("entities", []any{rows[0], rows[2]})
	check("instanceEntities", vanillaTestTable([]int{0, 2, 2}, []int{0, 2}))
	check("references", map[string]any{"entityEntRefs": vanillaTestTable([]int{0, 2, 2, 3, 3}, []int{-1, 2, -1}), "entityVarRefs": vanillaTestTable([]int{0, 3, 3, 4, 4}, []int{st | 1, 1, st | 0xffffff, st | 0})})
	check("targets", map[string]any{"connections": []int{-1, 2, -3, 0}, "entitySources": vanillaTestTable([]int{}, []int{}), "entityTargets": vanillaTestTable([]int{}, []int{})})
	check("doorsAndCaps", map[string]any{"portalDoors": []int{0, -1}, "portalFrames": []int{-1, -1}})
	check("variables", map[string]any{"allocCount": []int{4, 2, 0, 0, 2}, "string": []any{vanillaTestVariable(settings, "A real authored string"), vanillaTestVariable("my_variable", "mods/other123/old")}})
}

func TestVanillaProjectionRefusesMalformedGraphAndUnknownMap(t *testing.T) {
	pins := vanillaTestPins(t)
	entity := vanillaTestEntity(1, "mods/missing123/boss", nil)
	stock := vanillaTestEntity(2, "snapmaps/unknown", nil)
	original := map[string]any{"~type": "idSnapMap", "entities": []any{entity, stock}, "snapmap-plus": map[string]any{"format": 1, "mods": []any{vanillaTestRow("missing123")}}}
	for k, v := range map[string]any{"instanceEntities": vanillaTestTable([]int{0, 2}, []int{}), "targets": map[string]any{"connections": []int{9}}, "references": map[string]any{"entityEntRefs": vanillaTestTable([]int{0, 2, 1}, []int{1})}, "~type": "idSnapEntityPrefab", "snapmap-plus": map[string]any{"format": 9, "mods": []any{vanillaTestRow("missing123")}}} {
		t.Run(k, func(t *testing.T) {
			old := original[k]
			original[k] = v
			defer func() {
				if old == nil {
					delete(original, k)
				} else {
					original[k] = old
				}
			}()
			raw := pinJSON(original)
			copy := bytes.Clone(raw)
			out, err := projectVanillaMap(raw, pins)
			if err == nil || out != nil || !bytes.Equal(raw, copy) {
				t.Fatal("projected invalid map", err)
			}
		})
	}
	dup := map[string]any{"~type": "idSnapMap", "entities": []any{entity, entity, stock}, "snapmap-plus": map[string]any{"format": 1, "mods": []any{vanillaTestRow("missing123")}}}
	if out, err := projectVanillaMap(pinJSON(dup), pins); err != nil || bytes.Contains(out, []byte("mods/missing123/boss")) || !bytes.Contains(out, []byte("snapmaps/unknown")) {
		t.Fatalf("duplicate entity ID did not recover cleanly: err=%v out=%s", err, out)
	}
	raw := []byte(`{"~type":"idSnapMap","variables":{"string":[{"info":{"~type":"snapVarInfo_t","name":"smpmod1.0.1"},"initialValue":"user value"}]}}`)
	if out, err := projectVanillaMap(raw, pins); err == nil || out != nil {
		t.Fatal("ordinary authored variable was classified")
	}
}

func TestVanillaProjectionDropsOnlyOwnedRoomAndPortalGroups(t *testing.T) {
	pins := vanillaTestPins(t)
	group := func(n string) any { return map[string]any{"moduleName": n} }
	root := map[string]any{"~type": "idSnapMap", "snapmap-plus": map[string]any{"format": 1, "mods": []any{vanillaTestRow("old")}},
		"instances":        []any{group("maps/modules/stock/room.decl"), group("maps/modules/mods/old/test.decl")},
		"entities":         []any{vanillaTestEntity(3, "stock/door", nil), vanillaTestEntity(7, "stock/door", nil), vanillaTestEntity(8, "stock/global", nil)},
		"instanceEntities": vanillaTestTable([]int{0, 1, 2, 3}, []int{3, 7, 8}), "doorsAndCaps": map[string]any{"portalDoors": []int{3, 7}, "portalFrames": []int{-1, -1}}}
	out, err := projectVanillaMap(pinJSON(root), pins)
	if err != nil {
		t.Fatal(err)
	}
	var doc struct {
		Instances        []any
		Entities         []struct{ UniqueID int }
		InstanceEntities struct{ KeyValues, Values []int }
		DoorsAndCaps     struct{ PortalDoors, PortalFrames []int }
	}
	if e := json.Unmarshal(out, &doc); e != nil {
		t.Fatal(e)
	}
	if len(doc.Instances) != 1 || len(doc.Entities) != 2 || doc.Entities[1].UniqueID != 8 || !reflect.DeepEqual(doc.InstanceEntities.KeyValues, []int{0, 1, 2}) || !reflect.DeepEqual(doc.InstanceEntities.Values, []int{3, 8}) || !reflect.DeepEqual(doc.DoorsAndCaps.PortalDoors, []int{3}) {
		t.Fatalf("ambiguous module/portal splice: %s", out)
	}
	root["instances"] = []any{group("maps/modules/mods/old/test.decl")}
	if out, e := projectVanillaMap(pinJSON(root), pins); e == nil || out != nil || !strings.Contains(e.Error(), "no surviving room") {
		t.Fatal("invented a missing author room", e)
	}
	root["instances"] = []any{group("maps/modules/stock/room.decl"), group("maps/modules/mods/old/test.decl")}
	root["doorsAndCaps"] = map[string]any{"portalDoors": []int{-1, 7}, "portalFrames": []int{-1, -1}}
	out, e := projectVanillaMap(pinJSON(root), pins)
	if e != nil {
		t.Fatalf("failed on open -1 portal: %v", e)
	}
	var openDoc struct {
		DoorsAndCaps struct{ PortalDoors, PortalFrames []int }
	}
	if e := json.Unmarshal(out, &openDoc); e != nil {
		t.Fatal(e)
	}
	if !reflect.DeepEqual(openDoc.DoorsAndCaps.PortalDoors, []int{-1}) || !reflect.DeepEqual(openDoc.DoorsAndCaps.PortalFrames, []int{-1}) {
		t.Fatalf("unexpected open portal result: %+v", openDoc.DoorsAndCaps)
	}
}

func TestVanillaProjectionRestoresOnlyBoundStockPlacementAndRealStockAsset(t *testing.T) {
	pins := vanillaTestPins(t, testResource{"entityDef", "shared/barrel", "x", 1, 1, 1, 0}, testResource{"weapon", "player/pistol", "w", 2, 1, 1, 0})
	b := bytes.NewBufferString("SMPBIND\x02")
	number := func(v int) { _ = binary.Write(b, binary.LittleEndian, uint32(v)) }
	word := func(s string) { number(len(s)); b.WriteString(s) }
	number(1)
	number(2)
	number(1)
	b.Write(make([]byte, 32))
	word("")
	barrelAlias := "smp/" + strings.Repeat("a", 64)
	weaponAlias := "smp/" + strings.Repeat("b", 64)
	number(2)
	for _, v := range [][3]string{{"entitydef", "shared/barrel", barrelAlias}, {"weapon", "player/pistol", weaponAlias}} {
		for _, w := range v {
			word(w)
		}
		number(1)
		number(0)
	}
	number(2)
	for i, ref := range []string{"/k:entityDef/k:inherit", "/k:entityDef/k:state/k:edit/k:inventoryItemDecl"} {
		number(1)
		word("entity/0")
		word(ref)
		number(i)
		number(1)
		number(0)
		word(strings.Repeat("1", 64))
	}
	hash := sha256.Sum256(b.Bytes())
	v := vanillaTestVariable("smpbind.0.1."+hex.EncodeToString(hash[:8]), base64.StdEncoding.EncodeToString(b.Bytes()))
	root := map[string]any{"~type": "idSnapMap", "variables": map[string]any{"string": []any{v}}, "entities": []any{vanillaTestEntity(12, barrelAlias, map[string]string{"inventoryItemDecl": weaponAlias})}}
	raw := pinJSON(root)
	out, e := projectVanillaMap(raw, pins)
	if e != nil {
		t.Fatal(e)
	}
	if !bytes.Contains(out, []byte(`"inherit":"shared/barrel"`)) || !bytes.Contains(out, []byte(`"inventoryItemDecl":"player/pistol"`)) || bytes.Contains(out, []byte("smp/")) || bytes.Contains(out, []byte("smpbind.")) {
		t.Fatalf("wrong binding restoration: %s", out)
	}
	root["entities"] = []any{vanillaTestEntity(99, "smp/"+strings.Repeat("c", 64), nil), vanillaTestEntity(12, barrelAlias, map[string]string{"inventoryItemDecl": weaponAlias})}
	out, e = projectVanillaMap(pinJSON(root), pins)
	if e != nil {
		t.Fatalf("failed on shifted prototype site index: %v", e)
	}
	if !bytes.Contains(out, []byte(`"inherit":"shared/barrel"`)) || !bytes.Contains(out, []byte(`"inventoryItemDecl":"player/pistol"`)) || bytes.Contains(out, []byte("smp/")) || bytes.Contains(out, []byte("smpbind.")) || bytes.Contains(out, []byte(`"uniqueId":99`)) {
		t.Fatalf("wrong shifted binding recovery: %s", out)
	}
}

func TestVanillaProjectionPreservesNativeCommentAndAuthoredVariableBytes(t *testing.T) {
	raw := []byte("{\n// map metadata\n" + `"~type":"idSnapMap","version":12,"snapmap-plus":{"format":1,"mods":[{"mod":"abcd1234@` + strings.Repeat("a", 64) + `","names":[]}]},"entities":[],"variables":{"string":[` + "\n" + `{"info":{"~type":"snapVarInfo_t","name":"smpmod1.my_story"},"initialValue":"mods/abcd1234/keep"}` + `]},"keep":` + "/* intact */" + `1.234500e+00}`)
	raw = append([]byte{0xef, 0xbb, 0xbf}, raw...)
	out, e := projectVanillaMap(raw, nil)
	if e != nil {
		t.Fatal(e)
	}
	for _, s := range []string{"// map metadata", "/* intact */", "1.234500e+00", "mods/abcd1234/keep", "smpmod1.my_story"} {
		if !bytes.Contains(out, []byte(s)) {
			t.Fatalf("lost %q in %s", s, out)
		}
	}
	if !bytes.Equal(out[:3], raw[:3]) || bytes.Contains(out, []byte("snapmap-plus")) {
		t.Fatal("incorrect carrier removal")
	}
}

func TestVanillaProjectionChecksStructuredAssetArraysAndNativeIcon(t *testing.T) {
	pins := vanillaTestPins(t)
	e := vanillaTestEntity(8, "stock/speaker", map[string]any{"steps": []any{map[string]any{"soundShader": "sounds/custom/loop", "volume": 72}}}).(map[string]any)
	e["customIcon"] = map[string]any{"~type": "|pointer", "targetType": "idDeclSnapCustomIcon", "value": "icons/old/logo"}
	root := map[string]any{"~type": "idSnapMap", "snapmap-plus": map[string]any{"format": 1, "mods": []any{vanillaTestRow("old", "sounds/custom/loop", "icons/old/logo")}}, "entities": []any{e}}
	out, err := projectVanillaMap(pinJSON(root), pins)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Contains(out, []byte(`"value":null`)) || bytes.Contains(out, []byte("sounds/custom/loop")) || !bytes.Contains(out, []byte(`"volume":72`)) {
		t.Fatalf("left part of an unavailable array or icon: %s", out)
	}
	e["entityDef"] = map[string]any{"~type": "idDeclEntityDef", "inherit": "stock/base", "state": map[string]any{"edit": map[string]any{"skins": []string{"mods/old/unknown"}, "health": 80}}}
	out, err = projectVanillaMap(pinJSON(root), pins)
	if err != nil {
		t.Fatalf("failed on typed string array in state.edit: %v", err)
	}
	if bytes.Contains(out, []byte("mods/old/unknown")) || bytes.Contains(out, []byte(`"skins"`)) || !bytes.Contains(out, []byte(`"health":80`)) || !bytes.Contains(out, []byte(`"stock/base"`)) {
		t.Fatalf("unexpected typed array strip: %s", out)
	}
}

func TestProjectVanillaMapInventoryAndEditDeclOverrides(t *testing.T) {
	pins := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/action/player/give_weapon", "e1", 1, 1, 1, 0},
		testResource{"entityDef", "snapmaps/action/player/take_weapon", "e2", 2, 1, 1, 0},
		testResource{"weapon", "weapon/zion/player/sp/shotgun", "w1", 3, 1, 1, 0},
		testResource{"throwable", "throwable/zion/player/coop/health_dispenser", "t1", 4, 1, 1, 0},
		testResource{"env", "snapmap/snap_dark", "env1", 5, 1, 1, 0},
	)
	giveStock := map[string]any{
		"~type": "idSnapEntity", "uniqueId": 10,
		"entityDef": map[string]any{
			"~type": "idDeclEntityDef", "inherit": "snapmaps/action/player/give_weapon",
			"state": map[string]any{"edit": map[string]any{
				"inventoryItemDecl": "weapon/zion/player/sp/shotgun",
				"newEnvironment":    "snapmap/snap_dark",
			}},
		},
	}
	takeCustom := map[string]any{
		"~type": "idSnapEntity", "uniqueId": 11,
		"entityDef": map[string]any{
			"~type": "idDeclEntityDef", "inherit": "snapmaps/action/player/take_weapon",
			"state": map[string]any{"edit": map[string]any{
				"inventoryItemDecl": "weapon/custom/missing_gun",
				"pickupParticle":    "particles/custom/missing_fx",
				"renderModelToUse":  "models/custom/missing.lwo",
				"actionDelay":       map[string]any{"constantValue": 2.5},
			}},
		},
	}
	root := map[string]any{
		"~type": "idSnapMap",
		"snapmap-plus": map[string]any{"format": 1, "mods": []any{
			vanillaTestRow("sp-weapon-decls", "weapon/zion/player/sp/shotgun", "weapon/custom/missing_gun", "particles/custom/missing_fx", "models/custom/missing.lwo", "snapmap/snap_dark"),
		}},
		"entities": []any{giveStock, takeCustom},
	}
	out, err := projectVanillaMap(pinJSON(root), pins)
	if err != nil {
		t.Fatalf("projectVanillaMap: %v", err)
	}
	if !bytes.Contains(out, []byte(`"weapon/zion/player/sp/shotgun"`)) || !bytes.Contains(out, []byte(`"snapmap/snap_dark"`)) {
		t.Fatalf("dropped stock inventoryItemDecl or newEnvironment override: %s", out)
	}
	if bytes.Contains(out, []byte(`"weapon/custom/missing_gun"`)) || bytes.Contains(out, []byte(`"particles/custom/missing_fx"`)) || bytes.Contains(out, []byte(`"models/custom/missing.lwo"`)) {
		t.Fatalf("kept unavailable decl override: %s", out)
	}
	if !bytes.Contains(out, []byte(`"constantValue":2.5`)) {
		t.Fatalf("dropped sibling authored field: %s", out)
	}
}

func TestProjectVanillaMapIndexedAnimWebsAndUnknownEditOverrides(t *testing.T) {
	pins := vanillaTestPins(t,
		testResource{"entityDef", "ai/monster/imp", "e1", 1, 1, 1, 0},
		testResource{"animWeb", "animweb/characters/monsters/imp/imp", "aw1", 2, 1, 1, 0},
	)
	ent := map[string]any{
		"~type": "idSnapEntity", "uniqueId": 58,
		"entityDef": map[string]any{
			"~type": "idDeclEntityDef", "inherit": "ai/monster/imp",
			"state": map[string]any{"edit": map[string]any{
				"aiConstants": map[string]any{
					"animation": map[string]any{
						"animWebs": map[string]any{
							"animWebs[0]": "animweb/characters/monsters/imp/imp",
							"animWebs[1]": "mods/missing_demons/animweb/custom_imp",
						},
					},
				},
				"obscureCustomDeclField": "mods/missing_demons/decls/custom_foo",
				"health":                 250,
			}},
		},
	}
	root := map[string]any{
		"~type": "idSnapMap",
		"snapmap-plus": map[string]any{"format": 1, "mods": []any{
			vanillaTestRow("missing_demons", "animweb/characters/monsters/imp/imp", "mods/missing_demons/animweb/custom_imp", "mods/missing_demons/decls/custom_foo"),
		}},
		"entities": []any{ent},
	}
	out, err := projectVanillaMap(pinJSON(root), pins)
	if err != nil {
		t.Fatalf("projectVanillaMap failed on indexed animWebs / unknown override: %v", err)
	}
	if !bytes.Contains(out, []byte(`"animweb/characters/monsters/imp/imp"`)) {
		t.Fatalf("dropped stock animWebs[0] override: %s", out)
	}
	if bytes.Contains(out, []byte(`"mods/missing_demons/animweb/custom_imp"`)) || bytes.Contains(out, []byte(`"mods/missing_demons/decls/custom_foo"`)) {
		t.Fatalf("kept unavailable mod override in edit: %s", out)
	}
	if !bytes.Contains(out, []byte(`"health":250`)) {
		t.Fatalf("dropped sibling health edit: %s", out)
	}
}

func TestVanillaProjectionClearsSurvivingRoomEnvironmentAndSkipsDroppedRoom(t *testing.T) {
	pins := vanillaTestPins(t)
	root := map[string]any{
		"~type":        "idSnapMap",
		"snapmap-plus": map[string]any{"format": 1, "mods": []any{vanillaTestRow("old")}},
		"instances": []any{
			map[string]any{"moduleName": "maps/modules/stock/room.decl", "environmentName": "mods/old/custom_env"},
			map[string]any{"moduleName": "maps/modules/mods/old/dropped_room.decl", "environmentName": "mods/old/dropped_env"},
			map[string]any{"moduleName": "maps/modules/smpgrid/v1/badkind/1_2_3.decl"},
		},
		"entities":         []any{vanillaTestEntity(1, "stock/prop", nil), vanillaTestEntity(2, "stock/prop", nil)},
		"instanceEntities": vanillaTestTable([]int{0, 1, 2, 2, 2}, []int{1, 2}),
		"doorsAndCaps":     map[string]any{"portalDoors": []int{1, 2}, "portalFrames": []int{-1, -1}},
	}
	out, err := projectVanillaMap(pinJSON(root), pins)
	if err != nil {
		t.Fatalf("projectVanillaMap: %v", err)
	}
	var doc struct {
		Instances []struct {
			ModuleName      string
			EnvironmentName string
		}
	}
	if err := json.Unmarshal(out, &doc); err != nil {
		t.Fatal(err)
	}
	if len(doc.Instances) != 2 || doc.Instances[0].ModuleName != "maps/modules/stock/room.decl" || doc.Instances[0].EnvironmentName != "" {
		t.Fatalf("unexpected instances after clearing environmentName: %+v", doc.Instances)
	}
	if bytes.Contains(out, []byte("mods/old/custom_env")) || bytes.Contains(out, []byte("mods/old/dropped_env")) {
		t.Fatalf("unavailable environmentName remained in output: %s", out)
	}
}

func TestVanillaProjectionPortalFramesNullPortalsAndAbsentDoorsAndCaps(t *testing.T) {
	root := map[string]any{
		"~type":        "idSnapMap",
		"snapmap-plus": map[string]any{"format": 1, "mods": []any{vanillaTestRow("old")}},
		"instances": []any{
			map[string]any{"moduleName": "maps/modules/stock/room_a.decl"},
			map[string]any{"moduleName": "maps/modules/mods/old/room_b.decl"},
			map[string]any{"moduleName": "maps/modules/stock/room_c.decl"},
		},
		"entities": []any{
			vanillaTestEntity(10, "stock/door", nil),
			vanillaTestEntity(20, "stock/frame", nil),
			vanillaTestEntity(30, "stock/door", nil),
		},
		// Includes negative entity ID -1 and duplicate entity 20 in room 0 and removed room 1.
		"instanceEntities": vanillaTestTable([]int{0, 3, 4, 5, 5}, []int{-1, 10, 20, 20, 30}),
		// Non-monotonic room order (room 2, room 1 via frame, open -1/-1, room 0).
		"doorsAndCaps": map[string]any{
			"portalDoors":  []int{30, -1, -1, 10},
			"portalFrames": []int{-1, 20, -1, -1},
		},
	}
	// Pass nil pins: mods/old/... is under a mod namespace and needs no snap_gameresources.pindex.
	out, err := projectVanillaMap(pinJSON(root), nil)
	if err != nil {
		t.Fatalf("projectVanillaMap: %v", err)
	}
	var doc struct {
		Instances    []any
		Entities     []struct{ UniqueID int }
		DoorsAndCaps struct{ PortalDoors, PortalFrames []int }
	}
	if err := json.Unmarshal(out, &doc); err != nil {
		t.Fatal(err)
	}
	if len(doc.Instances) != 2 || len(doc.Entities) != 2 {
		t.Fatalf("unexpected surviving counts: instances=%d entities=%d", len(doc.Instances), len(doc.Entities))
	}
	if !reflect.DeepEqual(doc.DoorsAndCaps.PortalDoors, []int{30, -1, 10}) || !reflect.DeepEqual(doc.DoorsAndCaps.PortalFrames, []int{-1, -1, -1}) {
		t.Fatalf("unexpected portals: %+v", doc.DoorsAndCaps)
	}

	// Absent doorsAndCaps and absent instanceEntities.
	delete(root, "doorsAndCaps")
	delete(root, "instanceEntities")
	if out, err := projectVanillaMap(pinJSON(root), nil); err != nil || bytes.Contains(out, []byte("mods/old/room_b.decl")) {
		t.Fatalf("failed with absent doorsAndCaps/instanceEntities: err=%v out=%s", err, out)
	}

	// Null portalDoors/portalFrames and empty {} instanceEntities.
	root["doorsAndCaps"] = map[string]any{"portalDoors": nil, "portalFrames": nil}
	root["instanceEntities"] = map[string]any{}
	if out, err := projectVanillaMap(pinJSON(root), nil); err != nil || bytes.Contains(out, []byte("mods/old/room_b.decl")) {
		t.Fatalf("failed with null portals / empty instanceEntities: err=%v out=%s", err, out)
	}
}

func TestVanillaProjectionFiltersEntitySourcesAndTargetsAndOutOfRangeVarRefs(t *testing.T) {
	const st = 4 << 24
	root := map[string]any{
		"~type":        "idSnapMap",
		"snapmap-plus": map[string]any{"format": 1, "mods": []any{vanillaTestRow("old")}},
		"entities": []any{
			vanillaTestEntity(0, "stock/button", nil),
			vanillaTestEntity(1, "mods/old/removed_demon", nil),
			vanillaTestEntity(2, "stock/door", nil),
		},
		"references": map[string]any{
			"entityEntRefs": vanillaTestTable([]int{0, 1, 2, 2}, []int{1, 2}),
			// Index 99 is out of range of variables.string (length 2).
			"entityVarRefs": vanillaTestTable([]int{0, 2, 3, 4}, []int{st | 0, st | 99, st | 1, st | 1}),
		},
		"targets": map[string]any{
			"connections":   []int{-1, 1, 2, -2, 2},
			"entitySources": vanillaTestTable([]int{0, 0, 1, 3}, []int{0, 0, 1}),
			"entityTargets": vanillaTestTable([]int{0, 2, 3, 3}, []int{1, 2, 2}),
		},
		"variables": map[string]any{
			"allocCount": []int{1, 2},
			"string": []any{
				vanillaTestVariable("smp.bounds.v1", "1;32000"),
				vanillaTestVariable("author_var", "hello"),
			},
		},
	}
	out, err := projectVanillaMap(pinJSON(root), nil)
	if err != nil {
		t.Fatalf("projectVanillaMap: %v", err)
	}
	var doc struct {
		References struct {
			EntityVarRefs struct{ KeyValues, Values []int }
		}
		Targets struct {
			Connections   []int
			EntitySources struct{ KeyValues, Values []int }
			EntityTargets struct{ KeyValues, Values []int }
		}
		Variables struct {
			AllocCount []int
		}
	}
	if err := json.Unmarshal(out, &doc); err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(doc.Targets.EntitySources.KeyValues, []int{0, 0, 0, 1}) || !reflect.DeepEqual(doc.Targets.EntitySources.Values, []int{0}) {
		t.Fatalf("entitySources not filtered cleanly: %+v", doc.Targets.EntitySources)
	}
	if !reflect.DeepEqual(doc.Targets.EntityTargets.KeyValues, []int{0, 1, 1, 1}) || !reflect.DeepEqual(doc.Targets.EntityTargets.Values, []int{2}) {
		t.Fatalf("entityTargets not filtered cleanly: %+v", doc.Targets.EntityTargets)
	}
	if !reflect.DeepEqual(doc.References.EntityVarRefs.Values, []int{st | 0xffffff, st | 0xffffff, st | 0}) {
		t.Fatalf("out-of-range entityVarRefs not remapped: %+v", doc.References.EntityVarRefs)
	}
	if !reflect.DeepEqual(doc.Variables.AllocCount, []int{1, 2, 0, 0, 1}) {
		t.Fatalf("short allocCount not padded: %v", doc.Variables.AllocCount)
	}
}

func TestVanillaProjectionTypedStringArraysInStateEdit(t *testing.T) {
	ent := vanillaTestEntity(5, "stock/base", map[string]any{
		"skins":  []string{"stock/a", "mods/old/skin_b"},
		"sounds": []string{"mods/old/sound_a"},
		"matrix": [][]string{{"mods/old/nested_asset"}},
		"health": 100,
	})
	root := map[string]any{
		"~type":        "idSnapMap",
		"snapmap-plus": map[string]any{"format": 1, "mods": []any{vanillaTestRow("old")}},
		"entities":     []any{ent},
	}
	out, err := projectVanillaMap(pinJSON(root), nil)
	if err != nil {
		t.Fatalf("projectVanillaMap: %v", err)
	}
	for _, banned := range []string{"mods/old/", `"skins"`, `"sounds"`, `"matrix"`} {
		if bytes.Contains(out, []byte(banned)) {
			t.Fatalf("expected %s to be stripped from output: %s", banned, out)
		}
	}
	if !bytes.Contains(out, []byte(`"health":100`)) || !bytes.Contains(out, []byte(`"stock/base"`)) {
		t.Fatalf("lost surviving entity or sibling edit: %s", out)
	}
}

func TestVanillaProjectionToleratesCorruptCarrierNavAndIncompleteManifest(t *testing.T) {
	modRow := pinJSON(map[string]any{"id": "manifest_mod", "bundle": "not-a-valid-hash", "names": []string{"mods/manifest_mod/prop"}})
	root := map[string]any{
		"~type": "idSnapMap",
		"variables": map[string]any{
			"allocCount": []int{0, 0, 0, 0, 6},
			"string": []any{
				vanillaTestVariable("smpkg.broken_mod.0.2.0123456789abcdef", "!!!not-base64!!!"),
				vanillaTestVariable("smnav1.maps/modules/foo.nav.0.2.0123456789abcdef.0123456789abcdef", "corrupt-nav-chunk"),
				vanillaTestVariable("smp.render.v1", "1;1000;0;0;0;0;0;0"),
				vanillaTestVariable("smp.render.v1", "4;0"),
				vanillaTestVariable("smpmod1.0.2", string(modRow)),
				vanillaTestVariable("keep_me", "author text"),
			},
		},
		"entities": []any{
			vanillaTestEntity(1, "mods/broken_mod/boss", nil),
			vanillaTestEntity(2, "mods/manifest_mod/prop", nil),
			vanillaTestEntity(3, "stock/surviving", nil),
		},
	}
	out, err := projectVanillaMap(pinJSON(root), nil)
	if err != nil {
		t.Fatalf("projectVanillaMap failed on corrupt carrier/nav/manifest: %v", err)
	}
	for _, banned := range []string{"smpkg.", "smnav1.", "smp.render.v1", "smpmod1.", "mods/broken_mod/boss", "mods/manifest_mod/prop"} {
		if bytes.Contains(out, []byte(banned)) {
			t.Fatalf("expected %s removed from output: %s", banned, out)
		}
	}
	if !bytes.Contains(out, []byte(`"keep_me"`)) || !bytes.Contains(out, []byte(`"stock/surviving"`)) {
		t.Fatalf("lost surviving variable or entity: %s", out)
	}
}

func TestVanillaProjectionMalformedModRowDuplicateKeysAndEdgeEntities(t *testing.T) {
	raw := []byte(`{` +
		`"~type":"idSnapMap",` +
		`"snapmap-plus":{"format":1,"mods":[{"id":"bad_mod","bundle":"badhash","units":{"mods/bad_mod/unit":"not-a-hash"},"unavailable":["mods/bad_mod/unavail","map"]},{"mod":"a1234567@notahash"}]},` +
		`"entities":[` +
		`{"~type":"idSnapCustomEntity","uniqueId":1,"entityDef":{"inherit":"mods/bad_mod/unavail"}},` +
		`{"~type":"idSnapEntity","entityDef":{"inherit":"mods/bad_mod/no_uid"}},` +
		`{"~type":"idSnapEntity","uniqueId":-1,"entityDef":{"inherit":"mods/a1234567/neg_uid"}},` +
		`{"~type":"idSnapEntity","uniqueId":4,"entityDef":123},` +
		`{"~type":"idSnapEntity","uniqueId":5,"customIcon":{"value":"mods/bad_mod/icon"},"entityDef":{"~type":"idDeclEntityDef","inherit":"stock/keep","state":{"edit":{"dup":1,"dup":2}}}}` +
		`]}`)
	out, err := projectVanillaMap(raw, nil)
	if err != nil {
		t.Fatalf("projectVanillaMap failed on malformed row / edge entities: %v", err)
	}
	for _, banned := range []string{"snapmap-plus", "mods/bad_mod/unavail", "mods/bad_mod/no_uid", "mods/a1234567/neg_uid", `"uniqueId":4`, "mods/bad_mod/icon"} {
		if bytes.Contains(out, []byte(banned)) {
			t.Fatalf("expected %s removed from output: %s", banned, out)
		}
	}
	if !bytes.Contains(out, []byte(`"stock/keep"`)) || !bytes.Contains(out, []byte(`"value":null`)) {
		t.Fatalf("lost surviving entity or cleared customIcon: %s", out)
	}
}

func TestVanillaProjectionBrokenPrototypeBindingRecovery(t *testing.T) {
	aliasA := "smp/" + strings.Repeat("a", 64)
	aliasB := "smp/" + strings.Repeat("b", 64)
	root := map[string]any{
		"~type": "idSnapMap",
		"variables": map[string]any{
			"allocCount": []int{0, 0, 0, 0, 3},
			"string": []any{
				vanillaTestVariable("smpbind.0.2.0123456789abcdef", "corrupt-truncated-binding"),
				vanillaTestVariable("smpref.delivery."+strings.Repeat("a", 64)+".0123456789abcdef", "corrupt-ref"),
				vanillaTestVariable("author_var", "keep"),
			},
		},
		"entities": []any{
			vanillaTestEntity(10, aliasA, nil),
			vanillaTestEntity(11, "stock/base", map[string]any{"inventoryItemDecl": aliasB, "health": 50}),
		},
	}
	out, err := projectVanillaMap(pinJSON(root), nil)
	if err != nil {
		t.Fatalf("projectVanillaMap failed on broken smpbind/smpref: %v", err)
	}
	for _, banned := range []string{"smpbind.", "smpref.", "smp/", `"uniqueId":10`, `"inventoryItemDecl"`} {
		if bytes.Contains(out, []byte(banned)) {
			t.Fatalf("expected %s removed from output: %s", banned, out)
		}
	}
	if !bytes.Contains(out, []byte(`"stock/base"`)) || !bytes.Contains(out, []byte(`"health":50`)) || !bytes.Contains(out, []byte(`"author_var"`)) {
		t.Fatalf("lost surviving entity or variable: %s", out)
	}
}
