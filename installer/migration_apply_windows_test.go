//go:build windows

package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

// These serial tests hold a real sharing lock until the operation returns.
// Check the full backoff without sleeping for a lock we cannot release yet.
func checkMigrationBackoff(t *testing.T) {
	t.Helper()
	sleep := migrationRetrySleep
	var waits []time.Duration
	migrationRetrySleep = func(d time.Duration) { waits = append(waits, d) }
	t.Cleanup(func() {
		migrationRetrySleep = sleep
		for i := 0; i+8 <= len(waits); i++ {
			match := true
			for j := 0; j < 8; j++ {
				if waits[i+j] != 25*time.Millisecond<<j {
					match = false
				}
			}
			if match {
				return
			}
		}
		t.Errorf("missing full migration retry schedule: %v", waits)
	})
}

func TestLockedMigrationItemDoesNotBlockSiblingsAndCanResume(t *testing.T) {
	data := t.TempDir()
	p := &migrationPlan{data: data, Roots: []string{data}, Scope: migrationScope{}.normalized(),
		work: t.TempDir(), destinations: map[string]int{}}
	add := func(relative, stage, kind string) string {
		t.Helper()
		path := filepath.Join(data, relative)
		writeF(t, path, "original")
		if err := p.putBytes(path, []byte("updated"), stage, true); err != nil {
			t.Fatal(err)
		}
		p.Changes[len(p.Changes)-1].Item = &migrationItem{Kind: kind, Name: filepath.Base(path), Path: path}
		return path
	}
	locked := add("mods/locked/mod.json", "Mods", "Mod")
	p.unchangedItem("Map", "Stock", filepath.Join(data, "maps", "Stock.json"), "No migration needed.")
	sameMod := add("mods/locked/part.json", "Mods", "Mod")
	p.Changes[len(p.Changes)-1].Item = p.Changes[0].Item
	healthy := []string{
		add("mods/healthy/mod.json", "Mods", "Mod"), add("maps/map.json", "Maps", "Map"),
		add("rawmaps/raw.json", "Maps", "Rawmap"), add("prefabs/prefab.json", "Prefabs", "Prefab"),
	}
	retire := filepath.Join(data, "cache", "legacy-builds", "old.json")
	writeF(t, retire, "keep until every item is ready")
	if err := p.remove(retire, "Mods"); err != nil {
		t.Fatal(err)
	}
	if err := p.prepareBackupDir(); err != nil {
		t.Fatal(err)
	}

	t.Run("locked", func(t *testing.T) {
		oldUI := ui
		defer func() { ui = oldUI }()
		console, output := testConsole(false)
		ui = console
		checkMigrationBackoff(t)
		lockFile(t, locked) // The contents can be verified and backed up, but cannot be replaced.
		if err := p.commit(); err == nil {
			t.Fatal("expected a partial migration")
		}
		if readF(t, locked) != "original" || readF(t, sameMod) != "original" {
			t.Fatal("continued into the same mod after its descriptor failed")
		}
		for _, path := range healthy {
			if readF(t, path) != "updated" {
				t.Fatalf("independent item not updated: %s", path)
			}
		}
		if !exists(retire) || !exists(filepath.Join(migrationJournal(data), "plan.json")) {
			t.Fatal("partial migration discarded its recovery data")
		}
		if strings.Count(output.String(), "MIGRATED") != len(healthy) || strings.Count(output.String(), "FAILED") != 1 {
			t.Fatal(output.String())
		}
	})

	resumed, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil || !samePath(resumed.work, migrationJournal(data)) {
		t.Fatalf("did not resume the pending transaction: %v", err)
	}
	oldUI := ui
	defer func() { ui = oldUI }()
	console, output := testConsole(false)
	ui = console
	if err := resumed.commit(); err != nil {
		t.Fatal(err)
	}
	if readF(t, locked) != "updated" || readF(t, sameMod) != "updated" ||
		exists(retire) || exists(migrationJournal(data)) {
		t.Fatal("retry did not finish")
	}
	if strings.Count(output.String(), "MIGRATED") != 1 || strings.Count(output.String(), "SKIPPED") != len(healthy)+1 ||
		!strings.Contains(output.String(), "No migration needed.") {
		t.Fatal(output.String())
	}
}

