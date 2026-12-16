package main

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestG1RetiredModKeysStrippedFromAssetsAndAssetlessMods(t *testing.T) {
	data := t.TempDir()

	// Asset-backed beta mod carrying every retired key plus hud.schema and clip_events.
	withAssets := filepath.Join(data, "mods", "alpha")
	writeF(t, filepath.Join(withAssets, "assets", "generated", "decls", "entitydef", "mods", "alpha", "npc.decl"), "{}\n")
	writeF(t, filepath.Join(withAssets, "mod.json"), `{
		"id": "alpha",
		"key": "alpha-key",
		"name": "Alpha",
		"shadows": ["old"],
		"stock": ["base"],
		"scope": "map",
		"player": true,
		"extends": "base",
		"replaces": "other",
		"legacy": true,
		"composes": ["part"],
		"schema": "snapmap-plus.mod.v1",
		"hud": {"schema": "snapmap-plus.hud.v1", "widgets": []},
		"clip_events": [{"clip": "idle", "event": "ping"}]
	}`)

	// Asset-less beta mod carrying retired keys, hud.schema, clip_events, and a sidecar build.
	assetless := filepath.Join(data, "mods", "beta")
	writeF(t, filepath.Join(assetless, "mod.json"), `{
		"id": "beta",
		"key": "beta-key",
		"name": "Beta",
		"shadows": [],
		"stock": [],
		"scope": "global",
		"player": false,
		"extends": "none",
		"replaces": "none",
		"legacy": true,
		"composes": [],
		"schema": "snapmap-plus.mod.v1",
		"hud": {"schema": "snapmap-plus.hud.v1", "widgets": []},
		"clip_events": [{"clip": "walk", "event": "step"}],
		"snapmap-plus": {"format": 2, "salt": "abcdefgh"}
	}`)
	sideManifest := filepath.Join(assetless, ".build", "manifest.json")
	writeF(t, sideManifest, `{"format":2,"salt":"abcdefgh","rules":17,"files":[]}`)

	if err := convertEarlierData("", data); err != nil {
		t.Fatalf("first migration failed: %v", err)
	}

	for _, dir := range []string{withAssets, assetless} {
		var doc map[string]any
		raw := readF(t, filepath.Join(dir, "mod.json"))
		if err := json.Unmarshal([]byte(raw), &doc); err != nil {
			t.Fatalf("%s invalid json: %v", dir, err)
		}
		for _, retired := range earlierRetiredModKeys {
			if _, ok := doc[retired]; ok {
				t.Errorf("%s still contains retired key %q: %s", dir, retired, raw)
			}
		}
		if _, ok := doc["clip_events"]; ok {
			t.Errorf("%s still contains clip_events", dir)
		}
		if doc["animation_events"] == nil {
			t.Errorf("%s lost animation_events", dir)
		}
		hud, ok := doc["hud"].(map[string]any)
		if !ok {
			t.Fatalf("%s lost hud block", dir)
		}
		if _, hasSchema := hud["schema"]; hasSchema {
			t.Errorf("%s still contains hud.schema", dir)
		}
		block, ok := doc["snapmap-plus"].(map[string]any)
		if !ok {
			t.Fatalf("%s missing snapmap-plus identity", dir)
		}
		if salt, _ := block["salt"].(string); !modSalt.MatchString(salt) {
			t.Errorf("%s invalid salt %q", dir, salt)
		}
	}
	if exists(sideManifest) {
		t.Errorf("assetless sidecar manifest was not invalidated after stripping retired keys")
	}

	// Second run must be a no-op.
	plan, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatalf("second plan failed: %v", err)
	}
	if plan.ready() {
		t.Fatalf("second migration still had changes: %v", plan.Changes)
	}
}

