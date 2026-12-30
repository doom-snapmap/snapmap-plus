package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"slices"
	"strings"
)

func archiveContentRelAndHash(entryName string) (string, string, bool) {
	clean := strings.TrimPrefix(strings.ToLower(strings.TrimSpace(entryName)), "./")
	if strings.Contains(clean, "\\") || !pinRelative(clean) {
		return "", "", false
	}
	parts := strings.Split(clean, "/")
	switch {
	case len(parts) == 2 && parts[0] == "units" && strings.HasSuffix(parts[1], ".json"):
		h := strings.TrimSuffix(parts[1], ".json")
		if pinHash(h) {
			return "units/" + h + ".json", h, true
		}
	case len(parts) == 2 && parts[0] == "files" && pinHash(parts[1]):
		h := parts[1]
		return "files/" + h[:2] + "/" + h, h, true
	case len(parts) == 3 && parts[0] == "files" && pinHash(parts[2]) && parts[1] == parts[2][:2]:
		h := parts[2]
		return "files/" + h[:2] + "/" + h, h, true
	}
	return "", "", false
}

func (p *migrationPlan) collectSelfHealZips() []string {
	if p.data == "" || !plainPath(p.data) {
		return nil
	}
	scope := p.Scope.normalized()
	seen := map[string]bool{}
	var out []string
	addZip := func(file string) {
		file = filepath.Clean(file)
		key := strings.ToLower(file)
		if seen[key] || !strings.EqualFold(filepath.Ext(file), ".zip") || !plainPath(file) || !isRegular(file) {
			return
		}
		seen[key] = true
		out = append(out, file)
	}
	walkZips := func(root string) {
		if !plainPath(root) {
			return
		}
		_ = walkLibrary(root, func(file string, e fs.DirEntry, walkErr error) error {
			if walkErr != nil {
				if file != root && e != nil && e.IsDir() {
					return filepath.SkipDir
				}
				return nil
			}
			if !e.IsDir() {
				addZip(file)
			}
			return nil
		})
	}
	if scope.Maps || scope.Rawmaps {
		walkZips(filepath.Join(p.data, "rawmaps", "Updated saves"))
	}
	if scope.Rawmaps {
		walkZips(filepath.Join(p.data, "rawmaps"))
		addZip(filepath.Join(p.data, "rawmap.zip"))
		if entries, err := os.ReadDir(p.data); err == nil {
			for _, e := range entries {
				low := strings.ToLower(e.Name())
				if !e.IsDir() && strings.HasPrefix(low, "rawmap (updated ") && strings.HasSuffix(low, ").zip") {
					addZip(filepath.Join(p.data, e.Name()))
				}
			}
		}
		for _, dir := range p.RawmapDirs {
			if entries, err := os.ReadDir(dir); err == nil {
				for _, e := range entries {
					if !e.IsDir() && strings.EqualFold(filepath.Ext(e.Name()), ".zip") {
						addZip(filepath.Join(dir, e.Name()))
					}
				}
			}
		}
	}
	if scope.Maps {
		walkZips(filepath.Join(p.data, "maps"))
	}
	if scope.Prefabs {
		walkZips(filepath.Join(p.data, "prefabs"))
	}
	slices.Sort(out)
	return out
}

// Step A: restore wiped cache/content/units/<uhash>.json and cache/content/files/<aa>/<fhash>
// entries from companion .zip archives in rawmaps/Updated saves/ and migrated map/rawmap .zip pairs.
func (p *migrationPlan) restoreCacheFromArchives(pins *earlierPins) error {
	if p.data == "" || p.work == "" || p.Export != "" {
		return nil
	}
	cacheRoot := filepath.Join(p.data, "cache", "content")
	if !plainPath(cacheRoot) {
		return nil
	}
	stageRoot := p.work
	if pins != nil && pins.output != "" && plainPath(pins.output) {
		stageRoot = pins.output
	}
	for _, zipPath := range p.collectSelfHealZips() {
		z, err := zip.OpenReader(zipPath)
		if err != nil {
			continue
		}
		for _, entry := range z.File {
			if entry.FileInfo().IsDir() || !entry.Mode().IsRegular() {
				continue
			}
			rel, wantHash, ok := archiveContentRelAndHash(entry.Name)
			if !ok {
				continue
			}
			dst := filepath.Join(cacheRoot, filepath.FromSlash(rel))
			if !plainPath(dst) {
				continue
			}
			if have, herr := p.effectiveFileHash(dst); herr == nil && have == wantHash {
				continue
			}
			staged := filepath.Join(stageRoot, "cache", "content", filepath.FromSlash(rel))
			r, oerr := entry.Open()
			if oerr != nil {
				continue
			}
			if cerr := copyPinFile(r, staged, wantHash, -1); cerr != nil {
				continue
			}
			if perr := p.stageOrUpdateFile(dst, staged, "Mods", true); perr != nil {
				continue
			}
		}
		_ = z.Close()
	}
	return nil
}

