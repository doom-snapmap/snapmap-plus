package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"math"
	"os"
	"path/filepath"
	"slices"
	"strings"
)

func (p *migrationPlan) legacyHomes() []string {
	out := []string{p.data}
	if !samePath(p.data, appDataDir()) {
		return out
	}
	if local := os.Getenv("LOCALAPPDATA"); local != "" {
		out = append(out, filepath.Join(local, "open-snaphak"))
	}
	if profile := os.Getenv("USERPROFILE"); profile != "" {
		out = append(out, filepath.Join(profile, "snaphak"))
	}
	return out
}

func historicalRow(row earlierObject) bool {
	if earlierID.MatchString(pinString(row, "id")) && row["bundle"] != nil {
		return true
	}
	salt, _, ok := strings.Cut(pinString(row, "mod"), "@")
	return ok && modSalt.MatchString(salt)
}

func historicalRows(raw json.RawMessage) bool {
	var rows []earlierObject
	if json.Unmarshal(raw, &rows) != nil {
		return false
	}
	for _, row := range rows {
		if historicalRow(row) {
			return true
		}
	}
	return false
}

func historicalVariable(name, value string) bool {
	if earlierRowName.MatchString(name) {
		var row earlierObject
		return json.Unmarshal([]byte(value), &row) == nil && historicalRow(row)
	}
	if name == "smp.render.v1" || name == "smp.bounds.v1" {
		if len(value) < 3 || value[0] < '1' || value[0] > '4' || value[1] != ';' || (name == "smp.bounds.v1" && value[0] != '1') {
			return false
		}
		digit := false
		for i := 2; i < len(value); i++ {
			c := value[i]
			if c >= '0' && c <= '9' {
				digit = true
			} else if !strings.ContainsRune("+-.eE; ", rune(c)) {
				return false
			}
		}
		return digit
	}
	return earlierCarrierName.MatchString(name) || earlierNavName.MatchString(name)
}

func isRawmapDocExt(ext string) bool {
	return ext == ".json" || ext == ".rawmap"
}

func mayHoldEarlierDocumentMarkers(body, metadata []byte) bool {
	if metadata != nil {
		return true
	}
	for _, marker := range [][]byte{[]byte(`"snapmap-plus"`), []byte(`"snapmapPlus"`), []byte(`"smp`), []byte(`"smnav1.`)} {
		if bytes.Contains(body, marker) {
			return true
		}
	}
	return false
}

func documentEvidence(body, metadata []byte) bool {
	if !mayHoldEarlierDocumentMarkers(body, metadata) {
		return false
	}
	var root earlierObject
	if json.Unmarshal(earlierJSONText(bytes.TrimPrefix(body, []byte{0xef, 0xbb, 0xbf})), &root) != nil {
		return false
	}
	var block earlierObject
	json.Unmarshal(root["snapmap-plus"], &block)
	var version int
	json.Unmarshal(block["format"], &version)
	if version == 1 || currentCarrierFormat(version) {
		if historicalRows(block["mods"]) || retiredRows(block["mods"]) {
			return true
		}
		var settings earlierObject
		if json.Unmarshal(block["settings"], &settings) == nil {
			for _, key := range []string{"render", "bounds"} {
				value := pinString(settings, key)
				if historicalVariable("smp."+key+".v1", value) && (version < carrierFormat || key == "render" && value[0] < '4') {
					return true
				}
			}
			if version < carrierFormat {
				for _, key := range []string{"values", "declComments"} {
					var obj map[string]any
					if json.Unmarshal(settings[key], &obj) == nil && len(obj) > 0 {
						return true
					}
				}
			}
		}
		var nav []earlierNav
		if version < carrierFormat && json.Unmarshal(block["nav"], &nav) == nil {
			for _, set := range nav {
				if set.Module != "" && set.Class != "" && set.Digest != "" && set.Data != nil {
					return true
				}
			}
		}
		if version < carrierFormat {
			var rows []earlierObject
			json.Unmarshal(block["mods"], &rows)
			for _, row := range rows {
				if modSalt.MatchString(pinString(row, "mod")) {
					return true
				}
			}
		}
	}
	var vars struct {
		String []struct {
			InitialValue string
			Info         struct {
				Name string
				Type string `json:"~type"`
			}
		}
	}
	json.Unmarshal(root["variables"], &vars)
	for _, row := range vars.String {
		if row.Info.Type != "snapVarInfo_t" {
			continue
		}
		if historicalVariable(row.Info.Name, row.InitialValue) {
			return true
		}
	}
	var prefab earlierObject
	if root[carrierKey] == nil && json.Unmarshal(root[carrierKeyEarlier], &prefab) == nil && prefab != nil {
		return true
	}
	if kind := pinString(root, "~type"); metadata != nil && (kind == "idSnapMap" || kind == "idSnapEntityPrefab") {
		return true
	}
	return earlierPrototypeDependency(body, root) != nil
}

