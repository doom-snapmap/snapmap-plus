package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

func makePreSaltBundle(t *testing.T, dir, id, version string, build int64, decls map[string]string) string {
	t.Helper()
	var files []earlierObject
	for name, body := range decls {
		req := "generated/decls/entitydef/" + name + ".decl"
		writeF(t, filepath.Join(dir, "assets", filepath.FromSlash(req)), body)
		files = append(files, earlierObject{
			"path":     pinJSON("assets/" + req),
			"request":  pinJSON(req),
			"size":     pinJSON(len(body)),
			"blob":     pinJSON(fmt.Sprintf("%x", sha256.Sum256([]byte(body)))),
			"needs":    pinJSON([]string{}),
			"provides": pinJSON(map[string]string{"type": "entityDef", "name": name}),
		})
	}
	canon := pinJSON(earlierObject{
		"format":  pinJSON(1),
		"id":      pinJSON(id),
		"name":    pinJSON("Mod " + id),
		"version": pinJSON(version),
		"build":   pinJSON(build),
		"files":   pinJSON(files),
	})
	writeF(t, filepath.Join(dir, "bundle.canonical.json"), string(canon))
	return fmt.Sprintf("%x", sha256.Sum256(canon))
}

func makeRecoveryMap(t *testing.T, rows []earlierObject, settings map[string]string, entities []map[string]any, targets any) []byte {
	t.Helper()
	var vars []map[string]any
	for i, row := range rows {
		vars = append(vars, map[string]any{
			"info":         map[string]any{"~type": "snapVarInfo_t", "name": fmt.Sprintf("smpmod1.%d.%d", i, len(rows))},
			"initialValue": string(pinJSON(row)),
		})
	}
	for k, v := range settings {
		vars = append(vars, map[string]any{
			"info":         map[string]any{"~type": "snapVarInfo_t", "name": "smp." + k + ".v1"},
			"initialValue": v,
		})
	}
	doc := map[string]any{
		"~type": "idSnapMap",
		"variables": map[string]any{
			"allocCount": []int{0, 0, 0, 0, len(vars)},
			"string":     vars,
		},
		"entities": entities,
	}
	if targets != nil {
		doc["targets"] = targets
	}
	return pinJSON(doc)
}

func recoverySnapEntity(id int, inherit string) map[string]any {
	return map[string]any{
		"~type":    "idSnapEntity",
		"uniqueId": id,
		"entityDef": map[string]any{
			"~type":   "idDeclEntityDef",
			"inherit": inherit,
		},
	}
}

func TestPartialMapMigrationKeepsResolvedModsAndStripsMissing(t *testing.T) {
	data := t.TempDir()
	doom := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/props/stock_crate", "s1", 1, 1, 1, 0},
	).doom
	keepHash := makePreSaltBundle(t, filepath.Join(data, "mods", ".builds", "keep.mod@1"), "keep.mod", "1.0.0", 1, map[string]string{
		"mods/keep.mod/crate": `entityDef mods/keep.mod/crate { inherit = "snapmaps/props/stock_crate"; }`,
	})
	rows := []earlierObject{
		{"id": pinJSON("keep.mod"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(keepHash), "names": pinJSON([]string{"mods/keep.mod/crate"})},
		{"id": pinJSON("gone.mod"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(strings.Repeat("a", 64)), "names": pinJSON([]string{"mods/gone.mod/ghost"})},
	}
	raw := makeRecoveryMap(t, rows, map[string]string{"bounds": "1;32671"}, []map[string]any{
		recoverySnapEntity(0, "snapmaps/props/stock_crate"),
		recoverySnapEntity(1, "mods/keep.mod/crate"),
		recoverySnapEntity(2, "mods/gone.mod/ghost"),
	}, map[string]any{"connections": []int{-1, 1, 2}})

	p := tinyResolver(t, data, nil)
	p.doom = doom
	res, err := p.migrateDocument(raw, nil, "Maps")
	if err != nil {
		t.Fatalf("migrateDocument: %v", err)
	}
	if !res.changed || res.vanilla {
		t.Fatalf("expected partial modded migration (changed=true, vanilla=false), got changed=%v vanilla=%v", res.changed, res.vanilla)
	}
	var out struct {
		Block struct {
			Format   int               `json:"format"`
			Mods     []earlierObject   `json:"mods"`
			Settings map[string]string `json:"settings"`
		} `json:"snapmap-plus"`
		Entities []struct {
			UniqueID  int `json:"uniqueId"`
			EntityDef struct {
				Inherit string `json:"inherit"`
			} `json:"entityDef"`
		} `json:"entities"`
		Targets struct {
			Connections []int `json:"connections"`
		} `json:"targets"`
	}
	if err := json.Unmarshal(res.body, &out); err != nil {
		t.Fatalf("unmarshal result: %v\n%s", err, res.body)
	}
	if out.Block.Format != carrierFormat || len(out.Block.Mods) != 1 || pinString(out.Block.Mods[0], "mod") != earlierSalt("keep.mod") {
		t.Fatalf("unexpected snapmap-plus block: %s", res.body)
	}
	if out.Block.Settings["bounds"] != "1;32671" {
		t.Fatalf("lost bounds setting during partial migration: %v", out.Block.Settings)
	}
	if len(out.Entities) != 2 {
		t.Fatalf("expected 2 surviving entities (stock + keep.mod), got %d: %s", len(out.Entities), res.body)
	}
	wantInherit := "mods/" + earlierSalt("keep.mod") + "/crate"
	if out.Entities[1].EntityDef.Inherit != wantInherit {
		t.Fatalf("expected salted inherit %q, got %q", wantInherit, out.Entities[1].EntityDef.Inherit)
	}
	if bytes.Contains(res.body, []byte("gone.mod")) {
		t.Fatalf("left missing mod reference in output: %s", res.body)
	}
	if len(out.Targets.Connections) != 2 || out.Targets.Connections[0] != -1 || out.Targets.Connections[1] != 1 {
		t.Fatalf("expected dangling target to removed entity 2 to be pruned, got %+v", out.Targets)
	}
}

func TestSameIDNewerBuildFallbackResolvesAndStripsRemovedRoot(t *testing.T) {
	data := t.TempDir()
	doom := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/props/stock_crate", "s1", 1, 1, 1, 0},
	).doom
	// Newer build (version 2.0.0, build 2) keeps door_a, deletes door_old.
	_ = makePreSaltBundle(t, filepath.Join(data, "mods", "my-doors"), "doors", "2.0.0", 2, map[string]string{
		"mods/doors/door_a": `entityDef mods/doors/door_a { inherit = "snapmaps/props/stock_crate"; }`,
	})
	rows := []earlierObject{
		{
			"id":      pinJSON("doors"),
			"version": pinJSON("1.0.0"),
			"build":   pinJSON(1),
			"bundle":  pinJSON(strings.Repeat("b", 64)),
			"names":   pinJSON([]string{"mods/doors/door_a", "mods/doors/door_old"}),
		},
	}
	raw := makeRecoveryMap(t, rows, nil, []map[string]any{
		recoverySnapEntity(1, "snapmaps/props/stock_crate"),
		recoverySnapEntity(2, "mods/doors/door_a"),
		recoverySnapEntity(3, "mods/doors/door_old"),
	}, nil)

	p := tinyResolver(t, data, nil)
	p.doom = doom
	res, err := p.migrateDocument(raw, nil, "Maps")
	if err != nil {
		t.Fatalf("migrateDocument: %v", err)
	}
	if !res.changed || res.vanilla {
		t.Fatalf("expected same-ID fallback modded migration, got changed=%v vanilla=%v", res.changed, res.vanilla)
	}
	var out struct {
		Block struct {
			Format int             `json:"format"`
			Mods   []earlierObject `json:"mods"`
		} `json:"snapmap-plus"`
		Entities []struct {
			UniqueID  int `json:"uniqueId"`
			EntityDef struct {
				Inherit string `json:"inherit"`
			} `json:"entityDef"`
		} `json:"entities"`
	}
	if err := json.Unmarshal(res.body, &out); err != nil {
		t.Fatalf("unmarshal: %v", err)
	}
	if out.Block.Format != carrierFormat || len(out.Block.Mods) != 1 {
		t.Fatalf("unexpected block: %s", res.body)
	}
	if out.Block.Mods[0]["unavailable"] != nil {
		t.Fatalf("expected stripped root to be cleared from unavailable: %s", pinJSON(out.Block.Mods[0]))
	}
	if len(out.Entities) != 2 || out.Entities[1].EntityDef.Inherit != "mods/"+earlierSalt("doors")+"/door_a" {
		t.Fatalf("expected door_a kept and door_old stripped, got %+v", out.Entities)
	}
	if bytes.Contains(res.body, []byte("door_old")) {
		t.Fatalf("left deleted root door_old in map: %s", res.body)
	}
}