func TestMigrateModsRepairsEarlierIdentity(t *testing.T) {
	r := newUpdateRig(t, "dev")
	if err := saveRecord(&installRecord{Version: "v1.0.0", DoomPath: r.doom, DoomBuild: build2024}); err != nil {
		t.Fatal(err)
	}
	tests := []struct{ dir, fields, wantSalt string }{
		{"retired", `"legacy":false`, ""},
		{"hud", `"hud":{"schema":1,"widgets":[]}`, ""},
		{"empty", `"snapmap-plus":{}`, ""},
		{"old", `"snapmap-plus":{"format":1,"campaign_cvars":{"g_test":"1"}}`, ""},
		{"old-build", `"snapmap-plus":{"format":1,"salt":"abcdefgh","rules":3}`, "abcdefgh"},
		{"saltless", `"snapmap-plus":{"format":3}`, ""},
		{"noninteger", `"snapmap-plus":{"format":2.5}`, ""},
		{"bad-salt", `"legacy":true,"snapmap-plus":{"format":2,"salt":"bad"}`, ""},
		{"alias", `"snapmapplus":{"format":1}`, ""},
		{"underscore", `"snapmap_plus":{"format":1,"salt":"a1234567"}`, "a1234567"},
		{"invalid", `"snapmap-plus":false`, ""},
		{"missing", `"schema":1,"snapmap-plus":{"format":2}`, ""},
		{"mixed", `"snapmap-plus":{"format":"2"},"snapmapplus":{"salt":"c1234567"}`, "c1234567"},
		{"old-id", `"id":"demo.old","snapmap-plus":{"format":1}`, earlierSalt("demo.old")},
		{"original", `"id":"demo.old","snapmap-plus":{"format":1,"salt":"b1234567"}`, "b1234567"},
		{"assets", `"snapmapplus":{"format":1}`, ""},
	}
	mods := filepath.Join(r.data, "mods")
	for _, tc := range tests {
		writeF(t, filepath.Join(mods, tc.dir, "mod.json"), `{"name":"Example",`+tc.fields+`}`)
		writeF(t, filepath.Join(mods, tc.dir, ".build", "manifest.json"), `{"stale":true}`)
	}
	writeF(t, filepath.Join(mods, "assets", "assets", "generated", "decls", "entitydef", "mods", "assets", "door.decl"), "{}")
	const fresh = `{"name": "Unbuilt"}`
	writeF(t, filepath.Join(mods, "fresh", "mod.json"), fresh)
	if err := runCommand("migrate", []string{"--mods", "--yes"}, false); err != nil {
		t.Fatal(err)
	}
	if got := readF(t, filepath.Join(mods, "fresh", "mod.json")); got != fresh {
		t.Fatalf("changed fresh descriptor: %s", got)
	}
	for _, tc := range tests {
		dir := filepath.Join(mods, tc.dir)
		doc, _, err := earlierDescriptor(dir)
		if err != nil {
			t.Fatal(err)
		}
		block, _ := doc["snapmap-plus"].(map[string]any)
		salt, _ := block["salt"].(string)
		if block["format"] != json.Number("2") || !modSalt.MatchString(salt) || tc.wantSalt != "" && tc.wantSalt != salt ||
			doc["name"] != "Example" || doc["snapmapplus"] != nil || doc["snapmap_plus"] != nil ||
			exists(filepath.Join(dir, ".build", "manifest.json")) || tc.dir == "old" && block["campaign_cvars"] == nil {
			t.Errorf("%s: invalid migrated identity or stale build: %v", tc.dir, doc)
		}
		if hud, _ := doc["hud"].(map[string]any); hud["schema"] != nil || doc["legacy"] != nil || doc["id"] != nil || doc["schema"] != nil {
			t.Errorf("%s: retired settings: %v", tc.dir, doc)
		}
	}
	if !exists(filepath.Join(mods, "assets", "entities", "door.decl")) {
		t.Error("asset conversion was skipped")
	}
	again, done, err := preparePlayerMigrationWithScope(r.doom, r.data, "", migrationScope{Mods: true})
	defer done()
	if err != nil || again.ready() || len(again.Skipped) != 0 {
		t.Fatalf("second pass: %+v (%v)", again, err)
	}
}

