package main

import (
	"archive/zip"
	"bytes"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func migrationZip(t *testing.T, file, body string) {
	t.Helper()
	var b bytes.Buffer
	z := zip.NewWriter(&b)
	for name, value := range map[string]string{"Room.json": body, "thumbnail.txt": "original"} {
		w, err := z.Create(name)
		if err != nil {
			t.Fatal(err)
		}
		if _, err = w.Write([]byte(value)); err != nil {
			t.Fatal(err)
		}
	}
	if err := z.Close(); err != nil {
		t.Fatal(err)
	}
	writeF(t, file, b.String())
}

func TestStageEarlierArchiveWhileItsSourceIsOpen(t *testing.T) {
	data := t.TempDir()
	src := filepath.Join(data, "room.zip")
	migrationZip(t, src, `{"~type":"idSnapMap","snapmap-plus":{"format":1,"settings":{"bounds":"1;90000"}}}`)
	original := readF(t, src)
	reader, err := os.Open(src)
	if err != nil {
		t.Fatal(err)
	}
	defer reader.Close()
	var staged bytes.Buffer
	pins := newEarlierPins(data, "", nil)
	pins.output = t.TempDir()
	result, err := pins.rewriteArchive(src, "Maps", &staged)
	if err != nil || !result.changed || readF(t, src) != original {
		t.Fatalf("staging an open export: changed %v, error %v", result.changed, err)
	}
	updated, err := zip.NewReader(bytes.NewReader(staged.Bytes()), int64(staged.Len()))
	if err != nil {
		t.Fatal(err)
	}
	for _, f := range updated.File {
		if f.Name == "Room.json" {
			b, err := earlierEntry(f)
			if err != nil || !bytes.Contains(b, []byte(`"format":3`)) {
				t.Fatalf("staged map: %s, %v", b, err)
			}
			return
		}
	}
	t.Fatal("staged export lost the map")
}

func TestMixedMigrationKeepsVanillaAndCurrentBytesAndTimes(t *testing.T) {
	r := newUpdateRig(t, "dev")
	stamp := time.Unix(1643673600, 0)
	saved := map[string]string{}
	keep := func(file string) {
		t.Helper()
		if err := os.Chtimes(file, stamp, stamp); err != nil {
			t.Fatal(err)
		}
		saved[file] = readF(t, file)
	}
	const stock = "{\"~type\":\"idSnapMap\",\"entities\":[]}"
	const earlier = "{\"~type\":\"idSnapMap\",\"snapmap-plus\":{\"format\":1,\"settings\":{\"bounds\":\"1;90000\"}}}"
	const current = "{\"snapmap-plus\":{\"format\":3,\"mods\":[{\"mod\":\"a1234567\",\"local\":true,\"roots\":[],\"size\":0}]}}"
	names := []string{"smpkg.digest", "smpkg.my-preview", "smpmod1.favorite", "smpprod1.my-version", "smpprod1.v0.2.1", "smp.render.v1.custom", "smpref.foo"}
	rows := []map[string]any{}
	row := func(name, v string) map[string]any {
		return map[string]any{"info": map[string]string{"~type": "snapVarInfo_t", "name": name}, "initialValue": v}
	}
	for _, n := range names {
		rows = append(rows, row(n, "player value"))
	}
	rows = append(rows, row("smpmod1.0.1", "{\"id\":\"my object\"}"))
	vars := func(rows []map[string]any) string {
		data, err := json.Marshal(map[string]any{"~type": "idSnapMap", "variables": map[string]any{"allocCount": []int{0, 0, 0, 0, len(rows)}, "string": rows}})
		if err != nil {
			t.Fatal(err)
		}
		return string(data)
	}
	for leaf, body := range map[string]string{"maps/stock.json": stock, "maps/current.json": current, "maps/current-settings.json": `{"snapmap-plus":{"format":3,"settings":{"render":"4;8192","bounds":"1;16000"}}}`, "maps/variables.json": vars(rows),
		"maps/published-stand-in.json": `{"snapmap-plus":{"format":3,"mods":[{"mod":"a1234567","units":{},"unavailable":["mods/a1234567/tyrant"],"size":0}]}}`,
		"maps/ambiguous.json":          "{\"snapmap-plus\":{\"format\":1,\"settings\":{\"author\":\"me\"},\"mods\":[]}}",
		"prefabs/vanilla.json":         stock, "prefabs/unpaired.meta.json": "{\"note\":\"unrelated third-party file\"}",
		"mods/snapmap-plus.json": "{\"format\":1,\"claims\":{\"a1234567\":{}},\"my-note\":3}",
		"config.json":            "{\"schema_version\":1,\"settings\":{\"overrides.user_enabled\":false}}",
		"overrides/generated/decls/material/stock/file.decl": "my disabled file"} {
		file := filepath.Join(r.data, leaf)
		writeF(t, file, body)
		keep(file)
	}
	for _, leaf := range []string{"rawmaps/vanilla.zip", "prefabs/current.zip"} {
		file := filepath.Join(r.data, leaf)
		migrationZip(t, file, stock)
		keep(file)
	}
	home := filepath.Join(os.Getenv("USERPROFILE"), "snaphak")
	unrelated := filepath.Join(home, "prefabs", "neighbor.json")
	writeF(t, unrelated, stock)
	keep(unrelated)
	cloud := filepath.Join(os.Getenv("LOCALAPPDATA"), "id Software", "DOOM", "base", "doomsnapmaps")
	for _, kind := range []string{"saved-maps", "published-maps"} {
		for name, body := range map[string]string{"vanilla": stock, "old": earlier} {
			file := filepath.Join(cloud, kind, name+".decl")
			writeF(t, file, body)
			keep(file)
		}
	}
	root, err := nativeSaveRoot()
	if err != nil {
		t.Fatal(err)
	}
	for id, body := range map[string]string{"a": stock, "b": earlier} {
		file := filepath.Join(root, "701", "SNAPMAPS0000000000000000000"+id, "map.decl")
		slotBody(t, file, body)
		keep(file)
		writeF(t, file+".verify", "native record")
		keep(file + ".verify")
	}
	mixed := filepath.Join(r.data, "rawmaps", "mixed.json")
	writeF(t, mixed, vars(append(rows, row("smp.bounds.v1", "1;90000"))))
	archive := filepath.Join(r.data, "prefabs", "modded.zip")
	migrationZip(t, archive, earlier)
	for tries := 0; tries < 2; tries++ {
		plan, done, err := preparePlayerMigration(r.doom, r.data, "")
		defer done()
		if err != nil {
			t.Fatal(err)
		}
		if tries == 0 && (plan.Maps != 2 || plan.Prefabs != 2) {
			t.Fatalf("planned %d maps and %d prefabs", plan.Maps, plan.Prefabs)
		}
		if (tries == 0) != plan.ready() {
			t.Fatalf("attempt %d needs changes: %v", tries, plan.Changes)
		}
		if err = plan.commit(); err != nil {
			t.Fatal(err)
		}
		for file, old := range saved {
			info, err := os.Stat(file)
			if err != nil || !info.ModTime().Equal(stamp) || old != readF(t, file) {
				t.Fatalf("changed %s: %v", file, err)
			}
		}
		if exists(migrationJournal(r.data)) {
			t.Fatal("transaction leftovers")
		}
		if !exists(pre10BackupsDir(r.data)) {
			t.Fatal("missing pre-1.0 backup")
		}
		if exists(filepath.Join(r.data, "mods", "my-overrides")) {
			t.Fatal("activated a disabled loose override")
		}
		if !strings.Contains(readF(t, mixed), "\"format\":3") {
			t.Fatal("missed earlier map")
		}
		for _, n := range names {
			if !strings.Contains(readF(t, mixed), n) {
				t.Fatalf("lost author variable %q", n)
			}
		}
		if !exists(filepath.Join(r.data, "prefabs", "neighbor.json")) || readF(t, filepath.Join(r.data, "prefabs", "neighbor.json")) != stock {
			t.Fatal("missing non-destructive copy of legacy SnapHak prefab")
		}
		if tries == 0 {
			keep(mixed)
			keep(archive)
			keep(filepath.Join(r.data, "prefabs", "neighbor.json"))
		}
	}
	copies, err := filepath.Glob(filepath.Join(r.data, "rawmaps", "Updated saves", "*.json"))
	if err != nil || len(copies) != 1 || filepath.Base(copies[0]) != "Map b.json" {
		t.Fatalf("native exports %v: %v", copies, err)
	}
}

func TestMigrationConsentAndRecovery(t *testing.T) {
	data := t.TempDir()
	config := filepath.Join(data, "config.json")
	orig := "{\"schema_version\":1,\"settings\":{\"mods.upload_confirmed\":true,\"mine\":4}}"
	writeF(t, config, orig)
	file := filepath.Join(data, "rawmap.json")
	writeF(t, file, "{\"snapmap-plus\":{\"format\":1,\"settings\":{\"bounds\":\"1;32000\"}}}")
	plan, clean, err := preparePlayerMigration("", data, "")
	defer clean()
	if err != nil {
		t.Fatal(err)
	}
	if plan.consent(false) {
		t.Fatal("accepted migration without a keyboard")
	}
	if readF(t, config) != orig || exists(migrationJournal(data)) {
		t.Fatal("preflight modified player data")
	}
	if err := plan.persist(); err != nil {
		t.Fatal(err)
	}
	if err := copyMigrationFile(filepath.Join(plan.work, "new-0"), plan.Changes[0].Path, plan.Changes[0].Before); err != nil {
		t.Fatal(err)
	}
	resumed, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatal(err)
	}
	oldFile := readF(t, file)
	writeF(t, file, "independent edit")
	if err := resumed.commit(); err == nil || readF(t, file) != "independent edit" {
		t.Fatal("overwrote concurrent edit")
	}
	writeF(t, file, oldFile)
	if err := resumed.commit(); err != nil {
		t.Fatal(err)
	}
	if exists(migrationJournal(data)) || strings.Contains(readF(t, config), "mods.upload_confirmed") || !strings.Contains(readF(t, config), "mine") {
		t.Fatal("incomplete recovery")
	}
}