func TestSameIDFallbackRejectsEmptyMatchAndPrefersExactHash(t *testing.T) {
	data := t.TempDir()
	doom := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/props/stock_crate", "s1", 1, 1, 1, 0},
	).doom
	exactHash := makePreSaltBundle(t, filepath.Join(data, "mods", ".builds", "doors@exact"), "doors", "1.0.0", 1, map[string]string{
		"mods/doors/door_a": `entityDef mods/doors/door_a { inherit = "snapmaps/props/stock_crate"; edit = { displayName = "v1"; } }`,
	})
	_ = makePreSaltBundle(t, filepath.Join(data, "mods", "doors-v2"), "doors", "2.0.0", 2, map[string]string{
		"mods/doors/door_a": `entityDef mods/doors/door_a { inherit = "snapmaps/props/stock_crate"; edit = { displayName = "v2"; } }`,
	})
	// Case 1: Exact hash exists alongside newer build -> exact hash must win.
	exactRow := earlierObject{
		"id": pinJSON("doors"), "version": pinJSON("1.0.0"), "build": pinJSON(1),
		"bundle": pinJSON(exactHash), "names": pinJSON([]string{"mods/doors/door_a"}),
	}
	rawExact := makeRecoveryMap(t, []earlierObject{exactRow}, nil, []map[string]any{
		recoverySnapEntity(1, "mods/doors/door_a"),
	}, nil)
	p := tinyResolver(t, data, nil)
	p.doom = doom
	res, err := p.migrateDocument(rawExact, nil, "Maps")
	if err != nil || res.vanilla {
		t.Fatalf("exact match failed: vanilla=%v err=%v", res.vanilla, err)
	}
	// Verify unit came from exact v1 build, not v2.
	var exactOut struct {
		Block struct {
			Mods []earlierObject `json:"mods"`
		} `json:"snapmap-plus"`
	}
	_ = json.Unmarshal(res.body, &exactOut)
	exactUnits, _ := rowUnits(exactOut.Block.Mods[0])
	exactUnitHash := exactUnits["entities/door_a"]

	// Now ask for a missing hash -> fallback picks v2, producing a different unit hash.
	missingRow := earlierObject{
		"id": pinJSON("doors"), "version": pinJSON("0.9.0"), "build": pinJSON(1),
		"bundle": pinJSON(strings.Repeat("c", 64)), "names": pinJSON([]string{"mods/doors/door_a"}),
	}
	rawFallback := makeRecoveryMap(t, []earlierObject{missingRow}, nil, []map[string]any{
		recoverySnapEntity(1, "mods/doors/door_a"),
	}, nil)
	resFB, err := p.migrateDocument(rawFallback, nil, "Maps")
	if err != nil || resFB.vanilla {
		t.Fatalf("fallback match failed: vanilla=%v err=%v", resFB.vanilla, err)
	}
	var fbOut struct {
		Block struct {
			Mods []earlierObject `json:"mods"`
		} `json:"snapmap-plus"`
	}
	_ = json.Unmarshal(resFB.body, &fbOut)
	fbUnits, _ := rowUnits(fbOut.Block.Mods[0])
	fbUnitHash := fbUnits["entities/door_a"]
	if exactUnitHash == "" || fbUnitHash == "" || exactUnitHash == fbUnitHash {
		t.Fatalf("expected exact v1 unit (%s) to differ from fallback v2 unit (%s)", exactUnitHash, fbUnitHash)
	}

	// Case 2: Map requests only a root that does NOT exist in any build of "doors" -> 0 resolved -> vanilla fallback.
	emptyRow := earlierObject{
		"id": pinJSON("doors"), "version": pinJSON("0.5.0"), "build": pinJSON(1),
		"bundle": pinJSON(strings.Repeat("d", 64)), "names": pinJSON([]string{"mods/doors/nonexistent"}),
	}
	rawEmpty := makeRecoveryMap(t, []earlierObject{emptyRow}, nil, []map[string]any{
		recoverySnapEntity(1, "snapmaps/props/stock_crate"),
		recoverySnapEntity(2, "mods/doors/nonexistent"),
	}, nil)
	resEmpty, err := p.migrateDocument(rawEmpty, nil, "Maps")
	if err != nil {
		t.Fatalf("empty fallback errored: %v", err)
	}
	if !resEmpty.vanilla {
		t.Fatalf("expected vanilla fallback when 0 roots match, got modded: %s", resEmpty.body)
	}
	if bytes.Contains(resEmpty.body, []byte("nonexistent")) || bytes.Contains(resEmpty.body, []byte(`"snapmap-plus"`)) {
		t.Fatalf("vanilla projection left mod content: %s", resEmpty.body)
	}
}

