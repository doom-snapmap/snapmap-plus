package main

import (
	"crypto/sha256"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// A map document whose one logic node shows the text `text`; `member` is a "snapmap-plus" member or "".
func subtitleDoc(typ, text, member string) string {
	doc := map[string]any{"~type": typ, "entities": []any{map[string]any{"~type": "idSnapEntity", "displayName": "Subtitle", "entityDef": map[string]any{"~type": "idDeclEntityDef", "targetType": "idDeclEntityDef", "inherit": "snapmaps/logic/subtitle", "state": map[string]any{"edit": map[string]any{"subtitleText": text}}}}}}
	if member != "" {
		doc["snapmap-plus"] = json.RawMessage(member)
	}
	return string(pinJSON(doc))
}

func stringRow(t *testing.T, text string) (earlierObject, int) {
	t.Helper()
	var doc earlierObject
	if err := json.Unmarshal([]byte(text), &doc); err != nil {
		t.Fatal(err)
	}
	var block struct {
		Format int
		Mods   []earlierObject
	}
	if doc["snapmap-plus"] == nil {
		return nil, 0
	}
	if err := json.Unmarshal(doc["snapmap-plus"], &block); err != nil {
		t.Fatalf("unreadable member: %s", text)
	}
	for _, row := range block.Mods {
		if pinString(row, "mod") == earlierSalt("my-overrides") {
			return row, block.Format
		}
	}
	return nil, block.Format
}

// Earlier releases applied the loose strings folder to every map, under the names its author wrote. The update
// keeps each key the string it was ("#str_<name>" is <name>, a key of another prefix stays whole), and every map,
// prefab and saved slot whose own text names one of those strings gets a row that uses "My overrides" for the
// whole map; a document that names none is not touched.
func TestLooseStringsFollowTheMapsThatNameThem(t *testing.T) {
	requireWindowsSlicer(t)
	r := newUpdateRig(t, "dev")
	writeF(t, filepath.Join(r.data, "strings", "en.json"), `{"#str_custom_hello":"Hello","custom_bare":"Bare","#swf_guis_bfgmarq3":"Sign","snapentity_demon_baron":"Big","#STR_Shout":"Loud"}`)
	writeF(t, filepath.Join(r.data, "strings", "fr.json"), `{"#str_custom_hello":"Bonjour"}`)
	writeF(t, filepath.Join(r.data, "strings", "strids.json"), `{"legacy_line":"From strids","custom_bare":"Lower priority"}`)
	named := map[string]string{
		filepath.Join(r.data, "rawmaps", "Custom.json"):  subtitleDoc("idSnapMap", "#str_custom_hello", ""),
		filepath.Join(r.data, "rawmaps", "Cased.json"):   subtitleDoc("idSnapMap", "#STR_CUSTOM_BARE", ""),
		filepath.Join(r.data, "rawmaps", "Marquee.json"): subtitleDoc("idSnapMap", "#swf_guis_bfgmarq3", ""),
		filepath.Join(r.data, "rawmaps", "Stock.json"):   subtitleDoc("idSnapMap", "#str_snapentity_demon_baron", ""),
		filepath.Join(r.data, "prefabs", "Legacy.json"):  subtitleDoc("idSnapEntityPrefab", "#str_legacy_line", ""),
		// A map this version saved before the strings were followed: it has a member and no row.
		filepath.Join(r.data, "rawmaps", "Current.json"): subtitleDoc("idSnapMap", "#str_shout", `{"format":3,"mods":[]}`),
	}
	plain := map[string]string{
		filepath.Join(r.data, "rawmaps", "Plain.json"):     subtitleDoc("idSnapMap", "No key here", ""),
		filepath.Join(r.data, "rawmaps", "Longer.json"):    subtitleDoc("idSnapMap", "#str_custom_hello_again", ""),
		filepath.Join(r.data, "rawmaps", "Other.json"):     subtitleDoc("idSnapMap", "#str_someone_elses", ""),
		filepath.Join(r.data, "rawmaps", "NotAMap.json"):   strings.Replace(subtitleDoc("idSnapMap", "#str_custom_hello", ""), "idSnapMap", "somethingElse", 1),
		filepath.Join(r.data, "rawmaps", "OtherSwf.json"):  subtitleDoc("idSnapMap", "#swf_guis_bfgmarq4", ""),
		filepath.Join(r.data, "prefabs", "PlainFab.json"):  subtitleDoc("idSnapEntityPrefab", "plain", ""),
		filepath.Join(r.data, "rawmaps", "BareWord.json"):  subtitleDoc("idSnapMap", "custom_hello", ""),
		filepath.Join(r.data, "rawmaps", "HashOnly.json"):  subtitleDoc("idSnapMap", "# custom_hello #", ""),
		filepath.Join(r.data, "rawmaps", "Prefixed.json"):  subtitleDoc("idSnapMap", "x#str_custom_hellos", ""),
		filepath.Join(r.data, "rawmaps", "StrOnly.json"):   subtitleDoc("idSnapMap", "#str_", ""),
		filepath.Join(r.data, "rawmaps", "SwfLonger.json"): subtitleDoc("idSnapMap", "#swf_guis_bfgmarq33", ""),
	}
	for file, body := range named {
		writeF(t, file, body)
	}
	// A map saved in the game: the slot is left as it is and a copy with the row is put in the library.
	saves, err := nativeSaveRoot()
	if err != nil {
		t.Fatal(err)
	}
	slot := filepath.Join(saves, "701", "SNAPMAPS00000000000000000321", "map.decl")
	slotBytes := slotBody(t, slot, subtitleDoc("idSnapMap", "#str_custom_hello", ""))
	plainSlot := filepath.Join(saves, "701", "SNAPMAPS00000000000000000322", "map.decl")
	slotBody(t, plainSlot, subtitleDoc("idSnapMap", "nothing", ""))
	savedCopy := filepath.Join(r.data, "rawmaps", "Updated saves", "Map 321.json")
	for file, body := range plain {
		writeF(t, file, body)
	}
	run := func() {
		t.Helper()
		plan, done, err := preparePlayerMigration(r.doom, r.data, "")
		defer done()
		if err != nil {
			t.Fatal(err)
		}
		if err = plan.commit(); err != nil {
			t.Fatal(err)
		}
	}
	run()

	// The strings are "My overrides"' own catalog, each key the string it always was.
	var en, fr map[string]string
	catalog := filepath.Join(r.data, "mods", "my-overrides", "editor", "strings")
	if err := json.Unmarshal([]byte(readF(t, filepath.Join(catalog, "en.json"))), &en); err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal([]byte(readF(t, filepath.Join(catalog, "fr.json"))), &fr); err != nil {
		t.Fatal(err)
	}
	want := map[string]string{"custom_hello": "Hello", "custom_bare": "Bare", "#swf_guis_bfgmarq3": "Sign", "snapentity_demon_baron": "Big", "Shout": "Loud", "legacy_line": "From strids"}
	if len(en) != len(want) {
		t.Fatalf("catalog keys: %v", en)
	}
	for key, text := range want {
		if en[key] != text {
			t.Fatalf("catalog key %q: %q in %v", key, en[key], en)
		}
	}
	if fr["custom_hello"] != "Bonjour" || len(fr) != 1 {
		t.Fatalf("translated catalog: %v", fr)
	}
	if exists(filepath.Join(r.data, "strings", "en.json")) || exists(filepath.Join(r.data, "strings", "strids.json")) {
		t.Fatal("the loose strings were left behind")
	}

	if readF(t, slot) != string(slotBytes) || exists(filepath.Join(r.data, "rawmaps", "Updated saves", "Map 322.json")) {
		t.Fatal("a saved slot changed, or a slot that names no string was copied")
	}
	named[savedCopy] = ""

	// Each document that names one of them uses the mod for the whole map: its map rule's unit, and the support
	// unit, which carries the strings nothing of the mod shows.
	after := map[string]string{}
	for file := range named {
		text := readF(t, file)
		row, format := stringRow(t, text)
		var units map[string]string
		if row == nil || format != 3 || json.Unmarshal(row["units"], &units) != nil || !pinHash(units["map"]) || !pinHash(units["support"]) || len(units) != 2 || row["unavailable"] != nil {
			t.Fatalf("%s has no row for the strings it names: %s", filepath.Base(file), text)
		}
		manifest, err := os.ReadFile(filepath.Join(r.data, "cache", "content", "units", units["support"]+".json"))
		if err != nil {
			t.Fatalf("%s: the support unit is not stored: %v", filepath.Base(file), err)
		}
		for _, key := range []string{`"custom_hello":"Hello"`, `"custom_hello":"Bonjour"`, `"#swf_guis_bfgmarq3":"Sign"`, `"snapentity_demon_baron":"Big"`, `"legacy_line":"From strids"`} {
			if !strings.Contains(string(manifest), key) {
				t.Fatalf("the support unit lacks %s: %s", key, manifest)
			}
		}
		if !strings.Contains(text, `"subtitleText":`) || strings.Contains(text, earlierSalt("my-overrides")+"_") {
			t.Fatalf("%s: the map's own text changed: %s", filepath.Base(file), text)
		}
		after[file] = text
	}
	if text := readF(t, filepath.Join(r.data, "prefabs", "Legacy.json")); !strings.Contains(text, `"description":`) || !strings.Contains(text, `"tags":`) {
		t.Fatalf("the prefab's member is not a prefab block: %s", text)
	}
	for file, body := range plain {
		if got := readF(t, file); got != body {
			t.Fatalf("%s names none of the strings and changed: %s", filepath.Base(file), got)
		}
	}

	// A second update finds every row in place and changes nothing.
	run()
	for file, text := range after {
		if got := readF(t, file); got != text {
			t.Fatalf("%s changed again: %s", filepath.Base(file), got)
		}
	}
	for file, body := range plain {
		if got := readF(t, file); got != body {
			t.Fatalf("%s changed on the second update: %s", filepath.Base(file), got)
		}
	}
}

func TestEarlierStringTokens(t *testing.T) {
	for key, want := range map[string]string{
		"custom_hello": "#str_custom_hello", "#str_Custom_Hello": "#str_custom_hello", "#swf_guis_bfgmarq3": "#swf_guis_bfgmarq3",
		"#DLC_str_ammo": "#dlc_str_ammo", "has space": "", "#": "", "": "", "#swf bad": "", "a.b": "",
	} {
		if got := earlierStringToken(key); got != want {
			t.Fatalf("token of %q: %q, want %q", key, got, want)
		}
	}
	a := &earlierPlacements{owners: map[string]*earlierOwner{}, byName: map[string][]string{}, byString: map[string][]string{}}
	a.addStrings("a1234567", "one", []string{"line", "#swf_sign"})
	a.addStrings("b1234567", "two", []string{"#str_line"})
	doc := func(text, member string) []byte { return []byte(subtitleDoc("idSnapMap", text, member)) }
	if got := a.unlinkedStringOwners(doc("#str_line then #SWF_SIGN", "")); len(got) != 2 || got[0] != "a1234567" || got[1] != "b1234567" {
		t.Fatalf("owners: %v", got)
	}
	if got := a.unlinkedStringOwners(doc("#str_line", `{"format":3,"mods":[{"mod":"a1234567","local":true,"roots":["map"],"size":0}]}`)); len(got) != 1 || got[0] != "b1234567" {
		t.Fatalf("a document's own row was not seen: %v", got)
	}
	if got := a.unlinkedStringOwners(doc("#str_line", `{"format":3,"mods":[{"mod":"a1234567","units":{"map":"`+strings.Repeat("1", 64)+`"}},{"mod":"b1234567","roots":["map"]}]}`)); len(got) != 0 {
		t.Fatalf("whole-map rows were not seen: %v", got)
	}
	// A row pinned for placed objects alone links the mod only when its units carry the string the text names.
	data := t.TempDir()
	a.plan = &migrationPlan{data: data}
	unit := func(body string) string {
		hash := fmt.Sprintf("%x", sha256.Sum256([]byte(body)))
		writeF(t, filepath.Join(data, "cache", "content", "units", hash+".json"), body)
		return hash
	}
	with, without := unit(`{"files":[],"mod":{"strings":{"english":{"line":"x"}}}}`), unit(`{"files":[],"mod":{}}`)
	objectRow := func(support string) string {
		return `{"format":3,"mods":[{"mod":"a1234567","units":{"entities/x":"` + without + `","support":"` + support + `"}}]}`
	}
	if got := a.unlinkedStringOwners(doc("#str_line", objectRow(without))); len(got) != 2 {
		t.Fatalf("a row pinned for an object alone has no strings of the map's: %v", got)
	}
	if got := a.unlinkedStringOwners(doc("#str_line", objectRow(with))); len(got) != 1 || got[0] != "b1234567" {
		t.Fatalf("a unit that carries the string was not seen: %v", got)
	}
	if got := a.unlinkedStringOwners(doc("#str_line", objectRow(strings.Repeat("5", 64)))); len(got) != 1 || got[0] != "b1234567" {
		t.Fatalf("a row whose units cannot be read was changed: %v", got)
	}
	a.plan = nil
	prior := earlierObject{"mod": pinJSON("a1234567"), "units": pinJSON(map[string]string{"entities/x": strings.Repeat("1", 64), "support": strings.Repeat("2", 64)})}
	next := earlierObject{"mod": pinJSON("a1234567"), "units": pinJSON(map[string]string{"map": strings.Repeat("3", 64), "support": strings.Repeat("4", 64)})}
	units, err := rowUnits(mergePlacementRow(prior, next))
	if err != nil || units["map"] != strings.Repeat("3", 64) || units["support"] != strings.Repeat("4", 64) || units["entities/x"] != strings.Repeat("1", 64) || len(units) != 3 {
		t.Fatalf("merged units: %v %v", units, err)
	}
	if got := a.unlinkedStringOwners(doc("#str_lines #swf_signs str_line", "")); len(got) != 0 {
		t.Fatalf("a longer name matched: %v", got)
	}
}

// A profile an earlier build of this version already updated: "My overrides" is in place with the strings, the
// loose folder is gone, no inventory names them, and the maps were left without the row. The next update repairs
// each map that names one of the strings, and leaves the mod folder as it is.
func TestInstalledOverrideStringsRepairUpdatedMaps(t *testing.T) {
	requireWindowsSlicer(t)
	r := newUpdateRig(t, "dev")
	mod := filepath.Join(r.data, "mods", "my-overrides")
	descriptor := `{"name":"My overrides","snapmap-plus":{"format":2,"salt":"` + earlierSalt("my-overrides") + `"}}`
	writeF(t, filepath.Join(mod, "mod.json"), descriptor)
	writeF(t, filepath.Join(mod, "editor", "strings", "en.json"), `{"custom_hello":"Hello","#swf_guis_bfgmarq3":"Sign"}`)
	// A mod written for this version has its own identifier: its strings are its maps' business.
	other := filepath.Join(r.data, "mods", "written-here")
	writeF(t, filepath.Join(other, "mod.json"), `{"name":"Written here","strings":{"english":{"native_line":"x"}},"snapmap-plus":{"format":2,"salt":"q1w2e3r4"}}`)
	subtitle := filepath.Join(r.data, "rawmaps", "Subtitle.json")
	marquee := filepath.Join(r.data, "rawmaps", "Marquee.json")
	native := filepath.Join(r.data, "rawmaps", "Native.json")
	plain := filepath.Join(r.data, "rawmaps", "Plain.json")
	writeF(t, subtitle, subtitleDoc("idSnapMap", "#str_custom_hello", `{"format":3,"mods":[]}`))
	writeF(t, marquee, subtitleDoc("idSnapMap", "#swf_guis_bfgmarq3", ""))
	writeF(t, native, subtitleDoc("idSnapMap", "#str_native_line", ""))
	writeF(t, plain, subtitleDoc("idSnapMap", "#str_custom_goodbye", ""))
	for range 2 {
		plan, done, err := preparePlayerMigration(r.doom, r.data, "")
		if err != nil {
			done()
			t.Fatal(err)
		}
		if err = plan.commit(); err != nil {
			done()
			t.Fatal(err)
		}
		done()
		for _, file := range []string{subtitle, marquee} {
			row, format := stringRow(t, readF(t, file))
			var units map[string]string
			if row == nil || format != 3 || json.Unmarshal(row["units"], &units) != nil || !pinHash(units["map"]) || !pinHash(units["support"]) {
				t.Fatalf("%s was not repaired: %s", filepath.Base(file), readF(t, file))
			}
		}
		if readF(t, native) != subtitleDoc("idSnapMap", "#str_native_line", "") || readF(t, plain) != subtitleDoc("idSnapMap", "#str_custom_goodbye", "") {
			t.Fatal("a map that names none of the earlier strings changed")
		}
		if readF(t, filepath.Join(mod, "mod.json")) != descriptor || exists(filepath.Join(r.data, "cache", "legacy-placements.json")) {
			t.Fatal("the installed mod or the inventory changed")
		}
	}
}