func exportStage(body, side []byte) string {
	var root earlierObject
	json.Unmarshal(earlierJSONText(bytes.TrimPrefix(body, []byte{0xef, 0xbb, 0xbf})), &root)
	if side != nil || isPrefabRoot(root) {
		return "Prefabs"
	}
	return "Maps"
}

func olderArchive(file string, pins *earlierPins) (string, error) {
	stage, needed, err := inspectMigrationArchive(file, pins)
	if !needed {
		return "", err
	}
	return stage, err
}

func inspectMigrationArchive(file string, pins *earlierPins) (string, bool, error) {
	z, err := zip.OpenReader(file)
	if err != nil {
		return "", false, err
	}
	defer z.Close()
	doc, side, _, err := earlierArchiveDocument(z, file)
	if errors.Is(err, errNotSnapmapExport) {
		return "", false, nil
	}
	if err != nil {
		return "", false, err
	}
	body, err := earlierEntry(doc)
	if err != nil {
		return "", false, err
	}
	var metadata []byte
	if side != nil {
		metadata, err = earlierEntry(side)
		if err != nil {
			return "", false, fmt.Errorf("%s: %w", side.Name, err)
		}
	}
	return exportStage(body, metadata), hasHistoricalEvidence(body, metadata, pins), nil
}

func (p *migrationPlan) keepMissingPins(path string, err error) bool {
	return p.keepMissingItem(p.describeItem("", "", path), err)
}

func (p *migrationPlan) keepMissingItem(item migrationItem, err error) bool {
	var absent *missingEarlierPins
	var prototype unavailablePrototype
	var conflict prefabMetadataConflict
	var catalog prefabCatalogError
	var reason error
	if errors.As(err, &absent) {
		for _, source := range absent.sources {
			p.needed[source] = true
		}
	}
	switch {
	case errors.As(err, &catalog):
		reason = catalog
	case absent != nil:
		reason = absent
	case errors.As(err, &prototype):
		reason = prototype
	case errors.As(err, &conflict):
		reason = conflict
	default:
		return false
	}
	note := fmt.Sprintf("%s: %s", item.Path, reason)
	p.Deferred = append(p.Deferred, note)
	detail := reason.Error()
	if reason == absent {
		detail = absent.displayReason()
	}
	if p.DeferredItems == nil {
		p.DeferredItems = make(map[string]migrationNotice)
	}
	if reason != absent && absent != nil {
		detail += ". " + absent.displayReason()
	}
	p.DeferredItems[note] = migrationNotice{item, detail, "SKIPPED"}
	return true
}

func isSnapMapDocument(raw []byte, stage string) bool {
	var root earlierObject
	if json.Unmarshal(earlierJSONText(bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf})), &root) != nil || root == nil {
		return false
	}
	kind := pinString(root, "~type")
	if kind == "idSnapEntityPrefab" || kind == "idSnapMap" {
		return true
	}
	if stage == "Maps" && root["instances"] != nil && root["entities"] != nil {
		return true
	}
	return false
}