func TestG2G3VanillaPrefabMetaAndSnapmapPlusMigration(t *testing.T) {
	data := t.TempDir()

	// Vanilla prefab with .meta.json carrying empty mods.
	p1 := filepath.Join(data, "prefabs", "bench.json")
	m1 := filepath.Join(data, "prefabs", "bench.meta.json")
	writeF(t, p1, `{"~type":"idSnapEntityPrefab","entities":[]}`)
	writeF(t, m1, `{"desc":"Park bench","tags":["prop"],"mods":[]}`)

	// Vanilla prefab with .meta.json carrying format+description only (no mods key).
	p2 := filepath.Join(data, "prefabs", "crate.json")
	m2 := filepath.Join(data, "prefabs", "crate.meta.json")
	writeF(t, p2, `{"~type":"idSnapEntityPrefab","entities":[]}`)
	writeF(t, m2, `{"format":1,"description":"Wooden crate"}`)

	// Vanilla prefab with earlier "snapmapPlus" key and empty mods.
	p3 := filepath.Join(data, "prefabs", "lamp.json")
	writeF(t, p3, `{"~type":"idSnapEntityPrefab","entities":[],"snapmapPlus":{"format":1,"description":"Wall lamp","tags":["light"],"mods":[]}}`)

	if err := convertEarlierData("", data); err != nil {
		t.Fatalf("migration failed: %v", err)
	}
	if exists(m1) || exists(m2) {
		t.Fatalf("sidecar metadata files were not retired")
	}
	for _, tc := range []struct {
		file, desc string
	}{
		{p1, `"description":"Park bench"`},
		{p2, `"description":"Wooden crate"`},
		{p3, `"description":"Wall lamp"`},
	} {
		got := readF(t, tc.file)
		if strings.Contains(got, "snapmapPlus") {
			t.Errorf("%s still uses snapmapPlus: %s", tc.file, got)
		}
		if !strings.Contains(got, `"snapmap-plus":{`) || !strings.Contains(got, `"format":3`) || !strings.Contains(got, tc.desc) {
			t.Errorf("%s not upgraded to format 3: %s", tc.file, got)
		}
	}

	plan, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil || plan.ready() {
		t.Fatalf("prefab migration not idempotent: err=%v changes=%v", err, plan.Changes)
	}
}