func (p *migrationPlan) readCachedUnitManifest(uhash string, pins *earlierPins) ([]byte, bool) {
	if !pinHash(uhash) {
		return nil, false
	}
	if pins != nil {
		if raw, ok := pins.locateUnitManifest(uhash); ok {
			return raw, true
		}
	}
	for _, sub := range []string{
		filepath.Join(p.data, "cache", "content", "units", uhash+".json"),
		filepath.Join(p.data, "mods", ".content", "units", uhash+".json"),
	} {
		raw, err := p.effectiveBytes(sub)
		if err == nil && fmt.Sprintf("%x", sha256.Sum256(raw)) == uhash {
			return raw, true
		}
	}
	return nil, false
}

func (p *migrationPlan) hasCachedBlob(fhash string, pins *earlierPins) bool {
	if !pinHash(fhash) {
		return false
	}
	rel := filepath.Join("files", fhash[:2], fhash)
	if pins != nil {
		if f := pins.content["files/"+fhash]; f != "" && plainPath(f) && isRegular(f) {
			if h, err := fileSHA256(f); err == nil && h == fhash {
				return true
			}
		}
		if pins.output != "" {
			cand := filepath.Join(pins.output, "cache", "content", rel)
			if plainPath(cand) && isRegular(cand) {
				if h, err := fileSHA256(cand); err == nil && h == fhash {
					return true
				}
			}
		}
	}
	for _, cand := range []string{
		filepath.Join(p.data, "cache", "content", rel),
		filepath.Join(p.data, "mods", ".content", rel),
	} {
		if h, err := p.effectiveFileHash(cand); err == nil && h == fhash {
			return true
		}
	}
	return false
}

func (p *migrationPlan) hasCachedUnitAndBlobs(uhash string, pins *earlierPins) bool {
	raw, ok := p.readCachedUnitManifest(uhash, pins)
	if !ok {
		return false
	}
	var unit struct {
		Files []earlierBlob `json:"files"`
	}
	if json.Unmarshal(raw, &unit) != nil {
		return false
	}
	for _, blob := range unit.Files {
		if !p.hasCachedBlob(blob.SHA256, pins) {
			return false
		}
	}
	return true
}

func (p *migrationPlan) mapReferencesAllCachedUnits(body []byte, pins *earlierPins) bool {
	rows, err := currentRows(body)
	if err != nil {
		return false
	}
	for _, row := range rows {
		units, err := rowUnits(row)
		if err != nil {
			return false
		}
		for _, uhash := range units {
			if !p.hasCachedUnitAndBlobs(uhash, pins) {
				return false
			}
		}
	}
	return true
}

func mapBodyMentionsModSalt(mapWithoutCarrier []byte, salt string) bool {
	if salt == "" {
		return false
	}
	needle := []byte("mods/" + strings.ToLower(salt) + "/")
	return bytes.Contains(bytes.ToLower(mapWithoutCarrier), needle)
}