func TestSupportUnitCoverageAndMidPathModelAuthorPath(t *testing.T) {
	// Verify mid-path mods/<id>/ under cooked/model/ translates cleanly (e.g. modularconsole-nova, urinal).
	for _, tc := range []struct{ id, req, want string }{
		{"modularconsole.nova", "cooked/model/models/snapmaps/mods/modularconsole.nova/props/new/console.bmodel", "meshes/models/snapmaps/props/new/console.bmodel"},
		{"urinal", "cooked/model/models/mods/urinal/mapobjects/prop/urinal.bmodel", "meshes/models/mapobjects/prop/urinal.bmodel"},
	} {
		got, err := earlierAuthorPath(tc.id, tc.req)
		if err != nil || got != tc.want {
			t.Fatalf("earlierAuthorPath(%q, %q) = (%q, %v), want %q", tc.id, tc.req, got, err, tc.want)
		}
	}
	if k := earlierReferenceKind("entitydef", "useableComponentDecl", "edit"); k != "propusecomponent" {
		t.Fatalf("expected useableComponentDecl -> propusecomponent, got %q", k)
	}
	for _, field := range []string{"entityStatic", "entityPinata", "capDecl", "doorDecl", "triggerDef"} {
		if k := earlierReferenceKind("entitydef", field, "edit"); k != "entitydef" {
			t.Fatalf("expected %s -> entitydef, got %q", field, k)
		}
	}
	if k := earlierReferenceKind("entitydef", "model", "renderModelInfo"); k != "model" {
		t.Fatalf("expected renderModelInfo.model -> model, got %q", k)
	}

	// Verify unitManifestCovers recognizes stock .bmodel -> .lwo and generated/decls/* in support units.
	data := t.TempDir()
	p := newEarlierPins(data, "", nil)
	supportHash := strings.Repeat("e", 64)
	unitPath := filepath.Join(data, "cache", "content", "units", supportHash+".json")
	writeF(t, unitPath, `{"format":2,"files":[{"path":"native/generated/decls/weapon/weapon/zion/player/sp/shotgun.decl"}],"game":[{"at":"native/cooked/model/models/modular/airlock/air_lock_shell.bmodel","path":"cooked/model/models/modular/airlock/air_lock_shell.bmodel"}]}`)
	covered := p.unitManifestCovers(map[string]string{supportRoot: supportHash})
	for _, want := range []string{"models/modular/airlock/air_lock_shell.lwo", "weapon/zion/player/sp/shotgun"} {
		if !covered[want] {
			t.Fatalf("expected support unit to cover %q, got %v", want, covered)
		}
	}
}

func TestMidPathModelDeclAndMapRewrite(t *testing.T) {
	// 1. Decl text rewriting via translateEarlierMod: cooked/model/models/mods/urinal/... -> meshes/models/...
	src := filepath.Join(t.TempDir(), "earlier-urinal")
	dst := filepath.Join(t.TempDir(), "author-urinal")
	writeF(t, filepath.Join(src, "mod.json"), `{"id":"urinal","name":"Urinal"}`)
	writeF(t, filepath.Join(src, "assets", "cooked", "model", "models", "mods", "urinal", "mapobjects", "prop", "urinal.bmodel"), "BMODEL")
	writeF(t, filepath.Join(src, "assets/generated/material/mods/urinal/porcelain.decl"), "{ sort opaque }")
	writeF(t, filepath.Join(src, "assets", "generated", "decls", "entitydef", "mods", "urinal", "urinal_prop.decl"),
		"entityDef mods/urinal/urinal_prop {\n\tedit = {\n\t\trenderModelInfo = { model = \"models/mods/urinal/mapobjects/prop/urinal.lwo\"; alt = \"models/mods/urinal/mapobjects/prop/urinal.ase\"; obj = \"models/mods/urinal/mapobjects/prop/urinal.obj\"; bin = \"models/mods/urinal/mapobjects/prop/urinal.bmodel\"; }\n\t}\n}\n")
	salt, err := translateEarlierMod(src, dst)
	if err != nil {
		t.Fatalf("translateEarlierMod: %v", err)
	}
	if got := readF(t, filepath.Join(dst, "meshes", "models", "mapobjects", "prop", "urinal.bmodel")); got != "BMODEL" {
		t.Fatalf("unexpected moved bmodel: %q", got)
	}
	if got := readF(t, filepath.Join(dst, "materials/porcelain.decl")); !strings.Contains(got, "sort opaque") {
		t.Fatalf("missing earlier surface material: %q", got)
	}
	declBody := readF(t, filepath.Join(dst, "entities", "urinal_prop.decl"))
	for _, want := range []string{
		`"meshes/models/mapobjects/prop/urinal.lwo"`,
		`"meshes/models/mapobjects/prop/urinal.ase"`,
		`"meshes/models/mapobjects/prop/urinal.obj"`,
		`"meshes/models/mapobjects/prop/urinal.bmodel"`,
	} {
		if !strings.Contains(declBody, want) {
			t.Errorf("expected %s in translated decl, got:\n%s", want, declBody)
		}
	}

	// 2. Map JSON reference rewriting: models/mods/<id>/... -> mods/<salt>/models/...
	novaSalt := earlierSalt("modularconsole.nova")
	mapJSON := []byte(`{"entities":[{"entityDef":{"inherit":"mods/urinal/urinal_prop","edit":{"renderModelInfo":{"model":"models/mods/urinal/mapobjects/prop/urinal.lwo"},"renderModelToUse":"models/snapmaps/mods/modularconsole.nova/props/new/console.bmodel"}}}],"instances":[{"moduleName":"maps/modules/mods/urinal/room"}]}`)
	rewritten := earlierMapNamespaces(mapJSON, map[string]string{
		"urinal":              salt,
		"modularconsole.nova": novaSalt,
	})
	for _, want := range []string{
		`"mods/` + salt + `/urinal_prop"`,
		`"mods/` + salt + `/models/mapobjects/prop/urinal.lwo"`,
		`"mods/` + novaSalt + `/models/snapmaps/props/new/console.bmodel"`,
		`"maps/modules/mods/` + salt + `/room"`,
	} {
		if !bytes.Contains(rewritten, []byte(want)) {
			t.Errorf("expected %s in rewritten map JSON, got:\n%s", want, rewritten)
		}
	}
	if bytes.Contains(rewritten, []byte(`"models/mods/`+salt)) {
		t.Fatalf("incorrectly kept models/ before mods/<salt>/: %s", rewritten)
	}
}

func TestBareEntityFallbackToInlineModRewritesMapInherit(t *testing.T) {
	data := t.TempDir()
	doom := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/props/stock_crate", "s1", 1, 1, 1, 0},
	).doom
	const oldID = "imp.pack"
	salt := earlierSalt(oldID)

	// Build an already-migrated inline format-2 mod under data/mods/imp-pack.
	modDir := filepath.Join(data, "mods", "imp-pack")
	writeF(t, filepath.Join(modDir, "mod.json"), fmt.Sprintf(`{"name":"Imp Pack","snapmap-plus":{"format":2,"salt":%q}}`, salt))
	writeF(t, filepath.Join(modDir, "entities", "custom_imp.decl"), `entityDef entities/custom_imp { inherit = "snapmaps/props/stock_crate"; }`)

	builder := tinyResolver(t, data, nil)
	builder.doom = doom
	if err := builder.ready(); err != nil {
		t.Fatal(err)
	}
	if out, err := builder.run(modDir, "mod=.", "out=.test-build", "names=map"); err != nil {
		t.Fatalf("build inline mod: %v\n%s", err, out)
	}

	p := tinyResolver(t, data, nil)
	p.doom = doom
	p.placements = &earlierPlacements{
		plan: &migrationPlan{data: data, work: t.TempDir()},
		owners: map[string]*earlierOwner{
			salt: {
				Salt:     salt,
				Folder:   "imp-pack",
				Entities: map[string]string{"custom_imp": "entities/custom_imp"},
			},
		},
		byName: map[string][]string{"custom_imp": {salt}},
		staged: map[string]string{},
	}

	row := earlierObject{
		"id":      pinJSON(oldID),
		"version": pinJSON("1.0.0"),
		"build":   pinJSON(1),
		"bundle":  pinJSON(strings.Repeat("9", 64)),
		"names":   pinJSON([]string{"custom_imp"}),
	}
	raw := makeRecoveryMap(t, []earlierObject{row}, nil, []map[string]any{
		recoverySnapEntity(1, "snapmaps/props/stock_crate"),
		recoverySnapEntity(2, "custom_imp"),
	}, nil)

	res, err := p.migrateDocument(raw, nil, "Maps")
	if err != nil {
		t.Fatalf("migrateDocument: %v", err)
	}
	if !res.changed || res.vanilla {
		t.Fatalf("expected modded recovery, got changed=%v vanilla=%v", res.changed, res.vanilla)
	}
	var out struct {
		Block struct {
			Mods []earlierObject `json:"mods"`
		} `json:"snapmap-plus"`
		Entities []struct {
			EntityDef struct {
				Inherit string `json:"inherit"`
			} `json:"entityDef"`
		} `json:"entities"`
	}
	if err := json.Unmarshal(res.body, &out); err != nil {
		t.Fatalf("unmarshal: %v\n%s", err, res.body)
	}
	wantInherit := "mods/" + salt + "/custom_imp"
	if len(out.Entities) != 2 || out.Entities[1].EntityDef.Inherit != wantInherit {
		t.Fatalf("expected bare entity inherit rewritten to %q, got %+v", wantInherit, out.Entities)
	}
	units, err := rowUnits(out.Block.Mods[0])
	if err != nil || units["entities/custom_imp"] == "" {
		t.Fatalf("expected entities/custom_imp unit in row, got %s (%v)", pinJSON(out.Block.Mods[0]), err)
	}
}