func TestMigrationRequiresCompletePriorRowsAndExactExternalSource(t *testing.T) {
	requireWindowsSlicer(t)
	data := t.TempDir()
	original := tinyFixture(t, data)
	file := filepath.Join(data, "rawmap.json")
	record := string(pinJSON(tinyPin("mods/alex.tiny/a")))
	body := fmt.Sprintf("{\"variables\":{\"allocCount\":[0,0,0,0,1],\"string\":[{\"info\":{\"name\":\"smpmod1.0.2\",\"~type\":\"snapVarInfo_t\"},\"initialValue\":%s}]}}", pinJSON(record))
	writeF(t, file, body)
	plan, done, err := preparePlayerMigration("", data, "")
	done()
	if err != nil || !plan.ready() || plan.Maps != 1 || readF(t, file) != body || exists(filepath.Join(data, "cache")) {
		t.Fatalf("partial dependency preflight: err=%v ready=%v maps=%d skipped=%+v", err, plan != nil && plan.ready(), plan.Maps, plan.Skipped)
	}
	if _, _, strictErr := convertEarlierJSON([]byte(body), nil); strictErr == nil || !strings.Contains(strictErr.Error(), "missing 1 of 2") {
		t.Fatalf("strict partial conversion should fail: %v", strictErr)
	}
	if expPlan, expDone, expErr := preparePlayerMigration("", data, file); expErr != nil || !expPlan.ready() || expPlan.Maps != 1 || readF(t, file) != body {
		if expDone != nil {
			expDone()
		}
		t.Fatalf("recoverable export should keep surviving row: err=%v ready=%v", expErr, expPlan != nil && expPlan.ready())
	} else {
		expDone()
	}
	if err = os.Remove(file); err != nil {
		t.Fatal(err)
	}
	notes := filepath.Join(original, ".build", "artist-notes.txt")
	writeF(t, notes, "these are mine")
	if err = convertEarlierData("", data); err != nil {
		t.Fatal(err)
	}
	if readF(t, notes) != "these are mine" {
		t.Fatal("discarded author extras")
	}
	// With backups/pre-1.0 present, a later external export can still recover from the backed-up original.
	pWithBackup := tinyResolver(t, data, nil)
	if recovered, err := pWithBackup.row(tinyPin("mods/alex.tiny/a")); err != nil || recovered == nil {
		t.Fatalf("later export should recover from pre-1.0 backup: %s %v", pinJSON(recovered), err)
	}
	// Once the pre-1.0 backup is removed, a later export without its exact original is refused.
	if err = os.RemoveAll(pre10BackupsDir(data)); err != nil {
		t.Fatal(err)
	}
	p := tinyResolver(t, data, nil)
	out, err := p.row(tinyPin("mods/alex.tiny/a"))
	if err == nil || out != nil || !strings.Contains(err.Error(), tinyBuild) || exists(filepath.Join(data, "cache", "legacy-builds")) {
		t.Fatalf("later export without its exact original was accepted: %s %v", pinJSON(out), err)
	}
}