func checkMigrationJSON(body []byte) error {
	text := earlierJSONText(bytes.TrimPrefix(body, []byte{0xef, 0xbb, 0xbf}))
	if json.Valid(text) {
		return nil
	}
	var raw json.RawMessage
	err := json.Unmarshal(text, &raw)
	var syntax *json.SyntaxError
	if errors.As(err, &syntax) {
		before := text[:max(0, syntax.Offset-1)]
		return fmt.Errorf("unreadable JSON document on line %d: %w", 1+bytes.Count(before, []byte{'\n'}), err)
	}
	return err
}

func (p *migrationPlan) document(src, dst, stage string, archive bool, pins *earlierPins) error {
	return p.stageDocument(src, dst, stage, archive, pins, false)
}

func (p *migrationPlan) stageDocument(src, dst, stage string, archive bool, pins *earlierPins, keepSource bool) (err error) {
	p.progress.detail(filepath.Base(src))

	start := len(p.Changes)
	recognized := false
	var vanillaReason string
	unchangedReason := "No migration needed."
	defer func() {
		if err != nil {
			if pins != nil && pins.keepMissing != nil && pins.keepMissing(src, err) {
				// A deferred document can still stage a recovery archive for its available mods.
				err = nil
			}
			return
		}
		kind := "Map"
		if stage == "Prefabs" {
			kind = "Prefab"
		}
		if len(p.Changes) > start {
			p.countDocument(stage)
			item := p.describeItem(kind, "", src)
			item.VanillaReason = vanillaReason
			p.markItem(item, start)
		} else if recognized && !keepSource {
			p.unchangedItem(kind, "", src, unchangedReason)
		}
	}()

	legacy := !samePath(src, dst)
	var original string
	if archive {
		detected, needed, err := inspectMigrationArchive(src, pins)
		recognized = detected != ""
		if stage == "" {
			stage = detected
		}
		if err != nil || !needed {
			return err
		}
		original, err = migrationFileHash(src)
		if err != nil {
			return err
		}
		tmp, err := os.CreateTemp(p.work, "archive-*.zip")
		if err != nil {
			return err
		}
		defer os.Remove(tmp.Name())
		result, err := pins.rewriteArchive(src, stage, tmp)
		if closeErr := tmp.Close(); closeErr != nil {
			return closeErr
		}
		if err != nil {
			return fmt.Errorf("%s: %w", src, err)
		}
		if !result.changed {
			return nil
		}
		if err = p.put(dst, tmp.Name(), stage, !legacy); err != nil {
			return err
		}
		if result.vanilla {
			vanillaReason = result.vanillaReason
			p.VanillaMaps = append(p.VanillaMaps, filepath.Base(src))
		}
		p.notePrefab(src, result)
	} else {
		raw, err := os.ReadFile(src)
		if err != nil {
			return err
		}
		sideFile := strings.TrimSuffix(src, filepath.Ext(src)) + ".meta.json"
		var side []byte
		if (stage == "Prefabs" || stage == "") && plainPath(sideFile) && isRegular(sideFile) {
			side, err = os.ReadFile(sideFile)
			if err != nil && !errors.Is(err, fs.ErrNotExist) {
				return err
			}
		}
		if !hasHistoricalEvidence(raw, side, pins) {
			// Report corrupt JSON files in library folders instead of silently ignoring them.
			if err := checkMigrationJSON(raw); err != nil {
				return err
			}
			// Copy valid vanilla SnapMap prefabs and maps non-destructively from legacy homes.
			if stage == "" {
				stage = exportStage(raw, side)
			}
			recognized = isSnapMapDocument(raw, stage)
			if legacy && recognized {
				if _, staged := p.hasActiveStaged(dst); !staged && !earlierPathExists(dst) {
					return p.putBytes(dst, raw, stage, false)
				}
				unchangedReason = "A copy already exists in the current library."
			}
			return nil
		}
		recognized = true
		original = fmt.Sprintf("%x", sha256.Sum256(raw))
		if stage == "" {
			stage = exportStage(raw, side)
		}
		result, err := pins.migrateDocument(raw, side, stage)
		if err != nil {
			return fmt.Errorf("%s: %w", src, err)
		}
		retire := side != nil
		if !result.changed && !retire {
			return nil
		}
		if stage == "Maps" || (p.Export != "" && stage == "Prefabs") {
			if _, err = p.companion(dst, result.body, stage); err != nil {
				return err
			}
		}
		if err = p.putBytes(dst, result.body, stage, !legacy); err != nil {
			return err
		}
		if result.vanilla {
			vanillaReason = result.vanillaReason
			p.VanillaMaps = append(p.VanillaMaps, filepath.Base(src))
		}
		p.notePrefab(src, result)
		if retire {
			if err = p.record(sideFile, fmt.Sprintf("%x", sha256.Sum256(side)), "", "", stage); err != nil {
				return err
			}
		}
	}
	if legacy {
		if keepSource {
			return nil
		}
		return p.record(src, original, "", "", stage)
	}
	if i, ok := p.destinations[strings.ToLower(filepath.Clean(dst))]; ok && p.Changes[i].Before != original {
		return fmt.Errorf("%s changed during conversion", src)
	}
	return nil
}

