package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestInstallEarlierContentAndRealPins(t *testing.T) {
	requireWindowsSlicer(t)
	r := newUpdateRig(t, "dev")
	tinyFixture(t, r.data)
	original := `{"entities":[{"entityDef":{"inherit":"mods/alex.tiny/a"}}],"snapmap-plus":{"format":1,"mods":[` + string(pinJSON(tinyPin("mods/alex.tiny/a"))) + `]}}`
	doc := filepath.Join(r.data, "rawmap.json")
	writeF(t, doc, original)
	var embedded bytes.Buffer
	z := zip.NewWriter(&embedded)
	for name, body := range map[string]string{"package.json": `{"id":"local.door","name":"Door"}`, "assets/generated/decls/entitydef/mods/local.door/a.decl": `{ inherit = ""; }`} {
		w, e := z.Create(name)
		if e != nil {
			t.Fatal(e)
		}
		if _, e = w.Write([]byte(body)); e != nil {
			t.Fatal(e)
		}
	}
	if err := z.Close(); err != nil {
		t.Fatal(err)
	}
	hash := sha256.Sum256(embedded.Bytes())
	carrier := fmt.Sprintf(`{"entities":[{"entityDef":{"inherit":"mods/local.door/a"}}],"variables":{"allocCount":[0,0,0,0,1],"string":[{"info":{"name":"smpkg.local.door.0.1.%x","~type":"snapVarInfo_t"},"initialValue":"%s"}]}}`, hash[:8], base64.StdEncoding.EncodeToString(embedded.Bytes()))
	slotPath := filepath.Join(os.Getenv("USERPROFILE"), "Saved Games", "id Software", "DOOM", "base", "savegame.user", "701", "SNAPMAPS0000000000000000ab01", "map.decl")
	native := slotBody(t, slotPath, carrier)
	writeF(t, slotPath+".verify", "test integrity")
	dist := synthDist(t, r.tmp, "upgrade")
	marker := "backend " + modBuildManifest
	writeF(t, filepath.Join(dist, currentProxy), marker)
	m := filepath.Join(dist, "MANIFEST.sha256")
	writeF(t, m, strings.Replace(readF(t, m), sha256Hex([]byte("backend-upgrade")), sha256Hex([]byte(marker)), 1))
	flags := flags{local: dist, doom: r.doom, yes: true, noSelf: true}
	if err := cmdInstall(flags); err != nil {
		t.Fatal(err)
	}
	if exists(doc) {
		t.Fatal("loose default map after installation")
	}
	doc = filepath.Join(r.data, "rawmaps", "rawmap.json")
	upgraded := readF(t, doc)
	if !strings.Contains(upgraded, `"format":3`) || !strings.Contains(upgraded, `"units":{`) || strings.Contains(upgraded, `"objects"`) || !strings.Contains(upgraded, "mods/"+earlierSalt("alex.tiny")+"/a") || strings.Contains(upgraded, tinyBuild) {
		t.Fatalf("map kept wrong build: %s", upgraded)
	}
	copies, _ := filepath.Glob(filepath.Join(r.data, "rawmaps", "Updated saves", "*.json"))
	if len(copies) != 1 || strings.Contains(readF(t, copies[0]), "smpkg.") || !strings.Contains(readF(t, copies[0]), `"units":{`) || readF(t, slotPath) != string(native) || readF(t, slotPath+".verify") != "test integrity" {
		t.Fatalf("native save copies: %v", copies)
	}
	before, _ := earlierTreeHash(filepath.Join(r.data, "backups"))
	if err := cmdUpdate(flags); err != nil {
		t.Fatal(err)
	}
	after, _ := earlierTreeHash(filepath.Join(r.data, "backups"))
	if before != after || readF(t, doc) != upgraded {
		t.Fatal("second update changed converted documents or backups")
	}
}

