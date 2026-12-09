package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func earlierTestMap(rows ...earlierObject) string {
	return string(pinJSON(map[string]any{"~type": "idSnapMap", "snapmap-plus": map[string]any{"format": 1, "mods": rows}}))
}

func archiveNames(t *testing.T, path string) map[string]bool {
	t.Helper()
	z, err := zip.OpenReader(path)
	if err != nil {
		t.Fatal(err)
	}
	defer z.Close()
	names := map[string]bool{}
	for _, f := range z.File {
		if names[f.Name] {
			t.Fatalf("duplicate %s", f.Name)
		}
		names[f.Name] = true
		data, err := earlierEntry(f)
		if err != nil {
			t.Fatal(err)
		}
		if strings.HasPrefix(f.Name, "files/") || strings.HasPrefix(f.Name, "units/") {
			if fmt.Sprintf("%x", sha256.Sum256(data)) != strings.TrimSuffix(filepath.Base(f.Name), ".json") {
				t.Fatalf("wrong digest for %s", f.Name)
			}
		}
	}
	return names
}

func TestHistoryRetiresOnlyVerifiedSnapshotAndSelectedUnit(t *testing.T) {
	requireWindowsSlicer(t)
	data := t.TempDir()
	snap, _ := frozenTiny(t, data)
	note := filepath.Join(snap, "author notes.txt")
	writeF(t, note, "keep")
	cache := filepath.Join(data, "cache", "legacy-builds", tinyBuild)
	writeF(t, filepath.Join(cache, "bundle.canonical.json"), readF(t, "testdata/earlier-tiny/bundle.canonical.json"))
	unknown := filepath.Join(data, "mods", ".builds", "my copy", "bundle.json")
	writeF(t, unknown, "user's other tool")
	stock := filepath.Join(data, "rawmaps", "vanilla.json")
	writeF(t, stock, "{ \"~type\":\"idSnapMap\" }")
	before, err := os.Stat(stock)
	if err != nil {
		t.Fatal(err)
	}
	selected := filepath.Join(data, "rawmaps", "room.json")
	original := earlierTestMap(tinyPin("mods/alex.tiny/a"))
	writeF(t, selected, original)
	collision := companionPath(selected, 0)
	writeF(t, collision, "unrelated existing export")
	plan, done, err := preparePlayerMigration("", data, "")
	defer done()
	if err != nil {
		t.Fatal(err)
	}
	if !isRegular(filepath.Join(snap, "bundle.json")) || readF(t, selected) != original || !isRegular(filepath.Join(cache, "bundle.canonical.json")) {
		t.Fatal("preflight changed inputs")
	}
	if err = plan.commit(); err != nil {
		t.Fatal(err)
	}
	if readF(t, note) != "keep" || readF(t, unknown) != "user's other tool" || readF(t, collision) != "unrelated existing export" || isRegular(filepath.Join(snap, "bundle.json")) || earlierPathExists(cache) {
		t.Fatal("unexpected snapshot or collision disposition")
	}
	after, err := os.Stat(stock)
	if err != nil || after.ModTime() != before.ModTime() || readF(t, stock) != "{ \"~type\":\"idSnapMap\" }" {
		t.Fatal("vanilla changed")
	}
	var block struct {
		Format int
		Mods   []struct {
			Units map[string]string
			Size  int
		}
	}
	var root earlierObject
	if json.Unmarshal([]byte(readF(t, selected)), &root) != nil || json.Unmarshal(root["snapmap-plus"], &block) != nil || block.Format != 3 || len(block.Mods) != 1 || len(block.Mods[0].Units) != 1 || block.Mods[0].Size != 17 {
		t.Fatalf("unexpected selected row: %s", readF(t, selected))
	}
	var unit string
	for _, h := range block.Mods[0].Units {
		unit = h
	}
	contents := archiveNames(t, companionPath(selected, 1))
	if len(contents) != 3 || !contents["room.json"] || !contents["units/"+unit+".json"] || !contents["files/0e9e6000b10994ecc327e98e5bb149860c3e5823d420fef5935ef5c311bb9068"] {
		t.Fatalf("selected archive: %v", contents)
	}
	repeat, finish, err := preparePlayerMigration("", data, "")
	defer finish()
	if err != nil || len(repeat.Changes) != 0 {
		t.Fatalf("repeat: %v %+v", err, repeat)
	}
}

