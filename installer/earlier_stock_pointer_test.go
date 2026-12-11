package main

import (
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
)

// Where a file at each of DOOM's global requests goes in a mod of today, and how the mod names it. A ribbon decl
// and every binary kind a mod ships have a place; a kind named by rules the translation does not hold has none.
func TestEarlierAddedShapes(t *testing.T) {
	const salt = "abcd1234"
	for _, c := range []struct{ request, kind, name, file, reference, engine string }{
		{"generated/decls/ribbon/crucible_magnetic_trail.decl", "ribbon", "crucible_magnetic_trail",
			"decls/ribbon/crucible_magnetic_trail.decl", "decls/ribbon/crucible_magnetic_trail", "mods/abcd1234/crucible_magnetic_trail"},
		{"generated/decls/entitydef/prop/star.decl", "entitydef", "prop/star",
			"entities/prop/star.decl", "entities/prop/star", "mods/abcd1234/prop/star"},
		{"generated/image/models/star_d.bimage", "image", "models/star_d", "images/models/star_d.bimage", "images/models/star_d",
			"mods/abcd1234/models/star_d"},
		{"cooked/model/models/mapobjects/prop/hell_star/hell_star.bmodel", "model", "models/mapobjects/prop/hell_star/hell_star",
			"meshes/models/mapobjects/prop/hell_star/hell_star.bmodel", "meshes/models/mapobjects/prop/hell_star/hell_star",
			"mods/abcd1234/models/mapobjects/prop/hell_star/hell_star"},
		{"cooked/anim/md6/cineractive/bfg_division/spencer_office/idle_a.bmd6anim", "anim",
			"md6/cineractive/bfg_division/spencer_office/idle_a.md6anim", "animations/cineractive/bfg_division/spencer_office/idle_a.bmd6anim",
			"animations/cineractive/bfg_division/spencer_office/idle_a.md6anim",
			"md6/mods/abcd1234/cineractive/bfg_division/spencer_office/idle_a.md6anim"},
		{"generated/skeleton/md6/weapons/crucible/crucible.bmd6skl", "skeleton", "md6/weapons/crucible/crucible.md6skl",
			"meshes/weapons/crucible/crucible.bmd6skl", "meshes/weapons/crucible/crucible.md6skl",
			"md6/mods/abcd1234/weapons/crucible/crucible.md6skl"},
		{"generated/basemodel/md6/weapons/crucible/crucible.bmd6model", "basemodel", "md6/weapons/crucible/crucible.md6mesh",
			"meshes/weapons/crucible/crucible.bmd6model", "meshes/weapons/crucible/crucible.md6mesh",
			"md6/mods/abcd1234/weapons/crucible/crucible.md6mesh"},
		{"generated/swf/props/marquee.bswf", "swf", "swf/props/marquee.swf", "movies/props/marquee.bswf", "movies/props/marquee.swf",
			"swf/mods/abcd1234/props/marquee.swf"},
		// Found by path alone: a movie's atlas and a mesh's collision models carry no name of their own.
		{"generated/swf/props/marquee.bimage", "", "", "movies/props/marquee.bimage", "", ""},
		{"generated/model/md6/weapons/crucible/collision/blade.bmodel", "", "", "collision/weapons/crucible/collision/blade.bmodel", "", ""},
		{"generated/cm/md6/weapons/crucible/collision/blade.bcm", "", "", "collision/weapons/crucible/collision/blade.bcm", "", ""},
	} {
		got, ok := earlierAddedShapeOf(salt, c.request)
		if !ok || got.kind != c.kind || got.name != c.name || got.file != c.file || got.reference != c.reference || got.engine != c.engine {
			t.Errorf("%s: ok=%v %+v", c.request, ok, got)
		}
	}
	for _, request := range []string{
		"generated/decalatlas/decals/blood.bimage", "generated/discreteanimation/props/fan.dmodel", "virtualtextures/board.pages",
		"generated/basemodel/md6/weapons/crucible/crucible.bmd6skl", "generated/decls/ribbon/.decl", "data/notes.txt",
	} {
		if got, ok := earlierAddedShapeOf(salt, request); ok {
			t.Errorf("%s has no place a mod names it by, but got %+v", request, got)
		}
	}
	// Two requests are the same kind of file only when their roots and extensions agree.
	a, _ := earlierAddedShapeOf(salt, "cooked/model/models/a.bmodel")
	b, _ := earlierAddedShapeOf(salt, "cooked/model/models/sub/b.bmodel")
	c, _ := earlierAddedShapeOf(salt, "generated/model/md6/a/collision/b.bmodel")
	if a.class != b.class || a.class == c.class {
		t.Fatalf("classes: %q %q %q", a.class, b.class, c.class)
	}
}