func TestEarlierFolderOnLongProfilePath(t *testing.T) {
	requireWindowsSlicer(t)
	rig := newUpdateRig(t, "dev")
	oneStockRequest(t, rig.doom, "generated/image/stock/b.bimage")
	base := t.TempDir()
	data := filepath.Join(base, strings.Repeat("p", max(1, 133-len(base)-1)))
	if err := copyEarlierPinTree(filepath.Join("..", "tests", "fixtures", "store-retired", "data"), data); err != nil {
		t.Fatal(err)
	}
	source := filepath.Join(data, "mods", "alex.tiny@1.0.0+1")
	want, err := earlierTreeHash(source)
	if err != nil {
		t.Fatal(err)
	}
	for pass := 0; pass < 2; pass++ {
		if err := convertEarlierData(rig.doom, data); err != nil {
			t.Fatalf("conversion %d: %v", pass, err)
		}
		if !exists(pre10BackupsDir(data)) || !isRegular(filepath.Join(source, "mod.json")) {
			t.Fatal("missing converted folder or pre-1.0 backup")
		}
		if got, _ := earlierTreeHash(source); got == want {
			t.Fatal("earlier folder not converted")
		}
	}
}

func TestEarlierVariableMap(t *testing.T) {
	variable := func(name, value string) map[string]any {
		return map[string]any{"info": map[string]any{"name": name, "~type": "snapVarInfo_t"}, "initialValue": value, "~type": "snapVarString_t"}
	}
	vars := map[string]any{"allocCount": []int{0, 0, 0, 0, 6}, "string": []any{
		variable("smp.bounds.v1", "1;32672"), variable("String 0", "bound by index"),
		variable("smpprod1.v0.2", ""), variable("smnav1.cat/room.monster48.1.2.b5d4045c3f466fa9.0123456789abcdef", "JD"),
		variable("smnav1.cat/room.monster48.0.2.b5d4045c3f466fa9.0123456789abcdef", "QU"),
		variable("smpmod1.0.1", `{"mod":"a1234567@`+strings.Repeat("0", 64)+`","names":[]}`),
	}}
	b, _ := json.Marshal(map[string]any{"entities": []any{}, "variables": vars})
	next, changed, err := convertEarlierJSON(b, nil)
	if err != nil || !changed {
		t.Fatal(err)
	}
	for _, want := range []string{`"allocCount":[0,0,0,0,2]`, `"initialValue":"bound by index"`, `"name":"String 0 (restored)"`, `"bounds":"1;32671"`, `"data":["QU","JD"]`, `"local":true`, `"roots":[]`, `"format":3`} {
		if !bytes.Contains(next, []byte(want)) {
			t.Errorf("missing %s in %s", want, next)
		}
	}
	for _, prefix := range []string{"smp.bounds.", "smpmod1.", "smpprod1.", "smnav1."} {
		if bytes.Contains(next, []byte(prefix)) {
			t.Errorf("retained %s in %s", prefix, next)
		}
	}
	bad := bytes.ReplaceAll(b, []byte("b5d4045c3f466fa9"), []byte("b5d4045c3f466fa8"))
	if _, _, err := convertEarlierJSON(bad, nil); err == nil {
		t.Error("damaged navigation was silently kept")
	}
	data, root := t.TempDir(), t.TempDir()
	slotBody(t, filepath.Join(root, "701", "SNAPMAPS0000000000000000abcd", "map.decl"), string(b))
	paths, err := applyNativeMaps(t, data, root)
	if err != nil || len(paths) != 1 {
		t.Fatalf("map slot with variables only: %v, %v", paths, err)
	}
	if !strings.Contains(readF(t, paths[0]), `"format":3`) {
		t.Fatal("no converted member in native map copy")
	}
}

