package main

import (
	"path/filepath"
	"strings"
	"testing"
)

func TestMigrationPlansHealthyNeighborsInEveryLibrary(t *testing.T) {
	data := t.TempDir()
	const oldMap = `{"~type":"idSnapMap","snapmap-plus":{"format":1,"settings":{"bounds":"1;90000"}}}`
	const oldPrefab = `{"~type":"idSnapEntityPrefab","snapmap-plus":{"format":1,"settings":{"bounds":"1;90000"}}}`
	broken := map[string]string{
		"mods/01-broken/mod.json": "{",
		"maps/01-broken.zip":      "not a ZIP",
		"rawmaps/01-broken.zip":   string(zipFiles(t, map[string]string{"first.json": oldMap, "second.json": oldMap})),
		"prefabs/01-broken.json":  "{",
	}
	for name, body := range broken {
		writeF(t, filepath.Join(data, name), body)
	}
	writeF(t, filepath.Join(data, "mods/02-good/mod.json"), `{"id":"lift","name":"Lift"}`)
	writeF(t, filepath.Join(data, "mods/02-good/assets/generated/decls/material/mods/lift/door.decl"), "{\n}\n")
	writeF(t, filepath.Join(data, "mods/third-party/package.json"), "{")
	writeF(t, filepath.Join(data, "maps/notes.zip"), string(zipFiles(t, map[string]string{"info.json": `{"author":"Fixture"}`})))
	for file, body := range map[string]string{"maps/02-good.json": oldMap, "rawmaps/02-good.json": oldMap, "prefabs/02-good.json": oldPrefab} {
		writeF(t, filepath.Join(data, file), body)
	}
	p, cleanup, err := preparePlayerMigration("", data, "")
	defer cleanup()
	if err != nil {
		t.Fatal(err)
	}
	if len(p.Skipped) != len(broken) {
		t.Fatalf("failed items = %+v", p.Skipped)
	}
	for _, item := range p.Skipped {
		rel, err := filepath.Rel(data, item.Path)
		if err != nil {
			t.Fatal(err)
		}
		if rel == filepath.Join("mods", "01-broken") {
			rel = filepath.Join(rel, "mod.json")
		}
		if _, ok := broken[filepath.ToSlash(rel)]; !ok || item.Reason == "" {
			t.Fatalf("unexpected migration failure: %+v", item)
		}
	}
	if err = p.commit(); err != nil {
		t.Fatal(err)
	}
	for name, body := range broken {
		if readF(t, filepath.Join(data, name)) != body {
			t.Errorf("changed broken source %s", name)
		}
	}
	for _, group := range []string{"maps", "rawmaps", "prefabs"} {
		body := readF(t, filepath.Join(data, group, "02-good.json"))
		if !strings.Contains(body, `"format":3`) {
			t.Errorf("did not migrate %s: %s", group, body)
		}
	}
	if !isRegular(filepath.Join(data, "mods/02-good/materials/door.decl")) {
		t.Fatal("healthy mod was not converted")
	}
}

func TestMigrationKeepsOtherModLibrariesWhenOneRootIsBroken(t *testing.T) {
	r := newUpdateRig(t, "dev")
	unusable := filepath.Join(filepath.Dir(r.data), "open-snaphak", "mods")
	writeF(t, unusable, "preserve")
	for _, name := range []string{"first", "last"} {
		root := filepath.Join(r.data, "mods", name)
		if name == "last" {
			root = filepath.Join(r.tmp, "profile", "snaphak", "mods", name)
		}
		writeF(t, filepath.Join(root, "mod.json"), `{"id":"`+name+`"}`)
		writeF(t, filepath.Join(root, "assets", "mods", name, "scripts", "enable.lua"), "print('synthetic')")
	}
	p, done, err := preparePlayerMigrationWithScope("", r.data, "", migrationScope{Mods: true})
	defer done()
	if err != nil {
		t.Fatal(err)
	}
	if len(p.Skipped) != 1 || p.Skipped[0].Path != unusable {
		t.Fatalf("failed items = %+v", p.Skipped)
	}
	if err = p.commit(); err != nil {
		t.Fatal(err)
	}
	for _, name := range []string{"first", "last"} {
		if !isRegular(filepath.Join(r.data, "mods", name, "scripts", "enable.lua")) {
			t.Errorf("did not convert %s", name)
		}
	}
	if readF(t, unusable) != "preserve" {
		t.Fatal("changed broken library root")
	}
}

func TestExplicitMigrationReportsUnreadableDocuments(t *testing.T) {
	data := t.TempDir()
	for name, body := range map[string]string{
		"broken.json": "{",
		"broken.zip":  string(zipFiles(t, map[string]string{"broken.json": "{"})),
	} {
		file := filepath.Join(t.TempDir(), name)
		writeF(t, file, body)
		if err := convertWithConsent(data, file, true); err == nil || !strings.Contains(err.Error(), "unreadable JSON") {
			t.Errorf("%s returned %v", name, err)
		}
		if readF(t, file) != body {
			t.Errorf("modified %s", name)
		}
	}
}