// The three shapes behind the mods an earlier beta left in format 1: DOOM's own bytes recorded under another path
// (a model, an animation, a skeleton at a mesh's path), a ribbon decl of the mod's own, and the binary kinds a mod
// ships. Each is classified without an error, so no folder is deferred for them.
func TestEarlierRelocatedStockPointersAndAddedKinds(t *testing.T) {
	data := t.TempDir()
	game := filepath.Join(data, "game")
	const stockModel = "cooked/model/models/mapobjects/prop/hell/hell_star/hell_star.bmodel"
	oneStockRequest(t, game, stockModel)
	p := tinyResolver(t, data, nil)
	p.doom = game
	const id = "caliban.prop"
	salt := earlierSalt(id)
	pointer := func(request, source string) earlierProvided {
		f := earlierProvided{Request: request}
		f.Stock = pinJSON(map[string]string{"source": source})
		return f
	}
	typed := func(request, kind, name string) earlierProvided {
		f := earlierProvided{Request: request}
		f.Provides.Type, f.Provides.Name = kind, name
		return f
	}
	const (
		movedModel = "cooked/model/models/mapobjects/prop/hell_star/hell_star.bmodel"
		movedAnim  = "cooked/anim/md6/cineractive/bfg_division/spencer_office/idle_a.bmd6anim"
		stockAnim  = "cooked/anim/md6/cineractive/maps/bfg_division/spencer_office/idle_a.bmd6anim"
		movedSkel  = "generated/basemodel/md6/weapons/crucible/crucible.bmd6skl"
		stockSkel  = "generated/skeleton/md6/weapons/crucible/crucible.bmd6skl"
		ribbon     = "generated/decls/ribbon/crucible_magnetic_trail.decl"
		ownModel   = "cooked/model/models/custom/altar.bmodel"
		ownAnim    = "cooked/anim/md6/custom/wave.bmd6anim"
		ownSkel    = "generated/skeleton/md6/custom/rig.bmd6skl"
		ownMovie   = "generated/swf/custom/sign.bswf"
		ownAtlas   = "generated/swf/custom/sign.bimage"
		ownHull    = "generated/model/md6/custom/collision/rig_chest.bmodel"
		noPlace    = "generated/decalatlas/custom/splat.bimage"
		shader     = "generated/renderprogs/water.inc"
		entity     = "generated/decls/entitydef/mods/caliban.prop/star.decl"
	)
	files := []earlierProvided{
		pointer(movedModel, stockModel), pointer(movedAnim, stockAnim), pointer(strings.ToUpper(movedSkel), stockSkel),
		typed(ribbon, "ribbon", "crucible_magnetic_trail"),
		// A record that names nothing for a binary is classified by its request.
		{Request: ownModel}, {Request: ownAnim}, {Request: ownSkel}, {Request: ownMovie}, {Request: ownAtlas}, {Request: ownHull},
		{Request: noPlace}, {Request: shader},
		// The mod's own entity, whose text names the moved model.
		typed(entity, "entityDef", "mods/caliban.prop/star"),
	}
	g, err := p.classifiedNames(id, "build-1", data, files)
	if err != nil {
		t.Fatalf("an earlier mod of these shapes must classify: %v", err)
	}
	// DOOM's own bytes under another path: the mod carries no file, and the old name reads as DOOM's.
	for _, request := range []string{movedModel, movedAnim, movedSkel} {
		if !g.dropped[request] {
			t.Errorf("%s points at DOOM's own bytes and must not be carried", request)
		}
	}
	if alias := g.files[movedModel]; alias.kind != "model" || alias.file != "" ||
		alias.reference != "models/mapobjects/prop/hell/hell_star/hell_star" || alias.engine != alias.reference {
		t.Errorf("relocated model alias: %+v", alias)
	}
	if alias := g.files[movedAnim]; alias.kind != "anim" || alias.file != "" ||
		alias.reference != "md6/cineractive/maps/bfg_division/spencer_office/idle_a.md6anim" {
		t.Errorf("relocated animation alias: %+v", alias)
	}
	// A skeleton recorded at a mesh's path is no name anything spells: dropped, with nothing to rename.
	if _, named := g.files[movedSkel]; named {
		t.Errorf("a pointer at a path of another kind has no alias: %+v", g.files[movedSkel])
	}
	// A decl that named the moved model now names DOOM's, whatever extension it was written with.
	for _, spelled := range []string{"models/mapobjects/prop/hell_star/hell_star.lwo", "models/mapobjects/prop/hell_star/hell_star"} {
		got, err := g.decl(`{ edit = { renderModelInfo = { model = "`+spelled+`"; } } }`, "entitydef")
		if err != nil || !strings.Contains(got, `"models/mapobjects/prop/hell/hell_star/hell_star`) || strings.Contains(got, "prop/hell_star/hell_star") {
			t.Errorf("model reference %q: got=%q err=%v", spelled, got, err)
		}
	}
	// The mod's own additions go to the folder for their kind, named in the mod's namespace.
	for request, want := range map[string]earlierGlobalName{
		ribbon:   {"ribbon", "crucible_magnetic_trail", "decls/ribbon/crucible_magnetic_trail.decl", "decls/ribbon/crucible_magnetic_trail", "mods/" + salt + "/crucible_magnetic_trail", "build-1"},
		ownModel: {"model", "models/custom/altar", "meshes/models/custom/altar.bmodel", "meshes/models/custom/altar", "mods/" + salt + "/models/custom/altar", "build-1"},
		ownAnim:  {"anim", "md6/custom/wave.md6anim", "animations/custom/wave.bmd6anim", "animations/custom/wave.md6anim", "md6/mods/" + salt + "/custom/wave.md6anim", "build-1"},
		ownSkel:  {"skeleton", "md6/custom/rig.md6skl", "meshes/custom/rig.bmd6skl", "meshes/custom/rig.md6skl", "md6/mods/" + salt + "/custom/rig.md6skl", "build-1"},
		ownMovie: {"swf", "swf/custom/sign.swf", "movies/custom/sign.bswf", "movies/custom/sign.swf", "swf/mods/" + salt + "/custom/sign.swf", "build-1"},
		ownAtlas: {"", "", "movies/custom/sign.bimage", "", "", "build-1"},
		ownHull:  {"", "", "collision/custom/collision/rig_chest.bmodel", "", "", "build-1"},
	} {
		if got := g.files[request]; got != want {
			t.Errorf("%s:\n got %+v\nwant %+v", request, got, want)
		}
		if g.dropped[request] || g.unused[request] {
			t.Errorf("%s is the mod's own file and must be carried", request)
		}
	}
	// A kind with no place is kept beside the mod; a shader file is left to the build, which ignores it.
	if !g.unused[noPlace] || g.dropped[noPlace] {
		t.Errorf("%s has no mod folder: it is set aside, never refused", noPlace)
	}
	if _, named := g.files[shader]; named || g.unused[shader] || g.dropped[shader] {
		t.Errorf("a shader file is neither renamed nor set aside: %+v", g.files[shader])
	}

	// The folder as it lands: the pointers are gone, the additions are in their folders, the unplaced file is under
	// .unused/, and the text that named the moved model names DOOM's.
	src := filepath.Join(data, "original")
	writeF(t, filepath.Join(src, "mod.json"), `{"id":"caliban.prop","name":"Prop"}`)
	for _, f := range files {
		if strings.EqualFold(f.Request, movedSkel) || f.Request == movedAnim || f.Request == movedModel {
			continue // pruned by the earlier build: only the record names them
		}
		writeF(t, filepath.Join(src, "assets", f.Request), "\x00bytes of "+f.Request)
	}
	writeF(t, filepath.Join(src, "assets", ribbon), `{ width = 4; }`)
	writeF(t, filepath.Join(src, "assets", entity), `{ edit = { renderModelInfo = { model = "models/mapobjects/prop/hell_star/hell_star.lwo"; } } }`)
	discover := func(string, []string) (earlierGlobalNames, error) { return g, nil }
	dst := filepath.Join(data, "converted")
	if _, err := translateEarlierFiles(src, dst, earlierGlobalNames{}, nil, nil, discover, ""); err != nil {
		t.Fatal(err)
	}
	var landed []string
	if err := filepath.WalkDir(dst, func(at string, d os.DirEntry, err error) error {
		if err == nil && !d.IsDir() {
			rel, _ := filepath.Rel(dst, at)
			landed = append(landed, filepath.ToSlash(rel))
		}
		return err
	}); err != nil {
		t.Fatal(err)
	}
	slices.Sort(landed)
	for _, want := range []string{
		"decls/ribbon/crucible_magnetic_trail.decl", "meshes/models/custom/altar.bmodel", "animations/custom/wave.bmd6anim",
		"meshes/custom/rig.bmd6skl", "movies/custom/sign.bswf", "movies/custom/sign.bimage",
		"collision/custom/collision/rig_chest.bmodel", ".unused/" + noPlace, "entities/star.decl",
	} {
		if !slices.Contains(landed, want) {
			t.Errorf("missing %s in the migrated folder: %v", want, landed)
		}
	}
	for _, at := range landed {
		if strings.Contains(at, "hell_star") || strings.Contains(at, "idle_a") || strings.HasPrefix(at, "extra/") {
			t.Errorf("%s was carried, but it is DOOM's own file", at)
		}
	}
	if got := readF(t, filepath.Join(dst, "entities/star.decl")); !strings.Contains(got, `"models/mapobjects/prop/hell/hell_star/hell_star`) {
		t.Errorf("the entity still names the moved model: %s", got)
	}
}

