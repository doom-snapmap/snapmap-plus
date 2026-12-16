package main

import (
	"bytes"
	"encoding/json"
	"path/filepath"
	"strings"
	"testing"
)

func rowOf(t *testing.T, text string) earlierObject {
	t.Helper()
	var row earlierObject
	if err := json.Unmarshal([]byte(text), &row); err != nil {
		t.Fatal(err)
	}
	return row
}

func TestPinnedRowPreservesDistinctRawRoots(t *testing.T) {
	row := rowOf(t, "{\"objects\":{\"a\x97\":\"first\",\"a\x98\":\"second\"},\"unavailable\":[\"*\",\"b\x97\"]}")
	current, err := currentRowShape(row)
	if err != nil {
		t.Fatal(err)
	}
	units, err := rowUnits(current)
	if err != nil || units["a\x97"] != "first" || units["a\x98"] != "second" ||
		!bytes.Contains(current["unavailable"], []byte("b\x97")) {
		t.Fatalf("changed raw roots: %q, %v", current, err)
	}
}

// Format 2 and format 3 rows read the same.
func TestRowRootsAndUnitsReadBothShapes(t *testing.T) {
	a, b := strings.Repeat("a", 64), strings.Repeat("b", 64)
	for _, c := range []struct {
		row     string
		names   []string
		usesMap bool
		units   map[string]string
	}{
		{`{"mod":"a1234567","local":true,"names":["door"],"attached":true}`, []string{"door"}, true, map[string]string{}},
		{`{"mod":"a1234567","local":true,"roots":["map","door"]}`, []string{"door"}, true, map[string]string{}},
		{`{"mod":"a1234567","local":true,"roots":["door"]}`, []string{"door"}, false, map[string]string{}},
		{`{"mod":"a1234567","objects":{"entities/a":"` + a + `"},"whole":"` + b + `"}`, []string{}, false, map[string]string{"entities/a": a, "support": b}},
		{`{"mod":"a1234567","units":{"entities/a":"` + a + `","map":"` + b + `"}}`, []string{}, false, map[string]string{"entities/a": a, "map": b}},
		{`{"mod":"a1234567","objects":{}}`, []string{}, false, map[string]string{}},
	} {
		row := rowOf(t, c.row)
		names, usesMap, err := rowRoots(row)
		if err != nil || strings.Join(names, ",") != strings.Join(c.names, ",") || usesMap != c.usesMap {
			t.Errorf("%s: roots %v %v %v", c.row, names, usesMap, err)
		}
		units, err := rowUnits(row)
		if err != nil || string(pinJSON(units)) != string(pinJSON(c.units)) {
			t.Errorf("%s: units %v %v", c.row, units, err)
		}
	}
	for _, bad := range []string{`{"roots":"map"}`, `{"names":{}}`, `{"attached":"yes"}`} {
		if _, _, err := rowRoots(rowOf(t, bad)); err == nil {
			t.Errorf("accepted %s", bad)
		}
	}
	if units, err := rowUnits(rowOf(t, `{"units":[]}`)); err != nil || len(units) != 0 {
		t.Errorf("empty array units: got %v, %v", units, err)
	}
	for _, bad := range []string{`{"units":"x"}`, `{"objects":"x"}`, `{"whole":1}`} {
		if _, err := rowUnits(rowOf(t, bad)); err == nil {
			t.Errorf("accepted %s", bad)
		}
	}
}