func TestHistoryPartialPrefabRetainsOnlyItsAvailableUnits(t *testing.T) {
	requireWindowsSlicer(t)
	data := t.TempDir()
	snap, _ := frozenTiny(t, data)
	canon := strings.ReplaceAll(readF(t, "testdata/earlier-tiny/bundle.canonical.json"), "alex.tiny", "alex.peer")
	peerHash := fmt.Sprintf("%x", sha256.Sum256([]byte(canon)))
	// A plain name is checked against DOOM's catalogs, which this folder does not have: the prefab waits.
	doom := t.TempDir()
	peer := tinyPin("mods/alex.peer/b", "props/plain_peer")
	peer["id"], peer["bundle"] = pinJSON("alex.peer"), pinJSON(peerHash)
	mapFile := filepath.Join(data, "prefabs", "mixed.json")
	first := string(pinJSON(map[string]any{"~type": "idSnapEntityPrefab", "snapmapPlus": map[string]any{"mods": []earlierObject{tinyPin("mods/alex.tiny/a"), peer}}}))
	writeF(t, mapFile, first)
	if err := convertEarlierData(doom, data); err != nil {
		t.Fatal(err)
	}
	retryDir := filepath.Join(data, "cache", "migration-units")
	keep, err := os.ReadDir(retryDir)
	if err != nil || len(keep) != 1 || readF(t, mapFile) != first || earlierPathExists(snap) || earlierPathExists(companionPath(mapFile, 0)) {
		t.Fatalf("incomplete peer dispositions: %v %v", keep, err)
	}
	if earlierPathExists(filepath.Join(data, "cache", "content", "units")) {
		t.Fatal("partial map leaked duplicate staged units")
	}
	contents := archiveNames(t, filepath.Join(retryDir, keep[0].Name()))
	if len(contents) != 3 || !contents["pin.json"] || !contents["files/0e9e6000b10994ecc327e98e5bb149860c3e5823d420fef5935ef5c311bb9068"] {
		t.Fatalf("retry stored unrelated content: %v", contents)
	}
	// Recovery units can be retired once no prefab needs them.
	orphan := t.TempDir()
	orphanFile := filepath.Join(orphan, "cache", "migration-units", keep[0].Name())
	writeF(t, orphanFile, readF(t, filepath.Join(retryDir, keep[0].Name())))
	unrelated := filepath.Join(filepath.Dir(orphanFile), "notes.zip")
	writeF(t, unrelated, "other content")
	if err := convertEarlierData("", orphan); err != nil || earlierPathExists(orphanFile) || readF(t, unrelated) != "other content" {
		t.Fatalf("retiring an orphan: %v", err)
	}
	next := filepath.Join(data, "mods", ".builds", "alex.peer@"+peerHash[:16])
	writeF(t, filepath.Join(next, "bundle.canonical.json"), canon)
	for _, name := range []string{"a.decl", "b.decl"} {
		rel := "assets/generated/decls/entitydef/mods/"
		writeF(t, filepath.Join(next, rel, "alex.peer", name), readF(t, filepath.Join("testdata/earlier-tiny", rel, "alex.tiny", name)))
	}
	if err := convertEarlierData(doom, data); err != nil {
		t.Fatal(err)
	}
	if readF(t, mapFile) == first || earlierPathExists(next) || earlierPathExists(retryDir) {
		t.Fatal("resolved peer did not convert/release recovery")
	}
	if converted := readF(t, mapFile); strings.Contains(converted, "snapmapPlus") || !strings.Contains(converted, `"snapmap-plus":{`) || !strings.Contains(converted, `"format":3`) {
		t.Fatalf("prefab block not moved to the current member: %s", converted)
	}
	rows, err := currentRows([]byte(readF(t, mapFile)))
	if err != nil || len(rows) != 2 || !isRegular(filepath.Join(data, "cache", "content", "files", "09", "097992204f8099b0f29fbd9d4da5f343b563fec09de1c1052819be9caadc2d0f")) {
		t.Fatalf("recovered prefab content: %v, %v", rows, err)
	}
}