func TestRejectedFallbackLeavesZeroStagedUnits(t *testing.T) {
	data := t.TempDir()
	doom := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/props/stock_crate", "s1", 1, 1, 1, 0},
	).doom
	// Build 2 (tried first by fallbackCandidatesForRow because build 2 > build 1) has a non-empty
	// support unit (overrides stock_crate) and an unrelated entity, so p.slice succeeds and writes
	// units/blobs, then resolveRowRecoverable rejects it for 0 matching roots.
	_ = makePreSaltBundle(t, filepath.Join(data, "mods", "doors-v2"), "doors", "2.0.0", 2, map[string]string{
		"mods/doors/other_door":      `entityDef mods/doors/other_door { inherit = "snapmaps/props/stock_crate"; }`,
		"snapmaps/props/stock_crate": `entityDef snapmaps/props/stock_crate { edit = { displayName = "v2 override"; } }`,
	})
	// Build 1 has the entity the map actually needs.
	_ = makePreSaltBundle(t, filepath.Join(data, "mods", ".builds", "doors@1"), "doors", "1.0.0", 1, map[string]string{
		"mods/doors/door_a": `entityDef mods/doors/door_a { inherit = "snapmaps/props/stock_crate"; }`,
	})

	row := earlierObject{
		"id":      pinJSON("doors"),
		"version": pinJSON("0.9.0"),
		"build":   pinJSON(1),
		"bundle":  pinJSON(strings.Repeat("c", 64)),
		"names":   pinJSON([]string{"mods/doors/door_a"}),
	}
	raw := makeRecoveryMap(t, []earlierObject{row}, nil, []map[string]any{
		recoverySnapEntity(1, "mods/doors/door_a"),
	}, nil)

	p := tinyResolver(t, data, nil)
	p.doom = doom
	res, err := p.migrateDocument(raw, nil, "Maps")
	if err != nil || res.vanilla {
		t.Fatalf("migrateDocument failed: vanilla=%v err=%v", res.vanilla, err)
	}

	var out struct {
		Block struct {
			Mods []earlierObject `json:"mods"`
		} `json:"snapmap-plus"`
	}
	if err := json.Unmarshal(res.body, &out); err != nil {
		t.Fatalf("unmarshal: %v", err)
	}
	wantFiles, err := p.unitFiles(out.Block.Mods)
	if err != nil || len(wantFiles) == 0 {
		t.Fatalf("unitFiles: %v (len=%d)", err, len(wantFiles))
	}
	if len(p.content) != len(wantFiles) {
		t.Fatalf("rejected fallback leaked entries into p.content: got %d (%v), want %d (%v)", len(p.content), p.content, len(wantFiles), wantFiles)
	}
	for name := range p.content {
		if wantFiles[name] == "" {
			t.Errorf("unexpected leaked entry in p.content: %s", name)
		}
	}
	// Verify cache/content on disk contains only the accepted build's unit and blob files.
	diskCount := 0
	cacheRoot := filepath.Join(data, "cache", "content")
	err = filepath.WalkDir(cacheRoot, func(path string, d fs.DirEntry, err error) error {
		if err != nil || d.IsDir() {
			return err
		}
		diskCount++
		rel, _ := filepath.Rel(cacheRoot, path)
		slash := filepath.ToSlash(rel)
		key := slash
		if rest, ok := strings.CutPrefix(slash, "files/"); ok {
			if _, hash, ok := strings.Cut(rest, "/"); ok {
				key = "files/" + hash
			}
		}
		if wantFiles[key] == "" {
			t.Errorf("rejected fallback leaked file on disk: %s (key=%s)", path, key)
		}
		return nil
	})
	if err != nil {
		t.Fatalf("walk cache/content: %v", err)
	}
	if diskCount != len(wantFiles) {
		t.Fatalf("cache/content file count = %d, want %d", diskCount, len(wantFiles))
	}
}

