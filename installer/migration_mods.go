package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
)

func walkLibrary(root string, fn fs.WalkDirFunc) error {
	return visitLibrary(root, fn, func(path string, linked bool, err error) error {
		if !linked {
			if path == root {
				return err
			}
			ui.Warn("Skipped unreadable path %s: %v.", path, err)
		}
		return nil
	})
}

// Keep a broken entry or library from discarding work staged for its siblings.
func (p *migrationPlan) walkPlayerLibrary(root, kind string, fn fs.WalkDirFunc) error {
	return visitLibrary(root, fn, func(path string, linked bool, err error) error {
		if linked {
			p.unchangedItem(kind, filepath.Base(path), path, "Linked path left in place")
		} else {
			p.skipKind(kind, filepath.Base(path), path, err)
		}
		return nil
	})
}

func visitLibrary(root string, fn fs.WalkDirFunc, issue func(string, bool, error) error) error {
	return filepath.WalkDir(root, func(path string, e fs.DirEntry, err error) error {
		if path == root && errors.Is(err, fs.ErrNotExist) {
			return nil
		}
		linked := err == nil && !plainPath(path)
		if err == nil && !linked && path == root && !e.IsDir() {
			err = fmt.Errorf("expected a library folder at %s", path)
		}
		if err != nil || linked {
			if err := issue(path, linked, err); err != nil {
				return err
			}
			if e != nil && e.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		return fn(path, e, nil)
	})
}

func (p *migrationPlan) putBytes(path string, body []byte, stage string, replace bool) error {
	out, err := os.CreateTemp(p.work, "body-*")
	if err != nil {
		return err
	}
	defer os.Remove(out.Name())
	_, writeErr := out.Write(body)
	err = errors.Join(writeErr, out.Close())
	if err != nil {
		return err
	}
	return p.put(path, out.Name(), stage, replace)
}

func (p *migrationPlan) transferTree(source, dest, stage string, replace bool) error {
	return filepath.WalkDir(source, func(path string, e fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if !plainPath(path) {
			return fmt.Errorf("linked content at %s", path)
		}
		if e.IsDir() {
			return nil
		}
		rel, err := filepath.Rel(source, path)
		if err != nil {
			return err
		}
		return p.put(filepath.Join(dest, rel), path, stage, replace)
	})
}

// Verify the original record before translating the editable folder.
func (p *migrationPlan) originalBuild(src, work string, consumed map[string]bool, pruned prunedStock) (*earlierBundle, error) {
	var doc, block earlierObject
	for _, name := range []string{"mod.json", "bundle.json"} {
		if b, err := os.ReadFile(filepath.Join(src, name)); err == nil && json.Unmarshal(bytes.TrimPrefix(b, []byte{0xef, 0xbb, 0xbf}), &doc) == nil {
			json.Unmarshal(doc["snapmap-plus"], &block)
			break
		}
	}
	if !isRegular(filepath.Join(src, "bundle.canonical.json")) && !pinHash(pinString(block, "bundle")) && !pinHash(pinString(block, "build")) {
		return nil, nil
	}
	fallback := func(err error) (*earlierBundle, error) {
		if len(pruned.paths) == 0 {
			ui.Warn("Build verification failed for %s (%v); translating from editable files on disk.", src, err)
			return nil, nil
		}
		return nil, err
	}
	b, err := p.pins.inspect(src, false)
	if err != nil {
		return fallback(err)
	}
	if !b.assets {
		return nil, nil
	}
	if b.inline {
		if err = p.pins.verifyInline(b, work); err != nil {
			return fallback(err)
		}
	} else {
		var old struct{ Extra earlierObject }
		json.Unmarshal(b.descriptor, &old)
		if old.Extra["legacy"] != nil {
			if err = p.pins.ready(); err != nil {
				return fallback(err)
			}
			b.added, err = p.pins.globalNames(b, work)
			if err != nil {
				return fallback(err)
			}
		}
		for _, name := range []string{"bundle.canonical.json", "bundle.json"} {
			consumed[filepath.Join(src, name)] = true
		}
	}
	return b, nil
}

func (p *migrationPlan) convertMod(src, dst string, pruned prunedStock) error {
	if p.held[src] {
		return nil
	}
	if !samePath(src, dst) && earlierPathExists(dst) {
		return fmt.Errorf("an existing mod already uses %s", dst)
	}
	tmp, err := os.MkdirTemp(p.work, "author-*")
	if err != nil {
		return err
	}
	defer os.RemoveAll(tmp)
	sourceHash, err := earlierTreeHash(src)
	if err != nil {
		return err
	}
	target := filepath.Join(tmp, "converted")
	consumed := map[string]bool{}
	bundle, err := p.originalBuild(src, tmp, consumed, pruned)
	if err != nil {
		return err
	}
	if bundle != nil && p.converting != nil {
		p.converting[src] = true
	}
	recovered, err := p.pins.prunedAuthorFiles(src, tmp, bundle, pruned)
	if err != nil {
		return err
	}
	if _, err = p.translateLocalAuthor(src, target, dst, bundle, consumed, recovered); err != nil {
		return err
	}
	if err = earlierExtraFiles(src, target, consumed); err != nil {
		return err
	}
	if err = stageEditorTiles(target); err != nil {
		return err
	}
	if err = p.transferTree(target, dst, "Mods", samePath(src, dst)); err != nil {
		return err
	}
	if h, e := earlierTreeHash(src); e != nil || h != sourceHash {
		return fmt.Errorf("the mod changed during preflight: %s", src)
	}
	return filepath.WalkDir(src, func(path string, e fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if !plainPath(path) {
			return fmt.Errorf("linked mod path %s", path)
		}
		rel, err := filepath.Rel(src, path)
		if err != nil {
			return err
		}
		if e.IsDir() {
			p.empty(path)
			return nil
		}
		if samePath(src, dst) && isRegular(filepath.Join(target, rel)) {
			return nil
		}
		return p.remove(path, "Mods")
	})
}

func (p *migrationPlan) splitAuthor(dir string) error {
	path := filepath.Join(dir, "mod.json")
	if !plainPath(path) {
		return fmt.Errorf("linked author manifest %s", path)
	}
	raw, err := os.ReadFile(path)
	if errors.Is(err, fs.ErrNotExist) {
		return nil
	}
	if err != nil {
		return err
	}
	start, block, identity := inlineModBuild(raw)
	if block == nil {
		return nil
	}
	side := filepath.Join(dir, ".build", "manifest.json")
	// A matching sidecar is an interrupted split. A different one can be another author's build.
	if err = p.putBytes(side, block, "Mods", false); err != nil {
		return err
	}
	out := append([]byte{}, raw[:start]...)
	out = append(out, identity...)
	out = append(out, raw[start+len(block):]...)
	return p.putBytes(path, out, "Mods", true)
}

// Some earlier installers kept an owned material's bytes under .unused because its
// path omitted decls/. Its old namespace must identify this editable mod.
func (p *migrationPlan) recoverUnusedMaterials(dir, salt string) (bool, error) {
	if !modSalt.MatchString(salt) {
		return false, nil
	}
	unused := filepath.Join(dir, earlierUnusedFolder)
	root := filepath.Join(unused, "generated", "material", "mods")
	changed := false
	err := walkLibrary(root, func(path string, entry fs.DirEntry, _ error) error {
		rel, err := filepath.Rel(root, path)
		if err != nil || rel == "." {
			return err
		}
		id, _, nested := strings.Cut(filepath.ToSlash(rel), "/")
		if !earlierID.MatchString(id) || earlierSalt(id) != salt {
			if entry.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		if !nested || !entry.Type().IsRegular() || !strings.EqualFold(filepath.Ext(path), ".decl") {
			return nil
		}
		author, err := earlierAuthorPath(id, "generated/material/mods/"+filepath.ToSlash(rel))
		if err != nil {
			return err
		}
		raw, err := os.ReadFile(path)
		if err != nil {
			return err
		}
		// No original provider inventory survives in this folder. Keep references to
		// its namespace exact rather than guessing a provider for an untyped name.
		names := earlierModNames{id: strings.ToLower(id), salt: salt}
		text := names.authorText(replaceEarlierNamespace(string(raw), id, salt))
		next, err := upgradeEarlierMaterial([]byte(text))
		if err != nil {
			ui.Warn("Kept earlier material %s: %v.", path, err)
			return nil
		}
		target := filepath.Join(dir, filepath.FromSlash(author))
		current, err := p.effectiveBytes(target)
		if err == nil {
			if !bytes.Equal(current, next) {
				ui.Warn("Kept existing material %s and differing earlier copy %s.", target, path)
			}
			return nil
		}
		if !errors.Is(err, fs.ErrNotExist) {
			return err
		}
		if err = p.putBytes(target, next, "Mods", false); err != nil {
			return err
		}
		// Bind removal to the exact source bytes translated above. The journal
		// checks them again before backup and application.
		if err = p.record(path, fmt.Sprintf("%x", sha256.Sum256(raw)), "", "", "Mods"); err != nil {
			return err
		}
		for parent := filepath.Dir(path); under(unused, parent); parent = filepath.Dir(parent) {
			p.empty(parent)
		}
		p.empty(unused)
		changed = true
		return nil
	})
	return changed, err
}

func (p *migrationPlan) authored(dir string, doc map[string]any) error {
	importedTiles := filepath.Join(dir, "editor", "imported-tiles.json")
	if err := editorTiles(dir, func(path string, data []byte) error {
		return p.putBytes(path, data, "Mods", samePath(path, importedTiles))
	}, func(path string) error {
		p.empty(filepath.Dir(path))
		return p.remove(path, "Mods")
	}); err != nil {
		return err
	}
	invalidated, err := p.cleanAuthorDescriptor(dir)
	if err != nil {
		return err
	}
	materialRoot := filepath.Join(dir, "materials")
	if err := walkLibrary(materialRoot, func(path string, e fs.DirEntry, _ error) error {
		if e.IsDir() || !strings.EqualFold(filepath.Ext(path), ".decl") {
			return nil
		}
		raw, err := os.ReadFile(path)
		if err != nil {
			ui.Warn("Could not read material %s: %v; leaving it untouched.", path, err)
			return nil
		}
		next, err := upgradeEarlierMaterial(raw)
		if err != nil {
			ui.Warn("Could not upgrade material %s: %v; leaving it untouched.", path, err)
			return nil
		}
		if !bytes.Equal(raw, next) {
			if !invalidated {
				if err := p.invalidateBuild(dir); err != nil {
					return err
				}
				invalidated = true
			}
			return p.putBytes(path, next, "Mods", true)
		}
		return nil
	}); err != nil {
		return err
	}
	block, _ := doc["snapmap-plus"].(map[string]any)
	if block["format"] == json.Number("2") {
		salt, _ := block["salt"].(string)
		recovered, err := p.recoverUnusedMaterials(dir, salt)
		if err != nil {
			return err
		}
		if recovered && !invalidated {
			if err := p.invalidateBuild(dir); err != nil {
				return err
			}
			invalidated = true
		}
	}
	if !invalidated && needsRule17Rebuild(dir) {
		if err := p.invalidateBuild(dir); err != nil {
			return err
		}
		invalidated = true
	}
	if !invalidated {
		return p.splitAuthor(dir)
	}
	return nil
}

func (p *migrationPlan) removeSidecarBuild(dir string) error {
	side := filepath.Join(dir, ".build", "manifest.json")
	if !plainPath(side) || !isRegular(side) {
		if earlierPathExists(side) {
			ui.Warn("Skipped non-regular generated manifest at %s.", side)
		}
		return nil
	}
	current, err := os.ReadFile(side)
	if errors.Is(err, fs.ErrNotExist) {
		return nil
	}
	if err != nil {
		ui.Warn("Could not read generated manifest at %s: %v; leaving it untouched.", side, err)
		return nil
	}
	trimmed := bytes.TrimPrefix(current, []byte{0xef, 0xbb, 0xbf})
	_, block, _ := inlineModBuild(append(append([]byte(`{"snapmap-plus":`), trimmed...), '}'))
	if block == nil {
		ui.Warn("Removing unrecognized generated manifest at %s so the mod can rebuild.", side)
	}
	return p.remove(side, "Mods")
}

func (p *migrationPlan) cleanAuthorDescriptor(dir string) (bool, error) {
	path := filepath.Join(dir, "mod.json")
	if !plainPath(path) {
		return false, fmt.Errorf("linked author manifest %s", path)
	}
	raw, err := os.ReadFile(path)
	if errors.Is(err, fs.ErrNotExist) {
		return false, nil
	}
	if err != nil {
		return false, err
	}
	var doc map[string]any
	r := json.NewDecoder(bytes.NewReader(bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf})))
	r.UseNumber()
	if err = r.Decode(&doc); err != nil || doc == nil {
		return false, nil
	}
	dirty := false
	for _, k := range earlierRetiredModKeys {
		if _, ok := doc[k]; ok {
			dirty = true
			break
		}
	}
	if !dirty {
		if hud, ok := doc["hud"].(map[string]any); ok {
			if _, has := hud["schema"]; has {
				dirty = true
			}
		}
	}
	if !dirty {
		if _, has := doc["clip_events"]; has {
			dirty = true
		}
	}
	if !dirty {
		return false, nil
	}
	id, _ := doc["id"].(string)
	var salt string
	var campaignCVars any
	if block, ok := doc["snapmap-plus"].(map[string]any); ok {
		if s, ok := block["salt"].(string); ok && modSalt.MatchString(s) {
			salt = s
		}
		campaignCVars = block["campaign_cvars"]
	}
	if salt == "" && earlierID.MatchString(id) {
		salt = earlierSalt(id)
	}
	for _, k := range earlierRetiredModKeys {
		delete(doc, k)
	}
	if hud, ok := doc["hud"].(map[string]any); ok {
		delete(hud, "schema")
	}
	if events, ok := doc["clip_events"]; ok {
		if _, conflict := doc["animation_events"]; conflict {
			ui.Warn("Mod %s defines both clip_events and animation_events; keeping animation_events and dropping clip_events.", dir)
		} else {
			doc["animation_events"] = events
		}
		delete(doc, "clip_events")
	}
	if salt != "" {
		identity := map[string]any{"format": 2, "salt": salt}
		if campaignCVars != nil {
			identity["campaign_cvars"] = campaignCVars
		}
		doc["snapmap-plus"] = identity
	}
	if err = p.removeSidecarBuild(dir); err != nil {
		return false, err
	}
	encoded, err := json.MarshalIndent(doc, "", "  ")
	if err != nil {
		return false, err
	}
	if err = p.putBytes(path, append(encoded, '\n'), "Mods", true); err != nil {
		return false, err
	}
	return true, nil
}