func (p *migrationPlan) isSpuriousMigratedModRow(mapWithoutCarrier []byte, row earlierObject, pins *earlierPins) bool {
	if row == nil {
		return false
	}
	salt := pinString(row, "mod")
	if !modSalt.MatchString(salt) || string(row["local"]) == "true" {
		return false
	}
	if string(row["map"]) == "true" || row["rules"] != nil || row["modules"] != nil || row["choices"] != nil {
		return false
	}
	if row["roots"] != nil {
		var roots []string
		if json.Unmarshal(row["roots"], &roots) != nil || len(roots) > 0 {
			return false
		}
	}
	if mapBodyMentionsModSalt(mapWithoutCarrier, salt) {
		return false
	}
	if row["unavailable"] != nil {
		var unavail []string
		if json.Unmarshal(row["unavailable"], &unavail) != nil {
			return false
		}
		for _, u := range unavail {
			low := strings.ToLower(strings.TrimSpace(u))
			if low == "" || low == "*" || isRuleRoot(low) || isModNamespacePath(low) || isCustomModObjectName(salt, "", low) {
				return false
			}
		}
	}
	units, err := rowUnits(row)
	if err != nil {
		return false
	}
	for root, uhash := range units {
		if root != supportRoot && root != mapRoot {
			return false
		}
		raw, ok := p.readCachedUnitManifest(uhash, pins)
		if !ok {
			return false
		}
		var u struct {
			Files []json.RawMessage `json:"files"`
			Game  []json.RawMessage `json:"game"`
			Mod   map[string]any    `json:"mod"`
		}
		if json.Unmarshal(raw, &u) != nil || len(u.Files) > 0 {
			return false
		}
		// A unit with no file still gives the map the strings its own text names (a subtitle, an objective).
		if tables, _ := u.Mod["strings"].(map[string]any); len(tables) > 0 {
			keys := map[string]bool{}
			for key := range catalogWords(tables) {
				keys[key] = true
			}
			if documentNamesString(mapWithoutCarrier, keys) {
				return false
			}
		}
		if root == mapRoot && len(u.Game) == 0 && len(u.Mod) > 0 {
			return false
		}
	}
	return true
}

func (p *migrationPlan) cleanSpuriousRowsInMapBytes(raw []byte, pins *earlierPins) ([]byte, bool, error) {
	if !bytes.Contains(raw, []byte(`"snapmap-plus"`)) {
		return raw, false, nil
	}
	trimmed := bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf})
	var root earlierObject
	if json.Unmarshal(earlierJSONText(trimmed), &root) != nil || root == nil {
		return raw, false, nil
	}
	if isPrefabRoot(root) || !isSnapMapDocument(raw, "Maps") {
		return raw, false, nil
	}
	rawBlock, err := earlierMemberValue(raw, carrierKey)
	if err != nil || rawBlock == nil {
		return raw, false, nil
	}
	var block earlierObject
	if json.Unmarshal(rawBlock, &block) != nil || block == nil {
		return raw, false, nil
	}
	var format int
	if json.Unmarshal(block["format"], &format) != nil || format != carrierFormat {
		return raw, false, nil
	}
	if block["mods"] == nil {
		return raw, false, nil
	}
	var rawRows []json.RawMessage
	if json.Unmarshal(block["mods"], &rawRows) != nil || len(rawRows) == 0 {
		return raw, false, nil
	}
	withoutCarrier, err := earlierDeleteMember(raw, carrierKey)
	if err != nil {
		withoutCarrier = raw
	}
	kept := make([]json.RawMessage, 0, len(rawRows))
	removed := false
	for _, r := range rawRows {
		var row earlierObject
		if json.Unmarshal(r, &row) != nil || row == nil {
			kept = append(kept, r)
			continue
		}
		if p.isSpuriousMigratedModRow(withoutCarrier, row, pins) {
			removed = true
			continue
		}
		kept = append(kept, orderedRowJSON(row))
	}
	if !removed {
		return raw, false, nil
	}
	block["mods"] = pinJSON(kept)
	var out []byte
	if len(kept) == 0 && !carrierBlockNonEmpty(block) && block["description"] == nil {
		out, err = earlierDeleteMember(raw, carrierKey)
	} else {
		out, err = earlierSetMember(raw, carrierKey, pinJSON(block))
	}
	if err != nil {
		return raw, false, err
	}
	return out, !bytes.Equal(out, raw), nil
}

func zipCarriesDocumentHash(zipPath, leafName, wantSHA string) bool {
	if !plainPath(zipPath) || !isRegular(zipPath) {
		return false
	}
	z, err := zip.OpenReader(zipPath)
	if err != nil {
		return false
	}
	defer z.Close()
	for _, f := range z.File {
		if f.FileInfo().IsDir() || !f.Mode().IsRegular() {
			continue
		}
		if strings.EqualFold(path.Base(f.Name), leafName) && !strings.Contains(f.Name, "/") {
			r, err := f.Open()
			if err != nil {
				return false
			}
			h := sha256.New()
			_, cerr := io.Copy(h, r)
			_ = r.Close()
			if cerr == nil && hex.EncodeToString(h.Sum(nil)) == wantSHA {
				return true
			}
		}
	}
	return false
}