func TestEarlierExport(t *testing.T) {
	syntheticProcessGuard(t, false)
	data := t.TempDir()
	t.Setenv("LOCALAPPDATA", data)
	file := filepath.Join(t.TempDir(), "Dropped Room.zip")
	var input bytes.Buffer
	w := zip.NewWriter(&input)
	for name, value := range map[string]string{
		"Room.json":        `{"~type":"idSnapEntityPrefab","entities":[]}`,
		"prefab.meta.json": `{"desc":"A room","scripts":["mymodule.lua"],"mods":[{"mod":"a1234567@` + strings.Repeat("0", 64) + `"}]}`,
		"export.json":      `{"format":1,"bundles":[]}`, "files/preserved": "verbatim",
	} {
		s, err := w.Create(name)
		if err != nil {
			t.Fatal(err)
		}
		if _, err = s.Write([]byte(value)); err != nil {
			t.Fatal(err)
		}
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	writeF(t, file, input.String())
	if err := runCommand("convert", []string{file, "--yes"}, false); err != nil {
		t.Fatal(err)
	}
	z, err := zip.OpenReader(file)
	if err != nil {
		t.Fatal(err)
	}
	if len(z.File) != 2 {
		t.Fatalf("archive: %+v", z.File)
	}
	for _, f := range z.File {
		value, err := earlierEntry(f)
		if err != nil {
			t.Fatal(err)
		}
		if f.Name == "Room.json" && (!bytes.Contains(value, []byte(`"description":"A room"`)) || !bytes.Contains(value, []byte(`"scripts":["mymodule.lua"]`))) {
			t.Errorf("document %s", value)
		}
		if f.Name == "files/preserved" && string(value) != "verbatim" {
			t.Errorf("unexpected file content %s", value)
		}
	}
	z.Close()
	before := readF(t, file)
	if err := runCommand("convert", []string{file}, false); err != nil || readF(t, file) != before {
		t.Fatalf("retry: %v", err)
	}
	if !exists(pre10BackupsDir(appDataDir())) {
		t.Fatal("missing pre-1.0 backup for converted export")
	}
}

func TestEarlierMapAndPrefabFiles(t *testing.T) {
	data := t.TempDir()
	zero := strings.Repeat("0", 64)
	rawmap := filepath.Join(data, "rawmap.json")
	prefab := filepath.Join(data, "prefabs", "Room.json")
	meta := filepath.Join(data, "prefabs", "Room.meta.json")
	engine := "/* object */ \"entities\" : [  ]"
	row := fmt.Sprintf(`{"mod":"a1234567@%s","size":42,"names":["door"],"attached":true,"choices":{"key":"a1234567"}}`, zero)
	oldMap := "\ufeff{" + engine + `,"url":"https://example.test","snapmap-plus":{"format":1,"settings":{"bounds":"1;32000","render":"3;10000;0;0;0;1;1;1","other":"kept"},"mods":[` + row + `],"nav":[{"module":"room"}]}}`
	side := `{"desc":"An author's room","tags":["mine"],"mods":[` + row + `],"scripts":[{"content":"function onLoad() end"}],"thing":7}`
	writeF(t, rawmap, oldMap)
	writeF(t, prefab, "{"+engine+`,"~type":"idSnapMap"}`)
	writeF(t, meta, side)
	writeF(t, filepath.Join(data, "rawmaps", "stock.json"), `{"~type":"idSnapMap"}`)
	writeF(t, filepath.Join(data, "maps", "empty.json"), `{"snapmap-plus":{"format":1,"mods":[]}}`)
	if err := convertEarlierData("", data); err != nil {
		t.Fatal(err)
	}
	rawmap = filepath.Join(data, "rawmaps", "rawmap.json")
	out := readF(t, rawmap)
	for _, keep := range []string{engine, `"format":3`, `"render":"4;0"`, `"bounds":"1;32671"`, `"other":"kept"`, `"roots":["map","door"]`, `"mod":"a1234567"`, `"local":true`, `"nav":[{"module":"room"}]`} {
		if !strings.Contains(out, keep) {
			t.Errorf("missing %s in %s", keep, out)
		}
	}
	got := readF(t, prefab)
	if exists(meta) || !strings.Contains(got, `"description":"An author's room"`) || !strings.Contains(got, `"scripts":[{"content":"function onLoad() end"}]`) ||
		!strings.Contains(got, `"thing":7`) || !strings.Contains(got, engine) || strings.Contains(got, "snapmapPlus") ||
		!strings.Contains(got, `"snapmap-plus":{`) || !strings.Contains(got, `"format":3`) || !strings.Contains(got, `"roots":["map","door"]`) {
		t.Fatalf("prefab %s", got)
	}
	if !strings.Contains(readF(t, filepath.Join(data, "maps", "empty.json")), `"format":1`) {
		t.Fatal("empty format-1 map was changed")
	}
	backups, _ := filepath.Glob(filepath.Join(data, "backups", "earlier-data", "*", "*"))
	if len(backups) != 0 {
		t.Errorf("backup count %d", len(backups))
	}
	// Resume after writing the inline document but before retiring its sidecar.
	writeF(t, meta, side)
	if err := convertEarlierData("", data); err != nil || exists(meta) || readF(t, prefab) != got || readF(t, rawmap) != out {
		t.Fatalf("resume: %v", err)
	}
}

func TestEarlierDocumentKeepsConflictsAndUnsupportedPins(t *testing.T) {
	data := t.TempDir()
	p := filepath.Join(data, "prefabs", "room.json")
	side := filepath.Join(data, "prefabs", "room.meta.json")
	body := `{"~type":"idSnapEntityPrefab","snapmapPlus":{"format":1,"description":"edited inline","tags":[],"mods":[]}}`
	writeF(t, p, body)
	writeF(t, side, `{"desc":"edited separately"}`)
	if err := convertEarlierData("", data); err != nil || exists(side) {
		t.Errorf("inline prefab should win and retire stale sidecar: %v", err)
	}
	migrated := readF(t, p)
	if !strings.Contains(migrated, `"snapmap-plus"`) || !strings.Contains(migrated, `"description":"edited inline"`) || strings.Contains(migrated, "edited separately") {
		t.Errorf("expected inline description to win over stale sidecar: %s", migrated)
	}
	rawData := t.TempDir()
	raw := filepath.Join(rawData, "rawmap.json")
	pinned := `{"snapmap-plus":{"format":1,"mods":[{"mod":"a1234567@` + strings.Repeat("f", 64) + `","size":1}]}}`
	writeF(t, raw, pinned)
	if err := convertWithConsent(rawData, raw, true); err == nil || readF(t, raw) != pinned {
		t.Errorf("missing pin: %v", err)
	}
	_, err := os.Stat(filepath.Join(rawData, "backups"))
	if !os.IsNotExist(err) {
		t.Fatalf("unexpected backup for a refused change: %v", err)
	}
}

func TestEarlierSettings(t *testing.T) {
	for _, c := range []struct{ key, old, want string }{
		{"bounds", "1;16000.8", ""}, {"bounds", "1;99999", "1;32671"}, {"render", "4;8192", ""},
		{"render", "1;0;0;0;0;0;0;0", "4;0"}, {"render", "2;0;16000;1;2;3;4;5;6", ""},
		{"render", "2;1;8192;1;2;3;4;5;6", ""}, {"render", "4;224", "ERROR"}, {"render", "4;NaN", "ERROR"},
	} {
		value, err := earlierSetting(c.key, c.old)
		if c.want == "ERROR" && err == nil || c.want != "ERROR" && (err != nil || value != c.want) {
			t.Errorf("%s %s -> %s, %v", c.key, c.old, value, err)
		}
	}
	current := []byte(`{ "snapmap-plus": {"format":3,"mods":[{"mod":"a1234567","local":true,"roots":["map","door"],"size":0},{"mod":"b1234567","name":"B","units":{"map":"` + strings.Repeat("c", 64) + `"},"unavailable":["entities/b"],"size":1}],"settings":{"bounds":"1;32671","render":"4;0"}} }`)
	out, changed, err := convertEarlierJSON(current, nil)
	if err != nil || changed || !bytes.Equal(out, current) || !json.Valid(out) {
		t.Fatalf("current %s: %v", current, err)
	}
}

// The product reads format 3 alone, so a format 2 member is earlier by its format: it is written as format 3 with
// its rows in the current shape, whether it holds rows in the shape format 2 wrote or settings only.
func TestFormat2MemberBecomesFormat3(t *testing.T) {
	b, c := strings.Repeat("b", 64), strings.Repeat("c", 64)
	for src, want := range map[string]string{
		`{"snapmap-plus":{"format":2,"mods":[],"settings":{"bounds":"1;32671","render":"4;0"}}}`:                                                                                                                           `{"snapmap-plus":{"format":3,"mods":[],"settings":{"bounds":"1;32671","render":"4;0"}}}`,
		`{"snapmap-plus":{"format":2,"mods":[{"mod":"a1234567","local":true,"names":["door"],"attached":true,"size":0},{"mod":"b1234567","name":"B","objects":{"entities/b":"` + b + `"},"whole":"` + c + `","size":1}]}}`: `{"snapmap-plus":{"format":3,"mods":[{"mod":"a1234567","size":0,"local":true,"roots":["map","door"]},{"mod":"b1234567","name":"B","size":1,"units":{"entities/b":"` + b + `","support":"` + c + `"}}]}}`,
		`{"snapmap-plus":{"format":2,"mods":[{"mod":"a1234567","local":true,"roots":["door"],"size":0}]}}`:                                                                                                                 `{"snapmap-plus":{"format":3,"mods":[{"mod":"a1234567","size":0,"local":true,"roots":["door"]}]}}`,
	} {
		if !documentEvidence([]byte(src), nil) {
			t.Fatalf("a format 2 member was not counted as earlier: %s", src)
		}
		out, changed, err := convertEarlierJSON([]byte(src), nil)
		if err != nil || !changed || string(out) != want {
			t.Fatalf("%s -> %s (%v), want %s", src, out, err, want)
		}
		if documentEvidence(out, nil) {
			t.Fatalf("the converted member still counts as earlier: %s", out)
		}
	}
	// An empty format 2 member holds nothing to keep: it is left, and the product reads past it.
	empty := []byte(`{"snapmap-plus":{"format":2,"mods":[]}}`)
	if out, changed, err := convertEarlierJSON(empty, nil); err != nil || changed || !bytes.Equal(out, empty) || documentEvidence(empty, nil) {
		t.Fatalf("empty format 2 member: %s %v", out, err)
	}
}

// A format 2 map rewritten for an earlier setting is written whole as format 3, its current rows reshaped.
func TestEarlierSettingRewritesFormat2Rows(t *testing.T) {
	h := strings.Repeat("b", 64)
	src := []byte(`{"snapmap-plus":{"format":2,"mods":[{"mod":"a1234567","local":true,"names":["door"],"attached":true,"size":0},` +
		`{"mod":"b1234567","name":"B","objects":{"entities/b":"` + h + `"},"whole":"` + h[:63] + `c","unavailable":["*","asset/x"],"size":1}],"settings":{"render":"3;10000;0;0;0;1;1;1"}}}`)
	out, changed, err := convertEarlierJSON(src, nil)
	if err != nil || !changed {
		t.Fatalf("%s: %v", out, err)
	}
	var doc struct {
		Block struct {
			Format int
			Mods   []earlierObject
		} `json:"snapmap-plus"`
	}
	if err = json.Unmarshal(out, &doc); err != nil || doc.Block.Format != 3 || len(doc.Block.Mods) != 2 {
		t.Fatalf("%s: %v", out, err)
	}
	local, pinned := doc.Block.Mods[0], doc.Block.Mods[1]
	if string(local["roots"]) != `["map","door"]` || local["names"] != nil || local["attached"] != nil {
		t.Fatalf("local row %s", pinJSON(local))
	}
	if string(pinned["units"]) != `{"entities/b":"`+h+`","support":"`+h[:63]+`c"}` || string(pinned["unavailable"]) != `["map","asset/x"]` || pinned["objects"] != nil || pinned["whole"] != nil {
		t.Fatalf("pinned row %s", pinJSON(pinned))
	}
}

// A format 1 map's local row becomes a format 3 row naming its roots, "map" first when it was attached.
func TestEarlierLocalRowGetsRoots(t *testing.T) {
	zero := strings.Repeat("0", 64)
	for _, c := range []struct{ row, roots string }{
		{`{"mod":"a1234567@` + zero + `","names":["door","lamp"],"attached":true}`, `["map","door","lamp"]`},
		{`{"mod":"a1234567@` + zero + `","names":["door"]}`, `["door"]`},
		{`{"mod":"a1234567@` + zero + `"}`, `[]`},
	} {
		out, changed, err := convertEarlierJSON([]byte(`{"snapmap-plus":{"format":1,"mods":[`+c.row+`]}}`), nil)
		if err != nil || !changed {
			t.Fatalf("%s: %v", c.row, err)
		}
		want := `{"snapmap-plus":{"format":3,"mods":[{"mod":"a1234567","size":0,"local":true,"roots":` + c.roots + `}]}}`
		if string(out) != want {
			t.Fatalf("got %s, want %s", out, want)
		}
	}
}

// Every prefab carrying the earlier "snapmapPlus" block moves into the "snapmap-plus" member at format 3.
func TestEarlierPrefabBlockMovesToCarrier(t *testing.T) {
	current := []byte(`{"~type":"idSnapEntityPrefab","entities":[],"snapmapPlus":{"format":1,"description":"d","tags":[],"mods":[{"mod":"a1234567","local":true,"roots":["door"],"size":0}]}}`)
	out, changed, err := convertEarlierJSON(current, nil)
	wantCurrent := `{"~type":"idSnapEntityPrefab","entities":[],"snapmap-plus":{"description":"d","format":3,"mods":[{"mod":"a1234567","size":0,"local":true,"roots":["door"]}],"tags":[]}}`
	if err != nil || !changed || string(out) != wantCurrent {
		t.Fatalf("current earlier-key prefab: got %s (%v), want %s", out, err, wantCurrent)
	}
	if again, changed, err := convertEarlierJSON(out, nil); err != nil || changed || !bytes.Equal(again, out) {
		t.Fatalf("converted current prefab changed again: %s %v", again, err)
	}
	zero := strings.Repeat("0", 64)
	old := []byte(`{"~type":"idSnapEntityPrefab","entities":[],"snapmapPlus":{"format":1,"description":"d","tags":["t"],"summary":{"n":1},"mods":[{"mod":"a1234567@` + zero + `","names":["door"],"attached":true}]}}`)
	out, changed, err = convertEarlierJSON(old, nil)
	if err != nil || !changed {
		t.Fatalf("%s: %v", out, err)
	}
	want := `{"~type":"idSnapEntityPrefab","entities":[],"snapmap-plus":{"description":"d","format":3,"mods":[{"mod":"a1234567","size":0,"local":true,"roots":["map","door"]}],"summary":{"n":1},"tags":["t"]}}`
	if string(out) != want {
		t.Fatalf("got %s, want %s", out, want)
	}
	if again, changed, err := convertEarlierJSON(out, nil); err != nil || changed || !bytes.Equal(again, out) {
		t.Fatalf("converted prefab changed again: %s %v", again, err)
	}
	// The block first in the file: its separator goes with it.
	first := []byte(`{"snapmapPlus":{"format":1,"mods":[{"mod":"a1234567@` + zero + `"}]},"~type":"idSnapEntityPrefab"}`)
	out, _, err = convertEarlierJSON(first, nil)
	if err != nil || string(out) != `{"~type":"idSnapEntityPrefab","snapmap-plus":{"description":"","format":3,"mods":[{"mod":"a1234567","size":0,"local":true,"roots":[]}],"tags":[]}}` {
		t.Fatalf("first-member block: %s %v", out, err)
	}
}

func TestEarlierDocumentsPreserveRawStringBytes(t *testing.T) {
	const high = "\x97\xff"
	const utf = "\xc3\xa9"
	resolve := func(row earlierObject) (earlierObject, error) {
		return earlierObject{"mod": pinJSON("a1234567"), "local": pinJSON(true), "names": row["names"], "name": row["name"]}, nil
	}
	for _, kind := range []string{"idSnapMap", "idSnapEntityPrefab"} {
		t.Run(kind, func(t *testing.T) {
			key := carrierKey
			if kind == "idSnapEntityPrefab" {
				key = carrierKeyEarlier
			}
			src := []byte(`{"~type":"` + kind + `","note":"` + high + ` untouched",/* mods/old/keep */` +
				`"caption":"` + high + ` mods/old/first <&> \"mods\/old\/second\" ` + utf + high + `",` +
				`"` + key + `":{"format":1,"description":"` + high + `","mods":[{"id":"old","bundle":"retained",` +
				`"name":"label ` + high + `","names":["mods/old/item` + high + `"]}]}}`)
			out, changed, err := convertEarlierJSONWithRows(src, nil, resolve)
			if err != nil || !changed || !json.Valid(earlierJSONText(out)) {
				t.Fatalf("conversion: %s (%v)", out, err)
			}
			for _, want := range []string{`"note":"` + high + ` untouched"`, `/* mods/old/keep */`,
				`"caption":"` + high + ` mods/a1234567/first <&> \"mods/a1234567/second\" ` + utf + high + `"`,
				`"description":"` + high + `"`, `"name":"label ` + high + `"`, `"roots":["mods/a1234567/item` + high + `"]`} {
				if !bytes.Contains(out, []byte(want)) {
					t.Errorf("missing %q in %q", want, out)
				}
			}
			if again, changed, err := convertEarlierJSONWithRows(out, nil, resolve); err != nil || changed || !bytes.Equal(out, again) {
				t.Fatalf("second pass: %q (%v)", again, err)
			}
		})
	}
}

func TestEarlierResolvedMapNamespaces(t *testing.T) {
	src := []byte(`{"note":"myothermods/alex.old/leave","entities":[{"inherit":"mods/alex.old/npc","moduleName":"maps/modules/mods/alex.old/room"}],"snapmap-plus":{"format":1,"mods":[{"id":"alex.old","bundle":"retained"}]}}`)
	resolve := func(row earlierObject) (earlierObject, error) {
		return earlierObject{"mod": json.RawMessage(`"a1234567"`), "whole": json.RawMessage(`"checked"`)}, nil
	}
	out, changed, err := convertEarlierJSONWithRows(src, nil, resolve)
	if err != nil || !changed || !bytes.Contains(out, []byte(`"mods/a1234567/npc"`)) || !bytes.Contains(out, []byte(`"maps/modules/mods/a1234567/room"`)) || !bytes.Contains(out, []byte(`"myothermods/alex.old/leave"`)) {
		t.Fatalf("map namespace %s: %v", out, err)
	}
}

func TestEarlierPrefabMetadataPrefersInlineAndDescription(t *testing.T) {
	side := earlierObject{
		"description": pinJSON("canonical description"),
		"desc":        pinJSON("older desc"),
		"summary":     pinJSON(map[string]any{"author": "canonical"}),
		"author":      pinJSON("older"),
		"extra":       pinJSON(42),
		"tags":        pinJSON([]string{"side-tag"}),
	}
	block, err := earlierPrefabBlock(side)
	if err != nil {
		t.Fatalf("earlierPrefabBlock: %v", err)
	}
	if pinString(block, "description") != "canonical description" {
		t.Fatalf("expected description to win over desc, got %s", block["description"])
	}
	var summary map[string]any
	if err := json.Unmarshal(block["summary"], &summary); err != nil {
		t.Fatalf("summary: %v", err)
	}
	if summary["author"] != "canonical" || summary["extra"] != float64(42) {
		t.Fatalf("unexpected merged summary: %+v", summary)
	}
	inline := earlierObject{
		"description": pinJSON("inline wins"),
		"mods":        json.RawMessage("[]"),
	}
	added, err := mergePrefabBlock(inline, block)
	if err != nil || !added {
		t.Fatalf("mergePrefabBlock: added=%v err=%v", added, err)
	}
	if pinString(inline, "description") != "inline wins" || string(inline["tags"]) != `["side-tag"]` {
		t.Fatalf("unexpected merged inline block: %s", pinJSON(inline))
	}
}

func TestTolerantSettingsAllocCountAndRowUnits(t *testing.T) {
	variable := func(name, value string) map[string]any {
		return map[string]any{"info": map[string]any{"name": name, "~type": "snapVarInfo_t"}, "initialValue": value, "~type": "snapVarString_t"}
	}
	// Duplicate smp.bounds.v1 (last-wins), out-of-range smp.render.v1 (dropped), and short allocCount (left untouched).
	vars := map[string]any{
		"allocCount": []int{1, 2},
		"string": []any{
			variable("smp.bounds.v1", "1;10000"),
			variable("smp.bounds.v1", "1;32672"),
			variable("smp.render.v1", "4;224"),
		},
	}
	b, _ := json.Marshal(map[string]any{"~type": "idSnapMap", "entities": []any{}, "variables": vars})
	out, changed, err := convertEarlierJSON(b, nil)
	if err != nil || !changed {
		t.Fatalf("convertEarlierJSON: changed=%v err=%v", changed, err)
	}
	if !bytes.Contains(out, []byte(`"bounds":"1;32671"`)) || bytes.Contains(out, []byte(`"render"`)) {
		t.Fatalf("expected last-wins bounds and dropped out-of-range render: %s", out)
	}
	if !bytes.Contains(out, []byte(`"allocCount":[1,2]`)) {
		t.Fatalf("expected short allocCount left untouched: %s", out)
	}
	for _, raw := range []string{" null ", " [] "} {
		units, err := rowUnits(earlierObject{"units": json.RawMessage(raw)})
		if err != nil || len(units) != 0 {
			t.Fatalf("rowUnits(%q) = (%v, %v), want empty map", raw, units, err)
		}
	}
}

func TestKeepMissingPinsNamesTheMissingModsForEachItem(t *testing.T) {
	plan := &migrationPlan{needed: map[string]bool{}}
	first := &missingEarlierPins{items: []missingEarlierPin{{mod: "mod.b", build: strings.Repeat("1", 64)}}}
	second := &missingEarlierPins{items: []missingEarlierPin{{mod: "mod.a", build: strings.Repeat("2", 64)}, {mod: "mod.b", build: strings.Repeat("1", 64)}}}
	if !plan.keepMissingPins("a.json", first) || !plan.keepMissingPins("b.json", second) {
		t.Fatal("keepMissingPins declined missingEarlierPins")
	}
	notes := plan.itemNotices()
	if len(notes) != 2 || notes[0].Reason != "Original mod files unavailable: mod.b" ||
		notes[1].Reason != "Original mod files unavailable: mod.a, mod.b" {
		t.Fatalf("missing mod reasons: %+v", notes)
	}
}

func TestEarlierWrappedFilesSkipsBrokenComponent(t *testing.T) {
	src := t.TempDir()
	doom := t.TempDir()
	oneStockRequest(t, doom, "generated/decls/entitydef/stock/actor.decl")
	writeF(t, filepath.Join(src, "broken", "package.json"), `{corrupt`)
	writeF(t, filepath.Join(src, "good", "package.json"), `{"schema":"snapmap-plus.override-package.v1"}`)
	paths := []string{
		"broken/assets/decls/entitydef/bad.decl",
		"good/assets/decls/entitydef/custom.decl",
	}
	components := map[string]bool{"broken": true, "good": true}
	targets, err := earlierWrappedFiles(src, paths, components, &earlierResourceRoot{doom: doom})
	if err != nil {
		t.Fatalf("earlierWrappedFiles aborted on broken component: %v", err)
	}
	if targets["good/assets/decls/entitydef/custom.decl"] != "generated/decls/entitydef/custom.decl" {
		t.Fatalf("expected good component translated, got %v", targets)
	}
	if targets["broken/assets/decls/entitydef/bad.decl"] != "" {
		t.Fatalf("expected broken component skipped, got %v", targets)
	}
}
