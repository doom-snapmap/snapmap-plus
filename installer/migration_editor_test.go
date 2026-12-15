package main

import (
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestEditorMigrationKeepsBindingsCatalogsAndCachedMapBytes(t *testing.T) {
	r := newUpdateRig(t, "dev")
	dir := filepath.Join(r.data, "mods", "collection", "controls")
	const row = `{ inherit = "prop/prop_base"; edit = { nested = { entityDef = "wrong"; } entityDef = "entities/panel"; categoryNameTag = "#str_ci_tab"; displayNameTag = "#str_use"; previewImage = "materials/panel"; } }`
	const lift = `{ edit = { propertySheets = { num = 7; } } }`
	doc := `{"name":"Controls","strings":{"en":{"ci_tab":"Controls","use":"Switch"},"it":{"use":"Interruttore"}},"snapmap-plus":{"format":2,"salt":"` + earlierSalt("campaign-interactables-panels") + `"}}`
	for path, body := range map[string]string{
		"mod.json": doc, "entities/panel.decl": "{ }", "decls/snapeditorentitydef/panel.decl": row,
		"native/generated/decls/snapeditorentitydef/func/lift.decl": lift, "editor/strings/en.json": `{"other":"Earlier edit"}`,
	} {
		writeF(t, filepath.Join(dir, path), body)
	}
	cache := filepath.Join(r.data, "cache", "content", "served", "pin", "mod.json")
	writeF(t, cache, doc)
	plan, done, err := preparePlayerMigration("", r.data, "")
	if err != nil {
		t.Fatal(err)
	}
	defer done()
	if readF(t, filepath.Join(dir, "mod.json")) != doc {
		t.Fatal("preflight changed the source")
	}
	if got := plan.modPreview().Names; len(got) != 1 || got[0] != "Controls" {
		t.Fatalf("preview %v", got)
	}
	if err := plan.commit(); err != nil {
		t.Fatal(err)
	}
	for path, want := range map[string]string{
		"editor/templates/panel.decl": row, "editor/native/generated/decls/snapeditorentitydef/func/lift.decl": lift,
	} {
		if actual := readF(t, filepath.Join(dir, path)); actual != want {
			t.Fatalf("%s changed native data", path)
		}
	}
	if readF(t, cache) != doc || strings.Contains(readF(t, filepath.Join(dir, "mod.json")), `"strings"`) {
		t.Fatal("catalog location")
	}
	for path, want := range map[string][]string{
		"editor/strings.json": {"Earlier edit", "Controls", "Switch"}, "editor/strings/en.json": {"Earlier edit"},
		"editor/imported-tiles.json": {"shared/campaign-interactables", "entities/panel", "editor/templates/panel.decl"},
	} {
		got := readF(t, filepath.Join(dir, path))
		if !json.Valid([]byte(got)) {
			t.Fatalf("%s invalid JSON", path)
		}
		for _, text := range want {
			if !strings.Contains(got, text) {
				t.Fatalf("%s missing %s", path, text)
			}
		}
	}
	again, done, err := preparePlayerMigration("", r.data, "")
	if err != nil {
		t.Fatal(err)
	}
	defer done()
	if again.ready() {
		t.Fatalf("second pass: %+v", again.Changes)
	}
}

func TestEditorMigrationKeepsExistingCatalogOnKeyConflict(t *testing.T) {
	r := newUpdateRig(t, "dev")
	dir := filepath.Join(r.data, "mods", "test")
	file := filepath.Join(dir, "mod.json")
	const doc = `{"strings":{"en":{"a":"old","b":"added"}},"name":"My mod"}`
	writeF(t, file, doc)
	writeF(t, filepath.Join(dir, "editor", "strings", "en.json"), `{"a":"new"}`)
	plan, done, err := preparePlayerMigration("", r.data, "")
	defer done()
	if err != nil || len(plan.Skipped) != 0 {
		t.Fatalf("conflicting catalog should resolve gracefully: err=%v skipped=%+v", err, plan.Skipped)
	}
	if err := plan.commit(); err != nil {
		t.Fatal(err)
	}
	got := readF(t, filepath.Join(dir, "editor", "strings.json"))
	if !strings.Contains(got, `"a": "new"`) || !strings.Contains(got, `"b": "added"`) {
		t.Fatalf("expected existing key kept and new key merged, got: %s", got)
	}
	if strings.Contains(readF(t, file), `"strings"`) {
		t.Fatal("strings member was not removed from mod.json")
	}
	if _, err = os.Stat(filepath.Join(dir, "editor", "imported-tiles.json")); !os.IsNotExist(err) {
		t.Fatal(err)
	}
}

func TestEditorCatalogMetadataAndAtomicStaging(t *testing.T) {
	words, err := editorWords([]byte(`{"hello":"world","_meta":{"v":1},"count":42}`))
	if err != nil || len(words) != 1 || words["hello"] != "world" {
		t.Fatalf("editorWords did not skip non-string metadata cleanly: %v %v", words, err)
	}

	// mod.json with duplicate non-strings key and an older en_US table still migrates cleanly.
	r := newUpdateRig(t, "dev")
	dir := filepath.Join(r.data, "mods", "locale-mod")
	writeF(t, filepath.Join(dir, "mod.json"), `{"name":"A","name":"B","strings":{"en_US":{"k":"Hello","_note":1}}}`)
	if err := convertEarlierData("", r.data); err != nil {
		t.Fatal(err)
	}
	got := readF(t, filepath.Join(dir, "editor", "strings.json"))
	if !strings.Contains(got, `"k": "Hello"`) || strings.Contains(got, "_note") {
		t.Fatalf("unexpected en-US catalog: %s", got)
	}
}

func TestEditorTilesMergeExistingAndSkipCollidingTemplates(t *testing.T) {
	r := newUpdateRig(t, "dev")
	dir := filepath.Join(r.data, "mods", "tiles-mod")
	writeF(t, filepath.Join(dir, "mod.json"), `{"name":"Tiles","snapmap-plus":{"format":2,"salt":"a1234567"}}`)
	writeF(t, filepath.Join(dir, "editor", "imported-tiles.json"), `{"tiles":{"existing":{"entity":"entities/existing","template":"editor/templates/existing.decl"}}}`)
	writeF(t, filepath.Join(dir, "editor", "templates", "collide.decl"), "existing template")
	writeF(t, filepath.Join(dir, "decls", "snapeditorentitydef", "collide.decl"), `{ edit = { entityDef = "entities/collide"; } }`)
	writeF(t, filepath.Join(dir, "decls", "snapeditorentitydef", "fresh.decl"), `{ edit = { entityDef = "entities/fresh"; } }`)
	writeF(t, filepath.Join(dir, "editor", "native", "generated", "decls", "snapeditorentitydef", "func", "dup.decl"), "existing native")
	writeF(t, filepath.Join(dir, "native", "generated", "decls", "snapeditorentitydef", "func", "dup.decl"), "incoming native")

	if err := convertEarlierData("", r.data); err != nil {
		t.Fatalf("convertEarlierData failed: %v", err)
	}
	imported := readF(t, filepath.Join(dir, "editor", "imported-tiles.json"))
	if !strings.Contains(imported, `"existing"`) || !strings.Contains(imported, `"fresh"`) || strings.Contains(imported, `"collide"`) {
		t.Fatalf("imported-tiles.json not merged cleanly: %s", imported)
	}
	if readF(t, filepath.Join(dir, "editor", "templates", "collide.decl")) != "existing template" {
		t.Fatal("colliding template was overwritten")
	}
	if readF(t, filepath.Join(dir, "editor", "native", "generated", "decls", "snapeditorentitydef", "func", "dup.decl")) != "existing native" {
		t.Fatal("colliding native decl was overwritten")
	}
}

func TestFlatAndLegacyEditorLabels(t *testing.T) {
	r := newUpdateRig(t, "dev")
	root := filepath.Join(r.data, "mods")
	flat := filepath.Join(root, "flat", "mod.json")
	const inline = `{"name":"Flat","strings":{"label":"Cassa"}}`
	writeF(t, flat, inline)
	dir := filepath.Join(root, "mixed")
	writeF(t, filepath.Join(dir, "mod.json"), `{"name":"Mixed","strings":{"c":"Direct","it":{"c":"Other","d":"Quattro","e":"Cinque"},"en":{"D":"Four"}}}`)
	editor := filepath.Join(dir, "editor")
	writeF(t, filepath.Join(editor, "strings.json"), `{"a":"First"}`)
	for name, data := range map[string]string{
		"en.json":      `{"#str_A":"Ignored","b":"Second"}`,
		"italian.json": `{"B":"Ignored","f":"Sei"}`,
		"strids.json":  `{"f":"Ignored","g":"Seven"}`,
	} {
		writeF(t, filepath.Join(editor, "strings", name), data)
	}
	if err := convertEarlierData("", r.data); err != nil {
		t.Fatal(err)
	}
	if readF(t, flat) != inline || exists(filepath.Join(root, "flat", "editor")) {
		t.Fatal("a flat inline table should stay in place")
	}
	if readF(t, filepath.Join(editor, "strings", "italian.json")) != `{"B":"Ignored","f":"Sei"}` {
		t.Fatal("legacy file changed")
	}
	var got map[string]string
	text := readF(t, filepath.Join(editor, "strings.json"))
	if err := json.Unmarshal([]byte(text), &got); err != nil || len(got) != 7 || got["a"] != "First" ||
		got["b"] != "Second" || got["c"] != "Direct" || got["D"] != "Four" || got["e"] != "Cinque" ||
		got["f"] != "Sei" || got["g"] != "Seven" {
		t.Fatalf("catalog precedence: %s", text)
	}
}