func TestRewriteArchiveIsolationAndPartialRecovery(t *testing.T) {
	requireWindowsSlicer(t)
	data := t.TempDir()
	doom := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/props/stock_crate", "s1", 1, 1, 1, 0},
	).doom

	// Stage two bundles on disk to obtain their exact canonical hashes, then pack them into a ZIP.
	stageDir := t.TempDir()
	keepDir := filepath.Join(stageDir, "keep")
	keepHash := makePreSaltBundle(t, keepDir, "keep.mod", "1.0.0", 1, map[string]string{
		"mods/keep.mod/crate": `entityDef mods/keep.mod/crate { inherit = "snapmaps/props/stock_crate"; }`,
	})
	brokenDir := filepath.Join(stageDir, "broken")
	brokenHash := makePreSaltBundle(t, brokenDir, "broken.mod", "1.0.0", 1, map[string]string{
		"mods/broken.mod/ghost": `entityDef mods/broken.mod/ghost { inherit = "snapmaps/props/stock_crate"; }`,
	})

	rows := []earlierObject{
		{"id": pinJSON("keep.mod"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(keepHash), "names": pinJSON([]string{"mods/keep.mod/crate"})},
		{"id": pinJSON("broken.mod"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(brokenHash), "names": pinJSON([]string{"mods/broken.mod/ghost"})},
	}
	mapBody := makeRecoveryMap(t, rows, nil, []map[string]any{
		recoverySnapEntity(0, "snapmaps/props/stock_crate"),
		recoverySnapEntity(1, "mods/keep.mod/crate"),
		recoverySnapEntity(2, "mods/broken.mod/ghost"),
	}, nil)

	exportIndex := pinJSON(map[string]any{
		"format": 1,
		"bundles": []map[string]any{
			{"folder": "mods/keep.mod@1.0.0+1", "bundle": keepHash, "id": "keep.mod", "version": "1.0.0", "build": 1},
			{"folder": "mods/broken.mod@1.0.0+1", "bundle": brokenHash, "id": "broken.mod", "version": "1.0.0", "build": 1},
		},
	})

	var zipBuf bytes.Buffer
	zw := zip.NewWriter(&zipBuf)
	addEntry := func(name string, body []byte) {
		t.Helper()
		w, err := zw.Create(name)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(body); err != nil {
			t.Fatal(err)
		}
	}
	addEntry("Room.json", mapBody)
	addEntry("export.json", exportIndex)
	addEntry("mods/keep.mod@1.0.0+1/bundle.canonical.json", []byte(readF(t, filepath.Join(keepDir, "bundle.canonical.json"))))
	addEntry("mods/keep.mod@1.0.0+1/assets/generated/decls/entitydef/mods/keep.mod/crate.decl",
		[]byte(readF(t, filepath.Join(keepDir, "assets", "generated", "decls", "entitydef", "mods", "keep.mod", "crate.decl"))))
	// Carry broken.mod's canonical manifest with a corrupted asset blob so it fails verification.
	addEntry("mods/broken.mod@1.0.0+1/bundle.canonical.json", []byte(readF(t, filepath.Join(brokenDir, "bundle.canonical.json"))))
	addEntry("mods/broken.mod@1.0.0+1/assets/generated/decls/entitydef/mods/broken.mod/ghost.decl", []byte("corrupted bytes"))
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	zipPath := filepath.Join(t.TempDir(), "partial.zip")
	writeF(t, zipPath, zipBuf.String())

	parentOut := filepath.Join(t.TempDir(), "parent-output")
	parent := tinyResolver(t, data, nil)
	parent.doom = doom
	parent.output = parentOut

	var rewritten bytes.Buffer
	res, err := parent.rewriteArchive(zipPath, "Maps", &rewritten)
	if err != nil {
		t.Fatalf("rewriteArchive on partially recoverable export: %v", err)
	}
	if !res.changed || res.vanilla {
		t.Fatalf("expected partial modded archive, got changed=%v vanilla=%v", res.changed, res.vanilla)
	}
	if exists(parentOut) {
		t.Fatalf("rewriteArchive leaked files into parent.output: %s", parentOut)
	}

	zr, err := zip.NewReader(bytes.NewReader(rewritten.Bytes()), int64(rewritten.Len()))
	if err != nil {
		t.Fatalf("open rewritten zip: %v", err)
	}
	hasUnit, hasFile, hasRoom := false, false, false
	for _, f := range zr.File {
		low := strings.ToLower(f.Name)
		if strings.HasPrefix(low, "mods/") || low == "export.json" {
			t.Errorf("rewritten archive kept legacy entry %s", f.Name)
		}
		if strings.HasPrefix(low, "units/") {
			hasUnit = true
		}
		if strings.HasPrefix(low, "files/") {
			hasFile = true
		}
		if f.Name == "Room.json" {
			hasRoom = true
			b, err := earlierEntry(f)
			if err != nil {
				t.Fatal(err)
			}
			if !bytes.Contains(b, []byte("mods/"+earlierSalt("keep.mod")+"/crate")) || bytes.Contains(b, []byte("broken.mod")) {
				t.Fatalf("unexpected Room.json in partially recovered archive: %s", b)
			}
		}
	}
	if !hasRoom || !hasUnit || !hasFile {
		t.Fatalf("rewritten archive missing expected entries: room=%v unit=%v file=%v", hasRoom, hasUnit, hasFile)
	}

	// Strict enforcement must remain intact when no partial recovery occurred (e.g. extra unverified file).
	var strictBuf bytes.Buffer
	sw := zip.NewWriter(&strictBuf)
	strictMap := makeRecoveryMap(t, rows[:1], nil, []map[string]any{
		recoverySnapEntity(1, "mods/keep.mod/crate"),
	}, nil)
	for name, body := range map[string][]byte{
		"Room.json": strictMap,
		"mods/keep.mod@1.0.0+1/bundle.canonical.json":                                     []byte(readF(t, filepath.Join(keepDir, "bundle.canonical.json"))),
		"mods/keep.mod@1.0.0+1/assets/generated/decls/entitydef/mods/keep.mod/crate.decl": []byte(readF(t, filepath.Join(keepDir, "assets", "generated", "decls", "entitydef", "mods", "keep.mod", "crate.decl"))),
		"mods/keep.mod@1.0.0+1/unverified.txt":                                            []byte("stray"),
	} {
		w, err := sw.Create(name)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(body); err != nil {
			t.Fatal(err)
		}
	}
	if err := sw.Close(); err != nil {
		t.Fatal(err)
	}
	strictPath := filepath.Join(t.TempDir(), "strict.zip")
	writeF(t, strictPath, strictBuf.String())
	var discarded bytes.Buffer
	if _, err := parent.rewriteArchive(strictPath, "Maps", &discarded); err == nil {
		t.Fatal("strict archive with unverified file should still fail")
	}
	if exists(parentOut) {
		t.Fatalf("failed rewriteArchive leaked files into parent.output: %s", parentOut)
	}
}

func TestCaseInsensitiveAndHyphenFoldedNamespaceReplacement(t *testing.T) {
	mixedSalt := earlierSalt("MyMod")
	hyphenSalt := earlierSalt("my-mod")

	// 1. earlierMapNamespaces handles mixed-case and hyphen-folded cooked paths.
	src := []byte(`{"entities":[` +
		`{"entityDef":{"inherit":"mods/MYMOD/crate","edit":{"renderModelInfo":{"model":"models/mods/MyMod/prop.lwo"}}}},` +
		`{"entityDef":{"inherit":"mods/my_mod/door","edit":{"renderModelInfo":{"model":"models/mods/MY_MOD/door.bmodel"}}}}` +
		`],"instances":[{"moduleName":"maps/modules/mods/my_mod/room"}],"note":"myothermods/my_mod/leave"}`)
	got := earlierMapNamespaces(src, map[string]string{
		"MyMod":  mixedSalt,
		"my-mod": hyphenSalt,
	})
	for _, want := range []string{
		`"mods/` + mixedSalt + `/crate"`,
		`"mods/` + mixedSalt + `/models/prop.lwo"`,
		`"mods/` + hyphenSalt + `/door"`,
		`"mods/` + hyphenSalt + `/models/door.bmodel"`,
		`"maps/modules/mods/` + hyphenSalt + `/room"`,
		`"myothermods/my_mod/leave"`,
	} {
		if !bytes.Contains(got, []byte(want)) {
			t.Errorf("expected %s in rewritten JSON, got:\n%s", want, got)
		}
	}

	// 2. End-to-end pin resolution with mixed-case "MyMod" and hyphen-folded "mods/my_mod/...".
	data := t.TempDir()
	doom := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/props/stock_crate", "s1", 1, 1, 1, 0},
	).doom
	mixedHash := makePreSaltBundle(t, filepath.Join(data, "mods", ".builds", "MyMod@1"), "MyMod", "1.0.0", 1, map[string]string{
		"mods/mymod/crate": `entityDef mods/mymod/crate { inherit = "snapmaps/props/stock_crate"; }`,
	})
	hyphenHash := makePreSaltBundle(t, filepath.Join(data, "mods", ".builds", "my-mod@1"), "my-mod", "1.0.0", 1, map[string]string{
		"mods/my_mod/door": `entityDef mods/my_mod/door { inherit = "snapmaps/props/stock_crate"; }`,
	})
	p := tinyResolver(t, data, nil)
	p.doom = doom

	r1, err := p.row(earlierObject{
		"id": pinJSON("MyMod"), "version": pinJSON("1.0.0"), "build": pinJSON(1),
		"bundle": pinJSON(mixedHash), "names": pinJSON([]string{"mods/MYMOD/crate"}),
	})
	if err != nil {
		t.Fatalf("resolve mixed-case MyMod row: %v", err)
	}
	if u, _ := rowUnits(r1); u["entities/crate"] == "" || r1["unavailable"] != nil {
		t.Fatalf("expected entities/crate resolved for MyMod, got %s", pinJSON(r1))
	}

	r2, err := p.row(earlierObject{
		"id": pinJSON("my-mod"), "version": pinJSON("1.0.0"), "build": pinJSON(1),
		"bundle": pinJSON(hyphenHash), "names": pinJSON([]string{"mods/my_mod/door"}),
	})
	if err != nil {
		t.Fatalf("resolve hyphen-folded my-mod row: %v", err)
	}
	if u, _ := rowUnits(r2); u["entities/door"] == "" || r2["unavailable"] != nil {
		t.Fatalf("expected entities/door resolved for my-mod, got %s", pinJSON(r2))
	}
}