func TestMigrationDeclinesConflictingMyOverridesFolder(t *testing.T) {
	requireWindowsSlicer(t)
	doom := t.TempDir()
	oneStockRequest(t, doom, "generated/decls/material/stock/wall.decl")
	writeF(t, filepath.Join(doom, "base", "snap_gameresources.pindex"), readF(t, filepath.Join(doom, "base", "gameresources.pindex")))
	data := t.TempDir()
	current := filepath.Join(data, "mods", "my-overrides", "mod.json")
	writeF(t, current, `{"name":"This is my own unrelated mod"}`)
	loose := filepath.Join(data, "overrides", "generated", "decls", "material", "mine", "lamp.decl")
	writeF(t, loose, "original")
	p, done, err := preparePlayerMigration(doom, data, "")
	defer done()
	if err != nil || !p.ready() {
		t.Fatalf("unrelated mod collides: err=%v ready=%v", err, p != nil && p.ready())
	}
	if err := p.commit(); err != nil {
		t.Fatalf("commit fallback my-overrides-2: %v", err)
	}
	if readF(t, current) != `{"name":"This is my own unrelated mod"}` {
		t.Fatal("unrelated my-overrides mod was modified")
	}
	if !exists(filepath.Join(data, "mods", "my-overrides-2", "mod.json")) {
		t.Fatal("loose overrides were not migrated into fallback mods\\my-overrides-2")
	}
}

