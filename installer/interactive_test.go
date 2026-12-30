package main

import (
	"bufio"
	"io"
	"path/filepath"
	"strings"
	"testing"
	"testing/iotest"
)

func TestConfirmationRequiresFreshY(t *testing.T) {
	old := confirmationInput
	t.Cleanup(func() { confirmationInput = old })
	for _, tc := range []struct {
		input string
		want  bool
	}{
		{"y\n", true}, {"Y\r\n", true}, {"yes\n", true}, {"YES\r\n", true},
		{"y", true}, {"yes", true},
		{"n\n", false}, {"\r\n", false}, {"maybe\nY\n", false}, {"", false},
	} {
		confirmationInput = func() io.ReadCloser { return io.NopCloser(strings.NewReader(tc.input)) }
		if got := confirm(false, "Continue?"); got != tc.want {
			t.Fatalf("answer %q: %v", tc.input, got)
		}
	}
	confirmationInput = func() io.ReadCloser { return io.NopCloser(iotest.ErrReader(io.ErrClosedPipe)) }
	if confirm(false, "Continue?") {
		t.Fatal("accepted a failed keyboard read")
	}
	confirmationInput = func() io.ReadCloser { t.Fatal("--yes opened the keyboard"); return nil }
	if !confirm(true, "Continue?") {
		t.Fatal("--yes did not confirm")
	}
}

// TestEnterDefault covers what a bare Enter does at the interactive prompt.
func TestEnterDefault(t *testing.T) {
	cases := []struct {
		name             string
		installed        bool
		installedVersion string
		latestTag        string
		want             string
	}{
		{"not installed -> install", false, "", "", "install"},
		{"not installed ignores latest", false, "", "v0.3.0", "install"},
		{"installed, newer available -> update", true, "v0.2.0-beta.4", "v0.2.0-beta.5", "update"},
		{"installed, up to date -> nothing", true, "v0.2.0-beta.5", "v0.2.0-beta.5", ""},
		{"installed, check failed -> nothing (no false notice)", true, "v0.2.0-beta.5", "", ""},
		{"installed, latest is older -> nothing (never a downgrade)", true, "v1.1.0-beta.1", "v1.0.0", ""},
		{"installed beta, stable is newer -> update", true, "v1.0.0-beta.26", "v1.0.0", "update"},
	}
	for _, c := range cases {
		if got := enterDefault(c.installed, c.installedVersion, c.latestTag); got != c.want {
			t.Errorf("%s: enterDefault(%v,%q,%q)=%q want %q", c.name, c.installed, c.installedVersion, c.latestTag, got, c.want)
		}
	}
}

// TestSplitArgs covers the interactive tokenizer: quoted paths with spaces stay one token, quotes
// never leak into tokens.
func TestSplitArgs(t *testing.T) {
	cases := []struct {
		in   string
		want []string
	}{
		{"", nil},
		{"   ", nil},
		{"update", []string{"update"}},
		{"install --beta --yes", []string{"install", "--beta", "--yes"}},
		{`install --doom "C:\Program Files (x86)\Steam\steamapps\common\DOOM"`,
			[]string{"install", "--doom", `C:\Program Files (x86)\Steam\steamapps\common\DOOM`}},
		{`install --doom "C:\DOOM"`, []string{"install", "--doom", `C:\DOOM`}},
		{`--release v0.2.0-beta.4`, []string{"--release", "v0.2.0-beta.4"}},
		{`say "unterminated quote`, []string{"say", "unterminated quote"}},
	}
	for _, c := range cases {
		got := splitArgs(c.in)
		if len(got) != len(c.want) {
			t.Errorf("splitArgs(%q)=%v want %v", c.in, got, c.want)
			continue
		}
		for i := range got {
			if got[i] != c.want[i] {
				t.Errorf("splitArgs(%q)[%d]=%q want %q", c.in, i, got[i], c.want[i])
			}
		}
	}
}

// A 2018 install whose record names another release is offered the restoring update.
func TestLegacyNeedsUpdate(t *testing.T) {
	old := doomBuild{build: build2018}
	cur := doomBuild{build: build2024}
	for _, c := range []struct {
		b    doomBuild
		v    string
		want bool
	}{
		{old, "v0.2.1-beta.20", true},
		{old, legacyReleaseTag, false},
		{cur, "v0.2.1-beta.19", false},
	} {
		if got := legacyNeedsUpdate(c.b, c.v); got != c.want {
			t.Errorf("legacyNeedsUpdate(%s, %s) = %v", c.b.build, c.v, got)
		}
	}
}