func TestG4MultilayerProgramAndRule17RebuildAndInlineMaterialUpgrade(t *testing.T) {
	// 1. snapmapplus/multilayer/ shader program rewrite (outer + nested, comment ignored).
	src := "material demo/wall {\n" +
		"\t// ambientprogram snapmapplus/multilayer/commented\n" +
		"\tambientprogram snapmapplus/multilayer/terrain_blend\n" +
		"\tstageprogram \"snapmapplus/multilayer/pbr_blend\"\n" +
		"\t{\n" +
		"\t\tprogram snapmapplus/multilayer/stage_pass\n" +
		"\t}\n" +
		"}\n"
	out, err := upgradeEarlierMaterial([]byte(src))
	if err != nil {
		t.Fatalf("upgradeEarlierMaterial failed: %v", err)
	}
	got := string(out)
	for _, want := range []string{
		"// ambientprogram snapmapplus/multilayer/commented",
		"ambientprogram snapmapplus/layered/terrain_blend",
		`stageprogram "snapmapplus/layered/pbr_blend"`,
		"program snapmapplus/layered/stage_pass",
	} {
		if !strings.Contains(got, want) {
			t.Errorf("missing %q in:\n%s", want, got)
		}
	}

	// 2. Pre-rule-17 campaign manifest invalidation vs non-stock and rule-17 manifests.
	data := t.TempDir()
	oldCampaign := filepath.Join(data, "mods", "oldcamp")
	writeF(t, filepath.Join(oldCampaign, "mod.json"), `{"name":"OldCamp","snapmap-plus":{"format":2,"salt":"a1234567"}}`)
	oldManifest := filepath.Join(oldCampaign, ".build", "manifest.json")
	writeF(t, oldManifest, `{"format":2,"salt":"a1234567","rules":16,"files":[{"path":"native/x.decl","stock":{"sha256":"`+strings.Repeat("a", 64)+`","source":"base"}}]}`)

	noStock := filepath.Join(data, "mods", "nostock")
	writeF(t, filepath.Join(noStock, "mod.json"), `{"name":"NoStock","snapmap-plus":{"format":2,"salt":"b1234567"}}`)
	noStockManifest := filepath.Join(noStock, ".build", "manifest.json")
	writeF(t, noStockManifest, `{"format":2,"salt":"b1234567","rules":16,"files":[]}`)

	currentRule := filepath.Join(data, "mods", "currule")
	writeF(t, filepath.Join(currentRule, "mod.json"), `{"name":"CurRule","snapmap-plus":{"format":2,"salt":"c1234567"}}`)
	curManifest := filepath.Join(currentRule, ".build", "manifest.json")
	writeF(t, curManifest, `{"format":2,"salt":"c1234567","rules":17,"files":[{"path":"native/x.decl","stock":{"sha256":"`+strings.Repeat("b", 64)+`","source":"base"}}]}`)

	if err := convertEarlierData("", data); err != nil {
		t.Fatalf("rule-17 migration failed: %v", err)
	}
	if exists(oldManifest) {
		t.Errorf("pre-rule-17 campaign manifest was not invalidated")
	}
	if !exists(noStockManifest) {
		t.Errorf("non-stock rule-16 manifest should not be invalidated")
	}
	if !exists(curManifest) {
		t.Errorf("rule-17 manifest should not be invalidated")
	}

	// 3. Inline format-2 bundle staging upgrades legacy materials and marks bundle for rebuild.
	folder := t.TempDir()
	matBody := []byte("material mods/a1234567/old {\n\tstageprogram snapmapplus/eternal/uberparticles\n}\n")
	sum := sha256.Sum256(matBody)
	matHash := hex.EncodeToString(sum[:])
	writeF(t, filepath.Join(folder, "materials", "old.decl"), string(matBody))
	b := &earlierBundle{
		folder:     folder,
		id:         "a1234567",
		inline:     true,
		assets:     false,
		descriptor: []byte(`{"name":"Inline","snapmap-plus":{"format":2,"salt":"a1234567"}}`),
		block:      []byte(`{"format":2,"salt":"a1234567","rules":17}`),
		files:      []earlierBlob{{Path: "materials/old.decl", SHA256: matHash, Size: int64(len(matBody))}},
	}
	pins := newEarlierPins(data, "", nil)
	work := t.TempDir()
	if _, err := pins.stage(b, work); err != nil {
		t.Fatalf("stage failed: %v", err)
	}
	if !b.upgraded {
		t.Fatalf("expected inline bundle with legacy material to be marked upgraded")
	}
	stagedMat := readF(t, filepath.Join(work, "mod", "materials", "old.decl"))
	if !strings.Contains(stagedMat, "snapmapplus/particles/uberparticles") {
		t.Errorf("staged material was not upgraded: %s", stagedMat)
	}
	if exists(filepath.Join(work, "mod", ".build", "manifest.json")) {
		t.Errorf("stale manifest should not be written when material was upgraded")
	}
}