func (p *migrationPlan) syncCompanionZipAfterClean(mapPath, oldMapSHA string, newBody []byte, pins *earlierPins) (string, string, bool) {
	if pins == nil {
		return "", "", false
	}
	dir := filepath.Dir(mapPath)
	leaf := filepath.Base(mapPath)
	entries, err := os.ReadDir(dir)
	if err != nil {
		return "", "", false
	}
	stem := strings.TrimSuffix(leaf, filepath.Ext(leaf))
	var matchedZip string
	for _, e := range entries {
		if e.IsDir() || !strings.HasSuffix(strings.ToLower(e.Name()), ".zip") {
			continue
		}
		name := e.Name()
		isCand := strings.EqualFold(name, stem+".zip") ||
			(strings.HasPrefix(strings.ToLower(name), strings.ToLower(stem+" (updated ")) && strings.HasSuffix(strings.ToLower(name), ").zip"))
		if !isCand {
			continue
		}
		cand := filepath.Join(dir, name)
		if zipCarriesDocumentHash(cand, leaf, oldMapSHA) {
			matchedZip = cand
			break
		}
	}
	if matchedZip == "" {
		return "", "", false
	}
	rows, err := currentRows(newBody)
	if err != nil {
		return "", "", false
	}
	unitFiles, err := pins.unitFiles(rows)
	if err != nil {
		return "", "", false
	}
	if len(unitFiles) == 0 {
		if err := p.stageRemoveFile(matchedZip, "Maps"); err != nil {
			return "", "", false
		}
		return "", "", true
	}
	tmp, err := os.CreateTemp(p.work, "selfheal-share-*.zip")
	if err != nil {
		return "", "", false
	}
	defer os.Remove(tmp.Name())
	werr := writeUnitArchive(tmp, leaf, newBody, unitFiles)
	if err := errors.Join(werr, tmp.Close()); err != nil {
		return "", "", false
	}
	newZipSHA, err := fileSHA256(tmp.Name())
	if err != nil {
		return "", "", false
	}
	if err := p.stageOrUpdateFile(matchedZip, tmp.Name(), "Maps", true); err != nil {
		return "", "", false
	}
	return filepath.Base(matchedZip), newZipSHA, true
}

func (p *migrationPlan) syncRedirectsAndSaveRecords(updatedHashes map[string][2]string, updatedZips map[string][2]string) {
	if len(updatedHashes) == 0 {
		return
	}
	for _, localRoot := range []string{
		filepath.Join(p.data, "rawmaps", "Updated saves", ".local"),
		filepath.Join(p.data, "maps", ".local"),
	} {
		if !plainPath(localRoot) {
			continue
		}
		_ = walkLibrary(localRoot, func(file string, e fs.DirEntry, walkErr error) error {
			if walkErr != nil || e.IsDir() || !strings.EqualFold(filepath.Ext(file), ".json") || !plainPath(file) {
				return nil
			}
			raw, err := p.effectiveBytes(file)
			if err != nil {
				return nil
			}
			var rec vanillaSlot
			if json.Unmarshal(raw, &rec) != nil || rec.Format != 1 || !pinHash(rec.Source) || !pinHash(rec.SHA256) || rec.Map == "" {
				return nil
			}
			pair, ok := updatedHashes[strings.ToLower(rec.Map)]
			if !ok || rec.SHA256 != pair[0] {
				return nil
			}
			rec.SHA256 = pair[1]
			_ = p.stageOrUpdateBytes(file, pinJSON(rec), "Maps")
			return nil
		})
	}
	savesDir := filepath.Join(p.data, "cache", "migrated-saves")
	if !plainPath(savesDir) {
		return
	}
	entries, err := os.ReadDir(savesDir)
	if err != nil {
		return
	}
	for _, e := range entries {
		if e.IsDir() || !strings.EqualFold(filepath.Ext(e.Name()), ".json") {
			continue
		}
		file := filepath.Join(savesDir, e.Name())
		if !plainPath(file) {
			continue
		}
		raw, err := p.effectiveBytes(file)
		if err != nil {
			continue
		}
		var rec migratedNative
		if json.Unmarshal(raw, &rec) != nil || !pinHash(rec.Source) || !pinHash(rec.MapSHA) || rec.Map == "" {
			continue
		}
		key := strings.ToLower(rec.Map)
		pair, ok := updatedHashes[key]
		if !ok || rec.MapSHA != pair[0] {
			continue
		}
		rec.MapSHA = pair[1]
		if zpair, zok := updatedZips[key]; zok {
			rec.Archive = zpair[0]
			rec.ArchiveSHA = zpair[1]
		}
		_ = p.stageOrUpdateBytes(file, pinJSON(rec), "Maps")
	}
}