func (p *migrationPlan) configuredRawmapDirs() []string {
	if p.data == "" || !plainPath(p.data) {
		return nil
	}
	homes := p.legacyHomes()
	var out []string
	addCandidate := func(rawDir string) {
		rawDir = strings.TrimSpace(rawDir)
		if rawDir == "" || !filepath.IsAbs(rawDir) {
			return
		}
		dir := filepath.Clean(rawDir)
		if filepath.Dir(dir) == dir || !plainPath(dir) {
			return
		}
		info, err := os.Stat(dir)
		if err != nil || !info.IsDir() {
			return
		}
		if p.Doom != "" && (samePath(dir, p.Doom) || under(p.Doom, dir)) {
			return
		}
		for _, blocked := range []string{
			backupsDir(p.data),
			filepath.Join(p.data, "cache"),
			filepath.Join(p.data, "mods"),
			filepath.Join(p.data, "publishing"),
			filepath.Join(p.data, "workshop"),
		} {
			if samePath(dir, blocked) || under(blocked, dir) {
				return
			}
		}
		for _, home := range homes {
			if samePath(dir, home) {
				return
			}
			for _, sub := range []string{"maps", "rawmaps", "prefabs", "mods", "overrides", "strings"} {
				lib := filepath.Join(home, sub)
				if samePath(dir, lib) || under(lib, dir) {
					return
				}
			}
		}
		if slices.ContainsFunc(out, func(existing string) bool { return samePath(existing, dir) }) {
			return
		}
		out = append(out, dir)
	}
	for _, home := range homes {
		cfgFile := filepath.Join(home, "config.json")
		if !plainPath(cfgFile) || !isRegular(cfgFile) {
			continue
		}
		info, err := os.Stat(cfgFile)
		if err != nil || info.Size() <= 0 || info.Size() > maxConfigBytes {
			continue
		}
		raw, err := os.ReadFile(cfgFile)
		if err != nil {
			continue
		}
		var doc struct {
			Settings map[string]any `json:"settings"`
		}
		if json.Unmarshal(bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf}), &doc) != nil || doc.Settings == nil {
			continue
		}
		for _, key := range []string{"dialogs.rawmap_load", "dialogs.rawmap_save"} {
			if s, ok := doc.Settings[key].(string); ok {
				addCandidate(s)
			}
		}
	}
	return out
}