func TestPartialMapKeepsAvailablePinsAndRetiresHistory(t *testing.T) {
	requireWindowsSlicer(t)
	data := t.TempDir()
	snap, _ := frozenTiny(t, data)
	missing := tinyPin("mods/alex.peer/b")
	missing["id"], missing["bundle"] = pinJSON("alex.peer"), pinJSON(strings.Repeat("2", 64))
	first := earlierTestMap(tinyPin("mods/alex.tiny/a"), missing)
	mapFile := filepath.Join(data, "rawmaps", "mixed.json")
	writeF(t, mapFile, first)
	if err := convertEarlierData("", data); err != nil {
		t.Fatal(err)
	}
	rows, err := currentRows([]byte(readF(t, mapFile)))
	if err != nil || len(rows) != 1 || pinString(rows[0], "mod") != earlierSalt("alex.tiny") || earlierPathExists(snap) ||
		earlierPathExists(filepath.Join(data, "cache", "migration-units")) || !earlierPathExists(filepath.Join(data, "cache", "content", "units")) {
		t.Fatalf("partial map did not keep resolved mod cleanly: %v, %v", rows, err)
	}

	// When zero mods are available, the map falls back cleanly to vanilla with no cached units.
	dataAllMissing := t.TempDir()
	missing2 := tinyPin("mods/alex.other/a")
	missing2["id"], missing2["bundle"] = pinJSON("alex.other"), pinJSON(strings.Repeat("3", 64))
	allMissingFile := filepath.Join(dataAllMissing, "rawmaps", "gone.json")
	writeF(t, allMissingFile, earlierTestMap(missing, missing2))
	if err := convertEarlierData("", dataAllMissing); err != nil {
		t.Fatal(err)
	}
	rows, err = currentRows([]byte(readF(t, allMissingFile)))
	if err != nil || len(rows) != 0 || earlierPathExists(companionPath(allMissingFile, 0)) ||
		earlierPathExists(filepath.Join(dataAllMissing, "cache", "migration-units")) || earlierPathExists(filepath.Join(dataAllMissing, "cache", "content", "units")) {
		t.Fatalf("all-missing map retained mod data: %v, %v", rows, err)
	}
}

func TestHistoryRetainsEditedAndConcurrentInputs(t *testing.T) {
	for _, when := range []string{"before", "after preflight"} {
		t.Run(when, func(t *testing.T) {
			data := t.TempDir()
			snap, _ := frozenTiny(t, data)
			file := filepath.Join(snap, "assets/generated/decls/entitydef/mods/alex.tiny/a.decl")
			if when == "before" {
				writeF(t, file, "edited")
			}
			plan, done, err := preparePlayerMigration("", data, "")
			defer done()
			if err != nil {
				t.Fatal(err)
			}
			if when == "before" {
				if len(plan.Changes) != 0 {
					t.Fatal("planned to remove edited tree")
				}
			} else {
				writeF(t, file, "edited")
				if err = plan.commit(); err == nil {
					t.Fatal("accepted concurrent change")
				}
			}
			if readF(t, file) != "edited" || !isRegular(filepath.Join(snap, "bundle.json")) {
				t.Fatal("input changed")
			}
		})
	}
}

func TestHistoryArchiveVerifiesBlobBytesAgainstManifest(t *testing.T) {
	contents := []byte("expected")
	hash := fmt.Sprintf("%x", sha256.Sum256(contents))
	path := filepath.Join(t.TempDir(), hash)
	writeF(t, path, "different")
	var archive bytes.Buffer
	if err := writeUnitArchive(&archive, "map.json", []byte("{}"), map[string]string{"files/" + hash: path}); err == nil {
		t.Fatal("accepted a mismatched cached blob")
	}
}

func TestHistoryNativeCopyChecksBothDestinationsAndSlot(t *testing.T) {
	requireWindowsSlicer(t)
	data := t.TempDir()
	_, _ = frozenTiny(t, data)
	slot := filepath.Join(t.TempDir(), "slotA", "game.details")
	source := earlierTestMap(tinyPin("mods/alex.tiny/a"))
	hash := fmt.Sprintf("%x", sha256.Sum256([]byte(source)))
	plan, finish, err := preparePlayerMigration("", data, "")
	defer finish()
	if err != nil {
		t.Fatal(err)
	}
	pins := tinyResolver(t, data, nil)
	row, err := pins.row(tinyPin("mods/alex.tiny/a"))
	if err != nil {
		t.Fatal(err)
	}
	plan.pins = pins
	out := pinJSON(map[string]any{"~type": "idSnapMap", "snapmap-plus": map[string]any{"format": 2, "mods": []earlierObject{row}}})
	if err = plan.nativeCopy(slot, hash, "Pinned", migratedDocument{body: out, changed: true}); err != nil {
		t.Fatal(err)
	}
	if err = plan.commit(); err != nil {
		t.Fatal(err)
	}
	assertKnown := func(slot string, want bool) {
		t.Helper()
		ok, err := plan.knownNativeCopy(slot, hash)
		if err != nil || ok != want {
			t.Fatalf("verified=%v want %v: %v", ok, want, err)
		}
	}
	assertKnown(slot, true)
	assertKnown(filepath.Join(filepath.Dir(slot), "other-slot.details"), false)
	output := filepath.Join(data, "rawmaps", "Updated saves", "Pinned.json")
	archive := companionPath(output, 0)
	old := readF(t, archive)
	writeF(t, archive, "changed")
	assertKnown(slot, false)
	writeF(t, archive, old)
	assertKnown(slot, true)
	writeF(t, output, "changed")
	assertKnown(slot, false)
}

