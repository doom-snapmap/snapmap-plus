package main

import (
	"encoding/json"
	"path/filepath"
	"strings"
	"testing"
)

func TestInstallDefaultFiles(t *testing.T) {
	r := newUpdateRig(t, "v1.0.0-beta.2")
	m := newMockGitHub(t)
	m.publish(migratingRelease(t, "v1.0.0-beta.2", true))
	const config = `{"schema_version":1,"settings":{"theme":"dark","assets.pins":[],"mods.upload_confirmed":true,"ext":1.00}}`
	const pins = `{"version":1,"pins":[null,{"type":"","name":"bad"},{"type":"material","name":"Stone"},{"type":"sound","name":"stone"},{"type":"sound","name":"Play"}]}`
	const body = `{"~type":"idSnapMap","entities":[{"name":"arena"}]}`
	writeF(t, filepath.Join(r.data, "config.json"), config)
	writeF(t, filepath.Join(r.data, "pinned.json"), pins)
	writeF(t, filepath.Join(r.data, "rawmap.json"), body)
	zip := filepath.Join(r.data, "rawmap.zip")
	migrationZip(t, zip, body)
	archive := readF(t, zip)
	if err := cmdInstall(flags{yes: true, doom: r.doom}); err != nil {
		t.Fatal(err)
	}
	wantData(t, "install with favorites and default files", r.data)
	got := readF(t, filepath.Join(r.data, "config.json"))
	if !json.Valid([]byte(got)) || !strings.Contains(got, `"assets.pins":[{"type":"material","name":"Stone"},{"type":"sound","name":"Play"}]`) ||
		!strings.Contains(got, `"theme":"dark"`) || !strings.Contains(got, `"ext":1.00`) || strings.Contains(got, "mods.upload_confirmed") {
		t.Fatalf("config after install %s", got)
	}
	for name, want := range map[string]string{"rawmap.json": body, "rawmap.zip": archive} {
		if readF(t, filepath.Join(r.data, "rawmaps", name)) != want {
			t.Fatalf("changed %s", name)
		}
	}
}

func TestLegacyAssetPins(t *testing.T) {
	const old = `[{"type":"material","name":"old"}]`
	const current = `{"schema_version":1,"settings":{"assets.pins":[{"type":"sound","name":"current"}]}}`
	for _, tc := range []struct{ name, config, pins, want string }{
		{"bare", "", old, `"assets.pins":` + old},
		{"existing", current, old, current},
		{"empty", current, `{"version":1,"pins":[]}`, current},
		{"malformed", current, "{", current},
		{"repair", `{"schema_version":1,"settings":{"assets.pins":false}}`, old, `"assets.pins":` + old},
	} {
		t.Run(tc.name, func(t *testing.T) {
			data := t.TempDir()
			file, side := filepath.Join(data, "config.json"), filepath.Join(data, "pinned.json")
			if tc.config != "" {
				writeF(t, file, tc.config)
			}
			writeF(t, side, tc.pins)
			plan, done, err := preparePlayerMigration("", data, "")
			defer done()
			if err != nil || !plan.ready() || !exists(side) || exists(file) != (tc.config != "") {
				t.Fatalf("preflight: %v", err)
			}
			if err := plan.commit(); err != nil {
				t.Fatal(err)
			}
			if exists(side) || !strings.Contains(readF(t, file), tc.want) {
				t.Fatal("missing favorites or sidecar still present")
			}
			if hasPendingOrPre10Content("", data) {
				t.Fatal("repeat migration offered")
			}
		})
	}
}

func TestPinRetirementWaitsForConfig(t *testing.T) {
	data := t.TempDir()
	file, side := filepath.Join(data, "config.json"), filepath.Join(data, "pinned.json")
	const original = `{"schema_version":1,"settings":{}}`
	writeF(t, file, original)
	writeF(t, side, `[{"type":"sound","name":"one"}]`)
	plan, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatal(err)
	}
	writeF(t, file, original+"\n")
	if err := plan.commit(); err == nil || !exists(side) || readF(t, file) != original+"\n" {
		t.Fatal("lost sidecar or newer settings")
	}
}

func TestUnsupportedOrFullConfigKeepsLegacyFavorites(t *testing.T) {
	for _, config := range []string{
		`{"schema_version":2,"settings":{}}`,
		`{"schema_version":1,"settings":{"keep":"` + strings.Repeat("x", 256*1024-60) + `"}}`,
	} {
		data := t.TempDir()
		file, side := filepath.Join(data, "config.json"), filepath.Join(data, "pinned.json")
		const pins = `[{"type":"material","name":"wall"}]`
		writeF(t, file, config)
		writeF(t, side, pins)
		if err := convertEarlierData("", data); err != nil {
			t.Fatal(err)
		}
		if readF(t, file) != config || readF(t, side) != pins {
			t.Fatal("retired favorites without a supported config write")
		}
	}
}

func TestScopedRawmapLayout(t *testing.T) {
	r := newUpdateRig(t, "dev")
	root := func(name string) string { return filepath.Join(r.data, name) }
	dest := func(name string) string { return filepath.Join(r.data, "rawmaps", name) }
	const empty = ` { "instances": [], "entities" : [ ] } `
	const real = `{"entities":[],"snapmap-plus":{"format":3,"mods":[]}}`
	run := func() {
		t.Helper()
		if err := cmdMigrate(flags{rawmaps: true, yes: true, doom: r.doom}, []string{"--rawmaps", "--yes"}); err != nil {
			t.Fatal(err)
		}
		if exists(root("rawmap.json")) || exists(root("rawmap.zip")) {
			t.Fatal("loose file left after --rawmaps")
		}
	}
	writeF(t, root("pinned.json"), "[]")
	writeF(t, root("rawmap.json"), empty)
	run()
	if exists(dest("rawmap.json")) || !exists(root("pinned.json")) {
		t.Fatal("placeholder retained or unrelated category migrated")
	}
	writeF(t, root("rawmap.json"), real)
	run()
	writeF(t, root("rawmap.json"), real)
	run()
	if readF(t, dest("rawmap.json")) != real || exists(dest("rawmap (previous).json")) {
		t.Fatal("duplicate was not removed")
	}
	writeF(t, root("rawmap.json"), empty)
	migrationZip(t, root("rawmap.zip"), empty)
	archive := readF(t, root("rawmap.zip"))
	run()
	if readF(t, dest("rawmap.json")) != real || readF(t, dest("rawmap (previous).json")) != empty ||
		readF(t, dest("rawmap (previous).zip")) != archive {
		t.Fatal("map and companion separated or overwritten")
	}
	migrationZip(t, root("rawmap.zip"), real)
	orphan := readF(t, root("rawmap.zip"))
	run()
	if readF(t, dest("rawmap (previous 2).zip")) != orphan {
		t.Fatal("orphan archive was lost")
	}
	if err := convertEarlierData("", r.data); err != nil {
		t.Fatal(err)
	}
	wantData(t, "scoped rawmaps", r.data)
}
