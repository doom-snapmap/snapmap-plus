package main

import (
	"bufio"
	"bytes"
	"compress/zlib"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"math"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

// Read the local slots in each native account. Service caches may contain someone else's map or an old revision.
func (p *migrationPlan) nativeFrom(saveRoot string, pins *earlierPins) error {
	if !p.selfHealed && p.work != "" && p.Export == "" {
		p.selfHealed = true
		_ = p.restoreCacheFromArchives(pins)
		_ = p.cleanSpuriousMigratedMaps(pins)
	}
	if saveRoot == "" || !plainPath(saveRoot) {
		reason := fmt.Errorf("could not locate the native save folder")
		if saveRoot != "" {
			reason = fmt.Errorf("linked native save folder %s", saveRoot)
		}
		p.skipItem("DOOM save slots", saveRoot, reason)
		return nil
	}
	profiles, err := os.ReadDir(saveRoot)
	if errors.Is(err, fs.ErrNotExist) {
		return nil
	}
	if err != nil {
		p.skipItem("DOOM save slots", saveRoot, err)
		return nil
	}
	for _, profile := range profiles {
		dir := filepath.Join(saveRoot, profile.Name())
		if _, err := strconv.ParseUint(profile.Name(), 10, 64); err != nil || !profile.IsDir() || !plainPath(dir) {
			continue
		}
		slots, err := os.ReadDir(dir)
		if err != nil {
			p.skipItem("DOOM profile "+profile.Name(), dir, err)
			continue
		}
		for _, slot := range slots {
			name := slot.Name()
			if !slot.IsDir() || len(name) != 28 || !strings.EqualFold(name[:8], "SNAPMAPS") {
				continue
			}
			id := name[8:]
			if _, err := hex.DecodeString(id); err != nil {
				continue
			}
			slotDir := filepath.Join(dir, name)
			if !plainPath(slotDir) {
				continue
			}
			cp := p.checkpoint()
			title, err := nativeSlotTitle(slotDir, id)
			item := p.describeItem("Map", title, slotDir)
			if err == nil && title != "" {
				p.progress.detail(title)
				err = p.convertNativeSave(&item, pins)
			}
			if err != nil {
				if pins != nil && pins.keepMissing != nil && p.keepMissingItem(item, err) {
					continue
				}
				p.rollback(cp)
				label := title
				if label == "" {
					label = name
				}
				p.skipKind("Map", label, slotDir, err)
			} else if title != "" {
				p.markItem(item, cp.changes)
			}
		}
	}
	return nil
}

func (p *migrationPlan) convertNativeSave(item *migrationItem, pins *earlierPins) error {
	slot, title := item.Path, item.Name
	path := filepath.Join(slot, "map.decl")
	if !plainPath(path) {
		p.unchangedItem("Map", title, slot, "Linked save file left in place.")
		return nil
	}
	stat, err := os.Stat(path)
	if errors.Is(err, fs.ErrNotExist) {
		p.unchangedItem("Map", title, slot, "No map.decl in this slot.")
		return nil
	}
	if err != nil {
		return err
	}
	if !stat.Mode().IsRegular() {
		return fmt.Errorf("map.decl is not a regular file")
	}
	f, err := os.Open(path)
	if err != nil {
		return err
	}
	defer f.Close()
	source := bufio.NewReader(f)
	if _, err = source.Discard(4); err != nil {
		return err
	}
	z, err := zlib.NewReader(source)
	if err != nil {
		return err
	}
	defer z.Close()
	var scan nativeMapMarker
	if pins != nil && pins.placements != nil && len(pins.placements.byName)+len(pins.placements.byString) > 0 {
		scan.placed = pins.placements
	}
	size, err := io.Copy(&scan, io.LimitReader(z, math.MaxInt32+1))
	if err != nil {
		return err
	}
	if size > math.MaxInt32 {
		return fmt.Errorf("map exceeds the rawmap reader's size limit")
	}
	if _, err = source.Peek(1); err != io.EOF {
		return fmt.Errorf("unexpected data after map.decl's zlib stream")
	}
	if !scan.found {
		p.unchangedItem("Map", title, slot, "No migration needed.")
		return nil
	}
	if _, err = f.Seek(4, io.SeekStart); err != nil {
		return err
	}
	source.Reset(f)
	if err = z.(zlib.Resetter).Reset(source, nil); err != nil {
		return err
	}
	original, err := io.ReadAll(io.LimitReader(z, size+1))
	if err != nil {
		return err
	}
	if int64(len(original)) != size {
		return fmt.Errorf("map changed during conversion")
	}
	if !hasHistoricalEvidence(original, nil, pins) {
		p.unchangedItem("Map", title, slot, "No migration needed.")
		return nil
	}
	digest := fmt.Sprintf("%x", sha256.Sum256(original))
	knownLocal, err := p.knownVanillaSlot(slot, digest)
	if err != nil {
		return err
	}
	if knownLocal {
		if _, ok := p.knownNativeCopyRecord(slot, digest); ok || !p.hasNativeCopyRecord(slot, digest) {
			p.unchangedItem("Map", title, slot, "An updated copy already exists.")
			return nil
		}
	}
	if rec, ok := p.knownNativeCopyRecord(slot, digest); ok {
		// Backfill the .local My Maps redirect for modded saves migrated by earlier beta builds.
		if !knownLocal {
			if err := p.writeLocalSlotRecord(slot, digest, rec.Map, rec.MapSHA); err != nil {
				return err
			}
			p.countDocument("Maps")
			return nil
		}
		p.unchangedItem("Map", title, slot, "An updated copy already exists.")
		return nil
	}
	result, err := pins.migrateDocument(original, nil, "Maps")
	if err == nil && !result.changed {
		p.unchangedItem("Map", title, slot, "No migration needed.")
	}
	if err != nil || !result.changed {
		return err
	}
	item.VanillaReason = result.vanillaReason
	return p.nativeCopy(slot, digest, title, result)
}

type vanillaSlot struct {
	Format int    `json:"format"`
	Source string `json:"source"`
	Map    string `json:"map"`
	SHA256 string `json:"sha256"`
}

// The native reader selects this map only for the same local account, slot and source bytes.
func (p *migrationPlan) vanillaSlotFile(slot, source string) (string, error) {
	name := strings.ToLower(filepath.Base(slot))
	account := filepath.Base(filepath.Dir(slot))
	if _, err := strconv.ParseUint(account, 10, 64); err != nil || !filepath.IsAbs(slot) || !pinHash(source) ||
		len(name) != 28 || !strings.HasPrefix(name, "snapmaps") {
		return "", fmt.Errorf("invalid local map slot")
	}
	if _, err := hex.DecodeString(name[8:]); err != nil {
		return "", fmt.Errorf("invalid local map ID")
	}
	return filepath.Join(p.data, "rawmaps", "Updated saves", ".local", account, name[8:], source+".json"), nil
}

func (p *migrationPlan) writeLocalSlotRecord(slot, source, mapName, mapSHA string) error {
	record, err := p.vanillaSlotFile(slot, source)
	if err != nil {
		return err
	}
	body := pinJSON(vanillaSlot{Format: 1, Source: source, Map: mapName, SHA256: mapSHA})
	return p.stageOrUpdateBytes(record, body, "Maps")
}

func (p *migrationPlan) knownVanillaSlot(slot, source string) (bool, error) {
	file, err := p.vanillaSlotFile(slot, source)
	if err != nil {
		return false, err
	}
	if !plainPath(file) {
		ui.Warn("Ignoring linked migrated map record %s.", file)
		return false, nil
	}
	raw, err := p.effectiveBytes(file)
	if errors.Is(err, fs.ErrNotExist) {
		return false, nil
	}
	if err != nil {
		ui.Warn("Ignoring unreadable migrated map record %s: %v.", file, err)
		return false, nil
	}
	var record vanillaSlot
	if json.Unmarshal(raw, &record) != nil || !bytes.Equal(raw, pinJSON(record)) || record.Format != 1 ||
		record.Source != source || record.SHA256 == source || !pinHash(record.SHA256) ||
		!pinRelative(record.Map) || filepath.Base(record.Map) != record.Map || !strings.EqualFold(filepath.Ext(record.Map), ".json") {
		return false, nil
	}
	target := filepath.Join(p.data, "rawmaps", "Updated saves", record.Map)
	hash, err := p.effectiveFileHash(target)
	if err != nil {
		ui.Warn("Ignoring unreadable migrated map %s: %v.", target, err)
		return false, nil
	}
	if hash != record.SHA256 {
		return false, nil
	}
	mapBody, err := p.effectiveBytes(target)
	if err != nil {
		return false, nil
	}
	return p.mapReferencesAllCachedUnits(mapBody, p.pins), nil
}

// Scan stock maps without allocating their uncompressed size.
type nativeMapMarker struct {
	placed *earlierPlacements
	tail   []byte
	found  bool
}

func (s *nativeMapMarker) Write(p []byte) (int, error) {
	const marker = "\"snapmap-plus\""
	if !s.found {
		width := len(marker) - 1
		if s.placed != nil {
			width = max(width, s.placed.width)
		}
		overlap := min(len(p), width)
		edge := append(s.tail, p[:overlap]...)
		for _, word := range []string{marker, `"smp`, `"smnav1.`} {
			if bytes.Contains(edge, []byte(word)) || bytes.Contains(p, []byte(word)) {
				s.found = true
				break
			}
		}
		if !s.found && s.placed != nil {
			s.found = s.placed.couldMention(p) || s.placed.couldMention(edge)
		}
		if len(p) >= width {
			s.tail = append(s.tail[:0], p[len(p)-width:]...)
		} else {
			s.tail = append(s.tail, p...)
			s.tail = s.tail[max(0, len(s.tail)-width):]
		}
	}
	return len(p), nil
}

// The metadata localId ties this directory to the native My Maps slot. Display names may repeat or be absent.
func nativeSlotTitle(slot, id string) (string, error) {
	path := filepath.Join(slot, "game.details")
	if !plainPath(path) || !isRegular(path) {
		return "", nil
	}
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer f.Close()
	r := bufio.NewReader(f)
	for {
		line, err := r.ReadString('\n')
		if value, ok := strings.CutPrefix(line, "metadata="); ok {
			var meta struct{ LocalID, Name string }
			if json.Unmarshal([]byte(value), &meta) != nil || !strings.EqualFold(meta.LocalID, id) {
				return "", nil
			}
			clean := strings.Map(func(r rune) rune {
				if r < 32 || strings.ContainsRune("<>:\"/\\|?*", r) {
					return '_'
				}
				return r
			}, meta.Name)
			name := []rune(strings.Trim(clean, " ."))
			name = name[:min(len(name), 80)]
			if len(name) > 0 && filepath.IsLocal(string(name)+".json") {
				return string(name), nil
			}
			return "Untitled map", nil
		}
		if errors.Is(err, io.EOF) {
			return "", nil
		}
		if err != nil {
			return "", err
		}
	}
}