func TestG5RetireVerifiedMapModsAndKeepUnverified(t *testing.T) {
	data := t.TempDir()

	// Verified pre-salt bundle inside mods\maps\old-map\alpha.
	verifiedDir := filepath.Join(data, "mods", "maps", "old-map", "alpha")
	assetBody := []byte("{}\n")
	assetSum := sha256.Sum256(assetBody)
	assetHash := hex.EncodeToString(assetSum[:])
	writeF(t, filepath.Join(verifiedDir, "assets", "generated", "decls", "entitydef", "mods", "alpha", "npc.decl"), string(assetBody))
	canon := map[string]any{
		"format":  1,
		"id":      "alpha",
		"version": "1.0.0",
		"build":   1,
		"files": []map[string]any{
			{
				"path":    "assets/generated/decls/entitydef/mods/alpha/npc.decl",
				"request": "generated/decls/entitydef/mods/alpha/npc.decl",
				"sha256":  assetHash,
				"size":    len(assetBody),
			},
		},
	}
	canonRaw, _ := json.Marshal(canon)
	canonSum := sha256.Sum256(canonRaw)
	canon["bundle"] = hex.EncodeToString(canonSum[:])
	bundleRaw, _ := json.Marshal(canon)
	writeF(t, filepath.Join(verifiedDir, "bundle.canonical.json"), string(canonRaw))
	writeF(t, filepath.Join(verifiedDir, "bundle.json"), string(bundleRaw))

	// Unverified folder inside mods\maps\broken.
	brokenDir := filepath.Join(data, "mods", "maps", "broken")
	writeF(t, filepath.Join(brokenDir, "mod.json"), `{"name":"Broken","snapmap-plus":{"format":2,"salt":"z1234567","rules":7,"build":"notahash"}}`)

	plan, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatalf("plan failed: %v", err)
	}
	if len(plan.Deferred) == 0 {
		t.Fatalf("expected deferred warning for unverified mods\\maps folder")
	}
	if err := plan.commit(); err != nil {
		t.Fatalf("commit failed: %v", err)
	}
	if exists(verifiedDir) || exists(filepath.Dir(verifiedDir)) {
		t.Errorf("verified mods\\maps bundle was not retired")
	}
	if !exists(filepath.Join(brokenDir, "mod.json")) {
		t.Errorf("unverified mods\\maps folder should be preserved")
	}
}

func TestG6OGSnapHakAndOpenSnapHakNonModdedData(t *testing.T) {
	r := newUpdateRig(t, "dev")

	// OG SnapHak vanilla prefab, vanilla rawmap, and locale string files.
	ogHome := filepath.Join(os.Getenv("USERPROFILE"), "snaphak")
	ogPrefab := filepath.Join(ogHome, "prefabs", "arch.json")
	ogPrefabBody := `{"~type":"idSnapEntityPrefab","entities":[]}`
	writeF(t, ogPrefab, ogPrefabBody)

	ogRawmap := filepath.Join(ogHome, "rawmap.json")
	ogRawmapBody := `{"~type":"idSnapMap","entities":[]}`
	writeF(t, ogRawmap, ogRawmapBody)

	ogEnStrings := filepath.Join(ogHome, "strings", "en.json")
	ogFrStrings := filepath.Join(ogHome, "strings", "fr.json")
	writeF(t, ogEnStrings, `{"str_hello":"Hello"}`)
	writeF(t, ogFrStrings, `{"str_hello":"Bonjour","other":"Autre"}`)

	// open-snaphak config.json with a retired key.
	openHome := filepath.Join(os.Getenv("LOCALAPPDATA"), "open-snaphak")
	openCfg := filepath.Join(openHome, "config.json")
	openCfgBody := `{"schema_version":1,"settings":{"mods.upload_confirmed":true,"theme":"dark"}}`
	writeF(t, openCfg, openCfgBody)

	if err := convertEarlierData(r.doom, r.data); err != nil {
		t.Fatalf("migration failed: %v", err)
	}

	// Vanilla prefab and rawmap copied non-destructively (originals kept).
	if readF(t, filepath.Join(r.data, "prefabs", "arch.json")) != ogPrefabBody {
		t.Errorf("OG SnapHak vanilla prefab not copied")
	}
	if readF(t, ogPrefab) != ogPrefabBody {
		t.Errorf("OG SnapHak original prefab should remain untouched")
	}
	if readF(t, filepath.Join(r.data, "rawmaps", "rawmap.json")) != ogRawmapBody {
		t.Errorf("OG SnapHak vanilla rawmap not copied")
	}
	if readF(t, ogRawmap) != ogRawmapBody {
		t.Errorf("OG SnapHak original rawmap should remain untouched")
	}

	// Legacy catalogs merge into one table.
	if got := readF(t, filepath.Join(r.data, "mods", "my-overrides", "editor", "strings.json")); !strings.Contains(got, `"Hello"`) {
		t.Errorf("en.json strings not migrated: %s", got)
	}
	if got := readF(t, filepath.Join(r.data, "mods", "my-overrides", "editor", "strings.json")); !strings.Contains(got, `"Autre"`) || strings.Contains(got, "Bonjour") {
		t.Errorf("fr.json strings not migrated: %s", got)
	}

	// open-snaphak config.json adopted and cleaned, original kept.
	adoptedCfg := readF(t, filepath.Join(r.data, "config.json"))
	if strings.Contains(adoptedCfg, "mods.upload_confirmed") || !strings.Contains(adoptedCfg, `"theme":"dark"`) {
		t.Errorf("adopted config.json unexpected: %s", adoptedCfg)
	}
	if readF(t, openCfg) != openCfgBody {
		t.Errorf("open-snaphak config.json should remain untouched")
	}
}