// Every item the migration keeps as it is reaches the summary with its reason: none is counted without being named,
// however many there are.
func TestMigrationReportsEveryDeferredItemWithItsReason(t *testing.T) {
	var p migrationPlan
	for i := 0; i < 27; i++ {
		p.Deferred = append(p.Deferred, "C:\\mods\\folder-"+string(rune('a'+i%26))+strings.Repeat("x", i/26)+": the added asset cannot be translated (reason "+string(rune('a'+i%26))+")")
	}
	out := captureStdout(t, p.reportDeferred)
	if strings.Count(out, "SKIPPED") != len(p.Deferred) {
		t.Fatalf("expected a row for every deferred item: %q", out)
	}
	for _, note := range p.Deferred {
		path, reason, _ := strings.Cut(note, ": ")
		if !strings.Contains(out, filepath.Base(path)) || !strings.Contains(out, reason) {
			t.Errorf("deferred item not reported with its reason: %s", note)
		}
	}
	if strings.Contains(out, "more.") {
		t.Errorf("the report left items unnamed: %q", out)
	}
	one := migrationPlan{Deferred: []string{"C:\\mods\\crucible: unrecognized mod asset path generated/x"}}
	out = captureStdout(t, one.reportDeferred)
	if strings.Count(out, "SKIPPED") != 1 || !strings.Contains(out, "crucible") || !strings.Contains(out, "unrecognized mod asset path generated/x") {
		t.Fatalf("a single kept item is named with its reason: %q", out)
	}
}