func TestMigrationKeepsUnrecognizedConfigAndConvertsNeighbor(t *testing.T) {
	for _, cfg := range []string{"broken json", `{"schema_version":2,"settings":{"new.option":true}}`} {
		data := t.TempDir()
		file := filepath.Join(data, "config.json")
		writeF(t, file, cfg)
		loose := filepath.Join(data, "overrides", "generated", "decls", "material", "demo", "lamp.decl")
		writeF(t, loose, "held by existing settings")
		mapfile := filepath.Join(data, "rawmap.json")
		writeF(t, mapfile, `{"snapmap-plus":{"format":1,"settings":{"bounds":"1;32000"}}}`)
		if err := convertEarlierData("", data); err != nil {
			t.Fatal(err)
		}
		if readF(t, loose) != "held by existing settings" || readF(t, file) != cfg || !strings.Contains(readF(t, filepath.Join(data, "rawmaps", "rawmap.json")), `"format":3`) {
			t.Fatal("unknown preferences interfered with a valid modded map")
		}
	}
}

func TestMigrationRefusesConcurrentWriter(t *testing.T) {
	data := t.TempDir()
	file := filepath.Join(data, "rawmap.json")
	orig := `{"snapmap-plus":{"format":1,"settings":{"bounds":"1;32000"}}}`
	writeF(t, file, orig)
	p, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatal(err)
	}
	unlock, err := lockMigration(data)
	if err != nil {
		t.Fatal(err)
	}
	blocked := p.commit()
	unlock()
	if blocked == nil || readF(t, file) != orig || exists(migrationJournal(data)) {
		t.Fatalf("duplicate writer: %v", blocked)
	}
	if err = p.commit(); err != nil {
		t.Fatal(err)
	}
}

func TestMigrationDoesNotChangeEmptyJournalBeforeConsent(t *testing.T) {
	data := t.TempDir()
	dir := migrationJournal(data)
	if err := os.MkdirAll(dir, 0700); err != nil {
		t.Fatal(err)
	}
	original, err := os.Stat(dir)
	if err != nil {
		t.Fatal(err)
	}
	unchanged := func() {
		t.Helper()
		current, err := os.Stat(dir)
		if err != nil || !os.SameFile(original, current) || !current.ModTime().Equal(original.ModTime()) {
			t.Fatal("preview changed the empty journal", err)
		}
	}
	file := filepath.Join(data, "stock.json")
	writeF(t, file, `{"~type":"idSnapMap","entities":[]}`)
	if err := convertWithConsent(data, file, true); err != nil {
		t.Fatal(err)
	}
	unchanged()
	config := filepath.Join(data, "config.json")
	writeF(t, config, `{"schema_version":1,"settings":{"mods.upload_confirmed":true,"theme":"dark"}}`)
	p, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil || !p.ready() {
		t.Fatal("expected one config update", err)
	}
	unchanged()
	if err := p.commit(); err != nil {
		t.Fatal(err)
	}
	if exists(dir) || readF(t, config) != `{"schema_version":1,"settings":{"theme":"dark"}}` {
		t.Fatal("confirmed cleanup failed")
	}
}