// Pre-rule-17 builds that pull campaign surfaces may lack current blacklist cvar requirements.
func needsRule17Rebuild(dir string) bool {
	var block struct {
		Format int             `json:"format"`
		Salt   string          `json:"salt"`
		Rules  int             `json:"rules"`
		Stock  json.RawMessage `json:"stock"`
		Files  []struct {
			Stock json.RawMessage `json:"stock"`
		} `json:"files"`
	}
	side := filepath.Join(dir, ".build", "manifest.json")
	if raw, err := os.ReadFile(side); err == nil {
		_ = json.Unmarshal(bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf}), &block)
	}
	modRaw, err := os.ReadFile(filepath.Join(dir, "mod.json"))
	if err != nil {
		return false
	}
	if block.Rules == 0 {
		if _, inline, _ := inlineModBuild(modRaw); inline != nil {
			_ = json.Unmarshal(inline, &block)
		}
	}
	if block.Format != 2 || !modSalt.MatchString(block.Salt) || block.Rules <= 0 || block.Rules >= 17 {
		return false
	}
	hasStock := len(bytes.TrimSpace(block.Stock)) > 2
	if !hasStock {
		for _, f := range block.Files {
			if len(bytes.TrimSpace(f.Stock)) > 0 && string(bytes.TrimSpace(f.Stock)) != "null" {
				hasStock = true
				break
			}
		}
	}
	if !hasStock {
		return false
	}
	var doc struct {
		Requirements struct {
			CVars map[string]any `json:"cvars"`
		} `json:"requirements"`
	}
	if json.Unmarshal(bytes.TrimPrefix(modRaw, []byte{0xef, 0xbb, 0xbf}), &doc) == nil && doc.Requirements.CVars != nil {
		r, _ := doc.Requirements.CVars["g_useResourceBlackList"].(string)
		i, _ := doc.Requirements.CVars["g_useImageBlackList"].(string)
		if r == "0" && i == "0" {
			return false
		}
	}
	return true
}