func (p *migrationPlan) externalDocumentCandidate(file string, recursive bool, pins *earlierPins) (stage string, archive bool, ok bool) {
	low := strings.ToLower(file)
	if strings.HasSuffix(low, ".meta.json") || !plainPath(file) || !isRegular(file) {
		return "", false, false
	}
	ext := strings.ToLower(filepath.Ext(file))
	switch {
	case ext == ".zip":
		detected, needed, err := inspectMigrationArchive(file, pins)
		if err != nil || !needed || detected == "" {
			return "", false, false
		}
		if !recursive && detected != "Maps" {
			return "", false, false
		}
		return detected, true, true
	case isRawmapDocExt(ext):
		info, err := os.Stat(file)
		if err != nil || info.Size() <= 0 || info.Size() > math.MaxInt32 {
			return "", false, false
		}
		var side []byte
		if recursive && ext == ".json" {
			sideFile := strings.TrimSuffix(file, filepath.Ext(file)) + ".meta.json"
			if plainPath(sideFile) && isRegular(sideFile) {
				side, _ = os.ReadFile(sideFile)
			}
		}
		raw, err := os.ReadFile(file)
		if err != nil {
			return "", false, false
		}
		canMentionPlacements := pins != nil && pins.placements != nil &&
			(pins.placements.couldMention(raw) || len(pins.placements.byString) > 0 || pins.placements.preview != nil)
		if !mayHoldEarlierDocumentMarkers(raw, side) && !canMentionPlacements {
			return "", false, false
		}
		if recursive && p.ExportDir && pins != nil && pins.placements != nil && pins.placements.preview != nil && !documentEvidence(raw, side) {
			if isSnapMapDocument(raw, exportStage(raw, side)) {
				_ = p.previewPlacementOwners(file)
			}
		}
		if !hasHistoricalEvidence(raw, side, pins) {
			return "", false, false
		}
		st := exportStage(raw, side)
		if !recursive && st != "Maps" {
			return "", false, false
		}
		return st, false, true
	default:
		return "", false, false
	}
}

func (p *migrationPlan) externalRawmapDir(dir string, recursive bool, pins *earlierPins) error {
	if !plainPath(dir) {
		return nil
	}
	processFile := func(file string) {
		stage, archive, ok := p.externalDocumentCandidate(file, recursive, pins)
		if !ok {
			return
		}
		start, startEmpty := len(p.Changes), len(p.Empty)
		if err := p.document(file, file, stage, archive, pins); err != nil {
			p.rollbackTo(start, startEmpty)
			kind := "Rawmap"
			if stage == "Prefabs" {
				kind = "Prefab"
			}
			p.skipKind(kind, filepath.Base(file), file, err)
		}
	}
	if recursive {
		return p.walkPlayerLibrary(dir, "Rawmap", func(file string, e fs.DirEntry, _ error) error {
			if !e.IsDir() {
				processFile(file)
			}
			return nil
		})
	}
	entries, err := os.ReadDir(dir)
	if err != nil {
		return nil
	}
	for _, e := range entries {
		if !e.IsDir() {
			processFile(filepath.Join(dir, e.Name()))
		}
	}
	return nil
}

func (p *migrationPlan) documents(pins *earlierPins) error {
	scope := p.Scope.normalized()
	var dirs []string
	if scope.Maps {
		dirs = append(dirs, "maps")
	}
	if scope.Rawmaps {
		dirs = append(dirs, "rawmaps")
	}
	if scope.Prefabs {
		dirs = append(dirs, "prefabs")
	}
	for _, home := range p.legacyHomes() {
		for _, sub := range dirs {
			root := filepath.Join(home, sub)
			stage := "Maps"
			if sub == "prefabs" {
				stage = "Prefabs"
			}
			kind := map[string]string{"maps": "Map", "rawmaps": "Rawmap", "prefabs": "Prefab"}[sub]
			err := p.walkPlayerLibrary(root, kind, func(file string, e fs.DirEntry, _ error) error {
				if e.IsDir() {
					if sub == "rawmaps" && samePath(file, filepath.Join(root, "Updated saves", ".local")) {
						return filepath.SkipDir
					}
					return nil
				}
				ext := strings.ToLower(filepath.Ext(file))
				allowRawmapExt := sub != "prefabs" && ext == ".rawmap"
				if (ext != ".json" && ext != ".zip" && !allowRawmapExt) || strings.HasSuffix(strings.ToLower(file), ".meta.json") {
					return nil
				}
				rel, err := filepath.Rel(home, file)
				if err != nil {
					p.skipItem(filepath.Base(file), file, err)
					return nil
				}
				start, startEmpty := len(p.Changes), len(p.Empty)
				if err := p.document(file, filepath.Join(p.data, rel), stage, ext == ".zip", pins); err != nil {
					p.rollbackTo(start, startEmpty)
					p.skipItem(filepath.Base(file), file, err)
				}
				return nil
			})
			if err != nil {
				p.skipItem(sub, root, err)
				continue
			}
		}
		if scope.Rawmaps {
			cp := p.checkpoint()
			if err := p.defaultRawmap(home, pins); err != nil {
				p.rollback(cp)
				p.skipItem("rawmap", filepath.Join(home, "rawmap.json"), err)
			}
		}
	}
	if scope.Rawmaps {
		for _, dir := range p.RawmapDirs {
			_ = p.externalRawmapDir(dir, false, pins)
		}
	}
	return nil
}

