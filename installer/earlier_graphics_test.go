package main

import (
	"bytes"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestEarlierParticleSourceAndCache(t *testing.T) {
	data := t.TempDir()
	mod := filepath.Join(data, "mods", "sample")
	path := filepath.Join(mod, "materials", "glow.decl")
	manifest := filepath.Join(mod, modBuildManifest)
	original, err := os.ReadFile(filepath.Join("..", "tests", "fixtures", "modprog", "legacy_particle_explosion.decl"))
	if err != nil {
		t.Fatal(err)
	}
	for file, contents := range map[string][]byte{filepath.Join(mod, "mod.json"): []byte(`{"name":"Example"}`), path: original, manifest: []byte(`{"format":2,"salt":"a1234567","rules":1,"build":"generated"}`)} {
		if err := os.MkdirAll(filepath.Dir(file), 0700); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(file, contents, 0600); err != nil {
			t.Fatal(err)
		}
	}
	if err := convertEarlierData("", data); err != nil {
		t.Fatal(err)
	}
	got, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	for _, part := range []string{"type\tparticle", "lighting\texplosion", "gradient\t{ 1, 0.099899, 0, 1, 0.111932, 0.022174 }", `glowmask	"mods/wuahwfly/effect/texture/fire/explosion_m_33_emissive_2.tga"`, "softdistance\t20.997376"} {
		if !strings.Contains(string(got), part) {
			t.Fatal("missing", part)
		}
	}
	if bytes.Contains(got, []byte("eternalparticle")) || exists(manifest) {
		t.Fatal("retained obsolete shader data")
	}
	if err := convertEarlierData("", data); err != nil {
		t.Fatal(err)
	}
	again, _ := os.ReadFile(path)
	if !bytes.Equal(again, got) {
		t.Fatal("second conversion changed the source")
	}
	if !exists(pre10BackupsDir(data)) {
		t.Fatal("missing pre-1.0 author backup")
	}
	if side, _ := filepath.Glob(filepath.Join(mod, ".build", "before-graphics-*.json")); len(side) > 0 {
		t.Fatal("unexpected generated manifest duplicate")
	}
}

func TestAuthoredUnusedMaterials(t *testing.T) {
	data := t.TempDir()
	dir := filepath.Join(data, "mods", "renderer-examples")
	const id = "sample.props"
	salt := earlierSalt(id)
	writeF(t, filepath.Join(dir, "mod.json"), `{"snapmap-plus":{"format":2,"salt":"`+salt+`"}}`)
	const oldRoot = ".unused/generated/material/mods/"
	hidden := filepath.Join(dir, oldRoot, id, "props", "crate.decl")
	conflict := filepath.Join(dir, oldRoot, id, "props", "wall.decl")
	other := filepath.Join(dir, oldRoot, "another.mod", "foreign.decl")
	unrelated := filepath.Join(dir, ".unused/generated/ribbon/mods", id, "ribbon.decl")
	target := filepath.Join(dir, "materials", "props", "crate.decl")
	edited := filepath.Join(dir, "materials", "props", "wall.decl")
	const original = "{look particle\ndiffusemap \"mods/sample.props/crate.tga\"\n}\n"
	for _, path := range []string{hidden, conflict, other, unrelated} {
		writeF(t, path, original)
	}
	writeF(t, edited, "{\ndiffusemap \"textures/edited\"\n}\n")
	manifest := filepath.Join(dir, modBuildManifest)
	build := `{"format":2,"salt":"` + salt + `","rules":30,"build":"derived"}`
	writeF(t, manifest, build)
	if err := convertEarlierData("", data); err != nil {
		t.Fatal(err)
	}
	got := readF(t, target)
	if !strings.Contains(got, "type particle") || !strings.Contains(got, `"mods/`+salt+`/crate.tga"`) || exists(hidden) || exists(manifest) {
		t.Fatalf("material recovery or build invalidation failed: %q", got)
	}
	for _, path := range []string{conflict, other, unrelated} {
		if readF(t, path) != original {
			t.Fatalf("lost earlier source at %s", path)
		}
	}
	if readF(t, edited) != "{\ndiffusemap \"textures/edited\"\n}\n" || exists(filepath.Join(dir, "materials", "foreign.decl")) {
		t.Fatal("changed conflicting or foreign material")
	}
	writeF(t, manifest, build)
	if err := convertEarlierData("", data); err != nil {
		t.Fatal(err)
	}
	if readF(t, manifest) != build || readF(t, target) != got {
		t.Fatal("second pass changed the rebuilt manifest or the recovered material")
	}
}

func TestUnrelatedAndMalformedEarlierParticleSources(t *testing.T) {
	unrelated := []byte("{\r\n/*\r\neternalparticle {1,2,3,4}\r\nstageprogram snapmapplus/eternal/uberparticles\r\n*/\r\nsubblock {\r\nmultiblendsoftness {1,1,1,1}\r\n}\r\nemissive\tcustomExpr\r\n}\r\n")
	if out, err := upgradeEarlierMaterial(unrelated); err != nil || !bytes.Equal(out, unrelated) {
		t.Fatal(out, err)
	}
	if _, err := upgradeEarlierMaterial([]byte("{\neternalparticle\t{1, invalid}\n}")); err == nil {
		t.Fatal("accepted malformed vector")
	}
}

func TestEarlierLayeredSource(t *testing.T) {
	original, err := os.ReadFile(filepath.Join("..", "tests", "fixtures", "modprog", "legacy_wounds.decl"))
	if err != nil {
		t.Fatal(err)
	}
	got, err := upgradeEarlierMaterial(original)
	if err != nil {
		t.Fatal(err)
	}
	for _, part := range []string{"type\tlayered", "wounds\tyes", `layer1	"mods/wuahwfly/ml/art/tile/gore/blood_gore_char_albedo.tga"`, "surfacetype\t"} {
		if !strings.Contains(string(got), part) {
			t.Fatal("missing", part)
		}
	}
	for _, part := range []string{"multiblend", "blendlayer1", "layerstilingfactor"} {
		if strings.Contains(string(got), part) {
			t.Fatal("retained old key", part)
		}
	}
	again, err := upgradeEarlierMaterial(got)
	if err != nil || !bytes.Equal(again, got) {
		t.Fatal("layered source changed on second conversion", err)
	}
}

func TestEarlierCompactLookHeader(t *testing.T) {
	for _, test := range []struct{ in, want string }{
		{"{look layered}", "{\ntype layered\n}"},
		{"  { look particle\r\n  glow 2\r\n}\r\n", "  {\r\n type particle\r\n  glow 2\r\n}\r\n"},
		{"\t{LoOk Particle // a colour\r\n}\r\n", "\t{\r\ntype Particle // a colour\r\n}\r\n"},
		{"/*\n{look layered}\n*/\n{\nsubblock\n{look particle}\n}\n", "/*\n{look layered}\n*/\n{\nsubblock\n{look particle}\n}\n"},
	} {
		got, err := upgradeEarlierMaterial([]byte(test.in))
		if err != nil || string(got) != test.want {
			t.Errorf("%q yielded %q, %v; want %q", test.in, got, err, test.want)
		}
	}
}

func TestEarlierLookMixedLineEndingsAndVectorPunctuation(t *testing.T) {
	// Mixed CRLF and LF lines must parse cleanly without corrupting values.
	mixed := "{\r\neternalparticle {1, 2, 1, 0};\neternalparticlefade (5, 1, 10, 0);\r\n}\n"
	got, err := upgradeEarlierMaterial([]byte(mixed))
	if err != nil {
		t.Fatalf("mixed EOL material failed: %v", err)
	}
	s := string(got)
	if !strings.Contains(s, "type\tparticle") || !strings.Contains(s, "glow\t2") || !strings.Contains(s, "softdistance\t10") {
		t.Fatalf("unexpected mixed EOL output:\n%s", s)
	}
	if !strings.Contains(s, "\r\n") {
		t.Fatalf("expected CRLF to be preserved:\n%q", s)
	}

	for _, tc := range []struct {
		in   string
		want [4]float64
	}{
		{"{1, 2, 3, 4};", [4]float64{1, 2, 3, 4}},
		{"(1, 2, 3);", [4]float64{1, 2, 3, 0}},
		{`"2.5";`, [4]float64{2.5, 2.5, 2.5, 2.5}},
		{`"{1, 2}"`, [4]float64{1, 2, 0, 0}},
	} {
		v, err := earlierVector(tc.in)
		if err != nil || v != tc.want {
			t.Errorf("earlierVector(%q) = (%v, %v), want %v", tc.in, v, err, tc.want)
		}
	}
}
