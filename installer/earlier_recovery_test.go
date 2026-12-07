package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/json"
	"fmt"
	"path/filepath"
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
	if k := earlierReferenceKind("entitydef", "useableComponentDecl", "edit"); k != "weapon" {
		t.Fatalf("expected useableComponentDecl -> weapon, got %q", k)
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