func TestHasPendingOrPre10Content(t *testing.T) {
	t.Setenv("USERPROFILE", t.TempDir())
	t.Setenv("LOCALAPPDATA", t.TempDir())

	t.Run("clean_is_false", func(t *testing.T) {
		data := t.TempDir()
		if hasPendingOrPre10Content("", data) {
			t.Fatal("clean directory reported pending pre-1.0 content")
		}
	})
	t.Run("pending_journal", func(t *testing.T) {
		data := t.TempDir()
		writeF(t, filepath.Join(migrationJournal(data), "plan.json"), `{}`)
		if !hasPendingOrPre10Content("", data) {
			t.Fatal("non-empty journal not detected")
		}
	})
	t.Run("legacy_dirs_and_config_override", func(t *testing.T) {
		for _, rel := range []string{
			"overrides/a.decl",
			"strings/en.json",
			"mods/.content/u.json",
			"mods/.served/bank.bnk",
			"mods/.builds/old/mod.json",
			"mods/pkg/package.json",
			"mods/inline/mod.json",
			"mods/assetsmod/assets/a.decl",
			"pinned.json",
			"rawmap.json",
			"rawmap.zip",
			"rawmaps/skirmish.json",
			"rawmaps/chapter1.rawmap",
			"maps/arena.json",
			"prefabs/turret.json",
		} {
			data := t.TempDir()
			switch rel {
			case "strings/en.json":
				writeF(t, filepath.Join(data, rel), `{"welcome":"Hello"}`)
			case "mods/inline/mod.json":
				writeF(t, filepath.Join(data, rel), `{"snapmap-plus":`+testModBlock+`}`)
			case "mods/assetsmod/assets/a.decl":
				writeF(t, filepath.Join(data, "mods/assetsmod/mod.json"), `{"name":"x"}`)
				writeF(t, filepath.Join(data, rel), "decl")
			case "rawmap.json", "rawmaps/skirmish.json", "rawmaps/chapter1.rawmap", "maps/arena.json":
				writeF(t, filepath.Join(data, rel), `{"~type":"idSnapMap","entities":[],"snapmap-plus":{"format":1,"settings":{"bounds":"1;32000"}}}`)
			case "prefabs/turret.json":
				writeF(t, filepath.Join(data, rel), `{"~type":"idSnapEntityPrefab","entities":[],"snapmapPlus":{"format":1,"description":"Turret"}}`)
			case "rawmap.zip":
				migrationZip(t, filepath.Join(data, rel), `{"~type":"idSnapMap","snapmap-plus":{"format":1,"settings":{"bounds":"1;32000"}}}`)
			default:
				writeF(t, filepath.Join(data, rel), "data")
			}
			if !hasPendingOrPre10Content("", data) {
				t.Errorf("%s was not detected as pre-1.0 content", rel)
			}
		}
		// Configured dialogs.rawmap_load folder holding an earlier smpmod1.* rawmap triggers migrate offer.
		data := t.TempDir()
		extDir := t.TempDir()
		writeF(t, filepath.Join(data, "config.json"), `{"schema_version":1,"settings":{"dialogs.rawmap_load":`+string(pinJSON(extDir))+`}}`)
		writeF(t, filepath.Join(extDir, "Awareness_rawmap.json"),
			`{"~type":"idSnapMap","entities":[],"instances":[],"instanceEntities":{},"version":111,"variables":{"string":[{"info":{"name":"smpmod1.0.1","~type":"snapVarInfo_t"},"initialValue":"{\"id\":\"doors\",\"version\":\"0.0.0\",\"bundle\":\"`+strings.Repeat("a", 64)+`\",\"size\":10,\"names\":[\"zion/objects/props_set/doors/bc_door_a.md6\"]}"}]}}`)
		if !hasPendingOrPre10Content("", data) {
			t.Fatal("earlier smpmod1 rawmap in dialogs.rawmap_load was not detected")
		}
		// Clean format-3 rawmaps in rawmaps/ and dialogs.rawmap_load do not falsely trigger pending migration.
		cleanData := t.TempDir()
		cleanExt := t.TempDir()
		writeF(t, filepath.Join(cleanData, "config.json"), `{"schema_version":1,"settings":{"dialogs.rawmap_load":`+string(pinJSON(cleanExt))+`}}`)
		writeF(t, filepath.Join(cleanData, "rawmaps", "clean.json"), `{"~type":"idSnapMap","entities":[],"instances":[]}`)
		writeF(t, filepath.Join(cleanExt, "unrelated.json"), `// non-SnapMap JSON with comments`)
		writeF(t, filepath.Join(cleanExt, "clean_rawmap.json"), `{"~type":"idSnapMap","entities":[],"instances":[]}`)
		if hasPendingOrPre10Content("", cleanData) {
			t.Fatal("clean rawmaps or unrelated external files falsely triggered pending migration")
		}
		// Disabled overrides should not trigger on loose overrides alone.
		data = t.TempDir()
		writeF(t, filepath.Join(data, "config.json"), `{"schema_version":1,"settings":{"overrides.user_enabled":false}}`)
		writeF(t, filepath.Join(data, "overrides", "a.decl"), "decl")
		if hasPendingOrPre10Content("", data) {
			t.Fatal("disabled loose overrides falsely triggered pending migration")
		}
	})
}

func TestInteractiveMainOffersMigrateWhenUpToDateWithPre10Content(t *testing.T) {
	r := newUpdateRig(t, "v1.0.0")
	m := newMockGitHub(t)
	m.publish(goodRelease(t, "v1.0.0", false))
	if err := saveRecord(&installRecord{Version: "v1.0.0", DoomPath: r.doom, DoomBuild: build2024}); err != nil {
		t.Fatal(err)
	}
	writeF(t, filepath.Join(r.data, "strings", "en.json"), `{"#str_a":"A"}`)

	savedStdin := stdin
	stdin = bufio.NewReader(strings.NewReader("quit\n"))
	t.Cleanup(func() { stdin = savedStdin })

	out := captureStdout(t, func() {
		interactiveMain(true)
	})
	if !strings.Contains(out, "Earlier Snapmap+ content still needs migration. Press Enter to migrate now, or type a command.") {
		t.Fatalf("expected interactive migrate offer, got:\n%s", out)
	}
}