func TestEarlierCarrierZipBombLimit(t *testing.T) {
	// Build a valid ZIP whose deflate stream expands to 4096 bytes, then spoof its header
	// UncompressedSize to 16 so unpack must stop at 17 bytes via io.LimitReader.
	var raw bytes.Buffer
	zw := zip.NewWriter(&raw)
	w, err := zw.Create("payload.txt")
	if err != nil {
		t.Fatal(err)
	}
	payload := bytes.Repeat([]byte("A"), 4096)
	if _, err := w.Write(payload); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	zb := raw.Bytes()
	// Patch local file header uncompressed size (offset 22) and central directory uncompressed size.
	binary.LittleEndian.PutUint32(zb[22:26], 16)
	cd := bytes.Index(zb, []byte{'P', 'K', 1, 2})
	if cd < 0 {
		t.Fatal("missing central directory header")
	}
	binary.LittleEndian.PutUint32(zb[cd+24:cd+28], 16)

	sum := sha256.Sum256(zb)
	c := &earlierCarrier{
		key:    "bomb",
		digest: hex.EncodeToString(sum[:8]),
		total:  1,
		parts:  map[int]string{0: base64.StdEncoding.EncodeToString(zb)},
	}
	work := t.TempDir()
	err = c.unpack(work)
	if err == nil {
		t.Fatal("expected spoofed zip bomb entry to be rejected")
	}
	info, statErr := os.Stat(filepath.Join(work, "source", "payload.txt"))
	if statErr == nil && info.Size() > 17 {
		t.Fatalf("unpack wrote %d bytes before stopping; expected <= 17", info.Size())
	}
}

func TestEarlierCarrierAllowsLargeEmbeddedPackage(t *testing.T) {
	// Embedded beta.6-beta.19 packages can hold compressible assets (e.g. .mega2)
	// whose uncompressed size exceeds 64 MiB. Unpacking must not enforce artificial caps.
	const largeSize = 65 << 20
	var raw bytes.Buffer
	zw := zip.NewWriter(&raw)
	w, err := zw.Create("assets/large.mega2")
	if err != nil {
		t.Fatal(err)
	}
	chunk := make([]byte, 1<<20)
	for range 65 {
		if _, err := w.Write(chunk); err != nil {
			t.Fatal(err)
		}
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	zb := raw.Bytes()
	sum := sha256.Sum256(zb)
	c := &earlierCarrier{
		key:    "large",
		digest: hex.EncodeToString(sum[:8]),
		total:  1,
		parts:  map[int]string{0: base64.StdEncoding.EncodeToString(zb)},
	}
	work := t.TempDir()
	if err := c.unpack(work); err != nil {
		t.Fatalf("unpack rejected legitimate >64 MiB embedded asset: %v", err)
	}
	info, err := os.Stat(filepath.Join(work, "source", "assets", "large.mega2"))
	if err != nil {
		t.Fatal(err)
	}
	if info.Size() != largeSize {
		t.Fatalf("unpacked size = %d, want %d", info.Size(), largeSize)
	}
}

func TestCopyMigrationFileReplacesReadOnlyWindows(t *testing.T) {
	if runtime.GOOS != "windows" {
		t.Skip("Windows read-only replacement check")
	}
	dir := t.TempDir()
	dst := filepath.Join(dir, "target.json")
	src := filepath.Join(dir, "staged.json")
	writeF(t, dst, "old-content")
	writeF(t, src, "new-content")
	before, err := fileSHA256(dst)
	if err != nil {
		t.Fatal(err)
	}
	if err := os.Chmod(dst, 0o444); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = os.Chmod(dst, 0o644) })
	if err := copyMigrationFile(src, dst, before); err != nil {
		t.Fatalf("copyMigrationFile on read-only destination: %v", err)
	}
	if got := readF(t, dst); got != "new-content" {
		t.Fatalf("expected replaced content, got %q", got)
	}
}

func TestLibraryMigrationSkipsCorruptDocumentAndMigratesRest(t *testing.T) {
	data := t.TempDir()
	rawDir := filepath.Join(data, "rawmaps")
	bad := filepath.Join(rawDir, "corrupt.json")
	good := filepath.Join(rawDir, "good.json")
	badBody := `{"~type":"idSnapMap","snapmap-plus":{not-valid-json`
	writeF(t, bad, badBody)
	writeF(t, good, `{"~type":"idSnapMap","entities":[],"snapmap-plus":{"format":1,"settings":{"bounds":"1;32671"}}}`)

	plan, cleanup, err := preparePlayerMigration("", data, "")
	defer cleanup()
	if err != nil {
		t.Fatalf("corrupt rawmap aborted entire migration: %v", err)
	}
	if len(plan.Skipped) != 1 || !strings.Contains(plan.Skipped[0].Path, "corrupt.json") {
		t.Fatalf("expected corrupt.json to be skipped, got %+v", plan.Skipped)
	}
	if err := plan.commit(); err != nil {
		t.Fatalf("commit failed: %v", err)
	}
	if !strings.Contains(readF(t, good), `"format":3`) {
		t.Fatalf("good.json was not migrated: %s", readF(t, good))
	}
	if readF(t, bad) != badBody {
		t.Fatalf("corrupt.json was modified")
	}
}