// Rows come out in the format 3 shape with their members in the product's order. A pinned row says "roots":["map"]
// only when the map chose the mod map-wide and the row also places something.
func TestCurrentRowShape(t *testing.T) {
	a, b := strings.Repeat("a", 64), strings.Repeat("b", 64)
	for in, want := range map[string]string{
		`{"local":true,"mod":"a1234567","names":["door"],"attached":true,"size":0}`:                      `{"mod":"a1234567","size":0,"local":true,"roots":["map","door"]}`,
		`{"local":true,"mod":"a1234567","names":[],"size":0}`:                                            `{"mod":"a1234567","size":0,"local":true,"roots":[]}`,
		`{"mod":"a1234567","objects":{"entities/a":"` + a + `"},"unavailable":["*"],"size":1}`:           `{"mod":"a1234567","size":1,"units":{"entities/a":"` + a + `"},"unavailable":["map"]}`,
		`{"mod":"a1234567","whole":"` + a + `","size":1}`:                                                `{"mod":"a1234567","size":1,"units":{"map":"` + a + `"}}`,
		`{"mod":"a1234567","units":{"map":"` + a + `"},"unavailable":["asset/x"],"size":1,"choices":{}}`: `{"mod":"a1234567","size":1,"units":{"map":"` + a + `"},"unavailable":["asset/x"],"choices":{}}`,
		// A legacy whole beside objects, not attached: support unit (must not activate uses_map=1).
		`{"name":"N","mod":"a1234567","objects":{"entities/a":"` + a + `"},"whole":"` + b + `","size":1}`: `{"mod":"a1234567","name":"N","size":1,"units":{"entities/a":"` + a + `","support":"` + b + `"}}`,
		// Attached with an object: "map" in units itself turns the default map rule on (no redundant "roots":["map"]).
		`{"mod":"a1234567","objects":{"entities/a":"` + a + `"},"whole":"` + b + `","attached":true,"names":["x"],"size":1}`: `{"mod":"a1234567","size":1,"units":{"entities/a":"` + a + `","map":"` + b + `"}}`,
		// Attached and placing nothing: the map root alone says it.
		`{"mod":"a1234567","whole":"` + b + `","attached":true,"size":1}`: `{"mod":"a1234567","size":1,"units":{"map":"` + b + `"}}`,
		// Attached, its only placed name unavailable.
		`{"mod":"a1234567","objects":{},"unavailable":["entities/a"],"attached":true,"size":0}`: `{"mod":"a1234567","size":0,"units":{},"unavailable":["entities/a"],"roots":["map"]}`,
		// Already current units retain their selections except retired roots.
		`{"mod":"a1234567","size":1,"units":{"entities/a":"` + a + `","map":"` + b + `"},"roots":["map"],"labels":{}}`:           `{"mod":"a1234567","size":1,"units":{"entities/a":"` + a + `","map":"` + b + `"},"labels":{}}`,
		`{"mod":"a1234567","size":1,"units":{"entities/a":"` + a + `","support":"` + b + `"},"roots":["rule/fast"],"labels":{}}`: `{"mod":"a1234567","size":1,"units":{"entities/a":"` + a + `","support":"` + b + `"},"labels":{}}`,
	} {
		row, err := currentRowShape(rowOf(t, in))
		if err != nil || string(orderedRowJSON(row)) != want {
			t.Errorf("%s: got %s, want %s (%v)", in, orderedRowJSON(row), want, err)
		}
	}
}
func TestRetiredSelections(t *testing.T) {
	b := rowOf(t, `{"mods":[{"mod":"abc12345","local":true,"roots":["rule/x"]},{"mod":"xyz12345","units":{"support":"a","rule/x":"b"}},{"mod":"mod12345","units":{"obj":"a","rule/x":"b"},"unavailable":["rule/y","missing"]},{"mod":"mod56789","roots":["rule/old","crate"],"local":true}]}`)
	if !retiredRows(b["mods"]) {
		t.Fatal("retired selections missed")
	}
	if err := currentBlockRowsMode(b, false); err != nil {
		t.Fatal(err)
	}
	var rows []earlierObject
	if err := json.Unmarshal(b["mods"], &rows); err != nil || len(rows) != 2 || strings.Contains(string(b["mods"]), "rule/") || string(rows[0]["unavailable"]) != `["missing"]` || string(rows[1]["roots"]) != `["crate"]` {
		t.Fatalf("unexpected surviving rows %s", b["mods"])
	}
}