func TestRetireRecoveryKeepsArchiveWhenSkippedNonEmpty(t *testing.T) {
	requireWindowsSlicer(t)
	data := t.TempDir()
	snap, _ := frozenTiny(t, data)
	_ = snap
	canon := strings.ReplaceAll(readF(t, "testdata/earlier-tiny/bundle.canonical.json"), "alex.tiny", "alex.peer")
	peerHash := fmt.Sprintf("%x", sha256.Sum256([]byte(canon)))
	peer := tinyPin("mods/alex.peer/b", "props/plain_peer")
	peer["id"], peer["bundle"] = pinJSON("alex.peer"), pinJSON(peerHash)
	mapFile := filepath.Join(data, "prefabs", "mixed.json")
	first := string(pinJSON(map[string]any{"~type": "idSnapEntityPrefab", "snapmapPlus": map[string]any{"mods": []earlierObject{tinyPin("mods/alex.tiny/a"), peer}}}))
	writeF(t, mapFile, first)
	if err := convertEarlierData(t.TempDir(), data); err != nil {
		t.Fatal(err)
	}
	retryDir := filepath.Join(data, "cache", "migration-units")
	entries, err := os.ReadDir(retryDir)
	if err != nil || len(entries) != 1 {
		t.Fatalf("expected 1 recovery zip, got %v, %v", entries, err)
	}
	orphan := t.TempDir()
	recZip := filepath.Join(orphan, "cache", "migration-units", entries[0].Name())
	writeF(t, recZip, readF(t, filepath.Join(retryDir, entries[0].Name())))

	p := &migrationPlan{
		Roots:        []string{orphan},
		data:         orphan,
		work:         t.TempDir(),
		destinations: map[string]int{},
		Skipped:      []migrationSkip{{Name: "broken.json", Path: "broken.json", Reason: "read error"}},
	}
	p.pins = newEarlierPins(orphan, "", nil)
	defer p.pins.close()
	if err := p.retireRecovery(); err != nil {
		t.Fatalf("retireRecovery: %v", err)
	}
	if len(p.Changes) != 0 {
		t.Fatalf("retireRecovery scheduled deletion despite Skipped items: %+v", p.Changes)
	}
}

func TestHistoryCacheMissesAndCompanionSkipsUnreadable(t *testing.T) {
	requireWindowsSlicer(t)
	data := t.TempDir()
	_, _ = frozenTiny(t, data)
	p := &migrationPlan{Roots: []string{data}, data: data, work: t.TempDir(), destinations: map[string]int{}}
	pins := tinyResolver(t, data, nil)
	defer pins.close()
	p.pins = pins

	// Corrupt retry zip in cache/migration-units -> restoreRetry returns cache miss (nil, nil).
	row := tinyPin("mods/alex.tiny/a")
	badZipBody := "not a zip"
	badHash := sha256Hex([]byte(badZipBody))
	writeF(t, filepath.Join(data, "cache", "migration-units", retryKey(row)+"-"+badHash+".zip"), badZipBody)
	var added earlierGlobalNames
	if got, err := pins.restoreRetry(row, &added); err != nil || got != nil {
		t.Fatalf("corrupt retry zip returned (%v, %v), want (nil, nil)", got, err)
	}

	// Unreadable knownNativeCopy record -> cache miss (false, nil).
	slot := filepath.Join(t.TempDir(), "slotA", "map.decl")
	sourceHash := strings.Repeat("b", 64)
	recPath, err := p.nativeCopyRecord(slot, sourceHash)
	if err != nil {
		t.Fatal(err)
	}
	mkdirAll(t, recPath)
	if known, err := p.knownNativeCopy(slot, sourceHash); err != nil || known {
		t.Fatalf("unreadable native copy record returned (%v, %v), want (false, nil)", known, err)
	}

	// companion() skips past an unreadable directory at companionPath(dst, 0) and writes (updated 1).zip.
	resolved, err := pins.row(row)
	if err != nil {
		t.Fatal(err)
	}
	dst := filepath.Join(data, "rawmaps", "demo.json")
	mkdirAll(t, companionPath(dst, 0))
	body := pinJSON(map[string]any{"~type": "idSnapMap", "snapmap-plus": map[string]any{"format": 3, "mods": []earlierObject{resolved}}})
	gotZip, err := p.companion(dst, body, "Maps")
	if err != nil || gotZip != companionPath(dst, 1) {
		t.Fatalf("companion = (%q, %v), want %q", gotZip, err, companionPath(dst, 1))
	}
}