func TestLibraryMigrationSkipsDuplicateOverrideAndBrokenMod(t *testing.T) {
	data := t.TempDir()
	// Existing mod in mods\airlock plus a leftover beta.20-26 duplicate in overrides\airlock.
	writeF(t, filepath.Join(data, "mods", "airlock", "mod.json"), `{"id":"airlock","name":"Airlock"}`)
	writeF(t, filepath.Join(data, "mods", "airlock", "assets", "generated", "decls", "material", "mods", "airlock", "door.decl"), "{\n}\n")
	writeF(t, filepath.Join(data, "overrides", "airlock", "package.json"), `{"id":"airlock","name":"Airlock Old"}`)
	writeF(t, filepath.Join(data, "overrides", "airlock", "decls", "material", "door.decl"), "{\n}\n")
	// A second valid mod that must still migrate even when overrides\airlock and mods\broken are present.
	writeF(t, filepath.Join(data, "mods", "goodmod", "mod.json"), `{"id":"goodmod","name":"Good Mod"}`)
	writeF(t, filepath.Join(data, "mods", "goodmod", "assets", "generated", "decls", "material", "mods", "goodmod", "mat.decl"), "{\n}\n")
	// A broken mod folder with invalid JSON beside assets/.
	writeF(t, filepath.Join(data, "mods", "broken", "mod.json"), `{not valid json`)
	writeF(t, filepath.Join(data, "mods", "broken", "assets", "generated", "decls", "material", "mods", "broken", "x.decl"), "{\n}\n")

	plan, cleanup, err := preparePlayerMigration("", data, "")
	defer cleanup()
	if err != nil {
		t.Fatalf("duplicate override or broken mod aborted migration: %v", err)
	}
	if len(plan.Skipped) != 2 {
		t.Fatalf("expected 2 skipped items (overrides\\airlock and mods\\broken), got %+v", plan.Skipped)
	}
	if err := plan.commit(); err != nil {
		t.Fatalf("commit failed: %v", err)
	}
	if !exists(filepath.Join(data, "mods", "airlock", "materials", "door.decl")) {
		t.Fatal("mods\\airlock did not migrate")
	}
	if !exists(filepath.Join(data, "mods", "goodmod", "materials", "mat.decl")) {
		t.Fatal("mods\\goodmod did not migrate")
	}
	if readF(t, filepath.Join(data, "overrides", "airlock", "package.json")) != `{"id":"airlock","name":"Airlock Old"}` {
		t.Fatal("skipped overrides\\airlock was modified")
	}
	if readF(t, filepath.Join(data, "mods", "broken", "mod.json")) != `{not valid json` {
		t.Fatal("skipped mods\\broken was modified")
	}
}

func TestPerRowIsolationMalformedRowControlCharAndCorruptRetry(t *testing.T) {
	data := t.TempDir()
	doom := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/props/stock_crate", "s1", 1, 1, 1, 0},
	).doom
	keepHash := makePreSaltBundle(t, filepath.Join(data, "mods", ".builds", "keep.mod@1"), "keep.mod", "1.0.0", 1, map[string]string{
		"mods/keep.mod/crate": `entityDef mods/keep.mod/crate { inherit = "snapmaps/props/stock_crate"; }`,
	})
	keepRow := earlierObject{
		"id": pinJSON("keep.mod"), "version": pinJSON("1.0.0"), "build": pinJSON(1),
		"bundle": pinJSON(keepHash), "names": pinJSON([]string{"mods/keep.mod/crate"}),
	}
	// Plant a corrupt retry zip matching keepRow's retryKey so resolveRowRecoverable must ignore it and still resolve keep.mod.
	corruptZip := []byte("not a valid zip")
	corruptSum := fmt.Sprintf("%x", sha256.Sum256(corruptZip))
	writeF(t, filepath.Join(data, "cache", "migration-units", retryKey(keepRow)+"-"+corruptSum+".zip"), string(corruptZip))

	// Include a malformed mod row (bad bundle hash) and a non-object element alongside keepRow.
	raw := pinJSON(map[string]any{
		"~type": "idSnapMap",
		"entities": []any{
			recoverySnapEntity(0, "snapmaps/props/stock_crate"),
			recoverySnapEntity(1, "mods/keep.mod/crate"),
			recoverySnapEntity(2, "mods/malformed.mod/bad"),
		},
		"snapmap-plus": map[string]any{
			"format": 1,
			"mods": []any{
				keepRow,
				map[string]any{"id": "malformed.mod", "bundle": "not-a-hash", "names": []string{"mods/malformed.mod/bad"}},
				"stray-non-object-row",
			},
		},
	})

	p := tinyResolver(t, data, nil)
	p.doom = doom
	res, err := p.migrateDocument(raw, nil, "Maps")
	if err != nil {
		t.Fatalf("migrateDocument with corrupt retry + malformed row: %v", err)
	}
	if !res.changed || res.vanilla {
		t.Fatalf("expected partial modded migration keeping keep.mod, got changed=%v vanilla=%v", res.changed, res.vanilla)
	}
	if !bytes.Contains(res.body, []byte("mods/"+earlierSalt("keep.mod")+"/crate")) || bytes.Contains(res.body, []byte("malformed.mod")) {
		t.Fatalf("unexpected output: %s", res.body)
	}

	// Control characters in a root name must record as unavailable instead of aborting slice().
	ctrlRow := earlierObject{
		"id": pinJSON("keep.mod"), "version": pinJSON("1.0.0"), "build": pinJSON(1),
		"bundle": pinJSON(keepHash), "names": pinJSON([]string{"mods/keep.mod/crate", "bad\tname\nctrl"}),
	}
	sliced, err := p.row(ctrlRow)
	if err != nil {
		t.Fatalf("slice() aborted on control-char root name: %v", err)
	}
	if units, _ := rowUnits(sliced); units["entities/crate"] == "" || sliced["unavailable"] == nil {
		t.Fatalf("expected valid crate sliced and control-char root marked unavailable: %s", pinJSON(sliced))
	}
}

func TestTolerantShardsAndPerNavKeyRecovery(t *testing.T) {
	data := t.TempDir()
	doom := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/props/stock_crate", "s1", 1, 1, 1, 0},
	).doom
	keepHash := makePreSaltBundle(t, filepath.Join(data, "mods", ".builds", "keep.mod@1"), "keep.mod", "1.0.0", 1, map[string]string{
		"mods/keep.mod/crate": `entityDef mods/keep.mod/crate { inherit = "snapmaps/props/stock_crate"; }`,
	})
	keepRow := earlierObject{
		"id": pinJSON("keep.mod"), "version": pinJSON("1.0.0"), "build": pinJSON(1),
		"bundle": pinJSON(keepHash), "names": pinJSON([]string{"mods/keep.mod/crate"}),
	}
	// Missing shard 1 of 2 (smpmod1.0.2 present, smpmod1.1.2 missing), plus a corrupt shard, plus 1 valid nav + 1 corrupt nav.
	vars := []map[string]any{
		{"info": map[string]any{"~type": "snapVarInfo_t", "name": "smpmod1.0.2"}, "initialValue": string(pinJSON(keepRow))},
		{"info": map[string]any{"~type": "snapVarInfo_t", "name": "smpmod1.1.2"}, "initialValue": "{not json"},
		{"info": map[string]any{"~type": "snapVarInfo_t", "name": "smnav1.cat/good.monster48.0.2.b5d4045c3f466fa9.0123456789abcdef"}, "initialValue": "QU"},
		{"info": map[string]any{"~type": "snapVarInfo_t", "name": "smnav1.cat/good.monster48.1.2.b5d4045c3f466fa9.0123456789abcdef"}, "initialValue": "JD"},
		{"info": map[string]any{"~type": "snapVarInfo_t", "name": "smnav1.cat/bad.monster48.0.1.b5d4045c3f466fa8.0123456789abcdef"}, "initialValue": "QUJD"},
	}
	raw := pinJSON(map[string]any{
		"~type": "idSnapMap",
		"variables": map[string]any{
			"allocCount": []int{0, 0, 0, 0, len(vars)},
			"string":     vars,
		},
		"entities": []any{
			recoverySnapEntity(0, "snapmaps/props/stock_crate"),
			recoverySnapEntity(1, "mods/keep.mod/crate"),
		},
	})
	p := tinyResolver(t, data, nil)
	p.doom = doom
	res, err := p.migrateDocument(raw, nil, "Maps")
	if err != nil {
		t.Fatalf("tolerant shards + mixed nav failed: %v", err)
	}
	if !res.changed || res.vanilla {
		t.Fatalf("expected modded recovery, got changed=%v vanilla=%v", res.changed, res.vanilla)
	}
	if bytes.Contains(res.body, []byte("smpmod1.")) || bytes.Contains(res.body, []byte("smnav1.")) || bytes.Contains(res.body, []byte("cat/bad")) {
		t.Fatalf("dead shards or corrupt nav remained: %s", res.body)
	}
	if !bytes.Contains(res.body, []byte(`"cat/good"`)) || !bytes.Contains(res.body, []byte("mods/"+earlierSalt("keep.mod")+"/crate")) {
		t.Fatalf("valid nav or mod lost: %s", res.body)
	}
}