func TestG6OpenLibraryCopyAndPrecedence(t *testing.T) {
	for _, tc := range []struct {
		rel, body     string
		maps, prefabs int
	}{
		{"rawmap.json", `{"instances":[],"entities":[]}`, 1, 0},
		{`prefabs\rooms\arena.json`, `{"~type":"idSnapEntityPrefab","entities":[]}`, 0, 1},
	} {
		t.Run(tc.rel, func(t *testing.T) {
			r := newUpdateRig(t, "dev")
			src := filepath.Join(os.Getenv("LOCALAPPDATA"), "open-snaphak", tc.rel)
			dst := filepath.Join(r.data, tc.rel)
			if tc.rel == "rawmap.json" {
				dst = filepath.Join(r.data, "rawmaps", "rawmap.json")
			}
			og := filepath.Join(os.Getenv("USERPROFILE"), "snaphak", tc.rel)
			writeF(t, src, tc.body)
			writeF(t, og, tc.body+"\n")
			if !hasPendingOrPre10Content(r.doom, r.data) {
				t.Error("did not offer legacy library migration")
			}
			plan, done, err := preparePlayerMigration(r.doom, r.data, "")
			defer done()
			if err != nil || plan.Maps != tc.maps || plan.Prefabs != tc.prefabs || len(plan.Skipped) > 0 {
				t.Fatalf("wrong preview: %+v, %v", plan, err)
			}
			if err = plan.commit(); err != nil {
				t.Fatal(err)
			}
			if readF(t, dst) != tc.body || hasPendingOrPre10Content(r.doom, r.data) {
				t.Error("did not copy once in priority order")
			}
			writeF(t, dst, tc.body+"  ")
			if err := convertEarlierData(r.doom, r.data); err != nil {
				t.Fatal(err)
			}
			if readF(t, dst) != tc.body+"  " || readF(t, src) != tc.body || readF(t, og) != tc.body+"\n" {
				t.Error("overwrote player data")
			}
		})
	}
}

func TestG6LegacyLocaleFiles(t *testing.T) {
	r := newUpdateRig(t, "dev")
	src := filepath.Join(os.Getenv("LOCALAPPDATA"), "open-snaphak", "strings")
	writeF(t, filepath.Join(src, "pt_br.json"), `{"welcome":"Ola","ptOnly":"Unico"}`)
	writeF(t, filepath.Join(src, "en.json"), `{"welcome":"Hello"}`)
	writeF(t, filepath.Join(src, "strids.json"), `{"welcome":"Earlier","extra":"Extra"}`)
	writeF(t, filepath.Join(src, "notes.json"), `{"welcome":"unrelated","notesOnly":"Notes"}`)
	writeF(t, filepath.Join(src, "it.json"), `[]`)
	if err := convertEarlierData(r.doom, r.data); err != nil {
		t.Fatal(err)
	}
	dst := filepath.Join(r.data, "mods", "my-overrides", "editor", "strings.json")
	var words map[string]string
	if err := json.Unmarshal([]byte(readF(t, dst)), &words); err != nil || len(words) != 4 || words["welcome"] != "Hello" || words["extra"] != "Extra" || words["notesOnly"] != "Notes" || words["ptOnly"] != "Unico" {
		t.Fatalf("merged labels %v, error %v", words, err)
	}
	if !exists(filepath.Join(src, "it.json")) || exists(filepath.Join(src, "notes.json")) {
		t.Error("invalid table should stay, valid arbitrary filename should migrate")
	}
	if hasPendingOrPre10Content(r.doom, r.data) {
		t.Error("unusable catalogs prompted for migration again")
	}
}