func TestResumingMigrationChecksTheSamePlanAfterConsent(t *testing.T) {
	data := t.TempDir()
	config := filepath.Join(data, "config.json")
	original := `{"schema_version":1,"settings":{"packages.embed_in_saved_maps":false}}`
	writeF(t, config, original)
	p, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatal(err)
	}
	if err := p.persist(); err != nil {
		t.Fatal(err)
	}
	journal := filepath.Join(p.work, "plan.json")
	if entries, err := os.ReadDir(p.work); err != nil || len(entries) != 2 || exists(filepath.Join(p.work, "old-0")) {
		t.Fatal("journal should contain only the plan and its replacement", err)
	}
	resuming, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatal(err)
	}
	body := readF(t, journal)
	writeF(t, journal, body+"\n")
	if err := resuming.commit(); err == nil || readF(t, config) != original || readF(t, journal) != body+"\n" {
		t.Fatal("resumed a different journal")
	}
	writeF(t, journal, body)
	// An interrupted earlier installer can still have its old copy.
	writeF(t, filepath.Join(p.work, "old-0"), original)
	if err := resuming.commit(); err != nil || exists(p.work) {
		t.Fatal("interrupted update did not finish", err)
	}
}

func TestStaleJournalArchivedAndReplanned(t *testing.T) {
	t.Run("corrupt_plan_json", func(t *testing.T) {
		data := t.TempDir()
		writeF(t, filepath.Join(migrationJournal(data), "plan.json"), "{not valid json")
		rawmap := filepath.Join(data, "rawmap.json")
		writeF(t, rawmap, `{"snapmap-plus":{"format":1,"settings":{"bounds":"1;32000"}}}`)
		p, done, err := preparePlayerMigration("", data, "")
		defer done()
		if err != nil || !p.ready() {
			t.Fatalf("failed to recover from corrupt plan.json: err=%v ready=%v", err, p != nil && p.ready())
		}
		matches, _ := filepath.Glob(filepath.Join(installerCacheDir(data), "content-migration.stale-*"))
		if len(matches) != 1 {
			t.Fatalf("expected 1 archived stale journal, got %v", matches)
		}
		if err := p.commit(); err != nil {
			t.Fatalf("commit after archiving corrupt journal: %v", err)
		}
		if !strings.Contains(readF(t, filepath.Join(data, "rawmaps", "rawmap.json")), `"format":3`) {
			t.Fatalf("rawmap not migrated: %s", readF(t, filepath.Join(data, "rawmaps", "rawmap.json")))
		}
	})

	t.Run("edited_file_after_interrupted_migration", func(t *testing.T) {
		data := t.TempDir()
		cfg := filepath.Join(data, "config.json")
		writeF(t, cfg, `{"schema_version":1,"settings":{"mods.upload_confirmed":true,"theme":"dark"}}`)
		rawmap := filepath.Join(data, "rawmap.json")
		writeF(t, rawmap, `{"snapmap-plus":{"format":1,"settings":{"bounds":"1;32000"}}}`)
		p, done, err := preparePlayerMigration("", data, "")
		defer done()
		if err != nil {
			t.Fatal(err)
		}
		if err := p.persist(); err != nil {
			t.Fatal(err)
		}
		// User independently edits rawmap.json before re-running migrate.
		writeF(t, rawmap, "user edited map")
		fresh, done2, err := preparePlayerMigration("", data, "")
		defer done2()
		if err != nil || !fresh.ready() {
			t.Fatalf("failed to archive stale journal and replan: err=%v", err)
		}
		if err := fresh.commit(); err != nil {
			t.Fatalf("commit fresh plan: %v", err)
		}
		if readF(t, filepath.Join(data, "rawmaps", "rawmap.json")) != "user edited map" {
			t.Fatal("fresh plan overwrote user's independent edit")
		}
		if strings.Contains(readF(t, cfg), "mods.upload_confirmed") {
			t.Fatal("remaining valid config.json did not migrate")
		}
	})

	t.Run("case_insensitive_roots_match", func(t *testing.T) {
		data := t.TempDir()
		cfg := filepath.Join(data, "config.json")
		writeF(t, cfg, `{"schema_version":1,"settings":{"mods.upload_confirmed":true}}`)
		p, done, err := preparePlayerMigration("", data, "")
		defer done()
		if err != nil {
			t.Fatal(err)
		}
		if err := p.persist(); err != nil {
			t.Fatal(err)
		}
		planPath := filepath.Join(migrationJournal(data), "plan.json")
		var saved migrationPlan
		if err := json.Unmarshal([]byte(readF(t, planPath)), &saved); err != nil {
			t.Fatal(err)
		}
		saved.Roots[0] = strings.ToUpper(saved.Roots[0])
		b, err := json.Marshal(&saved)
		if err != nil {
			t.Fatal(err)
		}
		writeF(t, planPath, string(b))
		resumed, done2, err := preparePlayerMigration("", data, "")
		defer done2()
		if err != nil || !samePath(resumed.work, migrationJournal(data)) {
			t.Fatalf("case-differing Roots failed to resume: err=%v", err)
		}
	})
}