func TestRewriteArchiveDiskFallbackCorruptUnitsAndExtraJSON(t *testing.T) {
	requireWindowsSlicer(t)
	data := t.TempDir()
	doom := vanillaTestPins(t,
		testResource{"entityDef", "snapmaps/props/stock_crate", "s1", 1, 1, 1, 0},
	).doom

	// Healthy keep.mod exists on disk (same canonical hash as the damaged ZIP copy).
	diskKeepDir := filepath.Join(data, "mods", ".builds", "keep.mod@1")
	keepHash := makePreSaltBundle(t, diskKeepDir, "keep.mod", "1.0.0", 1, map[string]string{
		"mods/keep.mod/crate": `entityDef mods/keep.mod/crate { inherit = "snapmaps/props/stock_crate"; }`,
	})
	// Unused bundle also carried in ZIP.
	unusedDir := filepath.Join(t.TempDir(), "unused")
	_ = makePreSaltBundle(t, unusedDir, "unused.mod", "1.0.0", 1, map[string]string{
		"mods/unused.mod/item": `entityDef mods/unused.mod/item { inherit = "snapmaps/props/stock_crate"; }`,
	})

	rows := []earlierObject{
		{"id": pinJSON("keep.mod"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(keepHash), "names": pinJSON([]string{"mods/keep.mod/crate"})},
	}
	mapBody := makeRecoveryMap(t, rows, nil, []map[string]any{
		recoverySnapEntity(0, "snapmaps/props/stock_crate"),
		recoverySnapEntity(1, "mods/keep.mod/crate"),
	}, nil)

	// Pre-resolve keep.mod once to learn its unit hash so we can plant a corrupt pre-existing units/<hash>.json in the ZIP.
	probe := tinyResolver(t, data, nil)
	probe.doom = doom
	probeRow, err := probe.row(rows[0])
	if err != nil {
		t.Fatalf("probe.row: %v", err)
	}
	probeUnits, _ := rowUnits(probeRow)
	crateUnitHash := probeUnits["entities/crate"]
	if !pinHash(crateUnitHash) {
		t.Fatalf("unexpected probe unit hash: %q", crateUnitHash)
	}

	var zipBuf bytes.Buffer
	zw := zip.NewWriter(&zipBuf)
	addEntry := func(name string, body []byte) {
		t.Helper()
		w, err := zw.Create(name)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(body); err != nil {
			t.Fatal(err)
		}
	}
	addEntry("Room.json", mapBody)
	addEntry("info.json", []byte(`{"note":"extra non-snapmap json"}`))
	addEntry("export.json", []byte(`{malformed obsolete export index`))
	addEntry("unrelated.meta.json", []byte(`{"desc":"wrong stem"}`))
	// Corrupt pre-existing unit entry with uppercase prefix that must be overwritten with verified bytes.
	addEntry("Units/"+crateUnitHash+".json", []byte("corrupt pre-existing unit"))
	// Carried keep.mod in ZIP has corrupt asset blob -> forces disk fallback for the exact same hash.
	addEntry("mods/keep.mod@1.0.0+1/bundle.canonical.json", []byte(readF(t, filepath.Join(diskKeepDir, "bundle.canonical.json"))))
	addEntry("mods/keep.mod@1.0.0+1/assets/generated/decls/entitydef/mods/keep.mod/crate.decl", []byte("corrupt zip blob"))
	// Unused carried bundle + broken carried bundle + stray file under mods/.
	addEntry("mods/unused.mod@1.0.0+1/bundle.canonical.json", []byte(readF(t, filepath.Join(unusedDir, "bundle.canonical.json"))))
	addEntry("mods/unused.mod@1.0.0+1/assets/generated/decls/entitydef/mods/unused.mod/item.decl", []byte(readF(t, filepath.Join(unusedDir, "assets/generated/decls/entitydef/mods/unused.mod/item.decl"))))
	addEntry("mods/badmeta@1/bundle.canonical.json", []byte(`{corrupt canonical`))
	addEntry("mods/readme.txt", []byte("stray non-bundle note"))
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	zipPath := filepath.Join(t.TempDir(), "resilient.zip")
	writeF(t, zipPath, zipBuf.String())

	parent := tinyResolver(t, data, nil)
	parent.doom = doom
	stage, err := olderArchive(zipPath, parent)
	if err != nil || stage != "Maps" {
		t.Fatalf("olderArchive = (%q, %v), want (Maps, nil)", stage, err)
	}
	var rewritten bytes.Buffer
	res, err := parent.rewriteArchive(zipPath, "Maps", &rewritten)
	if err != nil {
		t.Fatalf("rewriteArchive failed on disk-fallback / badCarried / corrupt unit archive: %v", err)
	}
	if !res.changed || res.vanilla {
		t.Fatalf("expected modded rewritten archive, got changed=%v vanilla=%v", res.changed, res.vanilla)
	}
	zr, err := zip.NewReader(bytes.NewReader(rewritten.Bytes()), int64(rewritten.Len()))
	if err != nil {
		t.Fatal(err)
	}
	unitVerified := false
	for _, f := range zr.File {
		low := strings.ToLower(f.Name)
		if strings.HasPrefix(low, "mods/") {
			t.Errorf("legacy mods/ entry remained: %s", f.Name)
		}
		if low == "units/"+crateUnitHash+".json" {
			b, err := earlierEntry(f)
			if err != nil {
				t.Fatal(err)
			}
			if fmt.Sprintf("%x", sha256.Sum256(b)) != crateUnitHash {
				t.Fatalf("pre-existing corrupt unit entry was not overwritten with verified bytes: %q", b)
			}
			unitVerified = true
		}
	}
	if !unitVerified {
		t.Fatalf("expected verified unit entry units/%s.json in rewritten archive", crateUnitHash)
	}
}