// A row's placed names and object or asset roots implicate a value; the map root names nothing placed.
func TestVanillaOwnersReadBothRowShapes(t *testing.T) {
	a := strings.Repeat("a", 64)
	for _, row := range []string{
		`{"mod":"a1234567@` + a + `","names":["mods/a1234567/door"],"attached":true}`,
		`{"mod":"a1234567","local":true,"roots":["map","mods/a1234567/door"]}`,
		`{"mod":"a1234567","units":{"mods/a1234567/door":"` + a + `","map":"` + a + `"}}`,
		`{"mod":"a1234567","objects":{"mods/a1234567/door":"` + a + `"},"whole":"` + a + `"}`,
	} {
		o := vanillaOwners{names: map[string]bool{}, ids: map[string]bool{}}
		if err := o.row(rowOf(t, row)); err != nil {
			t.Fatalf("%s: %v", row, err)
		}
		if !o.names["mods/a1234567/door"] || o.names["map"] || len(o.names) != 1 {
			t.Errorf("%s: names %v", row, o.names)
		}
	}
	o := vanillaOwners{names: map[string]bool{}, ids: map[string]bool{}}
	if err := o.row(rowOf(t, `{"mod":"a1234567","units":{"map":"not a hash"}}`)); err != nil {
		t.Errorf("malformed unit hash aborted vanilla ownership scan: %v", err)
	}
	if !o.ids["a1234567"] || o.names["map"] {
		t.Errorf("unexpected ownership from malformed hash row: ids=%v names=%v", o.ids, o.names)
	}
}

func TestEarlierDeleteMember(t *testing.T) {
	for in, want := range map[string]string{
		`{"a":1,"snapmapPlus":{"x":[1]},"b":2}`:                  `{"a":1,"b":2}`,
		`{"a":1,"snapmapPlus":{}}`:                               `{"a":1}`,
		"\xef\xbb\xbf{ \"snapmapPlus\" : {} , /* c */ \"a\":1 }": "\xef\xbb\xbf{ /* c */ \"a\":1 }",
		`{"snapmapPlus":{}}`:                                     `{}`,
		`{"a":"snapmapPlus","b":{"snapmapPlus":1}}`:              `{"a":"snapmapPlus","b":{"snapmapPlus":1}}`,
		"{\"a\":1, // note\n\"snapmapPlus\":{\"k\":\"//\"}}":     "{\"a\":1}",
	} {
		out, err := earlierDeleteMember([]byte(in), carrierKeyEarlier)
		if err != nil || string(out) != want {
			t.Errorf("%q: got %q (%v), want %q", in, out, err, want)
		}
	}
}

// A map-typed prefab whose map member is current and whose sidecar is retired: the prefab parts join the member.
func TestPrefabSidecarJoinsCurrentMember(t *testing.T) {
	body := []byte(`{"~type":"idSnapMap","entities":[],"snapmap-plus":{"format":2,"settings":{"render":"4;0"}}}`)
	old := `[{"mod":"a1234567@` + strings.Repeat("0", 64) + `","names":["door"]}]`
	side := []byte(`{"desc":"Room","tags":["mine"],"mods":` + old + `}`)
	out, changed, err := convertEarlierJSON(body, side)
	if err != nil || !changed {
		t.Fatalf("%s: %v", out, err)
	}
	want := `{"~type":"idSnapMap","entities":[],"snapmap-plus":{"description":"Room","format":3,"mods":[{"mod":"a1234567","size":0,"local":true,"roots":["door"]}],"settings":{"render":"4;0"},"tags":["mine"]}}`
	if string(out) != want {
		t.Fatalf("got %s, want %s", out, want)
	}
	// The member already agrees with the sidecar: nothing to write.
	if again, changed, err := convertEarlierJSON(out, side); err != nil || changed || !bytes.Equal(again, out) {
		t.Fatalf("agreeing member rewritten: %s %v", again, err)
	}
	// Inline metadata wins over a disagreeing stale sidecar.
	if kept, changed, err := convertEarlierJSON(out, []byte(`{"desc":"Other","mods":`+old+`}`)); err != nil || changed || !bytes.Equal(kept, out) {
		t.Fatalf("inline metadata did not win over stale sidecar: changed=%v err=%v out=%s", changed, err, kept)
	}
}