func (p *migrationPlan) invalidateBuild(dir string) error {

	// Invalidate the generated build before applying edited graphics, including an inline build.
	if err := p.removeSidecarBuild(dir); err != nil {
		return err
	}
	path := filepath.Join(dir, "mod.json")
	raw, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	start, block, identity := inlineModBuild(raw)
	if block != nil {
		result := append([]byte{}, raw[:start]...)
		result = append(result, identity...)
		result = append(result, raw[start+len(block):]...)
		return p.putBytes(path, result, "Mods", true)
	}
	return nil
}

var earlierPackageSubdirs = []string{"decls", "images", "resources", "strings", "shaders", "hud", "requirements", "assets"}

func earlierDirExists(path string) bool {
	info, err := os.Lstat(path)
	return err == nil && info.IsDir()
}

func hasEarlierPackageSubdir(dir string) bool {
	for _, leaf := range earlierPackageSubdirs {
		if earlierDirExists(filepath.Join(dir, leaf)) {
			return true
		}
	}
	return false
}

func (p *migrationPlan) modLibrary(root, destination string, overrides bool) error {
	return p.walkPlayerLibrary(root, "Mod", func(dir string, e fs.DirEntry, _ error) error {
		if !e.IsDir() || dir == root {
			return nil
		}
		if strings.HasPrefix(e.Name(), ".") || modWorkFolder.MatchString(e.Name()) ||
			(filepath.Dir(dir) == root && strings.EqualFold(e.Name(), "maps")) {
			return filepath.SkipDir
		}
		doc, descriptor, err := earlierDescriptor(dir)
		if err != nil {
			if descriptor == "package.json" && !hasEarlierPackageSubdir(dir) {
				return filepath.SkipDir
			}
			if p.Export == "" {
				p.skipItem(e.Name(), dir, err)
				return filepath.SkipDir
			}
			return err
		}
		if doc == nil {
			return nil
		}
		p.progress.detail(e.Name())
		_, hasID := doc["id"].(string)
		_, build := doc["snapmap-plus"].(map[string]any)
		assets := earlierDirExists(filepath.Join(dir, "assets"))
		pruned := prunedAuthorPaths(doc)
		previous := (assets || len(pruned.paths) != 0) && (hasID || build)
		if descriptor == "package.json" {
			previous = hasEarlierPackageSubdir(dir)
		}
		start, startEmpty := len(p.Changes), len(p.Empty)
		target := dir
		if previous {
			rel, err := filepath.Rel(root, dir)
			if err != nil {
				return err
			}
			target = filepath.Join(destination, rel)
			if overrides && !samePath(dir, target) && earlierPathExists(target) && p.Export == "" {
				p.Skipped = append(p.Skipped, migrationSkip{Name: e.Name(), Path: dir, Reason: "Already present in " + target, Kept: true})
				return filepath.SkipDir
			}
			if err = p.convertMod(dir, target, pruned); err != nil {
				p.rollbackTo(start, startEmpty)
				if errors.Is(err, errUntranslatableEarlierAsset) && p.Export == "" {
					p.Deferred = append(p.Deferred, fmt.Sprintf("%s: %v", dir, err))
					return filepath.SkipDir
				}
				if p.Export == "" {
					p.skipItem(e.Name(), dir, err)
					return filepath.SkipDir
				}
				return fmt.Errorf("%s: %w", dir, err)
			}
		} else if descriptor == "mod.json" && !overrides && samePath(root, destination) {
			if err = p.authored(dir, doc); err != nil {
				p.rollbackTo(start, startEmpty)
				if p.Export == "" {
					p.skipItem(e.Name(), dir, err)
					return filepath.SkipDir
				}
				return fmt.Errorf("%s: %w", dir, err)
			}
		}
		if previous && !p.held[dir] || descriptor == "mod.json" && !overrides && samePath(root, destination) {
			p.editorAuthors = append(p.editorAuthors, target)
		}
		p.noteModChanges(target, start)
		if len(p.Changes) == start {
			reason := "No migration needed."
			if p.held[dir] {
				reason = "An earlier map still needs this version."
			} else if !samePath(dir, target) || !samePath(root, destination) {
				reason = "Left in its original library."
			}
			name, _ := doc["name"].(string)
			p.unchangedItem("Mod", name, dir, reason)
		}
		return filepath.SkipDir
	})
}