func (p *migrationPlan) isOwnUneditedNativeCopy(slot, sourceSHA, mapName, currentSHA string) bool {
	if slot == "" || !pinHash(sourceSHA) || !pinHash(currentSHA) {
		return false
	}
	if recFile, err := p.nativeCopyRecord(slot, sourceSHA); err == nil {
		if raw, rerr := p.effectiveBytes(recFile); rerr == nil {
			var rec migratedNative
			if json.Unmarshal(raw, &rec) == nil && rec.Source == sourceSHA && strings.EqualFold(rec.Map, mapName) && rec.MapSHA == currentSHA {
				return true
			}
		}
	}
	if locFile, err := p.vanillaSlotFile(slot, sourceSHA); err == nil {
		if raw, rerr := p.effectiveBytes(locFile); rerr == nil {
			var loc vanillaSlot
			if json.Unmarshal(raw, &loc) == nil && loc.Source == sourceSHA && strings.EqualFold(loc.Map, mapName) && loc.SHA256 == currentSHA {
				return true
			}
		}
	}
	return false
}

func (p *migrationPlan) nativeCopy(slot, sourceSHA, title string, result migratedDocument) error {
	dir := filepath.Join(p.data, "rawmaps", "Updated saves")
	hash := fmt.Sprintf("%x", sha256.Sum256(result.body))
	for index := 1; ; index++ {
		name := title + ".json"
		if index > 1 {
			name = fmt.Sprintf("%s (%d).json", title, index)
		}
		file := filepath.Join(dir, name)
		replaceExisting := false
		if idx, ok := p.hasActiveStaged(file); ok {
			if p.Changes[idx].After != hash {
				if p.isOwnUneditedNativeCopy(slot, sourceSHA, name, p.Changes[idx].After) {
					replaceExisting = true
				} else {
					continue
				}
			}
		} else if earlierPathExists(file) {
			sum, err := migrationFileHash(file)
			if err != nil {
				return err
			}
			if sum != hash {
				if p.isOwnUneditedNativeCopy(slot, sourceSHA, name, sum) {
					replaceExisting = true
				} else {
					continue
				}
			}
		}
		start := len(p.Changes)
		archive, err := p.companion(file, result.body, "Maps")
		if err != nil {
			return err
		}
		if replaceExisting {
			if err = p.stageOrUpdateBytes(file, result.body, "Maps"); err != nil {
				return err
			}
		} else {
			if err = p.putBytes(file, result.body, "Maps", false); err != nil {
				return err
			}
		}
		if result.vanilla {
			if err := p.writeLocalSlotRecord(slot, sourceSHA, name, hash); err != nil {
				return err
			}
			if len(p.Changes) > start {
				p.countDocument("Maps")
				p.VanillaMaps = append(p.VanillaMaps, title)
			}
			return nil
		}
		if slot != "" {
			// Also link modded format-3 copies so My Maps opens the migrated copy directly instead of the untouched pre-1.0 slot.
			if _, slotErr := p.vanillaSlotFile(slot, sourceSHA); slotErr == nil {
				if err := p.writeLocalSlotRecord(slot, sourceSHA, name, hash); err != nil {
					return err
				}
			}
		}
		if len(p.Changes) > start {
			p.countDocument("Maps")
		}
		if slot == "" {
			return nil
		}
		return p.rememberNativeCopy(slot, sourceSHA, file, hash, archive)
	}
}

func (p *migrationPlan) native(pins *earlierPins) error {
	root, err := nativeSaveRoot()
	if err != nil {
		return err
	}
	return p.nativeFrom(root, pins)
}