// A format 3 map is current; its historical rows are still converted.
func TestFormat3MapIsCurrent(t *testing.T) {
	a := strings.Repeat("a", 64)
	current := []byte(`{"snapmap-plus":{"format":3,"mods":[{"mod":"a1234567","units":{"map":"` + a + `"},"size":1}]}}`)
	if documentEvidence(current, nil) {
		t.Fatal("a current format 3 map counted as earlier")
	}
	zero := strings.Repeat("0", 64)
	old := []byte(`{"snapmap-plus":{"format":3,"mods":[{"mod":"a1234567@` + zero + `","names":["door"]}]}}`)
	if !documentEvidence(old, nil) {
		t.Fatal("an earlier row in a format 3 map was missed")
	}
	out, changed, err := convertEarlierJSON(old, nil)
	if err != nil || !changed || string(out) != `{"snapmap-plus":{"format":3,"mods":[{"mod":"a1234567","size":0,"local":true,"roots":["door"]}]}}` {
		t.Fatalf("%s: %v", out, err)
	}
	if _, err := currentRows(current); err != nil {
		t.Fatal(err)
	}
}

// A map's portable archive collects the same units from a format 2 or a format 3 row.
func TestUnitFilesReadBothRowShapes(t *testing.T) {
	data := t.TempDir()
	file := []byte("payload")
	fileHash := sha256Hex(file)
	writeF(t, filepath.Join(data, "cache", "content", "files", fileHash[:2], fileHash), string(file))
	hashes := map[string]string{}
	for _, root := range []string{"entities/a", "map"} {
		manifest := pinJSON(map[string]any{"format": 2, "root": map[string]string{"name": root}, "files": []map[string]any{{"path": "entities/a.decl", "sha256": fileHash, "size": len(file)}}})
		hashes[root] = sha256Hex(manifest)
		writeF(t, filepath.Join(data, "cache", "content", "units", hashes[root]+".json"), string(manifest))
	}
	p := newEarlierPins(data, "", nil)
	for _, row := range []string{
		`{"mod":"a1234567","objects":{"entities/a":"` + hashes["entities/a"] + `"},"whole":"` + hashes["map"] + `"}`,
		`{"mod":"a1234567","units":{"entities/a":"` + hashes["entities/a"] + `","map":"` + hashes["map"] + `"}}`,
	} {
		files, err := p.unitFiles([]earlierObject{rowOf(t, row)})
		if err != nil || len(files) != 3 || files["units/"+hashes["map"]+".json"] == "" || files["files/"+fileHash] == "" {
			t.Errorf("%s: %v %v", row, files, err)
		}
	}
}

// A module prefab is typed idSnapMap; its member's description part is what tells it from a map.
func TestPrefabOrMap(t *testing.T) {
	for body, prefab := range map[string]bool{
		`{"~type":"idSnapEntityPrefab"}`:                                     true,
		`{"~type":"idSnapMap","snapmapPlus":{"format":1}}`:                   true,
		`{"~type":"idSnapMap","snapmap-plus":{"format":3,"description":""}}`: true,
		`{"~type":"idSnapMap","snapmap-plus":{"format":3,"mods":[]}}`:        false,
		`{"~type":"idSnapMap","snapmap-plus":{"format":2,"settings":{}}}`:    false,
		`{"~type":"idSnapMap"}`:                                              false,
	} {
		if got := isPrefabRoot(rowOf(t, body)); got != prefab {
			t.Errorf("%s: prefab %v", body, got)
		}
		want := "Maps"
		if prefab {
			want = "Prefabs"
		}
		if got := exportStage([]byte(body), nil); got != want {
			t.Errorf("%s: stage %s", body, got)
		}
	}
}