func (p *migrationPlan) moveCache(src, dst string) error {
	if !plainPath(src) || !plainPath(dst) {
		ui.Warn("Skipped linked cache path %s.", src)
		return nil
	}
	if _, err := os.Lstat(src); errors.Is(err, fs.ErrNotExist) {
		return nil
	} else if err != nil {
		ui.Warn("Skipped unreadable cache folder %s: %v.", src, err)
		return nil
	}
	return filepath.WalkDir(src, func(path string, e fs.DirEntry, err error) error {
		if err != nil {
			ui.Warn("Skipped unreadable cache entry %s: %v.", path, err)
			if e != nil && e.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		if !plainPath(path) {
			ui.Warn("Skipped linked cache entry %s.", path)
			if e.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		rel, err := filepath.Rel(src, path)
		if err != nil {
			ui.Warn("Skipped cache entry %s: %v.", path, err)
			return nil
		}
		target := filepath.Join(dst, rel)
		if !plainPath(target) {
			ui.Warn("Skipped linked cache destination %s.", target)
			if e.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		if e.IsDir() {
			if stat, e := os.Lstat(target); e == nil && !stat.IsDir() {
				ui.Warn("Cache directory %s is occupied by a file; skipping %s.", target, path)
				return filepath.SkipDir
			} else if e != nil && !os.IsNotExist(e) {
				ui.Warn("Could not inspect cache directory %s: %v; skipping %s.", target, e, path)
				return filepath.SkipDir
			}
			p.empty(path)
			return nil
		}
		if !e.Type().IsRegular() {
			ui.Warn("Skipped non-regular cache entry %s.", path)
			return nil
		}
		if filepath.Base(path) == "mod.json" && strings.EqualFold(filepath.Base(filepath.Dir(dst)), "cache") && strings.EqualFold(filepath.Base(dst), "content") && strings.HasPrefix(strings.ToLower(filepath.ToSlash(rel)), "served/") {
			data, err := os.ReadFile(path)
			if err != nil {
				ui.Warn("Skipped unreadable cache manifest %s: %v.", path, err)
				return nil
			}
			start, block, identity := inlineModBuild(data)
			if block != nil {
				cStart, cEmpty := len(p.Changes), len(p.Empty)
				if err = p.putBytes(filepath.Join(filepath.Dir(target), ".build", "manifest.json"), block, "Mods", false); err != nil {
					p.rollbackTo(cStart, cEmpty)
					ui.Warn("Kept existing cache manifest at %s and removed stale %s: %v.", target, path, err)
					if rerr := p.remove(path, "Mods"); rerr != nil {
						ui.Warn("Could not remove stale cache file %s: %v.", path, rerr)
					}
					return nil
				}
				out := append([]byte{}, data[:start]...)
				out = append(out, identity...)
				out = append(out, data[start+len(block):]...)
				if err = p.putBytes(target, out, "Mods", false); err != nil {
					p.rollbackTo(cStart, cEmpty)
					ui.Warn("Kept existing cache entry %s and removed stale %s: %v.", target, path, err)
					if rerr := p.remove(path, "Mods"); rerr != nil {
						ui.Warn("Could not remove stale cache file %s: %v.", path, rerr)
					}
					return nil
				}
				if err = p.remove(path, "Mods"); err != nil {
					p.rollbackTo(cStart, cEmpty)
					ui.Warn("Skipped stale cache file %s: %v.", path, err)
				}
				return nil
			}
		}
		existing, err := migrationFileHash(target)
		if err != nil {
			ui.Warn("Skipped cache entry %s: %v.", path, err)
			return nil
		}
		h, err := migrationFileHash(path)
		if err != nil {
			ui.Warn("Skipped cache entry %s: %v.", path, err)
			return nil
		}
		if existing == "" {
			key := strings.ToLower(target)
			if previous, present := p.destinations[key]; present {
				if p.Changes[previous].After == h {
					if rerr := p.remove(path, "Mods"); rerr != nil {
						ui.Warn("Could not remove duplicate cache entry %s: %v.", path, rerr)
					}
					return nil
				}
				ui.Warn("Cache conflict for %s; keeping staged entry and removing stale %s.", target, path)
				if rerr := p.remove(path, "Mods"); rerr != nil {
					ui.Warn("Could not remove stale cache entry %s: %v.", path, rerr)
				}
				return nil
			}
			p.destinations[key] = len(p.Changes)
			p.Changes = append(p.Changes, migrationChange{Path: target, After: h, Stage: "Mods", Move: path})
			return nil
		}
		if existing != h {
			slashRel := strings.ToLower(filepath.ToSlash(rel))
			if strings.HasPrefix(slashRel, "files/") && strings.EqualFold(filepath.Base(path), h) {
				if err = p.put(target, path, "Mods", true); err == nil {
					if rerr := p.remove(path, "Mods"); rerr != nil {
						ui.Warn("Could not remove migrated cache blob %s: %v.", path, rerr)
					}
					return nil
				}
			}
			if strings.HasSuffix(strings.ToLower(path), ".part") && strings.HasPrefix(slashRel, "partial/") {
				old, err1 := os.Stat(path)
				cur, err2 := os.Stat(target)
				if err1 == nil && err2 == nil {
					shorter, longer := target, path
					if old.Size() < cur.Size() {
						shorter, longer = path, target
					}
					if compatible, cerr := isFilePrefix(shorter, longer, min(old.Size(), cur.Size())); cerr == nil && compatible {
						if longer == path {
							if perr := p.put(target, path, "Mods", true); perr != nil {
								ui.Warn("Could not update partial cache %s: %v; keeping existing entry.", target, perr)
								return nil
							}
						}
						if rerr := p.remove(path, "Mods"); rerr != nil {
							ui.Warn("Could not remove stale partial cache %s: %v.", path, rerr)
						}
						return nil
					}
				}
			}
			ui.Warn("Cache entry %s differs from existing %s; keeping existing cache entry and removing stale copy.", path, target)
			if rerr := p.remove(path, "Mods"); rerr != nil {
				ui.Warn("Could not remove stale cache entry %s: %v.", path, rerr)
			}
			return nil
		}
		if err = p.remove(path, "Mods"); err != nil {
			ui.Warn("Could not remove duplicate cache entry %s: %v.", path, err)
		}
		return nil
	})
}

func (p *migrationPlan) mods() error {
	if err := p.previousTransactions(); err != nil {
		return err
	}
	mods := filepath.Join(p.data, "mods")
	if err := p.modLibrary(mods, mods, false); err != nil {
		return err
	}
	for _, root := range p.legacyHomes() {
		if !p.keepOverrides {
			if err := p.modLibrary(filepath.Join(root, "overrides"), mods, true); err != nil {
				return err
			}
			start, startEmpty := len(p.Changes), len(p.Empty)
			if err := p.loose(root); err != nil {
				p.rollbackTo(start, startEmpty)
				if p.Export == "" {
					p.skipItem("loose overrides", filepath.Join(root, "overrides"), err)
				} else {
					return err
				}
			}
		}
		if !samePath(root, p.data) {
			if err := p.modLibrary(filepath.Join(root, "mods"), mods, false); err != nil {
				return err
			}
		}
	}
	if !p.keepOverrides && p.Doom != "" {
		baseOverrides := filepath.Join(p.Doom, "base", "overrides")
		start, startEmpty := len(p.Changes), len(p.Empty)
		if err := p.looseAt(baseOverrides, ""); err != nil {
			p.rollbackTo(start, startEmpty)
			if p.Export == "" {
				p.skipItem("DOOM base overrides", baseOverrides, err)
			} else {
				return err
			}
		}
	}
	for _, dir := range p.editorAuthors {
		start, startEmpty := len(p.Changes), len(p.Empty)
		if err := p.editorCatalogs(dir); err != nil {
			p.rollbackTo(start, startEmpty)
			if p.Export == "" {
				p.skipItem(filepath.Base(dir), dir, err)
				continue
			}
			return fmt.Errorf("%s: %w", dir, err)
		}
		p.noteModChanges(dir, start)
	}
	for _, name := range []string{"served", "content"} {
		if err := p.moveCache(filepath.Join(mods, "."+name), filepath.Join(p.data, "cache", name)); err != nil {
			ui.Warn("Skipped cache relocation for .%s: %v.", name, err)
		}
	}
	served := filepath.Join(p.data, "cache", "content", "served")
	entries, err := os.ReadDir(served)
	if err != nil && !errors.Is(err, fs.ErrNotExist) {
		ui.Warn("Could not read served cache %s: %v.", served, err)
		entries = nil
	}
	for _, child := range entries {
		if child.IsDir() {
			childDir := filepath.Join(served, child.Name())
			start, startEmpty := len(p.Changes), len(p.Empty)
			if err = p.splitAuthor(childDir); err != nil {
				p.rollbackTo(start, startEmpty)
				if p.Export == "" {
					p.skipItem(child.Name(), childDir, err)
					continue
				}
				return err
			}
		}
	}
	return nil
}

func isFilePrefix(short, long string, size int64) (bool, error) {
	expected, err := fileSHA256(short)
	if err != nil {
		return false, err
	}
	f, err := os.Open(long)
	if err != nil {
		return false, err
	}
	defer f.Close()
	h := sha256.New()
	if _, err = io.CopyN(h, f, size); err != nil {
		return false, err
	}
	return fmt.Sprintf("%x", h.Sum(nil)) == expected, nil
}
