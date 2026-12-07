package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
)

// The original snapshot remains an input until every recognized map and prefab has been inspected.
func (p *migrationPlan) retireBuildHistory() error {
	_ = p.retireRecovery()
	for _, home := range p.legacyHomes() {
		dirs := []string{filepath.Join(home, "mods", ".builds")}
		if samePath(home, p.data) {
			dirs = append(dirs, filepath.Join(home, "cache", "legacy-builds"))
		}
		for _, dir := range dirs {
			if !plainPath(dir) {
				continue
			}
			entries, err := os.ReadDir(dir)
			if errors.Is(err, fs.ErrNotExist) {
				continue
			}
			if err != nil {
				ui.Warn("Could not read earlier mod builds in %s: %v.", dir, err)
				continue
			}
			for _, child := range entries {
				folder := filepath.Join(dir, child.Name())
				if !child.IsDir() || !plainPath(folder) || p.needed[folder] || p.held[folder] {
					continue
				}
				cp := p.checkpoint()
				if _, err = p.retireSnapshotEntry(folder, filepath.Base(dir) == "legacy-builds", false); err != nil {
					p.rollback(cp)
					ui.Warn("Kept earlier mod build %s: %v.", folder, err)
					continue
				}
			}
			p.empty(dir)
		}
	}
	_ = p.retireMapMods()
	return nil
}

func (p *migrationPlan) retireMapMods() error {
	for _, home := range p.legacyHomes() {
		mapsDir := filepath.Join(home, "mods", "maps")
		if !plainPath(mapsDir) {
			continue
		}
		if _, err := os.Lstat(mapsDir); errors.Is(err, fs.ErrNotExist) {
			continue
		} else if err != nil {
			ui.Warn("Could not inspect %s: %v.", mapsDir, err)
			continue
		}
		err := walkLibrary(mapsDir, func(dir string, e fs.DirEntry, _ error) error {
			if !e.IsDir() || dir == mapsDir {
				return nil
			}
			if p.needed[dir] || p.held[dir] {
				return filepath.SkipDir
			}
			hasDesc := isRegular(filepath.Join(dir, "mod.json")) ||
				isRegular(filepath.Join(dir, "bundle.canonical.json")) ||
				isRegular(filepath.Join(dir, "bundle.json"))
			if !hasDesc {
				p.empty(dir)
				return nil
			}
			cp := p.checkpoint()
			retired, err := p.retireSnapshotEntry(dir, false, true)
			if err != nil {
				p.rollback(cp)
				ui.Warn("Kept map mod folder %s: %v.", dir, err)
				return filepath.SkipDir
			}
			if !retired {
				p.Deferred = append(p.Deferred, fmt.Sprintf("%s: unverified map mod folder in mods\\maps; kept the folder", dir))
			}
			return filepath.SkipDir
		})
		if err != nil {
			ui.Warn("Could not finish checking %s: %v.", mapsDir, err)
			continue
		}
		p.empty(mapsDir)
	}
	return nil
}

func (p *migrationPlan) retireSnapshot(folder string, cached bool) error {
	_, err := p.retireSnapshotEntry(folder, cached, false)
	return err
}