func TestG6ConfigAdoptionOrder(t *testing.T) {
	const current = `{"schema_version":1,"settings":{"name":"current"}}`
	const open = `{"schema_version":1,"settings":{"name":"open"}}`
	const og = `{"schema_version":1,"settings":{"name":"og","mods.upload_confirmed":true}}`
	const clean = `{"schema_version":1,"settings":{"name":"og"}}`
	const future = `{"schema_version":9,"settings":{}}`
	for _, tc := range []struct{ name, installed, prior, original, want string }{
		{"original alone", "", "", og, clean},
		{"prefer open", "", open, og, open},
		{"unsupported open", "", future, og, clean},
		{"broken open", "", "{", og, clean},
		{"ambiguous open", "", `{"schema_version":1,"settings":{},"settings":{}}`, og, clean},
		{"none supported", "", future, "{", ""},
		{"keep current", current, open, og, current},
		{"keep unknown current", future, open, og, future},
	} {
		t.Run(tc.name, func(t *testing.T) {
			r := newUpdateRig(t, "dev")
			dst := filepath.Join(r.data, "config.json")
			older := map[string]string{
				filepath.Join(os.Getenv("LOCALAPPDATA"), "open-snaphak", "config.json"): tc.prior,
				filepath.Join(os.Getenv("USERPROFILE"), "snaphak", "config.json"):       tc.original,
			}
			for path, body := range older {
				if body != "" {
					writeF(t, path, body)
				}
			}
			if tc.installed != "" {
				writeF(t, dst, tc.installed)
			}
			if pending := hasPendingOrPre10Content(r.doom, r.data); pending != (tc.installed != tc.want) {
				t.Errorf("pending config migration = %v", pending)
			}
			if err := convertEarlierData(r.doom, r.data); err != nil {
				t.Fatal(err)
			}
			if (tc.want == "" && exists(dst)) || (tc.want != "" && readF(t, dst) != tc.want) {
				t.Errorf("unexpected config, want %q", tc.want)
			}
			for path, body := range older {
				if body != "" && readF(t, path) != body {
					t.Errorf("changed %s", path)
				}
			}
			if hasPendingOrPre10Content(r.doom, r.data) {
				t.Error("offered config migration again")
			}
		})
	}
}