func TestUpdateReportsMigrationAndResumesOnTheSameRelease(t *testing.T) {
	r := newUpdateRig(t, "v1.0.0")
	releases := newMockGitHub(t)
	releases.publish(goodRelease(t, "v1.0.0", false))
	if err := cmdInstall(flags{yes: true, doom: r.doom}); err != nil {
		t.Fatal(err)
	}
	releases.publish(migratingRelease(t, "v1.0.1", false))
	oldUI := ui
	t.Cleanup(func() { ui = oldUI })
	update := func(t *testing.T) string {
		t.Helper()
		console, output := testConsole(false)
		ui = console
		err := runCommand("update", []string{"--yes"}, true)
		ui.finishCommand(err)
		if err != nil {
			t.Fatalf("update: %v\n%s", err, output)
		}
		screen := output.String()
		before, totals, ok := strings.Cut(screen, "Migration summary")
		lines := strings.Split(strings.TrimSpace(totals), "\n")
		if !ok || !strings.Contains(before, "Launch DOOM") || strings.Contains(totals, ".json") ||
			!strings.HasPrefix(strings.TrimSpace(lines[len(lines)-1]), "Total ") {
			t.Fatalf("expected the counts after the install output:\n%s", screen)
		}
		return screen
	}
	const earlier = `{"~type":"idSnapMap","entities":[],"snapmap-plus":{"format":1,"settings":{"bounds":"1;32000"}}}`
	const stock = `{"~type":"idSnapMap","entities":[]}`
	locked := filepath.Join(r.data, "rawmaps", "Locked.json")
	healthy := filepath.Join(r.data, "rawmaps", "Healthy.json")
	stockPath := filepath.Join(r.data, "rawmaps", "Stock.json")
	for _, path := range []string{locked, healthy} {
		writeF(t, path, earlier)
	}
	writeF(t, stockPath, stock)
	missing := tinyPin("mods/missing.props/lamp")
	missing["id"], missing["bundle"] = pinJSON("missing.props"), pinJSON(strings.Repeat("9", 64))
	writeF(t, filepath.Join(r.data, "maps", "Annex.json"), earlierTestMap(missing))

	t.Run("upgrade with a locked rawmap", func(t *testing.T) {
		checkMigrationBackoff(t)
		lockFile(t, locked)
		screen := update(t)
		for _, want := range []string{"MIGRATED", "FAILED", "SKIPPED", "MADE VANILLA", "Original mod files unavailable: missing.props"} {
			if !strings.Contains(screen, want) {
				t.Fatalf("missing %q:\n%s", want, screen)
			}
		}
		rec, err := loadRecord()
		if err != nil || rec.Version != "v1.0.1" || !exists(migrationJournal(r.data)) ||
			readF(t, locked) != earlier || readF(t, healthy) == earlier || readF(t, stockPath) != stock {
			t.Fatal("update did not install the release and isolate the locked rawmap")
		}
	})
	copies, err := filepath.Glob(filepath.Join(pre10BackupsDir(r.data), "*", "rawmaps", "Healthy.json"))
	if err != nil || len(copies) != 1 || readF(t, copies[0]) != earlier {
		t.Fatalf("original backup: %v (%v)", copies, err)
	}
	backupInfo, err := os.Stat(copies[0])
	if err != nil {
		t.Fatal(err)
	}
	screen := update(t)
	if !strings.Contains(screen, "Resume the interrupted migration") || !strings.Contains(screen, "Already migrated.") ||
		!strings.Contains(screen, "MIGRATED") || readF(t, locked) == earlier || exists(migrationJournal(r.data)) {
		t.Fatalf("update did not resume:\n%s", screen)
	}
	screen = update(t)
	if strings.Contains(screen, "Backing up originals") || strings.Contains(screen, "MIGRATED") || !strings.Contains(screen, "SKIPPED") {
		t.Fatalf("current library was migrated again:\n%s", screen)
	}
	folders, err := os.ReadDir(pre10BackupsDir(r.data))
	if err != nil || len(folders) != 1 {
		t.Fatalf("expected one backup folder: %v (%v)", folders, err)
	}
	after, err := os.Stat(copies[0])
	if err != nil || after.ModTime() != backupInfo.ModTime() || readF(t, copies[0]) != earlier {
		t.Fatal("subsequent updates replaced the original backup")
	}
}

func TestMigrationBackupConflictOnlyBlocksItsItem(t *testing.T) {
	data := t.TempDir()
	p := &migrationPlan{data: data, Roots: []string{data}, Scope: migrationScope{}.normalized(),
		work: t.TempDir(), destinations: map[string]int{}}
	var files []string
	for _, name := range []string{"first", "second"} {
		path := filepath.Join(data, "prefabs", name+".json")
		writeF(t, path, "original")
		if err := p.putBytes(path, []byte("updated"), "Prefabs", true); err != nil {
			t.Fatal(err)
		}
		p.Changes[len(p.Changes)-1].Item = &migrationItem{Kind: "Prefab", Name: name, Path: path}
		files = append(files, path)
	}
	if err := p.prepareBackupDir(); err != nil {
		t.Fatal(err)
	}
	conflict := p.backupDest(files[0])
	writeF(t, conflict, "separate backup")
	if err := p.commit(); err == nil || readF(t, files[0]) != "original" || readF(t, files[1]) != "updated" || readF(t, conflict) != "separate backup" {
		t.Fatalf("backup conflict was not isolated: %v", err)
	}
	if err := os.Remove(conflict); err != nil {
		t.Fatal(err)
	}
	if err := p.commit(); err != nil || readF(t, files[0]) != "updated" || readF(t, conflict) != "original" {
		t.Fatalf("could not retry without losing original: %v", err)
	}
}

func TestMigrationPreflightDistinguishesPlayerEditsFromCorruptStaging(t *testing.T) {
	for _, corruptStaging := range []bool{false, true} {
		name := "edited item"
		if corruptStaging {
			name = "damaged journal"
		}
		t.Run(name, func(t *testing.T) {
			data := t.TempDir()
			p := &migrationPlan{data: data, Roots: []string{data}, Scope: migrationScope{}.normalized(),
				work: t.TempDir(), destinations: map[string]int{}}
			for _, label := range []string{"first.json", "second.json"} {
				path := filepath.Join(data, "rawmaps", label)
				writeF(t, path, "original")
				if err := p.putBytes(path, []byte("updated"), "Maps", true); err != nil {
					t.Fatal(err)
				}
				p.Changes[len(p.Changes)-1].Item = &migrationItem{Kind: "Rawmap", Name: label, Path: path}
			}
			first, second := p.Changes[0].Path, p.Changes[1].Path
			if corruptStaging {
				writeF(t, filepath.Join(p.work, "new-0"), "corrupt prepared data")
			} else {
				writeF(t, first, "edited by player")
			}
			if err := p.commit(); err == nil {
				t.Fatal("expected migration error")
			}
			if corruptStaging {
				if readF(t, first) != "original" || readF(t, second) != "original" || exists(migrationJournal(data)) {
					t.Fatal("published or applied corrupt staging")
				}
			} else if readF(t, first) != "edited by player" || readF(t, second) != "updated" {
				t.Fatal("failed to preserve independent edit and migrate peer")
			}
		})
	}
}
