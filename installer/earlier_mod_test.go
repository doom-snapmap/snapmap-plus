package main

import (
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestSaltOnlyAuthorIdentity(t *testing.T) {
	block := map[string]any{"salt": "a1234567"}
	doc := map[string]any{"name": "Gear", "snapmap-plus": block}
	if earlierAuthorSettings(doc) {
		t.Fatal("a salt-only descriptor must survive an installer scan unchanged")
	}
	block["build"] = "legacy"
	if !earlierAuthorSettings(doc) {
		t.Fatal("a versionless inline build still needs migration")
	}
}

func TestEarlierModFolder(t *testing.T) {
	requireWindowsSlicer(t)
	rig := newUpdateRig(t, "dev")
	oneStockRequest(t, rig.doom, "generated/decls/entitydef/stock/door.decl")
	data := t.TempDir()
	mod := filepath.Join(data, "mods", "Pack group", "My Pack")
	desc := `{"id":"alex.tiny","version":"1.2.3","name":"My Pack","author":"Alex","clip_events":[],"strings":{"English":{"Label":"A"}}}`
	writeF(t, filepath.Join(mod, "mod.json"), desc)
	for name, body := range map[string]string{
		"assets/generated/decls/entitydef/mods/alex.tiny/door.decl": `{ inherit = "mods/alex.tiny/door"; skin = "mods/alex.tiny/thing"; image = "mods/alex.tiny/surface.tga"; model = "materials/native_model"; }`,
		"assets/generated/decls/skin/mods/alex.tiny/thing.decl":     "{}",
		"assets/generated/decls/material/mods/alex.tiny/spark.decl": "{\neternalparticle {1,2,1,0}\neternalparticleemissivemap mods/alex.tiny/surface.tga\n}\n",
		"assets/generated/image/mods/alex.tiny/surface.bimage":      "\x00image\xff",
		"assets/generated/decls/entitydef/stock/door.decl":          `{ inherit = "mods/alex.tiny/door"; }`,
		"assets/mods/alex.tiny/scripts/entry.lua":                   "self:pos()\non.anim()\nlocal p=fx('mods/alex.tiny/door')",
		"notes/from-author.txt":                                     "keep exactly\n",
	} {
		writeF(t, filepath.Join(mod, name), body)
	}
	if err := convertEarlierData(rig.doom, data); err != nil {
		t.Fatal(err)
	}
	salt := earlierSalt("alex.tiny")
	author := readF(t, filepath.Join(mod, "mod.json"))
	if !strings.Contains(author, salt) || strings.Contains(author, "clip_events") || !strings.Contains(author, "animation_events") || !strings.Contains(author, "1.2.3") {
		t.Fatalf("descriptor: %s", author)
	}
	body := readF(t, filepath.Join(mod, "entities", "door.decl"))
	for _, s := range []string{`"entities/door"`, `"decls/skin/thing"`, `"images/surface.tga"`, `"native:materials/native_model"`} {
		if !strings.Contains(body, s) {
			t.Errorf("missing %s: %s", s, body)
		}
	}
	if readF(t, filepath.Join(mod, "images", "surface.bimage")) != "\x00image\xff" || readF(t, filepath.Join(mod, "notes/from-author.txt")) != "keep exactly\n" || exists(filepath.Join(mod, "assets")) {
		t.Fatal("source files not preserved")
	}
	if got := readF(t, filepath.Join(mod, "materials", "spark.decl")); !strings.Contains(got, "type\tparticle") || !strings.Contains(got, `glowmask	"images/surface.tga"`) {
		t.Fatal(got)
	}
	if lua := readF(t, filepath.Join(mod, "scripts/entry.lua")); !strings.Contains(lua, "self:position()") || !strings.Contains(lua, "on.animation()") || !strings.Contains(lua, "play_effect('mods/"+salt+"/door')") {
		t.Fatal(lua)
	}
	if !exists(pre10BackupsDir(data)) {
		t.Fatal("missing pre-1.0 mod backup")
	}
	writeF(t, filepath.Join(mod, "entities", "door.decl"), "author edited after upgrade")
	if err := convertEarlierData(rig.doom, data); err != nil || readF(t, filepath.Join(mod, "entities", "door.decl")) != "author edited after upgrade" {
		t.Fatalf("retry %v", err)
	}
}

func TestEarlierFolderResume(t *testing.T) {
	data := t.TempDir()
	record := filepath.Join(data, "backups/earlier-data/mod-folders/test")
	mod := filepath.Join(data, "mods", "Example")
	backup := filepath.Join(record, "original")
	writeF(t, filepath.Join(backup, "mod.json"), `{"name":"before","id":"example"}`)
	digest, err := earlierTreeHash(backup)
	if err != nil {
		t.Fatal(err)
	}
	converted := `{"name":"after","snapmap-plus":{"format":2,"salt":"a1234567"}}`
	writeF(t, filepath.Join(record, "converted", "mod.json"), converted)
	plan, err := json.Marshal(earlierModPlan{filepath.Join("mods", "Example"), filepath.Join("mods", "Example"), digest})
	if err != nil {
		t.Fatal(err)
	}
	writeF(t, filepath.Join(record, "plan.json"), string(plan))
	if err := convertEarlierFolders(data); err != nil {
		t.Fatal(err)
	}
	if !exists(backup) || readF(t, filepath.Join(mod, "mod.json")) != converted || !exists(filepath.Join(record, "plan.json")) {
		t.Fatal("incomplete recovery")
	}
}

func TestEarlierFolderKeepsIncompatibleBinary(t *testing.T) {
	data := t.TempDir()
	src := filepath.Join(data, "mods", "Earlier")
	bin := filepath.Join(src, "assets/generated/image/mods/old.id/imp.bimage")
	writeF(t, filepath.Join(src, "mod.json"), `{"id":"old.id"}`)
	writeF(t, bin, "\x00mods/old.id/embedded")
	plan, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil || len(plan.Skipped) != 1 || !strings.Contains(plan.Skipped[0].Reason, "binary") {
		t.Fatalf("expected incompatible binary mod to be skipped: err=%v skipped=%+v", err, plan.Skipped)
	}
	if err := plan.commit(); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(bin); err != nil {
		t.Fatal(err)
	}
	if exists(filepath.Join(src, "images")) {
		t.Fatal("a failed translation modified the mod")
	}
}

func TestEarlierCookedSpellingsAndBorrowedSound(t *testing.T) {
	src := filepath.Join(t.TempDir(), "earlier")
	dst := filepath.Join(t.TempDir(), "author")
	writeF(t, filepath.Join(src, "mod.json"), `{"id":"release-one","strings":{"en":{"mods/release-one/tile":"Tile"}},"companions":{"mods/release-one/tile":[{"entityDef":"mods/release-one/tile"}]}}`)
	files := map[string]string{
		"cooked/anim/md6/mods/release_one/clips/a.bmd6anim":                                "animation",
		"generated/basemodel/md6/mods/release_one/m.bmd6model":                             "model",
		"cooked/model/mods/release_one/preview.bmodel":                                     "preview",
		"generated/swf/mods/release-one/screens/a.bswf":                                    "movie",
		"generated/swf/mods/release-one/screens/a.bimage":                                  "frame",
		"generated/image/textures/guis/snapmaps/entity_icons/mods/release_one/tile.bimage": "icon",
		"generated/decls/sound/mods/release-one/ambient/hum.decl":                          `{ volume = -12; }`,
		"generated/decls/entitydef/mods/release-one/tile.decl":                             `{ anim="md6/mods/release-one/clips/a.md6anim"; image="textures/guis/snapmaps/entity_icons/mods/release_one/tile.tga"; sound="mods/release-one/ambient/hum"; label="#str_mods/release-one/tile"; external="textures/guis/snapmaps/entity_icons/mods/another-pack/tile.tga"; }`,
		"cooked/anim/md6/characters/humans/idle.bmd6anim":                                  "external clip",
	}
	for req, data := range files {
		writeF(t, filepath.Join(src, "assets", filepath.FromSlash(req)), data)
	}
	if _, err := translateEarlierMod(src, dst); err != nil {
		t.Fatal(err)
	}
	for author, data := range map[string]string{
		"animations/clips/a.bmd6anim": "animation", "meshes/m.bmd6model": "model",
		"meshes/preview.bmodel": "preview", "movies/screens/a.bswf": "movie", "movies/screens/a.bimage": "frame",
		"images/textures/guis/snapmaps/entity_icons/tile.bimage": "icon",
		"decls/sound/ambient/hum.decl":                           `{ volume = -12; }`,
		"native/cooked/anim/md6/characters/humans/idle.bmd6anim": "external clip",
	} {
		if got := readF(t, filepath.Join(dst, author)); got != data {
			t.Errorf("%s: %q", author, got)
		}
	}
	body := readF(t, filepath.Join(dst, "entities/tile.decl"))
	for _, want := range []string{"animations/clips/a.md6anim", "images/textures/guis/snapmaps/entity_icons/tile.tga", "decls/sound/ambient/hum", "#str_tile", "textures/guis/snapmaps/entity_icons/mods/another-pack/tile.tga"} {
		if !strings.Contains(body, want) {
			t.Errorf("expected %q in %s", want, body)
		}
	}
	var doc struct {
		Companions map[string][]map[string]string
		Strings    map[string]string
	}
	if err := json.Unmarshal([]byte(readF(t, filepath.Join(dst, "mod.json"))), &doc); err != nil {
		t.Fatal(err)
	}
	if rows := doc.Companions["entities/tile"]; len(rows) != 1 || rows[0]["entityDef"] != "entities/tile" || doc.Strings["tile"] != "Tile" {
		t.Fatalf("descriptor: %+v", doc)
	}
	if _, err := earlierAuthorPath("release-one", "generated/image/textures/mods/another-pack/tile.bimage"); err == nil {
		t.Fatal("claimed another mod's file")
	}
}

func TestModLibraryResilience(t *testing.T) {
	requireWindowsSlicer(t)
	doom := t.TempDir()
	oneStockRequest(t, doom, "generated/decls/entitydef/stock/actor.decl")
	writeF(t, filepath.Join(doom, "base", "snap_gameresources.pindex"), readF(t, filepath.Join(doom, "base", "gameresources.pindex")))
	data := t.TempDir()

	// 1. ID-less package.json inside mods/ with spaces/parens folder name converts cleanly.
	pkgDir := filepath.Join(data, "mods", "My Pack (v2)")
	writeF(t, filepath.Join(pkgDir, "package.json"), `{"name":"Pack V2","contents":"retired-format"}`)
	writeF(t, filepath.Join(pkgDir, "decls", "entitydef", "custom", "item.decl"), "{}\n")

	// 2. Corrupt package.json with recognized decls/ subdir is reported in Skipped, not silently dropped or fatal.
	corruptPkg := filepath.Join(data, "mods", "BrokenPkg")
	writeF(t, filepath.Join(corruptPkg, "package.json"), `{bad json`)
	writeF(t, filepath.Join(corruptPkg, "decls", "entitydef", "x.decl"), "{}\n")

	// 3. Regular file named "assets" inside a current mod does not trigger pre-1.0 asset conversion.
	assetsFileMod := filepath.Join(data, "mods", "FileNamedAssets")
	writeF(t, filepath.Join(assetsFileMod, "mod.json"), `{"name":"NotOld","snapmap-plus":{"format":2,"salt":"a1234567"}}`)
	writeF(t, filepath.Join(assetsFileMod, "assets"), "plain file")

	// 4. Authored mod with BOM sidecar manifest, conflicting clip_events/animation_events, and one bad + one good material.
	authoredMod := filepath.Join(data, "mods", "AuthoredResilient")
	writeF(t, filepath.Join(authoredMod, "mod.json"), `{"name":"Authored","clip_events":[{"old":1}],"animation_events":[{"keep":2}],"snapmap-plus":{"format":2,"salt":"b1234567"}}`)
	writeF(t, filepath.Join(authoredMod, ".build", "manifest.json"), "\xef\xbb\xbf"+`{"not":"recognized"}`)
	writeF(t, filepath.Join(authoredMod, "materials", "good.decl"), "{\nstageprogram snapmapplus/eternal/uberparticles\n}\n")
	writeF(t, filepath.Join(authoredMod, "materials", "bad.decl"), "{\neternalparticle {1, broken}\n}\n")

	// 5. Stale inline build (edited after building, no pruned stock) falls back to translating disk files.
	staleBuildMod := filepath.Join(data, "mods", "StaleBuild")
	writeF(t, filepath.Join(staleBuildMod, "mod.json"), `{"id":"stale.mod","name":"Stale","snapmap-plus":{"format":2,"salt":"c1234567","build":"`+strings.Repeat("a", 64)+`","files":[{"path":"assets/generated/decls/entitydef/mods/stale.mod/a.decl","sha256":"`+strings.Repeat("b", 64)+`"}]}}`)
	writeF(t, filepath.Join(staleBuildMod, "assets", "generated", "decls", "entitydef", "mods", "stale.mod", "a.decl"), "{ edited = 1; }\n")

	// 6. Conflicting cache entries keep existing cache/ and drop stale .content/.
	writeF(t, filepath.Join(data, "cache", "content", "conflict.dat"), "current cache")
	writeF(t, filepath.Join(data, "mods", ".content", "conflict.dat"), "stale cache")

	// 7. Previous transactions: corrupt plan is skipped, original-only abandoned folder is warned+ignored, valid one recovers.
	badTx := filepath.Join(data, "backups", "earlier-data", "mod-folders", "bad-tx")
	writeF(t, filepath.Join(badTx, "plan.json"), `{corrupt`)
	abandonedTx := filepath.Join(data, "backups", "earlier-data", "mod-folders", "abandoned-tx")
	abandonedOrig := filepath.Join(abandonedTx, "original")
	writeF(t, filepath.Join(abandonedOrig, "mod.json"), `{"id":"abandoned"}`)
	abandonedHash, err := earlierTreeHash(abandonedOrig)
	if err != nil {
		t.Fatal(err)
	}
	abandonedPlan, _ := json.Marshal(earlierModPlan{filepath.Join("mods", "Abandoned"), filepath.Join("mods", "Abandoned"), abandonedHash})
	writeF(t, filepath.Join(abandonedTx, "plan.json"), string(abandonedPlan))

	plan, done, err := preparePlayerMigration(doom, data, "")
	if err != nil {
		t.Fatalf("preparePlayerMigration aborted: %v", err)
	}
	defer done()
	if len(plan.Skipped) != 2 {
		t.Fatalf("expected 2 skipped items (BrokenPkg + bad-tx), got %+v", plan.Skipped)
	}
	if err := plan.commit(); err != nil {
		t.Fatalf("commit failed: %v", err)
	}
	if !exists(filepath.Join(pkgDir, "mod.json")) || !exists(filepath.Join(pkgDir, "entities", "custom", "item.decl")) {
		t.Fatal("ID-less package.json in mods/ did not migrate")
	}
	if readF(t, filepath.Join(assetsFileMod, "assets")) != "plain file" {
		t.Fatal("regular file named assets was altered")
	}
	authJSON := readF(t, filepath.Join(authoredMod, "mod.json"))
	if strings.Contains(authJSON, "clip_events") || !strings.Contains(authJSON, `"keep": 2`) {
		t.Fatalf("did not prefer animation_events over clip_events: %s", authJSON)
	}
	if exists(filepath.Join(authoredMod, ".build", "manifest.json")) {
		t.Fatal("unrecognized BOM sidecar manifest was not removed")
	}
	if !strings.Contains(readF(t, filepath.Join(authoredMod, "materials", "good.decl")), "snapmapplus/particles/uberparticles") {
		t.Fatal("good material was not upgraded")
	}
	if !strings.Contains(readF(t, filepath.Join(authoredMod, "materials", "bad.decl")), "broken") {
		t.Fatal("bad material was not preserved untouched")
	}
	if !exists(filepath.Join(staleBuildMod, "entities", "a.decl")) {
		t.Fatal("stale inline build did not fall back to editable disk files")
	}
	if readF(t, filepath.Join(data, "cache", "content", "conflict.dat")) != "current cache" || exists(filepath.Join(data, "mods", ".content", "conflict.dat")) {
		t.Fatal("cache conflict did not keep existing cache and remove stale copy")
	}
}

func TestEarlierModTranslationResilience(t *testing.T) {
	// earlierAuthorPath supports uppercase ID and both hyphen/underscore forms for soundbanks and sound decls.
	for _, tc := range []struct{ id, req, want string }{
		{"My-Pack", "sound/soundbanks/pc/my-pack_sfx.bnk", "sounds/sfx.bnk"},
		{"My-Pack", "sound/soundbanks/pc/my_pack_sfx.bnk", "sounds/sfx.bnk"},
		{"My-Pack", "generated/decls/sound/mods/my-pack/my-pack_boom.decl", "sounds/boom.decl"},
		{"My-Pack", "generated/decls/sound/mods/my-pack/my_pack_boom.decl", "sounds/boom.decl"},
	} {
		if got, err := earlierAuthorPath(tc.id, tc.req); err != nil || got != tc.want {
			t.Errorf("earlierAuthorPath(%q, %q) = (%q, %v), want %q", tc.id, tc.req, got, err, tc.want)
		}
	}

	// translateEarlierFiles: OS junk, *.materials.txt, unrecognized extra under assets/, colliding string keys,
	// empty string keys, identical JSON keys, campaign_cvars, text file rewrite, malformed sound bank, colliding extra file.
	src := filepath.Join(t.TempDir(), "src")
	dst := filepath.Join(t.TempDir(), "dst")
	writeF(t, filepath.Join(src, "mod.json"), `{
		"id": "demo-mod",
		"name": "Demo",
		"clip_events": [{"old": 1}],
		"animation_events": [{"keep": 2}],
		"snapmap-plus": {"format": 2, "salt": "`+earlierSalt("demo-mod")+`", "campaign_cvars": {"g_test": "1"}},
		"strings": {"en": {"": "drop", "   ": "drop2", "demo-mod_greet": "First", "greet": "Second"}},
		"companions": {"mods/demo-mod/a": [{"x": 1}], "mods/demo_mod/a": [{"x": 1}]}
	}`)
	writeF(t, filepath.Join(src, "assets", "Thumbs.db"), "junk")
	writeF(t, filepath.Join(src, "assets", "desktop.ini"), "junk")
	writeF(t, filepath.Join(src, "assets", ".DS_Store"), "junk")
	writeF(t, filepath.Join(src, "assets", "cooked", "model", "mods", "demo-mod", "m.materials.txt"), "mat list")
	writeF(t, filepath.Join(src, "assets", "mods", "other-mod", "note.bin"), "keep extra")
	writeF(t, filepath.Join(src, "assets", "generated", "decls", "entitydef", "mods", "demo-mod", "a.decl"), "{}\n")
	writeF(t, filepath.Join(src, "assets", "generated", "decls", "material", "mods", "demo-mod", "bad.decl"), "{\neternalparticle {bad}\n}\n")
	writeF(t, filepath.Join(src, "assets", "generated", "decls", "sound", "mods", "demo-mod", "demo_mod_hit.decl"), "{}\n")
	writeF(t, filepath.Join(src, "assets", "sound", "soundbanks", "pc", "demo_mod_hit.bnk"), "BADBNK")
	writeF(t, filepath.Join(src, "assets", "shader_includes", "custom.inc"), `// mods/demo-mod/test and mods/demo_mod/test`)
	writeF(t, filepath.Join(src, "entities", "a.decl"), "colliding extra file")

	consumed := map[string]bool{}
	salt, err := translateEarlierFiles(src, dst, earlierGlobalNames{}, consumed, nil, nil, "")
	if err != nil {
		t.Fatalf("translateEarlierFiles failed: %v", err)
	}
	if err := earlierExtraFiles(src, dst, consumed); err != nil {
		t.Fatalf("earlierExtraFiles failed: %v", err)
	}
	if exists(filepath.Join(dst, "assets")) {
		t.Fatal("assets/ should not exist in converted mod")
	}
	// A path DOOM never reads is kept beside the mod in a folder a build does not enter, never in one that would
	// make the build refuse the whole mod.
	if readF(t, filepath.Join(dst, ".unused", "mods", "other-mod", "note.bin")) != "keep extra" || exists(filepath.Join(dst, "extra")) {
		t.Fatal("unrecognized asset was not preserved under .unused/")
	}
	if readF(t, filepath.Join(dst, "entities", "a.decl")) != "{}\n" {
		t.Fatal("translated asset did not take precedence over colliding extra file")
	}
	if readF(t, filepath.Join(dst, "sounds", "hit.bnk")) != "BADBNK" {
		t.Fatal("malformed sound bank bytes were not preserved")
	}
	inc := readF(t, filepath.Join(dst, "native", "shader_includes", "custom.inc"))
	if !strings.Contains(inc, "mods/"+salt+"/test") || strings.Contains(inc, "demo-mod") || strings.Contains(inc, "demo_mod") {
		t.Fatalf("text include was not rewritten: %s", inc)
	}
	modRaw := readF(t, filepath.Join(dst, "mod.json"))
	if !strings.Contains(modRaw, `"campaign_cvars"`) || strings.Contains(modRaw, "clip_events") || !strings.Contains(modRaw, `"keep": 2`) {
		t.Fatalf("descriptor missing campaign_cvars or animation_events: %s", modRaw)
	}
}

func TestLooseOverridesResilienceAndPrecedence(t *testing.T) {
	requireWindowsSlicer(t)
	t.Setenv("USERPROFILE", t.TempDir())
	t.Setenv("LOCALAPPDATA", t.TempDir())
	doom := t.TempDir()
	data := t.TempDir()

	// Test earlierLooseCatalog: missing snap_gameresources.pindex keeps gameresources.pindex matches; archive > 1 skipped.
	font := testResource{kind: "font", name: "courier", alias: "fonts/courier/64_df.dat", size: 100, stored: 45, selector: 0}
	badArch := testResource{kind: "font", name: "future", alias: "fonts/future/64_df.dat", size: 100, stored: 45, selector: 3}
	writeResourceIndex(t, doom, font, badArch)
	found, err := earlierLooseCatalog(doom, []string{font.alias, badArch.alias})
	if err != nil || len(found[font.alias]) != 1 || len(found[badArch.alias]) != 0 {
		t.Fatalf("earlierLooseCatalog: found=%v err=%v", found, err)
	}
	// Populate both indexes and archive marker with the stock materials so loose overrides classify cleanly as native overrides.
	wallStock := testResource{kind: "material", name: "generated/decls/material/shared/wall.decl", alias: "generated/decls/material/shared/wall.decl", size: 100, stored: 45, selector: 0}
	floorStock := testResource{kind: "material", name: "generated/decls/material/onlybase/floor.decl", alias: "generated/decls/material/onlybase/floor.decl", size: 100, stored: 45, selector: 0}
	writeLooseIndexes(t, doom, []testResource{font, wallStock, floorStock}, []testResource{font, wallStock, floorStock})
	writeF(t, filepath.Join(doom, "base", "gameresources.resources"), "{}")

	// Occupy mods/my-overrides with an unrelated folder so loose migration selects mods/my-overrides-2.
	writeF(t, filepath.Join(data, "mods", "my-overrides", "unrelated.txt"), "do not touch")

	// AppData overrides (higher priority) vs DOOM\base\overrides (lower priority), plus en.json > strids.json and bad files.
	writeF(t, filepath.Join(data, "overrides", "generated", "decls", "material", "shared", "wall.decl"), "from appdata")
	writeF(t, filepath.Join(data, "overrides", "generated", "requirements", "mixed.requirements"), "cvar\tg_useResourceBlackList\t0\nbad row here\n")
	writeF(t, filepath.Join(data, "strings", "en.json"), `{"hello":"FromEnJson","only_en":"Yes"}`)
	writeF(t, filepath.Join(data, "strings", "strids.json"), `{"hello":"FromStrids","only_strids":"AlsoYes"}`)
	writeF(t, filepath.Join(data, "strings", "de.json"), `{corrupt json`)

	writeF(t, filepath.Join(doom, "base", "overrides", "generated", "decls", "material", "shared", "wall.decl"), "from doom base")
	writeF(t, filepath.Join(doom, "base", "overrides", "generated", "decls", "material", "onlybase", "floor.decl"), "only base")

	if err := convertEarlierData(doom, data); err != nil {
		t.Fatalf("convertEarlierData failed: %v", err)
	}
	target := filepath.Join(data, "mods", "my-overrides-2")
	if !exists(filepath.Join(target, "mod.json")) {
		t.Fatal("did not select my-overrides-2 when my-overrides was occupied")
	}
	if readF(t, filepath.Join(data, "mods", "my-overrides", "unrelated.txt")) != "do not touch" {
		t.Fatal("unrelated my-overrides folder was modified")
	}
	if got := readF(t, filepath.Join(target, "native", "generated", "decls", "material", "shared", "wall.decl")); got != "from appdata" {
		t.Fatalf("AppData/overrides did not win over DOOM/base/overrides: %q", got)
	}
	if got := readF(t, filepath.Join(target, "native", "generated", "decls", "material", "onlybase", "floor.decl")); got != "only base" {
		t.Fatalf("non-colliding DOOM/base/overrides file was not migrated: %q", got)
	}
	if !exists(filepath.Join(doom, "base", "overrides", "generated", "decls", "material", "shared", "wall.decl")) {
		t.Fatal("colliding lower-priority loose file should be left untouched in source")
	}
	if !exists(filepath.Join(data, "strings", "de.json")) {
		t.Fatal("malformed string file should be left untouched in source")
	}
	enCatalog := readF(t, filepath.Join(target, "editor", "strings.json"))
	if !strings.Contains(enCatalog, `"FromEnJson"`) || strings.Contains(enCatalog, `"FromStrids"`) || !strings.Contains(enCatalog, `"AlsoYes"`) {
		t.Fatalf("en.json > strids.json precedence failed: %s", enCatalog)
	}
}
