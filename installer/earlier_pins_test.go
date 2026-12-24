package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/json"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

const tinyBuild = "d199e9576a74b1e648f7b971bcb09f705ba1fd1a0ec0c6099b0050e65e305f45"

func tinyPin(names ...string) earlierObject {
	return earlierObject{"id": pinJSON("alex.tiny"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(tinyBuild), "size": pinJSON(34), "names": pinJSON(names), "choices": pinJSON(map[string]string{"color": "blue"})}
}
func tinyFixture(t *testing.T, data string) string {
	t.Helper()
	mod := filepath.Join(data, "mods", "alex.tiny@1.0.0+1")
	if err := os.MkdirAll(filepath.Dir(mod), 0755); err != nil {
		t.Fatal(err)
	}
	if err := copyEarlierPinTree("testdata/earlier-tiny", mod); err != nil {
		t.Fatal(err)
	}
	return mod
}
func requireWindowsSlicer(t *testing.T) {
	t.Helper()
	if runtime.GOOS != "windows" {
		t.Skip("the native mod unit slicer uses Windows game archive APIs")
	}
}

func tinyResolver(t *testing.T, data string, z *zip.Reader) *earlierPins {
	t.Helper()
	requireWindowsSlicer(t)
	p := newEarlierPins(data, os.Getenv("SNAPMAP_TEST_DOOM"), z)
	t.Cleanup(p.close)
	return p
}

func TestEarlierUnitCallsIsolateInstallAndWorkspace(t *testing.T) {
	requireWindowsSlicer(t)
	const first = "generated/decls/entitydef/test/first.decl"
	const second = "generated/decls/entitydef/test/second.decl"
	for _, tc := range []struct{ present, absent string }{{first, second}, {second, first}} {
		t.Run(filepath.Base(tc.present), func(t *testing.T) {
			t.Parallel()
			doom, work := t.TempDir(), t.TempDir()
			oneStockRequest(t, doom, tc.present)
			p := newEarlierPins("", doom, nil)
			writeF(t, filepath.Join(work, "requests.txt"), tc.present+"\n"+tc.absent+"\n")
			for range 3 {
				output, err := p.run(work, "classify=1")
				if err != nil || output != "1\t"+tc.present+"\r\n0\t"+tc.absent+"\r\n" {
					t.Fatalf("classify: %q, %v", output, err)
				}
			}
		})
	}
}

func TestEarlierPinRebuildsDecalAtlasDependency(t *testing.T) {
	requireWindowsSlicer(t)
	const salt = "decals01"
	const material = "materials/stamp.decl"
	const atlas = "generated/decalatlas/decals/sign.bimage"
	const body = "{\ndecaldiffusemap \"decals/sign.tga\"\n}\n"
	const oldBuild = "f2f6c0ce534375cad0f13434008fd1eed83173cbfb21a8e894a6e572bb3d2b94"
	doom, folder := t.TempDir(), t.TempDir()
	writeSyntheticRetailCatalog(t, doom, "snap_gameresources",
		syntheticRetailEntry{"decalatlas", "decals/sign.tga", atlas, "atlas pixels"},
		syntheticRetailEntry{"image", "decals/sign.tga", "generated/image/decals/sign.bimage", "image pixels"})
	writeF(t, filepath.Join(folder, material), body)
	// Rule 33 recorded a decal channel as a regular image.
	b := &earlierBundle{
		id: salt, folder: folder, inline: true, rules: 33, hash: oldBuild,
		descriptor: []byte(`{"name":"Sign","snapmap-plus":{"format":2,"salt":"decals01"}}`),
		files:      []earlierBlob{{Path: material, SHA256: sha256Hex([]byte(body)), Size: int64(len(body))}},
	}
	b.block = pinJSON(earlierObject{"format": pinJSON(2), "salt": pinJSON(salt), "rules": pinJSON(b.rules),
		"build": pinJSON(b.hash), "registries": pinJSON(earlierObject{}), "files": pinJSON([]earlierObject{{"path": pinJSON(material),
			"sha256": pinJSON(b.files[0].SHA256), "size": pinJSON(len(body)),
			"provides": pinJSON(map[string]string{"type": "material", "name": "mods/" + salt + "/stamp"}),
			"needs":    pinJSON([]map[string]string{{"type": "image", "name": "decals/sign.tga"}})}})})
	p := newEarlierPins(t.TempDir(), doom, nil)
	t.Cleanup(p.close)
	row, _, _, err := p.resolveBundleRow(nil, salt, b, []string{material}, false)
	if err != nil {
		t.Fatal(err)
	}
	var units map[string]string
	if err := json.Unmarshal(row["units"], &units); err != nil {
		t.Fatal(err)
	}
	raw, ok := p.readUnitManifestFile(units["asset/materials/stamp"], true)
	var unit struct{ Game []struct{ Path string } }
	if !ok || json.Unmarshal(raw, &unit) != nil || len(unit.Game) != 1 || unit.Game[0].Path != atlas {
		t.Fatalf("pinned decal material has the wrong dependency: %s", raw)
	}
}

func TestEarlierUnitOutputLongPathAndWriteFailure(t *testing.T) {
	t.Parallel()
	data := t.TempDir()
	src := tinyFixture(t, data)
	p := tinyResolver(t, data, nil)
	defer p.close()
	if err := p.ready(); err != nil {
		t.Fatal(err)
	}
	if err := convertEarlierFolders(data); err != nil {
		t.Fatal(err)
	}
	out := filepath.Join(data, strings.Repeat("long-path-", 12), strings.Repeat("profile-", 12), "\u65b0\u3057\u3044\u30d5\u30a9\u30eb\u30c0\u30fc")
	if err := os.MkdirAll(out, 0755); err != nil {
		t.Fatal(err)
	}
	const pin = "2d568f5efd7266e7808f8b227ac012af4461add0a46a5a1f1904ca544604b048"
	args := []string{"mod=.", "out=" + out, "names=mods/k03sc6ny/a", "compose=1"}
	result, err := p.run(src, args...)
	if err != nil || !strings.Contains(result, "\t"+pin+"\t") {
		t.Fatalf("writing unit: %v, %s", err, result)
	}
	manifest := filepath.Join(out, "units", pin+".json")
	raw, err := os.ReadFile(manifest)
	if err != nil || fmt.Sprintf("%x", sha256.Sum256(raw)) != pin {
		t.Fatalf("manifest %s: %v", manifest, err)
	}
	if !isRegular(filepath.Join(out, "0-unit", "entities", "a.decl")) || !isRegular(filepath.Join(out, "units", pin+".keep.txt")) {
		t.Fatal("missing composed unit or file list")
	}
	if err := os.Remove(manifest); err != nil {
		t.Fatal(err)
	}
	if err := os.Mkdir(manifest, 0755); err != nil {
		t.Fatal(err)
	}
	result, err = p.run(src, args...)
	if err == nil || strings.Contains(result, "\t"+pin+"\t") ||
		!strings.HasPrefix(result, "cannot write unit "+pin) || !strings.Contains(result, "\r\nbuild k03sc6ny\t") {
		t.Fatalf("unwritable manifest: %v, %s", err, result)
	}
}

func TestEarlierPinExactObjectAndMapUnit(t *testing.T) {
	t.Parallel()
	data := t.TempDir()
	builds := filepath.Join(data, "mods", ".builds")
	if err := os.MkdirAll(builds, 0755); err != nil {
		t.Fatal(err)
	}
	if err := copyEarlierPinTree("testdata/earlier-tiny", filepath.Join(builds, "alex.tiny@1.0.0+1")); err != nil {
		t.Fatal(err)
	}
	p := tinyResolver(t, data, nil)
	units := func(row earlierObject) map[string]string {
		t.Helper()
		var u map[string]string
		if row["objects"] != nil || row["whole"] != nil || row["names"] != nil || row["attached"] != nil || json.Unmarshal(row["units"], &u) != nil {
			t.Fatalf("not a format 3 pinned row: %s", pinJSON(row))
		}
		for root, h := range u {
			if !isRegular(filepath.Join(data, "cache", "content", "units", h+".json")) {
				t.Fatalf("unit of %s not stored: %s", root, h)
			}
		}
		return u
	}
	// The tiny mod gives a map nothing of its own: a row placing an object carries only that object's unit.
	row, e := p.row(tinyPin("mods/alex.tiny/a"))
	if e != nil {
		t.Fatal(e)
	}
	if u := units(row); len(u) != 1 || u["entities/a"] == "" || row["unavailable"] != nil || row["roots"] != nil || string(row["size"]) != "17" || row["choices"] == nil {
		t.Fatalf("wrong object row: %s", pinJSON(row))
	}
	// A row used in the map ("attached") carries the map unit even when it is empty; "map" in units itself
	// marks uses_map=1 so no redundant "roots":["map"] is written.
	req := tinyPin("mods/alex.tiny/a")
	req["attached"] = pinJSON(true)
	row, e = p.row(req)
	if e != nil {
		t.Fatal(e)
	}
	if u := units(row); len(u) != 2 || u["entities/a"] == "" || u["map"] == "" || row["roots"] != nil || string(row["size"]) != "17" {
		t.Fatalf("wrong attached row: %s", pinJSON(row))
	}
	// A name the build does not have is unavailable; nothing stands in for it.
	row, e = p.row(tinyPin("mods/alex.tiny/a", "mods/alex.tiny/absent"))
	if e != nil {
		t.Fatal(e)
	}
	var missing []string
	_ = json.Unmarshal(row["unavailable"], &missing)
	if u := units(row); len(u) != 1 || u["entities/a"] == "" || len(missing) != 1 || missing[0] != "mods/"+earlierSalt("alex.tiny")+"/absent" {
		t.Fatalf("wrong unavailable name: %s", pinJSON(row))
	}
	row, e = p.row(tinyPin("mods/alex.tiny/absent"))
	if e != nil {
		t.Fatal(e)
	}
	if u := units(row); len(u) != 0 || string(row["unavailable"]) != `["mods/`+earlierSalt("alex.tiny")+`/absent"]` || string(row["size"]) != "0" {
		t.Fatalf("wrong row of only an unavailable name: %s", pinJSON(row))
	}
	// A row that names nothing carries the support unit when the mod has no rule-scope map unit, so it names something without activating map rules.
	row, e = p.row(tinyPin())
	if e != nil {
		t.Fatal(e)
	}
	if u := units(row); len(u) != 1 || u["support"] == "" || row["unavailable"] != nil || row["roots"] != nil {
		t.Fatalf("wrong row of no names: %s", pinJSON(row))
	}
	// Attached with no names: the map root alone, no "roots".
	req = tinyPin()
	req["attached"] = pinJSON(true)
	row, e = p.row(req)
	if e != nil {
		t.Fatal(e)
	}
	if u := units(row); len(u) != 1 || u["map"] == "" || row["roots"] != nil {
		t.Fatalf("wrong attached row of no names: %s", pinJSON(row))
	}
}
func TestEarlierPinNeedsOriginalAndVerifiedFiles(t *testing.T) {
	t.Parallel()
	data := t.TempDir()
	src := tinyFixture(t, data)
	p := tinyResolver(t, data, nil)
	row := tinyPin()
	row["bundle"] = pinJSON(strings.Repeat("f", 64))
	if _, e := p.row(row); e == nil {
		t.Fatal("substituted a different release")
	}
	if e := os.WriteFile(filepath.Join(src, "assets/generated/decls/entitydef/mods/alex.tiny/a.decl"), []byte("changed"), 0644); e != nil {
		t.Fatal(e)
	}
	if _, e := p.row(tinyPin()); e == nil {
		t.Fatal("accepted changed asset")
	}
	if _, e := os.Stat(filepath.Join(data, "cache")); !os.IsNotExist(e) {
		t.Fatal("failed pin published content")
	}
}
func tinyZIP(t *testing.T, extra string) *zip.Reader {
	var buf bytes.Buffer
	w := zip.NewWriter(&buf)
	const prefix = "mods/alex.tiny@1.0.0+1/"
	err := filepath.WalkDir("testdata/earlier-tiny", func(p string, d fs.DirEntry, err error) error {
		if err != nil || d.IsDir() {
			return err
		}
		b, e := os.ReadFile(p)
		if e != nil {
			return e
		}
		rel, _ := filepath.Rel("testdata/earlier-tiny", p)
		f, e := w.Create(prefix + filepath.ToSlash(rel))
		if e != nil {
			return e
		}
		_, e = f.Write(b)
		return e
	})
	if err != nil {
		t.Fatal(err)
	}
	if extra != "" {
		f, e := w.Create(extra)
		if e != nil {
			t.Fatal(e)
		}
		f.Write([]byte("original only"))
	}
	if e := w.Close(); e != nil {
		t.Fatal(e)
	}
	z, e := zip.NewReader(bytes.NewReader(buf.Bytes()), int64(buf.Len()))
	if e != nil {
		t.Fatal(e)
	}
	return z
}
func TestEarlierPinArchiveCompleteness(t *testing.T) {
	t.Parallel()
	for _, extra := range []string{"", "mods/alex.tiny@1.0.0+1/unverified.txt"} {
		data := t.TempDir()
		p := tinyResolver(t, data, tinyZIP(t, extra))
		if _, e := p.row(tinyPin("mods/alex.tiny/a")); e != nil {
			t.Fatal(e)
		}
		var out bytes.Buffer
		w := zip.NewWriter(&out)
		e := p.addToArchive(w, nil)
		if (extra == "") != (e == nil) {
			t.Fatalf("archive %q: %v", extra, e)
		}
		w.Close()
		if extra == "" {
			z, e := zip.NewReader(bytes.NewReader(out.Bytes()), int64(out.Len()))
			if e != nil || len(z.File) != 2 {
				t.Fatalf("exported entries: %v %v", z, e)
			}
		}
	}
}

func TestEarlierSaltedPins(t *testing.T) {
	t.Parallel()
	const salt = "ac97d421"
	for _, assets := range []bool{true, false} {
		data := t.TempDir()
		dir := filepath.Join(data, "mods", "salted")
		if err := os.MkdirAll(filepath.Join(dir, "entities"), 0755); err != nil {
			t.Fatal(err)
		}
		p := tinyResolver(t, data, nil)
		payload := []byte("{\n\tsize = \"1\";\n}\n")
		id := map[string]any{"format": 2, "salt": salt}
		author := map[string]any{"name": "Salted", "snapmap-plus": id}
		makeFile := func(rel string, b []byte) {
			out := filepath.Join(dir, filepath.FromSlash(rel))
			if err := os.MkdirAll(filepath.Dir(out), 0755); err != nil {
				t.Fatal(err)
			}
			if err := os.WriteFile(out, b, 0644); err != nil {
				t.Fatal(err)
			}
		}
		var hash string
		if assets {
			route := "generated/decls/entitydef/mods/" + salt + "/a.decl"
			rel := "assets/" + route
			sha := fmt.Sprintf("%x", sha256.Sum256(payload))
			provided := map[string]string{"name": "mods/" + salt + "/a", "type": "entityDef"}
			file := map[string]any{"blob": sha, "needs": []any{}, "path": rel, "provides": provided, "request": route, "size": len(payload)}
			canonical := pinJSON(map[string]any{"files": []any{file}, "format": 2, "id": salt, "name": "Salted"})
			hash = fmt.Sprintf("%x", sha256.Sum256(canonical))
			id["build"] = hash
			id["files"] = []any{map[string]any{"sha256": sha, "needs": []any{}, "path": rel, "provides": provided, "size": len(payload)}}
			makeFile(rel, payload)
			makeFile("mod.json", pinJSON(author))
		} else {
			makeFile("mod.json", pinJSON(author))
			makeFile("entities/a.decl", payload)
			if err := p.ready(); err != nil {
				t.Fatal(err)
			}
			// The native builder records the exact canonical hash in this test folder's sidecar.
			out, e := p.run(dir, "mod=.", "out=.test-output", "names=map")
			if e != nil {
				t.Fatalf("build: %v %s", e, out)
			}
			raw, e := os.ReadFile(filepath.Join(dir, ".build", "manifest.json"))
			if e != nil {
				t.Fatal(e)
			}
			var block earlierObject
			_ = json.Unmarshal(raw, &block)
			hash = pinString(block, "build")
		}
		row := earlierObject{"mod": pinJSON(salt + "@" + hash), "names": pinJSON([]string{"mods/" + salt + "/a"})}
		next, e := p.row(row)
		if e != nil {
			t.Fatalf("assets=%v: %v", assets, e)
		}
		if next["unavailable"] != nil || !strings.Contains(string(next["units"]), `"entities/a"`) || string(next["size"]) != "17" {
			t.Fatalf("%v: %s", assets, pinJSON(next))
		}
		if assets {
			author["name"] = "Changed"
			makeFile("mod.json", pinJSON(author))
			other := tinyResolver(t, data, nil)
			if _, e = other.row(row); e == nil {
				t.Fatal("accepted an edited descriptor")
			}
		}
	}
}

func TestEarlierPreSaltAuthorBuild(t *testing.T) {
	data := t.TempDir()
	src := tinyFixture(t, data)
	raw, err := os.ReadFile(filepath.Join(src, "bundle.canonical.json"))
	if err != nil {
		t.Fatal(err)
	}
	var canonical earlierObject
	if err = json.Unmarshal(raw, &canonical); err != nil {
		t.Fatal(err)
	}
	var files []earlierObject
	if err = json.Unmarshal(canonical["files"], &files); err != nil {
		t.Fatal(err)
	}
	for _, f := range files {
		f["sha256"] = f["blob"]
		delete(f, "blob")
		delete(f, "request")
	}
	doc := earlierObject{"id": canonical["id"], "version": canonical["version"], "name": canonical["name"], "author": canonical["author"], "snapmap-plus": pinJSON(earlierObject{"build": pinJSON(1), "bundle": pinJSON(tinyBuild), "files": pinJSON(files)})}
	if err = os.WriteFile(filepath.Join(src, "mod.json"), pinJSON(doc), 0644); err != nil {
		t.Fatal(err)
	}
	for _, leaf := range []string{"bundle.canonical.json", "bundle.json"} {
		if err = os.Remove(filepath.Join(src, leaf)); err != nil {
			t.Fatal(err)
		}
	}
	p := tinyResolver(t, data, nil)
	next, err := p.row(tinyPin("mods/alex.tiny/b"))
	if err != nil {
		t.Fatal(err)
	}
	if string(next["size"]) != "17" || !strings.Contains(string(next["units"]), "/b") {
		t.Fatalf("incorrect row %s", pinJSON(next))
	}
}

func TestPreSaltInlineStockModelAlias(t *testing.T) {
	data := t.TempDir()
	pins := tinyResolver(t, data, nil)
	pins.doom = filepath.Join(data, "retail")
	const stock = "cooked/model/models/retail/star.bmodel"
	const moved = "cooked/model/models/custom/star.bmodel"
	oneStockRequest(t, pins.doom, stock)
	legacy := map[string]any{"source": "overrides"}
	sha := fmt.Sprintf("%x", sha256.Sum256([]byte("stock mesh")))
	row := map[string]any{"path": "assets/" + moved, "needs": []any{}, "provides": map[string]string{"type": "model", "name": moved}}
	row["request"] = moved
	row["stock"] = map[string]string{"source": stock, "sha256": sha}
	record := pinJSON(map[string]any{"format": 1, "version": "1", "id": "test.props", "build": 1,
		"extra": map[string]any{"legacy": legacy}, "files": []any{row}})
	hash := fmt.Sprintf("%x", sha256.Sum256(record))
	delete(row, "request")
	delete(row, "stock")
	row["source"], row["sha256"], row["inAssets"] = stock, sha, false
	block := map[string]any{"format": 1, "build": 1, "bundle": hash, "legacy": legacy, "stock": []any{row}}
	doc := map[string]any{"id": "test.props", "version": "1", "snapmap-plus": block}
	src := filepath.Join(data, "mod")
	writeF(t, filepath.Join(src, "mod.json"), string(pinJSON(doc)))
	p := migrationPlan{pins: pins}
	b, err := p.originalBuild(src, data, map[string]bool{}, prunedStock{hash, map[string]bool{"assets/" + moved: true}})
	if err != nil || b == nil || !b.added.dropped[moved] || b.added.files[moved].reference != "models/retail/star" {
		t.Fatalf("expected the verified inline record to resolve the relocated stock mesh, got %v (%v)", b, err)
	}
}