func (p *migrationPlan) retireSnapshotEntry(folder string, cached, mapCarried bool) (bool, error) {
	metadata := map[string]string{}
	for _, rel := range []string{"mod.json", ".build/manifest.json", "bundle.json", "bundle.canonical.json"} {
		path := filepath.Join(folder, filepath.FromSlash(rel))
		if !plainPath(path) {
			return false, nil
		}
		if earlierPathExists(path) && !isRegular(path) {
			return false, nil
		}
		hash, err := migrationFileHash(path)
		if err != nil {
			return false, err
		}
		metadata[rel] = hash
	}
	b, err := p.pins.inspect(folder, false)
	if err != nil {
		return false, nil
	}
	leaf := filepath.Base(folder)
	recordOnly := cached && strings.EqualFold(leaf, b.hash)
	if !mapCarried && !recordOnly && !strings.EqualFold(leaf, b.id+"@"+b.hash[:16]) {
		return false, nil
	}
	if b.inline {
		if err = p.pins.verifyInline(b, p.work); err != nil {
			return false, nil
		}
	}
	expected := map[string]string{}
	if b.inline {
		expected["mod.json"] = ""
		if isRegular(filepath.Join(folder, ".build", "manifest.json")) {
			var doc earlierObject
			var header struct{ Build string }
			if err = json.Unmarshal(b.descriptor, &doc); err == nil {
				err = json.Unmarshal(doc["snapmap-plus"], &header)
			}
			if err != nil {
				return false, err
			}
			if header.Build == "" {
				expected[".build/manifest.json"] = ""
			}
		}
	} else if b.originalFile != "" {
		expected[b.originalFile] = ""
	} else {
		expected["bundle.canonical.json"] = ""
		if isRegular(filepath.Join(folder, "bundle.json")) {
			expected["bundle.json"] = ""
		}
	}
	for _, file := range b.files {
		want := file.hash()
		if file.Stock != nil {
			want = file.Stock.SHA256
		}
		path := filepath.Join(folder, filepath.FromSlash(file.Path))
		if !plainPath(path) {
			return false, nil
		}
		actual, err := migrationFileHash(path)
		if err != nil {
			return false, err
		}
		if actual == "" && (file.Stock != nil || recordOnly) {
			continue
		}
		if actual != want {
			p.Deferred = append(p.Deferred, fmt.Sprintf("%s: historical build file %s is missing or edited; kept the folder", folder, file.Path))
			return true, nil
		}
		expected[file.Path] = want
	}
	for rel, hash := range expected {
		if hash == "" {
			hash = metadata[rel]
			if hash == "" {
				return false, fmt.Errorf("historical descriptor changed: %s", folder)
			}
		}
		path := filepath.Join(folder, filepath.FromSlash(rel))
		if err = p.record(path, hash, "", "", "Mods"); err != nil {
			return false, err
		}
		for parent := filepath.Dir(path); under(folder, parent); parent = filepath.Dir(parent) {
			p.empty(parent)
		}
	}
	p.empty(folder)
	return true, nil
}

// Keep edited archives and any archive that a skipped map or prefab may still need.
func (p *migrationPlan) retireRecovery() error {
	dir := filepath.Join(p.data, "cache", "migration-units")
	if !plainPath(dir) {
		return nil
	}
	files, err := os.ReadDir(dir)
	if os.IsNotExist(err) {
		return nil
	}
	if err != nil {
		ui.Warn("Could not read migration recovery cache %s: %v.", dir, err)
		return nil
	}
	for _, entry := range files {
		name := entry.Name()
		file := filepath.Join(dir, name)
		if p.keepRecovery[file] || entry.IsDir() || !strings.HasSuffix(name, ".zip") || !plainPath(file) || !isRegular(file) {
			continue
		}
		key, hash, ok := strings.Cut(strings.TrimSuffix(name, ".zip"), "-")
		if !ok || !pinHash(key) || !pinHash(hash) {
			continue
		}
		cp := p.checkpoint()
		if !p.usedRecovery[file] {
			if len(p.Deferred) > 0 || len(p.Skipped) > 0 {
				continue
			}
			actual, err := migrationFileHash(file)
			if err != nil {
				ui.Warn("Kept migration recovery archive %s: %v.", file, err)
				continue
			}
			if actual != hash {
				continue
			}
			tmp, err := os.MkdirTemp(p.work, "unused-retry-*")
			if err != nil {
				ui.Warn("Kept migration recovery archive %s: %v.", file, err)
				continue
			}
			inspect := newEarlierPins(p.data, p.pins.doom, nil)
			inspect.output = tmp
			var names earlierGlobalNames
			_, verified := inspect.readRetry(file, key, &names)
			if err = os.RemoveAll(tmp); err != nil {
				ui.Warn("Could not remove temporary directory %s: %v.", tmp, err)
			}
			if verified != nil {
				continue
			}
		}
		if err = p.record(file, hash, "", "", "Mods"); err != nil {
			p.rollback(cp)
			ui.Warn("Kept migration recovery archive %s: %v.", file, err)
			continue
		}
	}
	p.empty(dir)
	return nil
}