// Step B: clean spurious 0-custom-object stock-surface-only rows from already-migrated
// format-3 map carriers and keep companion .zip archives, .local redirects, and migrated-saves records in sync.
func (p *migrationPlan) cleanSpuriousMigratedMaps(pins *earlierPins) error {
	if p.data == "" || p.work == "" || p.Export != "" {
		return nil
	}
	scope := p.Scope.normalized()
	if !scope.Maps && !scope.Rawmaps {
		return nil
	}
	seen := map[string]bool{}
	var candidates []string
	addJSON := func(file string) {
		file = filepath.Clean(file)
		key := strings.ToLower(file)
		if seen[key] || !strings.EqualFold(filepath.Ext(file), ".json") || strings.HasSuffix(key, ".meta.json") {
			return
		}
		if !plainPath(file) {
			return
		}
		seen[key] = true
		candidates = append(candidates, file)
	}
	walkJSONs := func(root string) {
		if !plainPath(root) {
			return
		}
		_ = walkLibrary(root, func(file string, e fs.DirEntry, walkErr error) error {
			if walkErr != nil {
				if file != root && e != nil && e.IsDir() {
					return filepath.SkipDir
				}
				return nil
			}
			if !e.IsDir() {
				addJSON(file)
			}
			return nil
		})
	}
	walkJSONs(filepath.Join(p.data, "rawmaps", "Updated saves"))
	walkJSONs(filepath.Join(p.data, "maps", ".local"))
	if scope.Rawmaps {
		walkJSONs(filepath.Join(p.data, "rawmaps"))
		// Includes newly staged defaults that are not on disk until commit.
		for _, c := range p.Changes {
			if c.After != "" && under(filepath.Join(p.data, "rawmaps"), c.Path) {
				addJSON(c.Path)
			}
		}
	}
	if scope.Maps {
		walkJSONs(filepath.Join(p.data, "maps"))
	}
	slices.Sort(candidates)

	updatedSaveDir := filepath.Clean(filepath.Join(p.data, "rawmaps", "Updated saves"))
	updatedHashes := map[string][2]string{}
	updatedZips := map[string][2]string{}

	for _, file := range candidates {
		raw, err := p.effectiveBytes(file)
		if err != nil {
			continue
		}
		cleaned, changed, err := p.cleanSpuriousRowsInMapBytes(raw, pins)
		if err != nil || !changed {
			continue
		}
		oldSHA := fmt.Sprintf("%x", sha256.Sum256(raw))
		newSHA := fmt.Sprintf("%x", sha256.Sum256(cleaned))
		_, alreadyStaged := p.destinations[strings.ToLower(file)]
		if err := p.stageOrUpdateBytes(file, cleaned, "Maps"); err != nil {
			continue
		}
		if !alreadyStaged {
			p.countDocument("Maps")
		}
		zipName, zipSHA, zipUpdated := p.syncCompanionZipAfterClean(file, oldSHA, cleaned, pins)
		if samePath(filepath.Dir(file), updatedSaveDir) {
			key := strings.ToLower(filepath.Base(file))
			updatedHashes[key] = [2]string{oldSHA, newSHA}
			if zipUpdated {
				updatedZips[key] = [2]string{zipName, zipSHA}
			}
		}
	}
	p.syncRedirectsAndSaveRecords(updatedHashes, updatedZips)
	return nil
}
