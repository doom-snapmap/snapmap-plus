package main

import (
	"archive/zip"
	"bytes"
	"encoding/binary"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

type syntheticRetailEntry struct {
	kind, name, request string
	body                string
}

func writeSyntheticRetailCatalog(t *testing.T, doomDir, prefix string, entries ...syntheticRetailEntry) {
	t.Helper()
	var index bytes.Buffer
	var archive bytes.Buffer
	index.Write(make([]byte, 0x24))
	for _, e := range entries {
		offset := uint64(archive.Len())
		archive.WriteString(e.body)
		sz := uint32(len(e.body))
		index.Write(make([]byte, 4))
		for _, word := range []string{e.kind, e.name, e.request} {
			_ = binary.Write(&index, binary.LittleEndian, uint32(len(word)))
			index.WriteString(word)
		}
		var tail [21]byte
		binary.BigEndian.PutUint64(tail[:8], offset)
		binary.BigEndian.PutUint32(tail[8:12], sz)
		binary.BigEndian.PutUint32(tail[12:16], sz)
		tail[20] = 0
		index.Write(tail[:])
	}
	raw := index.Bytes()
	copy(raw, []byte{5, 'S', 'E', 'R'})
	binary.BigEndian.PutUint32(raw[4:8], uint32(len(raw)-0x20))
	binary.BigEndian.PutUint32(raw[0x20:0x24], uint32(len(entries)))
	writeF(t, filepath.Join(doomDir, "base", prefix+".pindex"), string(raw))
	writeF(t, filepath.Join(doomDir, "base", prefix+".resources"), archive.String())
}

func TestUnitManifestCoversAllAssetTypesAndIsCustomModObjectName(t *testing.T) {
	data := t.TempDir()
	p := newEarlierPins(data, "", nil)
	uhash := strings.Repeat("d", 64)
	unitDoc := map[string]any{
		"format": 2,
		"files": []map[string]any{
			{"path": "decls/material/custom_blood.decl"},
			{"path": "maps/modules/arena/hub.map"},
		},
		"game": []map[string]any{
			{"at": "native/generated/swf/hud/compass.bswf", "path": "generated/swf/hud/compass.bswf"},
			{"at": "native/generated/swf/hud/compass_atlas$bc7.bimage", "path": "generated/swf/hud/compass_atlas$bc7.bimage"},
			{"at": "native/cooked/anim/md6/characters/imp/idle.bmd6anim", "path": "cooked/anim/md6/characters/imp/idle.bmd6anim"},
			{"at": "native/cooked/md6/characters/imp/walk.bmd6anim", "path": "cooked/md6/characters/imp/walk.bmd6anim"},
			{"at": "native/generated/basemodel/md6/characters/imp/body.bmd6model", "path": "generated/basemodel/md6/characters/imp/body.bmd6model"},
			{"at": "native/generated/skeleton/md6/characters/imp/body.bmd6skl", "path": "generated/skeleton/md6/characters/imp/body.bmd6skl"},
			{"at": "native/generated/decls/material/olivia_blood2.decl", "path": "generated/decls/material/olivia_blood2.decl"},
			{"at": "native/virtualtextures/vmtr_hell.mega2", "path": "virtualtextures/vmtr_hell.mega2"},
			{"at": "native/generated/renderprogs/layered.bin", "path": "generated/renderprogs/layered.bin"},
		},
	}
	writeF(t, filepath.Join(data, "cache", "content", "units", uhash+".json"), string(pinJSON(unitDoc)))
	covered := p.unitManifestCovers(map[string]string{supportRoot: uhash})

	for _, want := range []string{
		"generated/swf/hud/compass.bswf",
		"swf/hud/compass.bswf",
		"swf/hud/compass.swf",
		"swf/hud/compass",
		"hud/compass.bswf",
		"hud/compass",
		"movies/hud/compass.bswf",
		"hud/compass_atlas",
		"swf/hud/compass_atlas",
		"cooked/anim/md6/characters/imp/idle.bmd6anim",
		"md6/characters/imp/idle.md6anim",
		"md6/characters/imp/idle",
		"cooked/md6/characters/imp/walk.bmd6anim",
		"md6/characters/imp/walk",
		"md6/characters/imp/body.md6mesh",
		"md6/characters/imp/body.md6skl",
		"olivia_blood2",
		"custom_blood",
		"decls/material/custom_blood.decl",
		"maps/modules/arena/hub",
		"maps/modules/arena/hub.map",
		"map-modules/arena/hub",
		"virtualtextures/vmtr_hell.mega2",
		"vmtr_hell",
		"generated/renderprogs/layered.bin",
		"layered",
	} {
		if !covered[want] {
			t.Errorf("expected unitManifestCovers to cover %q", want)
		}
	}

	for _, yes := range []string{
		"mods/lwh78lzd/spider_mastermind",
		"mods/spider-mastermind/spider_mastermind",
		"mods/spider_mastermind/spider_mastermind",
		"maps/modules/mods/lwh78lzd/arena",
		"maps/modules/mods/spider-mastermind/arena",
		"md6/mods/lwh78lzd/spider.md6mesh",
		"md6/mods/spider-mastermind/spider.md6mesh",
		"models/mods/spider-mastermind/prop.lwo",
	} {
		if !isCustomModObjectName("lwh78lzd", "spider-mastermind", yes) {
			t.Errorf("expected isCustomModObjectName true for %q", yes)
		}
	}
	for _, no := range []string{
		"",
		"default",
		"olivia_blood2",
		"generated/swf/hud/compass.bswf",
		"native/generated/swf/hud/compass.bswf",
		"mods/other_mod/prop",
		"maps/modules/stock/room",
		"myothermods/spider-mastermind/item",
	} {
		if isCustomModObjectName("lwh78lzd", "spider-mastermind", no) {
			t.Errorf("expected isCustomModObjectName false for %q", no)
		}
	}
}

func makeStockPointerPreSaltBundle(t *testing.T, dir, id, version string, build int64, stockReqs map[string][2]string, customDecls map[string]string) string {
	t.Helper()
	var files []earlierObject
	for req, meta := range stockReqs {
		kind, body := meta[0], meta[1]
		sum := sha256Hex([]byte(body))
		logical := req
		if rest, ok := strings.CutPrefix(req, "generated/decls/"); ok {
			if _, n, ok := strings.Cut(strings.TrimSuffix(rest, ".decl"), "/"); ok {
				logical = n
			}
		}
		files = append(files, earlierObject{
			"path":     pinJSON("assets/" + req),
			"request":  pinJSON(req),
			"size":     pinJSON(len(body)),
			"needs":    pinJSON([]string{}),
			"provides": pinJSON(map[string]string{"type": kind, "name": logical}),
			"stock":    pinJSON(map[string]string{"sha256": sum, "source": req}),
		})
	}
	for name, body := range customDecls {
		req := "generated/decls/entitydef/" + name + ".decl"
		writeF(t, filepath.Join(dir, "assets", filepath.FromSlash(req)), body)
		files = append(files, earlierObject{
			"path":     pinJSON("assets/" + req),
			"request":  pinJSON(req),
			"size":     pinJSON(len(body)),
			"blob":     pinJSON(sha256Hex([]byte(body))),
			"needs":    pinJSON([]string{}),
			"provides": pinJSON(map[string]string{"type": "entityDef", "name": name}),
		})
	}
	canon := pinJSON(earlierObject{
		"format":  pinJSON(1),
		"id":      pinJSON(id),
		"name":    pinJSON("Mod " + id),
		"version": pinJSON(version),
		"build":   pinJSON(build),
		"files":   pinJSON(files),
	})
	writeF(t, filepath.Join(dir, "bundle.canonical.json"), string(canon))
	return sha256Hex(canon)
}

func TestPre10MapMigrationDropsSpuriousStockSurfaceModsAndKeepsRealMods(t *testing.T) {
	requireWindowsSlicer(t)
	t.Setenv("USERPROFILE", t.TempDir())
	t.Setenv("LOCALAPPDATA", t.TempDir())
	data := t.TempDir()
	doom := t.TempDir()

	const compassReq = "generated/swf/hud/compass.bswf"
	const compassBytes = "CWS\x0aCOMPASS_STOCK_SWF"
	const bloodReq = "generated/decls/material/olivia_blood2.decl"
	const bloodBytes = "{\n}\n"
	const defaultMatReq = "generated/decls/material/default.decl"
	const defaultMatBytes = "{\n}\n"
	const crateReq = "generated/decls/entitydef/snapmaps/props/stock_crate.decl"
	const crateBytes = "{\n}\n"

	// Campaign archive holds compass.bswf, olivia_blood2, default, and stock_crate; SnapMap archive holds stock_crate + default.
	writeSyntheticRetailCatalog(t, doom, "gameresources",
		syntheticRetailEntry{"file", compassReq, compassReq, compassBytes},
		syntheticRetailEntry{"material", "olivia_blood2", bloodReq, bloodBytes},
		syntheticRetailEntry{"material", "default", defaultMatReq, defaultMatBytes},
		syntheticRetailEntry{"entityDef", "snapmaps/props/stock_crate", crateReq, crateBytes},
	)
	writeSyntheticRetailCatalog(t, doom, "snap_gameresources",
		syntheticRetailEntry{"material", "default", defaultMatReq, defaultMatBytes},
		syntheticRetailEntry{"entityDef", "snapmaps/props/stock_crate", crateReq, crateBytes},
	)

	// 1. SP SWF / Industrial Props shape: 0 custom objects, 100% stock pointers including generated/swf/hud/compass.bswf.
	spSwfHash := makeStockPointerPreSaltBundle(t, filepath.Join(data, "mods", ".builds", "sp-swf@1"), "sp-swf", "1.0.0", 1,
		map[string][2]string{
			compassReq: {"file", compassBytes},
			bloodReq:   {"material", bloodBytes},
		},
		nil,
	)

	// 2. Spider Mastermind stock-bleed shape: has custom entity mods/spider-bleed/boss, but the map places 0 of them
	// and only lists stock bleed ("olivia_blood2", "default") with usesMap == false.
	spiderHash := makeStockPointerPreSaltBundle(t, filepath.Join(data, "mods", ".builds", "spider-bleed@1"), "spider-bleed", "1.0.0", 1,
		map[string][2]string{
			bloodReq: {"material", bloodBytes},
		},
		map[string]string{
			"mods/spider-bleed/boss": "entityDef mods/spider-bleed/boss {\n\tinherit = \"snapmaps/props/stock_crate\";\n}\n",
		},
	)

	// 3. Real custom-object mod placed by the map.
	realCustomHash := makePreSaltBundle(t, filepath.Join(data, "mods", ".builds", "real-custom@1"), "real-custom", "1.0.0", 1, map[string]string{
		"mods/real-custom/crate": "entityDef mods/real-custom/crate {\n\tinherit = \"snapmaps/props/stock_crate\";\n}\n",
	})

	// 4. Real usesMap mod modifying a stock file (attached: true, map unit has len(unit.Files) == 1).
	editedCompassBytes := "CWS\x0aMODIFIED_CUSTOM_HUD_COMPASS_SWF"
	mapRuleDir := filepath.Join(data, "mods", ".builds", "real-maprule@1")
	writeF(t, filepath.Join(mapRuleDir, "assets", filepath.FromSlash(compassReq)), editedCompassBytes)
	mapRuleCanon := pinJSON(earlierObject{
		"format":  pinJSON(1),
		"id":      pinJSON("real-maprule"),
		"name":    pinJSON("Real Map Rule"),
		"version": pinJSON("1.0.0"),
		"build":   pinJSON(1),
		"files": pinJSON([]earlierObject{{
			"path":     pinJSON("assets/" + compassReq),
			"request":  pinJSON(compassReq),
			"size":     pinJSON(len(editedCompassBytes)),
			"blob":     pinJSON(sha256Hex([]byte(editedCompassBytes))),
			"needs":    pinJSON([]string{}),
			"provides": pinJSON(map[string]string{"type": "file", "name": compassReq}),
		}}),
	})
	writeF(t, filepath.Join(mapRuleDir, "bundle.canonical.json"), string(mapRuleCanon))
	realMapRuleHash := sha256Hex(mapRuleCanon)

	// Case A: Mixed pre-1.0 map with 2 spurious stock-surface rows + 1 real custom object mod + 1 real usesMap mod.
	mixedRows := []earlierObject{
		{"id": pinJSON("sp-swf"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(spSwfHash), "names": pinJSON([]string{compassReq, "olivia_blood2"})},
		{"id": pinJSON("spider-bleed"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(spiderHash), "names": pinJSON([]string{"olivia_blood2", "default"})},
		{"id": pinJSON("real-custom"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(realCustomHash), "names": pinJSON([]string{"mods/real-custom/crate"})},
		{"id": pinJSON("real-maprule"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(realMapRuleHash), "attached": pinJSON(true), "names": pinJSON([]string{})},
	}
	mixedMap := makeRecoveryMap(t, mixedRows, nil, []map[string]any{
		recoverySnapEntity(0, "snapmaps/props/stock_crate"),
		recoverySnapEntity(1, "mods/real-custom/crate"),
	}, nil)

	mixedPath := filepath.Join(data, "rawmaps", "mixed_arena.json")
	writeF(t, mixedPath, string(mixedMap))

	// Case B: Pure vanilla pre-1.0 map contaminated ONLY by sp-swf (compass.bswf) and spider-bleed (olivia_blood2).
	pureSpuriousRows := []earlierObject{
		{"id": pinJSON("sp-swf"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(spSwfHash), "names": pinJSON([]string{compassReq})},
		{"id": pinJSON("spider-bleed"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(spiderHash), "names": pinJSON([]string{"olivia_blood2", "default"})},
	}
	pureVanillaMap := makeRecoveryMap(t, pureSpuriousRows, nil, []map[string]any{
		recoverySnapEntity(0, "snapmaps/props/stock_crate"),
	}, nil)
	pureVanillaPath := filepath.Join(data, "rawmaps", "vanilla_contaminated.json")
	writeF(t, pureVanillaPath, string(pureVanillaMap))

	// Case C: Recoverable fallback path where sp-swf row pins an older unavailable bundle hash while v1.0.0 is in mods/.
	_ = makeStockPointerPreSaltBundle(t, filepath.Join(data, "mods", "sp-swf"), "sp-swf", "2.0.0", 2,
		map[string][2]string{
			compassReq: {"file", compassBytes},
			bloodReq:   {"material", bloodBytes},
		},
		nil,
	)
	fallbackRows := []earlierObject{
		{"id": pinJSON("sp-swf"), "version": pinJSON("0.9.0"), "build": pinJSON(0), "bundle": pinJSON(strings.Repeat("9", 64)), "names": pinJSON([]string{compassReq})},
		{"id": pinJSON("real-custom"), "version": pinJSON("1.0.0"), "build": pinJSON(1), "bundle": pinJSON(realCustomHash), "names": pinJSON([]string{"mods/real-custom/crate"})},
	}
	fallbackMap := makeRecoveryMap(t, fallbackRows, nil, []map[string]any{
		recoverySnapEntity(0, "snapmaps/props/stock_crate"),
		recoverySnapEntity(1, "mods/real-custom/crate"),
	}, nil)
	fallbackPath := filepath.Join(data, "rawmaps", "fallback_arena.json")
	writeF(t, fallbackPath, string(fallbackMap))

	plan, cleanup, err := preparePlayerMigration(doom, data, "")
	defer cleanup()
	if err != nil {
		t.Fatalf("preparePlayerMigration: %v", err)
	}
	if len(plan.VanillaMaps) != 0 {
		t.Fatalf("spurious stock-surface cleanup must not warn as missing-mod VanillaMaps, got %v", plan.VanillaMaps)
	}
	if err := plan.commit(); err != nil {
		t.Fatalf("commit: %v", err)
	}

	// Verify Case A: only real-custom and real-maprule remain; sp-swf and spider-bleed dropped; no compass.bswf unavailable leak.
	mixedOut := readF(t, mixedPath)
	if strings.Contains(mixedOut, "compass.bswf") || strings.Contains(mixedOut, `"unavailable"`) {
		t.Fatalf("leaked compass.bswf or unavailable into migrated mixed map: %s", mixedOut)
	}
	rowsA, err := currentRows([]byte(mixedOut))
	if err != nil || len(rowsA) != 2 {
		t.Fatalf("expected 2 real mod rows in mixed_arena.json, got %d (err=%v): %s", len(rowsA), err, mixedOut)
	}
	wantCustomSalt := earlierSalt("real-custom")
	wantRuleSalt := earlierSalt("real-maprule")
	gotMods := map[string]earlierObject{}
	for _, r := range rowsA {
		gotMods[pinString(r, "mod")] = r
	}
	if gotMods[wantCustomSalt] == nil || gotMods[wantRuleSalt] == nil {
		t.Fatalf("missing expected real mods (%s, %s) in %s", wantCustomSalt, wantRuleSalt, mixedOut)
	}
	if gotMods[earlierSalt("sp-swf")] != nil || gotMods[earlierSalt("spider-bleed")] != nil {
		t.Fatalf("spurious stock-surface mods remained pinned in %s", mixedOut)
	}

	// Verify Case B: pure vanilla map has no "snapmap-plus" carrier at all and no companion .zip.
	pureOut := readF(t, pureVanillaPath)
	if strings.Contains(pureOut, `"snapmap-plus"`) || strings.Contains(pureOut, "smpmod1.") {
		t.Fatalf("expected pure vanilla map without snapmap-plus carrier, got: %s", pureOut)
	}
	if exists(companionPath(pureVanillaPath, 0)) {
		t.Fatalf("unexpected companion zip created for pure vanilla map")
	}

	// Verify Case C: fallback sp-swf row dropped cleanly while real-custom kept.
	fallbackOut := readF(t, fallbackPath)
	rowsC, err := currentRows([]byte(fallbackOut))
	if err != nil || len(rowsC) != 1 || pinString(rowsC[0], "mod") != wantCustomSalt || strings.Contains(fallbackOut, "compass.bswf") {
		t.Fatalf("unexpected fallback_arena.json output: %s", fallbackOut)
	}
}

func makeTestFormat3Unit(bodyFiles map[string]string, gamePtrs []string, rootKind, rootName string) ([]byte, string, map[string][]byte) {
	blobs := map[string][]byte{}
	var fileList []map[string]any
	for rel, content := range bodyFiles {
		b := []byte(content)
		h := sha256Hex(b)
		blobs[h] = b
		fileList = append(fileList, map[string]any{
			"path":   rel,
			"sha256": h,
			"size":   len(b),
		})
	}
	if fileList == nil {
		fileList = []map[string]any{}
	}
	var gameList []map[string]any
	for _, gp := range gamePtrs {
		gameList = append(gameList, map[string]any{
			"at":     "native/" + gp,
			"path":   gp,
			"sha256": sha256Hex([]byte("stock:" + gp)),
			"source": "gameresources",
		})
	}
	if gameList == nil {
		gameList = []map[string]any{}
	}
	unit := map[string]any{
		"files":  fileList,
		"format": 2,
		"game":   gameList,
		"mod":    map[string]any{},
		"root":   map[string]string{"kind": rootKind, "name": rootName},
	}
	raw := pinJSON(unit)
	return raw, sha256Hex(raw), blobs
}

func writeCustomZip(t *testing.T, zipPath string, entries map[string][]byte) string {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(zipPath), 0755); err != nil {
		t.Fatal(err)
	}
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	for name, data := range entries {
		w, err := zw.Create(name)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(data); err != nil {
			t.Fatal(err)
		}
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(zipPath, buf.Bytes(), 0644); err != nil {
		t.Fatal(err)
	}
	return sha256Hex(buf.Bytes())
}

func TestSelfHealWipedCacheAndSpuriousRowsOnInstallUpdateMigrate(t *testing.T) {
	requireWindowsSlicer(t)

	for _, mode := range []string{"migrate", "install", "update"} {
		t.Run(mode, func(t *testing.T) {
			r := newUpdateRig(t, "v1.0.0")
			m := newMockGitHub(t)
			m.publish(migratingRelease(t, "v1.0.0", false))
			if mode == "update" {
				if err := saveRecord(&installRecord{
					Version:   "v1.0.0-beta.5",
					DoomPath:  r.doom,
					DoomBuild: build2024,
					Files:     buildPair(build2024),
				}); err != nil {
					t.Fatal(err)
				}
			} else if mode == "migrate" {
				if err := saveRecord(&installRecord{
					Version:   "v1.0.0",
					DoomPath:  r.doom,
					DoomBuild: build2024,
					Files:     buildPair(build2024),
				}); err != nil {
					t.Fatal(err)
				}
			}

			// Build 1 real custom-object unit (with 1 modified blob) + 2 spurious 0-file stock-surface units.
			realUnitRaw, realUnitHash, realBlobs := makeTestFormat3Unit(
				map[string]string{"entities/custom_demon.decl": "entityDef mods/k03sc6ny/custom_demon {}\n"},
				nil,
				"entity", "entities/custom_demon",
			)
			var realBlobHash string
			var realBlobBytes []byte
			for h, b := range realBlobs {
				realBlobHash, realBlobBytes = h, b
			}
			indUnitRaw, indUnitHash, _ := makeTestFormat3Unit(
				nil,
				[]string{"cooked/model/models/props/pipe.bmodel", "generated/decls/material/metal_pipe.decl"},
				"support", "support",
			)
			swfUnitRaw, swfUnitHash, _ := makeTestFormat3Unit(
				nil,
				[]string{"generated/swf/hud/compass.bswf"},
				"support", "support",
			)

			// 1. Seed a native save slot + already-migrated beta.1-beta.5 Updated saves/<Title>.json + .zip + .local redirect.
			saveRoot, err := nativeSaveRoot()
			if err != nil {
				t.Fatal(err)
			}
			slotDir := filepath.Join(saveRoot, "701", "SNAPMAPS0000000000000000ca11")
			nativePre10Body := `{"~type":"idSnapMap","entities":[{"~type":"idSnapEntity","uniqueId":1,"entityDef":{"~type":"idDeclEntityDef","inherit":"mods/alex.tiny/custom_demon"}}],"snapmap-plus":{"format":1,"mods":[{"id":"alex.tiny","bundle":"` + strings.Repeat("1", 64) + `","names":["mods/alex.tiny/custom_demon"]}]}}`
			slotBody(t, filepath.Join(slotDir, "map.decl"), nativePre10Body)
			writeF(t, filepath.Join(slotDir, "game.details"), "metadata={\"localId\":\"0000000000000000CA11\",\"name\":\"Caliban Save\"}\n")
			sourceSHA := sha256Hex([]byte(nativePre10Body))

			migratedMapDoc := map[string]any{
				"~type": "idSnapMap",
				"entities": []any{
					map[string]any{
						"~type":    "idSnapEntity",
						"uniqueId": 1,
						"entityDef": map[string]any{
							"~type":   "idDeclEntityDef",
							"inherit": "mods/k03sc6ny/custom_demon",
						},
					},
				},
				"snapmap-plus": map[string]any{
					"format": 3,
					"mods": []any{
						map[string]any{
							"mod":   "k03sc6ny",
							"name":  "Real Custom Demon",
							"size":  len(realBlobBytes),
							"units": map[string]string{"entities/custom_demon": realUnitHash},
						},
						map[string]any{
							"mod":   "n8wq03lp",
							"name":  "Industrial Props",
							"size":  0,
							"units": map[string]string{"support": indUnitHash},
						},
						map[string]any{
							"mod":         "k1c8k1hx",
							"name":        "SP SWF",
							"size":        0,
							"units":       map[string]string{"support": swfUnitHash},
							"unavailable": []string{"generated/swf/hud/compass.bswf"},
						},
						map[string]any{
							"mod":         "lwh78lzd",
							"name":        "Spider Mastermind",
							"size":        0,
							"units":       map[string]string{},
							"unavailable": []string{"olivia_blood2", "default"},
						},
					},
				},
			}
			migratedMapBytes := pinJSON(migratedMapDoc)
			oldMapSHA := sha256Hex(migratedMapBytes)

			updatedSavesDir := filepath.Join(r.data, "rawmaps", "Updated saves")
			mapPath := filepath.Join(updatedSavesDir, "Caliban Save.json")
			zipPath := filepath.Join(updatedSavesDir, "Caliban Save.zip")
			writeF(t, mapPath, string(migratedMapBytes))

			// Exercise sharded files/<aa>/<fhash> in one archive and flat files/<fhash> in another.
			blobEntryName := "files/" + realBlobHash
			if mode == "update" {
				blobEntryName = "files/" + realBlobHash[:2] + "/" + realBlobHash
			}
			oldZipSHA := writeCustomZip(t, zipPath, map[string][]byte{
				"Caliban Save.json":               migratedMapBytes,
				"units/" + realUnitHash + ".json": realUnitRaw,
				blobEntryName:                     realBlobBytes,
				"units/" + indUnitHash + ".json":  indUnitRaw,
				"units/" + swfUnitHash + ".json":  swfUnitRaw,
			})

			probePlan := &migrationPlan{data: r.data}
			localRedirectPath, err := probePlan.vanillaSlotFile(slotDir, sourceSHA)
			if err != nil {
				t.Fatal(err)
			}
			writeF(t, localRedirectPath, string(pinJSON(vanillaSlot{
				Format: 1,
				Source: sourceSHA,
				Map:    "Caliban Save.json",
				SHA256: oldMapSHA,
			})))
			nativeRecPath, err := probePlan.nativeCopyRecord(slotDir, sourceSHA)
			if err != nil {
				t.Fatal(err)
			}
			writeF(t, nativeRecPath, string(pinJSON(migratedNative{
				Source:     sourceSHA,
				Map:        "Caliban Save.json",
				MapSHA:     oldMapSHA,
				Archive:    "Caliban Save.zip",
				ArchiveSHA: oldZipSHA,
			})))

			// Also seed a format-3 map carrier copy under maps/.local/<account>/<slot>/<sha>.json with spurious rows.
			mapsLocalCarrier := filepath.Join(r.data, "maps", ".local", "701", "0000000000000000ca12", strings.Repeat("5", 64)+".json")
			writeF(t, mapsLocalCarrier, string(migratedMapBytes))

			// Also seed a pure-vanilla Updated save contaminated ONLY by Industrial Props + SP SWF.
			pureSpuriousBytes := pinJSON(map[string]any{
				"~type":    "idSnapMap",
				"entities": []any{},
				"snapmap-plus": map[string]any{
					"format": 3,
					"mods": []any{
						map[string]any{"mod": "n8wq03lp", "name": "Industrial Props", "size": 0, "units": map[string]string{"support": indUnitHash}},
						map[string]any{"mod": "k1c8k1hx", "name": "SP SWF", "size": 0, "units": map[string]string{"support": swfUnitHash}},
					},
				},
			})
			purePath := filepath.Join(updatedSavesDir, "Vanilla Room.json")
			pureZip := filepath.Join(updatedSavesDir, "Vanilla Room.zip")
			writeF(t, purePath, string(pureSpuriousBytes))
			_ = writeCustomZip(t, pureZip, map[string][]byte{
				"Vanilla Room.json":              pureSpuriousBytes,
				"units/" + indUnitHash + ".json": indUnitRaw,
				"units/" + swfUnitHash + ".json": swfUnitRaw,
			})

			// Simulate boot_sweep_and_sync wiping cache/content/units/ and cache/content/files/!
			_ = os.RemoveAll(filepath.Join(r.data, "cache", "content"))
			if exists(filepath.Join(r.data, "cache", "content", "units", realUnitHash+".json")) {
				t.Fatal("cache/content should start wiped")
			}
			// Before self-heal, knownNativeCopyRecord on a read-only plan must report false because cache/content/units is wiped.
			if ok, err := probePlan.knownNativeCopy(slotDir, sourceSHA); err != nil || ok {
				t.Fatalf("knownNativeCopy with wiped cache/content = (%v, %v), want (false, nil)", ok, err)
			}

			// Execute install / update / migrate!
			switch mode {
			case "migrate":
				if err := runCommand("migrate", []string{"--yes", "--doom", r.doom}, false); err != nil {
					t.Fatalf("migrate failed: %v", err)
				}
			case "install":
				if err := cmdInstall(flags{yes: true, doom: r.doom}); err != nil {
					t.Fatalf("install failed: %v", err)
				}
			case "update":
				if err := cmdUpdate(flags{yes: true, doom: r.doom, noSelf: true}); err != nil {
					t.Fatalf("update failed: %v", err)
				}
			}

			// 1. Wiped cache/content/units/<uhash>.json and cache/content/files/<aa>/<fhash> are restored and SHA-verified!
			restoredUnitPath := filepath.Join(r.data, "cache", "content", "units", realUnitHash+".json")
			restoredBlobPath := filepath.Join(r.data, "cache", "content", "files", realBlobHash[:2], realBlobHash)
			if got, err := fileSHA256(restoredUnitPath); err != nil || got != realUnitHash {
				t.Fatalf("restored unit hash = (%q, %v), want %s", got, err, realUnitHash)
			}
			if got, err := fileSHA256(restoredBlobPath); err != nil || got != realBlobHash {
				t.Fatalf("restored blob hash = (%q, %v), want %s", got, err, realBlobHash)
			}

			// 2. Spurious stock-surface-only rows removed from Updated saves/Caliban Save.json and maps/.local carrier, keeping k03sc6ny.
			for _, target := range []string{mapPath, mapsLocalCarrier} {
				cleanedRaw := []byte(readF(t, target))
				rows, err := currentRows(cleanedRaw)
				if err != nil || len(rows) != 1 || pinString(rows[0], "mod") != "k03sc6ny" {
					t.Fatalf("expected only k03sc6ny in %s, got rows=%v err=%v body=%s", target, rows, err, cleanedRaw)
				}
				for _, unwanted := range []string{"n8wq03lp", "k1c8k1hx", "lwh78lzd", "compass.bswf", "olivia_blood2"} {
					if bytes.Contains(cleanedRaw, []byte(unwanted)) {
						t.Fatalf("spurious content %q remained in %s: %s", unwanted, target, cleanedRaw)
					}
				}
			}

			// 3. Pure-spurious Vanilla Room.json stripped to clean vanilla and stale companion zip removed.
			pureCleaned := readF(t, purePath)
			if strings.Contains(pureCleaned, `"snapmap-plus"`) {
				t.Fatalf("expected Vanilla Room.json to have snapmap-plus stripped, got: %s", pureCleaned)
			}
			if exists(pureZip) {
				t.Fatalf("expected stale spurious-only companion zip %s to be removed", pureZip)
			}

			// 4. .local/<account>/<slot>/<sha>.json redirect and cache/migrated-saves record updated in lockstep, no duplicate (2).json created!
			if exists(filepath.Join(updatedSavesDir, "Caliban Save (2).json")) {
				t.Fatal("self-heal duplicated Caliban Save (2).json")
			}
			if ok, err := probePlan.knownVanillaSlot(slotDir, sourceSHA); err != nil || !ok {
				t.Fatalf("knownVanillaSlot after self-heal = (%v, %v), want (true, nil)", ok, err)
			}
			if ok, err := probePlan.knownNativeCopy(slotDir, sourceSHA); err != nil || !ok {
				t.Fatalf("knownNativeCopy after self-heal = (%v, %v), want (true, nil)", ok, err)
			}

			// 5. Repeat run is a clean, zero-change idempotent no-op!
			repeat, done, err := preparePlayerMigration(r.doom, r.data, "")
			defer done()
			if err != nil {
				t.Fatalf("repeat preparePlayerMigration: %v", err)
			}
			if repeat.ready() {
				t.Fatalf("expected idempotent 0-change repeat run, got changes: %+v", repeat.Changes)
			}
		})
	}
}

func TestKnownNativeCopyRecordReMigratesWhenUnitMissingFromBothCacheAndZip(t *testing.T) {
	requireWindowsSlicer(t)
	data, saveRoot := t.TempDir(), t.TempDir()
	_, _ = frozenTiny(t, data)

	slotDir := filepath.Join(saveRoot, "701", "SNAPMAPS0000000000000000dead")
	pre10 := `{"~type":"idSnapMap","entities":[{"~type":"idSnapEntity","uniqueId":1,"entityDef":{"~type":"idDeclEntityDef","inherit":"mods/alex.tiny/a"}}],"snapmap-plus":{"format":1,"mods":[` + string(pinJSON(tinyPin("mods/alex.tiny/a"))) + `]}}`
	slotBody(t, filepath.Join(slotDir, "map.decl"), pre10)
	writeF(t, filepath.Join(slotDir, "game.details"), "metadata={\"localId\":\"0000000000000000DEAD\",\"name\":\"Broken Cache Save\"}\n")
	sourceSHA := sha256Hex([]byte(pre10))

	// Initial migration succeeds and populates cache/content/units/ + Updated saves/Broken Cache Save.{json,zip}.
	p1 := &migrationPlan{data: data, work: t.TempDir(), Roots: []string{data}, destinations: map[string]int{}}
	pins1 := tinyResolver(t, data, nil)
	pins1.output = filepath.Join(p1.work, "pins")
	p1.pins = pins1
	if err := p1.nativeFrom(saveRoot, pins1); err != nil {
		t.Fatal(err)
	}
	if err := p1.transferTree(pins1.output, data, "Mods", false); err != nil {
		t.Fatal(err)
	}
	if err := p1.commit(); err != nil {
		t.Fatal(err)
	}

	mapPath := filepath.Join(data, "rawmaps", "Updated saves", "Broken Cache Save.json")
	zipPath := filepath.Join(data, "rawmaps", "Updated saves", "Broken Cache Save.zip")
	mapRaw := []byte(readF(t, mapPath))

	// Wipe cache/content/ AND rewrite Broken Cache Save.zip without its units/ entry (simulating unrecoverable archive), updating ArchiveSHA in migrated-saves.
	_ = os.RemoveAll(filepath.Join(data, "cache", "content"))
	incompleteZipSHA := writeCustomZip(t, zipPath, map[string][]byte{
		"Broken Cache Save.json": mapRaw,
	})
	recFile, err := p1.nativeCopyRecord(slotDir, sourceSHA)
	if err != nil {
		t.Fatal(err)
	}
	writeF(t, recFile, string(pinJSON(migratedNative{
		Source:     sourceSHA,
		Map:        "Broken Cache Save.json",
		MapSHA:     sha256Hex(mapRaw),
		Archive:    "Broken Cache Save.zip",
		ArchiveSHA: incompleteZipSHA,
	})))

	// knownNativeCopyRecord must return false and nativeFrom must cleanly re-migrate and restore cache/content/units/!
	p2 := &migrationPlan{data: data, work: t.TempDir(), Roots: []string{data}, destinations: map[string]int{}}
	pins2 := tinyResolver(t, data, nil)
	pins2.output = filepath.Join(p2.work, "pins")
	p2.pins = pins2
	if err := p2.nativeFrom(saveRoot, pins2); err != nil {
		t.Fatalf("re-migration nativeFrom failed: %v", err)
	}
	if err := p2.transferTree(pins2.output, data, "Mods", false); err != nil {
		t.Fatal(err)
	}
	if !p2.ready() {
		t.Fatal("expected broken save with unrecoverable archive to schedule re-migration")
	}
	if err := p2.commit(); err != nil {
		t.Fatalf("re-migration commit failed: %v", err)
	}
	check := &migrationPlan{data: data}
	if ok, err := check.knownNativeCopy(slotDir, sourceSHA); err != nil || !ok {
		t.Fatalf("after re-migration knownNativeCopy = (%v, %v), want (true, nil)", ok, err)
	}
}