func TestG7LegacyINIsAndDoomFolderForeignAndBaseOverrides(t *testing.T) {
	// 1. doomlegacymod.ini / snaphak.ini removed only when a legacy marker is present.
	doom := t.TempDir()
	writeF(t, filepath.Join(doom, "doomlegacymod.ini"), "[legacy]\n")
	writeF(t, filepath.Join(doom, "snaphak.ini"), "[sh]\n")
	if got := detectLegacy(doom); len(got) != 0 {
		t.Fatalf("extras alone should not trigger legacy detection: %v", got)
	}
	writeF(t, filepath.Join(doom, "snaphak_algo.dll"), "marker")
	got := detectLegacy(doom)
	if len(got) != 3 {
		t.Fatalf("expected 3 legacy files, got %v", got)
	}
	removeLegacy(doom, got)
	for _, rel := range []string{"snaphak_algo.dll", "doomlegacymod.ini", "snaphak.ini"} {
		if exists(filepath.Join(doom, rel)) {
			t.Errorf("%s was not removed", rel)
		}
	}

	// 2. cleanDoomFolder reports unrecognized DOOM\snaphak\* and DOOM\base\generated\ as foreign.
	writeF(t, filepath.Join(doom, "snaphak", "custom_note.txt"), "keep")
	writeF(t, filepath.Join(doom, "base", "generated", "decls", "material", "loose.decl"), "loose")
	rec := &installRecord{}
	tidy := cleanDoomFolder(doom, buildPair(""), newOwnership(doom, rec, nil), rec)
	hasSnapHakNote, hasBaseGen := false, false
	for _, f := range tidy.foreign {
		if strings.EqualFold(f, filepath.Join("snaphak", "custom_note.txt")) {
			hasSnapHakNote = true
		}
		if strings.EqualFold(f, filepath.Join("base", "generated")+`\`) {
			hasBaseGen = true
		}
	}
	if !hasSnapHakNote || !hasBaseGen {
		t.Fatalf("expected snaphak\\custom_note.txt and base\\generated\\ in foreign list, got %v", tidy.foreign)
	}
	if !exists(filepath.Join(doom, "snaphak", "custom_note.txt")) || !exists(filepath.Join(doom, "base", "generated", "decls", "material", "loose.decl")) {
		t.Errorf("foreign files under snaphak or base\\generated must not be deleted")
	}

	// 3. DOOM\base\overrides recognized files migrate into mods\my-overrides.
	t.Setenv("USERPROFILE", t.TempDir())
	t.Setenv("LOCALAPPDATA", t.TempDir())
	data := t.TempDir()
	baseOverride := filepath.Join(doom, "base", "overrides", "generated", "decls", "material", "mods", "my-overrides", "mat.decl")
	writeF(t, baseOverride, "{\n}\n")
	if err := convertEarlierData(doom, data); err != nil {
		t.Fatalf("base/overrides migration failed: %v", err)
	}
	if exists(baseOverride) {
		t.Errorf("migrated DOOM\\base\\overrides file was not retired")
	}
	if !exists(filepath.Join(data, "mods", "my-overrides", "mod.json")) {
		t.Errorf("expected mods\\my-overrides to be created from DOOM\\base\\overrides")
	}
}

func TestG9Format2SettingsValuesAndEmptyBackupsCleanup(t *testing.T) {
	// G9a: format-1/2 map carrying settings.values / settings.declComments upgrades to format 3.
	for _, src := range []string{
		`{"snapmap-plus":{"format":2,"mods":[],"settings":{"values":{"g_fov":"110"}}}}`,
		`{"snapmap-plus":{"format":1,"mods":[],"settings":{"declComments":{"entity":"note"}}}}`,
	} {
		if !documentEvidence([]byte(src), nil) {
			t.Fatalf("settings.values/declComments not detected: %s", src)
		}
		out, changed, err := convertEarlierJSON([]byte(src), nil)
		if err != nil || !changed || !strings.Contains(string(out), `"format":3`) {
			t.Fatalf("upgrade failed: out=%s changed=%v err=%v", out, changed, err)
		}
		if documentEvidence(out, nil) {
			t.Fatalf("upgraded format 3 map still matched documentEvidence: %s", out)
		}
	}

	// G9b: empty backups/earlier-data and removed-mods are removed; non-empty backup stays.
	data := t.TempDir()
	emptyModFolders := filepath.Join(data, "backups", "earlier-data", "mod-folders")
	emptyRemoved := filepath.Join(data, "removed-mods")
	if err := os.MkdirAll(emptyModFolders, 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(emptyRemoved, 0755); err != nil {
		t.Fatal(err)
	}
	removeLeftovers("", data, "")
	if exists(filepath.Join(data, "backups")) || exists(emptyRemoved) {
		t.Fatalf("empty backups or removed-mods directories were not cleaned")
	}

	// Non-empty backup must be preserved.
	kept := filepath.Join(data, "backups", "earlier-data", "mod-folders", "saved", "plan.json")
	writeF(t, kept, "{}")
	removeLeftovers("", data, "")
	if !exists(kept) {
		t.Fatalf("non-empty backup file was unexpectedly deleted")
	}
}