func TestMigrationCheckpointAndRollback(t *testing.T) {
	data := t.TempDir()
	work := t.TempDir()
	p := &migrationPlan{
		Roots:        []string{data},
		data:         data,
		work:         work,
		destinations: map[string]int{},
		keepRecovery: map[string]bool{"keep-a": true},
		converting:   map[string]bool{"mod-a": true},
	}
	f0 := filepath.Join(data, "mods", "a", "mod.json")
	if err := p.putBytes(f0, []byte("initial"), "Mods", true); err != nil {
		t.Fatal(err)
	}
	origAfter := p.Changes[0].After

	cp := p.checkpoint()
	if err := p.snapshotAuthorFile(0); err != nil {
		t.Fatal(err)
	}
	new0 := filepath.Join(work, "new-0")
	writeF(t, new0, "mutated")
	p.Changes[0].After = sha256Hex([]byte("mutated"))

	f1 := filepath.Join(data, "maps", "m.json")
	if err := p.putBytes(f1, []byte("second"), "Maps", true); err != nil {
		t.Fatal(err)
	}
	p.empty(filepath.Join(data, "maps"))
	p.Maps++
	p.Prefabs++
	p.VanillaMaps = append(p.VanillaMaps, "m.json")
	p.Deferred = append(p.Deferred, "deferred-item")
	p.keepRecovery["keep-b"] = true
	p.converting["mod-b"] = true

	p.rollback(cp)
	if len(p.Changes) != 1 || p.Changes[0].After != origAfter || readF(t, new0) != "initial" {
		t.Fatalf("rollback did not restore author file: changes=%+v new0=%q", p.Changes, readF(t, new0))
	}
	if exists(filepath.Join(work, "new-1")) || len(p.Empty) != 0 || p.Maps != 0 || p.Prefabs != 0 ||
		len(p.VanillaMaps) != 0 || len(p.Deferred) != 0 || p.keepRecovery["keep-b"] || !p.keepRecovery["keep-a"] ||
		p.converting["mod-b"] || !p.converting["mod-a"] {
		t.Fatalf("rollback leaked state: maps=%d prefabs=%d vanilla=%v deferred=%v empty=%v",
			p.Maps, p.Prefabs, p.VanillaMaps, p.Deferred, p.Empty)
	}
	if _, ok := p.destinations[strings.ToLower(f1)]; ok {
		t.Fatal("rollback did not clear destination index")
	}
}

func TestMigrationIsolatesCorruptPlacementsAndExtraneousFinishFiles(t *testing.T) {
	data := t.TempDir()
	writeF(t, filepath.Join(data, "cache", "legacy-placements.json"), "{corrupt")
	rawmap := filepath.Join(data, "rawmap.json")
	writeF(t, rawmap, `{"snapmap-plus":{"format":1,"settings":{"bounds":"1;32000"}}}`)

	p, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatalf("corrupt legacy-placements.json aborted preflight: %v", err)
	}
	if len(p.Skipped) != 1 || !strings.Contains(p.Skipped[0].Name, "placement") {
		t.Fatalf("expected skipped placement inventory, got %+v", p.Skipped)
	}
	if err := p.persist(); err != nil {
		t.Fatal(err)
	}
	stray := filepath.Join(migrationJournal(data), "Thumbs.db")
	writeF(t, stray, "stray explorer file")
	if err := p.apply(); err != nil {
		t.Fatalf("extraneous journal file failed verified migration: %v", err)
	}
	if !strings.Contains(readF(t, filepath.Join(data, "rawmaps", "rawmap.json")), `"format":3`) {
		t.Fatalf("rawmap not migrated: %s", readF(t, filepath.Join(data, "rawmaps", "rawmap.json")))
	}
	if exists(filepath.Join(migrationJournal(data), "plan.json")) {
		t.Fatal("plan.json was not removed by finish()")
	}
	if readF(t, stray) != "stray explorer file" {
		t.Fatal("finish() deleted an unrelated file in journal dir")
	}
}
