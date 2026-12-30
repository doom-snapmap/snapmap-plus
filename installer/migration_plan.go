package main

import (
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"runtime"
	"slices"
	"strconv"
	"strings"
	"syscall"
	"time"
)

type migrationChange struct {
	Path   string
	Before string
	After  string
	Stage  string
	Move   string         `json:",omitempty"`
	Item   *migrationItem `json:",omitempty"`
}

type migrationSkip struct {
	Kind   string `json:"kind,omitempty"`
	Name   string `json:"name"`
	Path   string `json:"path,omitempty"`
	Reason string `json:"reason"`
	Kept   bool   `json:"kept,omitempty"`
}

type authorFileEdit struct {
	idx   int
	after string
	body  []byte
}

type migrationCheckpoint struct {
	changes       int
	empty         int
	maps          int
	prefabs       int
	vanillaMaps   int
	prefabStock   int
	prefabMissing int
	deferred      int
	unchanged     int
	editorAuthors int
	authorEdits   int
	keepOverrides bool
	keepRecovery  map[string]bool
	converting    map[string]bool
	usedRecovery  map[string]bool
}

type migrationPlan struct {
	Roots         []string
	RawmapDirs    []string `json:",omitempty"`
	Doom          string   `json:",omitempty"`
	Export        string
	ExportDir     bool            `json:",omitempty"`
	Scope         migrationScope  `json:",omitempty"`
	BackupDir     string          `json:",omitempty"`
	Deferred      []string        `json:",omitempty"`
	Skipped       []migrationSkip `json:",omitempty"`
	Changes       []migrationChange
	Empty         []string
	Maps, Prefabs int      `json:",omitempty"`
	VanillaMaps   []string `json:",omitempty"`
	// Prefabs recovered without their original mod builds: the ones that now use DOOM's own files in place of
	// an earlier mod, and the ones that keep a row for a mod whose content is not on this computer.
	PrefabStock                []string                   `json:",omitempty"`
	PrefabMissing              []string                   `json:",omitempty"`
	Unchanged                  []migrationNotice          `json:",omitempty"`
	DeferredItems              map[string]migrationNotice `json:",omitempty"`
	modFolders                 map[string]migrationMod
	editorAuthors              []string
	authorEdits                []authorFileEdit
	progress                   *migrationProgress
	data, work                 string
	journalHash                string
	pins                       *earlierPins
	destinations               map[string]int
	keepOverrides              bool
	committed, selfHealed      bool
	held, needed, converting   map[string]bool
	usedRecovery, keepRecovery map[string]bool
}

func migrationFileHash(path string) (string, error) {
	if !plainPath(path) {
		return "", fmt.Errorf("linked content path %s", path)
	}
	stat, err := os.Lstat(path)
	if errors.Is(err, fs.ErrNotExist) {
		return "", nil
	}
	if err != nil {
		return "", err
	}
	if !stat.Mode().IsRegular() {
		return "", fmt.Errorf("expected a regular file at %s", path)
	}
	return fileSHA256(path)
}

func under(root, path string) bool {
	rel, err := filepath.Rel(root, path)
	return err == nil && rel != "." && filepath.IsLocal(rel)
}

func isAllowedExternalDocPath(path string) bool {
	ext := strings.ToLower(filepath.Ext(path))
	return ext == ".json" || ext == ".rawmap" || ext == ".zip"
}

func allowsCompanionOrExportFile(export, path string) bool {
	ext := strings.ToLower(filepath.Ext(export))
	if ext == ".json" || ext == ".rawmap" {
		if samePath(path, companionPath(export, 0)) {
			return true
		}
		stem := strings.TrimSuffix(export, filepath.Ext(export))
		tail, ok := strings.CutPrefix(path, stem+" (updated ")
		if ok && strings.HasSuffix(tail, ").zip") {
			i, err := strconv.Atoi(strings.TrimSuffix(tail, ").zip"))
			if err == nil && i > 0 && samePath(path, companionPath(export, i)) {
				return true
			}
		}
	}
	return samePath(path, export) || samePath(path, strings.TrimSuffix(export, filepath.Ext(export))+".meta.json")
}

func (p *migrationPlan) inRawmapDir(path string) bool {
	if p.ExportDir && p.Export != "" && under(p.Export, path) {
		return true
	}
	parent := filepath.Dir(path)
	for _, dir := range p.RawmapDirs {
		if samePath(parent, dir) {
			return true
		}
	}
	return false
}

func (p *migrationPlan) allows(path string) bool {
	if !filepath.IsAbs(path) || filepath.Clean(path) != path {
		return false
	}
	if p.Export != "" {
		if under(pre10BackupsDir(p.data), path) {
			return true
		}
		if p.ExportDir {
			if under(p.Export, path) && isAllowedExternalDocPath(path) {
				return true
			}
			return under(filepath.Join(p.data, "cache", "content"), path)
		}
		if allowsCompanionOrExportFile(p.Export, path) {
			return true
		}
		return under(filepath.Join(p.data, "cache", "content"), path)
	}
	for _, dir := range p.RawmapDirs {
		if samePath(filepath.Dir(path), dir) && isAllowedExternalDocPath(path) && !strings.HasSuffix(strings.ToLower(path), ".meta.json") {
			return true
		}
	}
	if samePath(path, filepath.Join(p.data, "cache", "legacy-placements.json")) {
		return true
	}
	for _, root := range p.Roots {
		for _, dir := range []string{"mods", "maps", "prefabs", "rawmaps", "overrides", "strings"} {
			base := filepath.Join(root, dir)
			if under(base, path) || samePath(base, path) {
				return true
			}
		}
		for _, file := range []string{"rawmap.json", "rawmap.zip"} {
			if samePath(path, filepath.Join(root, file)) {
				return true
			}
		}
	}
	if p.Doom != "" {
		base := filepath.Join(p.Doom, "base", "overrides")
		if under(base, path) || samePath(base, path) {
			return true
		}
	}
	for _, dir := range []string{"content", "served", "legacy-builds", "migration-units", "migrated-saves"} {
		if under(filepath.Join(p.data, "cache", dir), path) || ((dir == "legacy-builds" || dir == "migration-units") && samePath(path, filepath.Join(p.data, "cache", dir))) {
			return true
		}
	}
	if samePath(path, filepath.Join(p.data, "config.json")) || samePath(path, filepath.Join(p.data, "pinned.json")) {
		return true
	}
	if under(pre10BackupsDir(p.data), path) {
		return true
	}
	return false
}

func (p *migrationPlan) cacheMove(from, to string) bool {
	for _, group := range []struct{ from, to string }{{".content", "content"}, {".served", "served"}, {".builds", "legacy-builds"}} {
		src := filepath.Join(p.data, "mods", group.from)
		rel, err := filepath.Rel(src, from)
		if err == nil && filepath.IsLocal(rel) && rel != "." && samePath(filepath.Join(p.data, "cache", group.to, rel), to) {
			return true
		}
	}
	return false
}

func (p *migrationPlan) record(path, before, after, source, stage string) error {
	path = filepath.Clean(path)
	if !p.allows(path) || !plainPath(path) {
		return fmt.Errorf("unsafe migration path %s", path)
	}
	if before == after {
		return nil
	}
	key := strings.ToLower(path)
	if i, ok := p.destinations[key]; ok {
		op := p.Changes[i]
		if op.Before == before && op.After == after {
			return nil
		}
		return fmt.Errorf("different content would use %s", path)
	}
	idx := len(p.Changes)
	if after != "" {
		dst := filepath.Join(p.work, fmt.Sprintf("new-%d", idx))
		if err := copyFile(source, dst); err != nil {
			return err
		}
		h, err := fileSHA256(dst)
		if err != nil || h != after {
			return fmt.Errorf("content changed while preparing %s", path)
		}
	}
	p.destinations[key] = idx
	p.Changes = append(p.Changes, migrationChange{Path: path, Before: before, After: after, Stage: stage})
	return nil
}

func (p *migrationPlan) put(path, source, stage string, replace bool) error {
	old, err := migrationFileHash(path)
	if err != nil {
		return err
	}
	next, err := migrationFileHash(source)
	if err != nil {
		return err
	}
	if next == "" {
		return fmt.Errorf("missing staged content %s", source)
	}
	if old != "" && old != next && !replace {
		return fmt.Errorf("the existing file at %s differs; choose which file to keep and retry", path)
	}
	return p.record(path, old, next, source, stage)
}

func (p *migrationPlan) remove(path, stage string) error {
	before, err := migrationFileHash(path)
	if err != nil {
		return err
	}
	return p.record(path, before, "", "", stage)
}

func (p *migrationPlan) hasActiveStaged(path string) (int, bool) {
	if p.committed || p.work == "" || p.destinations == nil {
		return 0, false
	}
	idx, ok := p.destinations[strings.ToLower(filepath.Clean(path))]
	if !ok || idx < 0 || idx >= len(p.Changes) {
		return 0, false
	}
	return idx, true
}

func (p *migrationPlan) effectiveBytes(path string) ([]byte, error) {
	path = filepath.Clean(path)
	if idx, ok := p.hasActiveStaged(path); ok {
		c := p.Changes[idx]
		if c.After == "" {
			return nil, fs.ErrNotExist
		}
		if c.Move != "" {
			return os.ReadFile(c.Move)
		}
		return os.ReadFile(filepath.Join(p.work, fmt.Sprintf("new-%d", idx)))
	}
	if !plainPath(path) {
		return nil, fmt.Errorf("linked content path %s", path)
	}
	stat, err := os.Lstat(path)
	if err != nil {
		return nil, err
	}
	if !stat.Mode().IsRegular() {
		return nil, fmt.Errorf("expected a regular file at %s", path)
	}
	return os.ReadFile(path)
}

func (p *migrationPlan) effectiveFileHash(path string) (string, error) {
	path = filepath.Clean(path)
	if idx, ok := p.hasActiveStaged(path); ok {
		return p.Changes[idx].After, nil
	}
	return migrationFileHash(path)
}

func (p *migrationPlan) stageOrUpdateFile(path, source, stage string, replace bool) error {
	path = filepath.Clean(path)
	if idx, ok := p.hasActiveStaged(path); ok {
		if !p.allows(path) || !plainPath(path) {
			return fmt.Errorf("unsafe migration path %s", path)
		}
		next, err := migrationFileHash(source)
		if err != nil {
			return err
		}
		if next == "" {
			return fmt.Errorf("missing staged content %s", source)
		}
		if p.Changes[idx].After == next {
			return nil
		}
		if err := p.snapshotAuthorFile(idx); err != nil {
			return err
		}
		dst := filepath.Join(p.work, fmt.Sprintf("new-%d", idx))
		if err := copyFile(source, dst); err != nil {
			return err
		}
		h, err := fileSHA256(dst)
		if err != nil || h != next {
			return fmt.Errorf("content changed while preparing %s", path)
		}
		p.Changes[idx].After = next
		p.Changes[idx].Move = ""
		return nil
	}
	return p.put(path, source, stage, replace)
}

func (p *migrationPlan) stageOrUpdateBytes(path string, body []byte, stage string) error {
	out, err := os.CreateTemp(p.work, "body-*")
	if err != nil {
		return err
	}
	defer os.Remove(out.Name())
	_, writeErr := out.Write(body)
	if err = errors.Join(writeErr, out.Close()); err != nil {
		return err
	}
	return p.stageOrUpdateFile(path, out.Name(), stage, true)
}

func (p *migrationPlan) stageRemoveFile(path, stage string) error {
	path = filepath.Clean(path)
	if idx, ok := p.hasActiveStaged(path); ok {
		if err := p.snapshotAuthorFile(idx); err != nil {
			return err
		}
		_ = os.Remove(filepath.Join(p.work, fmt.Sprintf("new-%d", idx)))
		p.Changes[idx].After = ""
		p.Changes[idx].Move = ""
		return nil
	}
	return p.remove(path, stage)
}

func (p *migrationPlan) empty(dir string) {
	if p.allows(dir) && !slices.Contains(p.Empty, dir) {
		p.Empty = append(p.Empty, dir)
	}
}

var migrationRetrySleep = time.Sleep

// Windows scanners can briefly hold newly written exports. Each retry checks the original identity again.
func retryMigrationAccess(run func() error) error {
	for attempt := 0; ; attempt++ {
		err := run()
		if err == nil || runtime.GOOS != "windows" || attempt == 8 || (!errors.Is(err, fs.ErrPermission) && !errors.Is(err, syscall.Errno(32))) {
			return err
		}
		migrationRetrySleep(25 * time.Millisecond << attempt)
	}
}

func migrationFileHashRetry(path string) (string, error) {
	var h string
	err := retryMigrationAccess(func() error {
		var e error
		h, e = migrationFileHash(path)
		return e
	})
	return h, err
}

func samePathSlice(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if !samePath(a[i], b[i]) {
			return false
		}
	}
	return true
}

func archiveStaleMigrationJournal(pending string) (string, error) {
	stamp := time.Now().Format("20060102-150405")
	parent := filepath.Dir(pending)
	base := filepath.Base(pending)
	dst := filepath.Join(parent, fmt.Sprintf("%s.stale-%s", base, stamp))
	for i := 2; earlierPathExists(dst); i++ {
		dst = filepath.Join(parent, fmt.Sprintf("%s.stale-%s-%d", base, stamp, i))
	}
	if err := retryMigrationAccess(func() error { return os.Rename(pending, dst) }); err != nil {
		return "", err
	}
	return dst, nil
}

func cloneBoolMap(m map[string]bool) map[string]bool {
	if m == nil {
		return nil
	}
	out := make(map[string]bool, len(m))
	for k, v := range m {
		out[k] = v
	}
	return out
}

func copyMigrationFile(src, dst string, before string) error {
	if !plainPath(src) || !plainPath(dst) {
		return fmt.Errorf("linked migration path %s", dst)
	}
	if err := os.MkdirAll(filepath.Dir(dst), 0755); err != nil {
		return err
	}
	out, err := os.CreateTemp(filepath.Dir(dst), ".snapmap-install-*")
	if err != nil {
		return err
	}
	outName := out.Name()
	if err := out.Close(); err != nil {
		_ = os.Remove(outName)
		return err
	}
	defer os.Remove(outName)
	if err := retryMigrationAccess(func() error {
		input, err := os.Open(src)
		if err != nil {
			return err
		}
		defer input.Close()
		staged, err := os.OpenFile(outName, os.O_WRONLY|os.O_TRUNC, 0600)
		if err != nil {
			return err
		}
		_, e := io.Copy(staged, input)
		return errors.Join(e, staged.Sync(), staged.Close())
	}); err != nil {
		return err
	}
	return retryMigrationAccess(func() error {
		h, err := migrationFileHash(dst)
		if err != nil {
			return err
		}
		if h != before {
			return fmt.Errorf("%s changed before replacement", dst)
		}
		if before == "" {
			return publishNativeCopy(outName, dst)
		}
		err = os.Rename(outName, dst)
		if err != nil && runtime.GOOS == "windows" && errors.Is(err, fs.ErrPermission) {
			if info, statErr := os.Lstat(dst); statErr == nil && info.Mode().IsRegular() && info.Mode().Perm()&0o200 == 0 {
				if os.Chmod(dst, 0o644) == nil {
					err = os.Rename(outName, dst)
				}
			}
		}
		return err
	})
}

func (p *migrationPlan) snapshotAuthorFile(idx int) error {
	if idx < 0 || idx >= len(p.Changes) {
		return nil
	}
	c := p.Changes[idx]
	if c.After == "" || c.Move != "" {
		return nil
	}
	body, err := os.ReadFile(filepath.Join(p.work, fmt.Sprintf("new-%d", idx)))
	if err != nil {
		return err
	}
	p.authorEdits = append(p.authorEdits, authorFileEdit{idx: idx, after: c.After, body: body})
	return nil
}

func (p *migrationPlan) checkpoint() migrationCheckpoint {
	return migrationCheckpoint{
		changes:       len(p.Changes),
		empty:         len(p.Empty),
		maps:          p.Maps,
		prefabs:       p.Prefabs,
		vanillaMaps:   len(p.VanillaMaps),
		prefabStock:   len(p.PrefabStock),
		prefabMissing: len(p.PrefabMissing),
		deferred:      len(p.Deferred),
		unchanged:     len(p.Unchanged),
		editorAuthors: len(p.editorAuthors),
		authorEdits:   len(p.authorEdits),
		keepOverrides: p.keepOverrides,
		keepRecovery:  cloneBoolMap(p.keepRecovery),
		converting:    cloneBoolMap(p.converting),
		usedRecovery:  cloneBoolMap(p.usedRecovery),
	}
}

func (p *migrationPlan) rollback(cp migrationCheckpoint) {
	for i := len(p.authorEdits) - 1; i >= cp.authorEdits; i-- {
		edit := p.authorEdits[i]
		if edit.idx < cp.changes && edit.idx < len(p.Changes) {
			_ = writeAtomicFile(filepath.Join(p.work, fmt.Sprintf("new-%d", edit.idx)), edit.body)
			p.Changes[edit.idx].After = edit.after
		}
	}
	if len(p.authorEdits) > cp.authorEdits {
		p.authorEdits = p.authorEdits[:cp.authorEdits]
	}
	p.rollbackTo(cp.changes, cp.empty)
	p.Maps = cp.maps
	p.Prefabs = cp.prefabs
	if len(p.VanillaMaps) > cp.vanillaMaps {
		p.VanillaMaps = p.VanillaMaps[:cp.vanillaMaps]
	}
	if len(p.PrefabStock) > cp.prefabStock {
		p.PrefabStock = p.PrefabStock[:cp.prefabStock]
	}
	if len(p.PrefabMissing) > cp.prefabMissing {
		p.PrefabMissing = p.PrefabMissing[:cp.prefabMissing]
	}
	if len(p.Deferred) > cp.deferred {
		p.Deferred = p.Deferred[:cp.deferred]
	}
	p.Unchanged = p.Unchanged[:cp.unchanged]
	if len(p.editorAuthors) > cp.editorAuthors {
		p.editorAuthors = p.editorAuthors[:cp.editorAuthors]
	}
	p.keepOverrides = cp.keepOverrides
	p.keepRecovery = cp.keepRecovery
	p.converting = cp.converting
	p.usedRecovery = cp.usedRecovery
}

func (p *migrationPlan) rollbackTo(startChanges, startEmpty int) {
	for i := startChanges; i < len(p.Changes); i++ {
		c := p.Changes[i]
		if c.After != "" && c.Move == "" {
			_ = os.Remove(filepath.Join(p.work, fmt.Sprintf("new-%d", i)))
		}
		delete(p.destinations, strings.ToLower(c.Path))
	}
	p.Changes = p.Changes[:startChanges]
	p.Empty = p.Empty[:startEmpty]
	kept := p.authorEdits[:0]
	for _, edit := range p.authorEdits {
		if edit.idx < startChanges {
			kept = append(kept, edit)
		}
	}
	p.authorEdits = kept
}

func (p *migrationPlan) skipItem(name, path string, err error) {
	p.skipKind("", name, path, err)
}

func (p *migrationPlan) skipKind(kind, name, path string, err error) {
	if err == nil {
		return
	}
	if strings.TrimSpace(name) == "" {
		name = filepath.Base(path)
	}
	p.Skipped = append(p.Skipped, migrationSkip{Kind: kind, Name: name, Path: path, Reason: err.Error()})
}

// What a prefab recovered without its original mod builds now needs, for the summary.
func (p *migrationPlan) notePrefab(src string, result migratedDocument) {
	name := filepath.Base(src)
	if len(result.stockMods) > 0 {
		p.PrefabStock = append(p.PrefabStock, fmt.Sprintf("%s (was %s)", name, strings.Join(result.stockMods, ", ")))
	}
	if len(result.missingMods) > 0 {
		p.PrefabMissing = append(p.PrefabMissing, fmt.Sprintf("%s (needs %s)", name, strings.Join(result.missingMods, ", ")))
	}
}

func (p *migrationPlan) countDocument(stage string) {
	switch stage {
	case "Maps":
		p.Maps++
	case "Prefabs":
		p.Prefabs++
	}
}

func (p *migrationPlan) inspect(applied bool, run *migrationRun) error {
	p.progress.step("Checking migration files")
	for i, c := range p.Changes {
		p.progress.position(i+1, len(p.Changes))
		if !p.allows(c.Path) || (!pinHash(c.Before) && c.Before != "") ||
			(!pinHash(c.After) && c.After != "") || c.Before == c.After ||
			(c.Stage != "Mods" && c.Stage != "Maps" && c.Stage != "Prefabs") {
			return fmt.Errorf("invalid migration item %d", i)
		}
		if p.Export != "" && !samePath(c.Path, p.Export) && strings.EqualFold(filepath.Ext(c.Path), ".zip") && (c.Before != "" || c.After == "") {
			return fmt.Errorf("unsafe companion replacement %s", c.Path)
		}
		current, err := migrationFileHash(c.Path)
		if err != nil {
			// A temporary read failure on one player item does not make the journal stale.
			// Retry it under the lock, when its siblings can be updated independently.
			if !(run == nil && applied && c.Item != nil) {
				if err = run.itemFailure(i, err); err != nil {
					return err
				}
			}
		} else if current != c.Before && (!applied || current != c.After) {
			if err := run.itemFailure(i, fmt.Errorf("%s changed since the migration was prepared", c.Path)); err != nil {
				return err
			}
		}
		if c.Move != "" {
			if !p.allows(c.Move) || !plainPath(c.Move) || c.Before != "" || !p.cacheMove(c.Move, c.Path) {
				return fmt.Errorf("invalid cache relocation %s", c.Path)
			}
			h, err := migrationFileHash(c.Move)
			if err != nil || (current == c.After && h != "") || (current != c.After && h != c.After) {
				return fmt.Errorf("relocating cache file changed: %s", c.Move)
			}
		} else if c.After != "" && (!applied || current != c.After) {
			h, err := migrationFileHash(filepath.Join(p.work, fmt.Sprintf("new-%d", i)))
			if err != nil || h != c.After {
				return fmt.Errorf("prepared file for %s differs", c.Path)
			}
		}
	}
	for _, dir := range p.Empty {
		if !p.allows(dir) || !plainPath(dir) {
			return fmt.Errorf("invalid empty directory %s", dir)
		}
	}
	return nil
}

func migrationJournal(data string) string {
	return filepath.Join(installerCacheDir(data), "content-migration")
}

func journalHash(body []byte) string { return fmt.Sprintf("%x", sha256.Sum256(body)) }

func emptyMigrationJournal(path string) bool {
	entries, err := os.ReadDir(path)
	return err == nil && len(entries) == 0
}

func (p *migrationPlan) persist() error {
	dest := migrationJournal(p.data)
	if !plainPath(dest) {
		return fmt.Errorf("linked transaction directory %s", dest)
	}
	if err := os.MkdirAll(filepath.Dir(dest), 0755); err != nil {
		return err
	}
	scratch := installerCacheDir(p.data)
	if !plainPath(scratch) {
		return fmt.Errorf("linked temporary directory %s", scratch)
	}
	if err := os.MkdirAll(scratch, 0700); err != nil {
		return err
	}
	temp, err := os.MkdirTemp(scratch, "snapmap-content-preflight-*")
	if err != nil {
		return err
	}
	defer os.RemoveAll(temp)
	for i, c := range p.Changes {
		p.progress.position(i+1, len(p.Changes))
		if c.After != "" && c.Move == "" {
			leaf := fmt.Sprintf("new-%d", i)
			if err := copyMigrationFile(filepath.Join(p.work, leaf), filepath.Join(temp, leaf), ""); err != nil {
				return err
			}
		}
	}
	if err := p.inspect(false, p.newMigrationRun()); err != nil {
		return err
	}
	b, err := json.Marshal(p)
	if err != nil {
		return err
	}
	if err = writeAtomicFile(filepath.Join(temp, "plan.json"), b); err != nil {
		return err
	}
	// A completed update can leave its empty journal behind if interrupted during cleanup.
	if emptyMigrationJournal(dest) {
		if err := os.Remove(dest); err != nil {
			return err
		}
	}
	if err = renameEarlierFolder(temp, dest); err != nil {
		return err
	}
	p.work, p.journalHash = dest, journalHash(b)
	return nil
}

func (p *migrationPlan) backupDest(path string) string {
	if p.BackupDir == "" || path == "" {
		return ""
	}
	if under(filepath.Join(p.data, "cache"), path) || under(backupsDir(p.data), path) {
		return ""
	}
	if under(p.data, path) {
		rel, err := filepath.Rel(p.data, path)
		if err == nil && filepath.IsLocal(rel) && rel != "." {
			return filepath.Join(p.BackupDir, rel)
		}
	}
	for _, root := range p.Roots {
		if samePath(root, p.data) {
			continue
		}
		if under(root, path) {
			rel, err := filepath.Rel(root, path)
			if err == nil && filepath.IsLocal(rel) && rel != "." {
				return filepath.Join(p.BackupDir, "legacy", filepath.Base(root), rel)
			}
		}
	}
	if p.Doom != "" && under(p.Doom, path) {
		rel, err := filepath.Rel(p.Doom, path)
		if err == nil && filepath.IsLocal(rel) && rel != "." {
			return filepath.Join(p.BackupDir, "doom", rel)
		}
	}
	return filepath.Join(p.BackupDir, "exports", filepath.Base(path))
}

func (p *migrationPlan) needsBackup() bool {
	for _, c := range p.Changes {
		if c.Before == "" || c.Move != "" {
			continue
		}
		if under(filepath.Join(p.data, "cache"), c.Path) || under(backupsDir(p.data), c.Path) {
			continue
		}
		return true
	}
	return false
}

// compactNoopChanges drops any staged entry whose net effect reverted to Before (for example when
// loose strings were spliced into mod.json and then extracted into editor/strings.json), keeping
// new-<i> files and destinations aligned so inspect() never rejects a Before == After item.
func (p *migrationPlan) compactNoopChanges() error {
	hasNoop := false
	for _, c := range p.Changes {
		if c.Before == c.After {
			hasNoop = true
			break
		}
	}
	if !hasNoop {
		return nil
	}
	kept := make([]migrationChange, 0, len(p.Changes))
	dests := make(map[string]int, len(p.Changes))
	for i, c := range p.Changes {
		src := filepath.Join(p.work, fmt.Sprintf("new-%d", i))
		if c.Before == c.After {
			if c.After != "" && c.Move == "" {
				_ = os.Remove(src)
			}
			continue
		}
		newIdx := len(kept)
		if newIdx != i && c.After != "" && c.Move == "" {
			dst := filepath.Join(p.work, fmt.Sprintf("new-%d", newIdx))
			if err := os.Rename(src, dst); err != nil {
				return err
			}
		}
		dests[strings.ToLower(c.Path)] = newIdx
		kept = append(kept, c)
	}
	p.Changes = kept
	p.destinations = dests
	return nil
}

func (p *migrationPlan) prepareBackupDir() error {
	if p.BackupDir != "" || !p.needsBackup() {
		return nil
	}
	root := pre10BackupsDir(p.data)
	if !plainPath(root) {
		return fmt.Errorf("linked backup folder %s", root)
	}
	stamp := time.Now().Format("20060102-150405")
	cand := filepath.Join(root, stamp)
	for i := 2; ; i++ {
		if !earlierPathExists(cand) {
			p.BackupDir = cand
			return nil
		}
		if i > 1000 {
			return fmt.Errorf("no free pre-1.0 backup folder under %s", root)
		}
		cand = filepath.Join(root, fmt.Sprintf("%s-%d", stamp, i))
	}
}

func (p *migrationPlan) backupOriginals(run *migrationRun) error {
	if p.BackupDir == "" {
		return nil
	}
	if !under(pre10BackupsDir(p.data), p.BackupDir) || !plainPath(p.BackupDir) {
		return fmt.Errorf("unsafe pre-1.0 backup folder %s", p.BackupDir)
	}
	type backupItem struct {
		index int
		dst   string
	}
	var items []backupItem
	seenDst := map[string]string{}
	for i, c := range p.Changes {
		if c.Before == "" || c.Move != "" {
			continue
		}
		dst := p.backupDest(c.Path)
		if dst == "" {
			continue
		}
		key := strings.ToLower(dst)
		if prev, ok := seenDst[key]; ok && !samePath(prev, c.Path) {
			ext := filepath.Ext(dst)
			stem := strings.TrimSuffix(dst, ext)
			for i := 2; ; i++ {
				alt := fmt.Sprintf("%s-%d%s", stem, i, ext)
				if _, used := seenDst[strings.ToLower(alt)]; !used {
					dst = alt
					key = strings.ToLower(dst)
					break
				}
			}
		}
		seenDst[key] = c.Path
		items = append(items, backupItem{i, dst})
	}
	if len(items) == 0 {
		return nil
	}
	p.progress.step("Backing up pre-1.0 files")
	for i, it := range items {
		p.progress.position(i+1, len(items))
		if run.byChange[it.index].err != nil {
			continue
		}
		if err := backupMigrationChange(p.Changes[it.index], it.dst); err != nil {
			if err = run.itemFailure(it.index, err); err != nil {
				return err
			}
		}
	}
	return nil
}

func backupMigrationChange(c migrationChange, dst string) error {
	existing, err := migrationFileHashRetry(dst)
	if err != nil {
		return err
	}
	if existing == c.Before {
		return nil
	}
	if existing != "" {
		return fmt.Errorf("pre-1.0 backup %s already holds different content", dst)
	}
	current, err := migrationFileHashRetry(c.Path)
	if err != nil {
		return err
	}
	if current == c.After {
		return nil
	}
	if current != c.Before {
		return fmt.Errorf("%s changed before backup", c.Path)
	}
	if err := copyMigrationFile(c.Path, dst, ""); err != nil {
		return fmt.Errorf("could not back up %s: %w", c.Path, err)
	}
	got, err := migrationFileHashRetry(dst)
	if err != nil || got != c.Before {
		return fmt.Errorf("could not verify backup of %s", c.Path)
	}
	return nil
}

func (p *migrationPlan) apply() error {
	run := p.newMigrationRun()
	if err := p.inspect(true, run); err != nil {
		return err
	}
	if p.BackupDir != "" {
		ui.Section("Backing up originals")
		ui.PathField("Backup folder", p.BackupDir)
	}
	if err := p.backupOriginals(run); err != nil {
		return err
	}
	ui.Section("Migrating content")
	if err := p.applyMigrationItems(run); err != nil {
		return err
	}
	slices.SortFunc(p.Empty, func(a, b string) int { return len(b) - len(a) })
	for _, dir := range p.Empty {
		entries, err := os.ReadDir(dir)
		if errors.Is(err, fs.ErrNotExist) {
			continue
		}
		if err != nil {
			ui.Warn("Could not check empty directory %s: %v.", dir, err)
			continue
		}
		if len(entries) == 0 {
			if err = retryMigrationAccess(func() error { return os.Remove(dir) }); err != nil && !errors.Is(err, fs.ErrNotExist) {
				ui.Warn("Could not remove empty directory %s: %v.", dir, err)
			}
		}
	}
	if !samePath(p.work, migrationJournal(p.data)) {
		return fmt.Errorf("unexpected transaction directory")
	}
	p.progress.step("Finishing migration")
	if err := p.finish(); err != nil {
		return err
	}
	if n := p.failedChecks(); n == 1 {
		ui.Warn("Migration finished with one failed item. Its original was kept.")
	} else if n > 1 {
		ui.Warn("Migration finished with %d failed items. Their originals were kept.", n)
	} else {
		ui.OK("Migration complete.")
	}
	return nil
}

func (p *migrationPlan) finish() error {
	// Remove only transaction files named by this plan. An unrelated file is never swept.
	for i, c := range p.Changes {
		for _, x := range []struct{ prefix, hash string }{{"old", c.Before}, {"new", c.After}} {
			if x.hash == "" || (x.prefix == "new" && c.Move != "") {
				continue
			}
			path := filepath.Join(p.work, fmt.Sprintf("%s-%d", x.prefix, i))
			h, err := migrationFileHashRetry(path)
			if err != nil {
				ui.Warn("Could not check transaction file %s during cleanup: %v.", path, err)
				continue
			}
			if h == "" {
				continue
			}
			if h != x.hash {
				ui.Warn("Kept modified transaction file %s during cleanup.", path)
				continue
			}
			if err = retryMigrationAccess(func() error { return os.Remove(path) }); err != nil && !errors.Is(err, fs.ErrNotExist) {
				ui.Warn("Could not remove transaction file %s: %v.", path, err)
			}
		}
	}
	planFile := filepath.Join(p.work, "plan.json")
	if err := retryMigrationAccess(func() error { return os.Remove(planFile) }); err != nil && !errors.Is(err, fs.ErrNotExist) {
		return err
	}
	entries, err := os.ReadDir(p.work)
	if errors.Is(err, fs.ErrNotExist) {
		return nil
	}
	if err != nil {
		ui.Warn("Could not check migration journal %s during cleanup: %v.", p.work, err)
		return nil
	}
	if len(entries) > 0 {
		names := make([]string, 0, len(entries))
		for _, e := range entries {
			names = append(names, e.Name())
		}
		ui.Warn("Left unexpected entry in migration journal %s: %s.", p.work, strings.Join(names, ", "))
		return nil
	}
	if err = retryMigrationAccess(func() error { return os.Remove(p.work) }); err != nil && !errors.Is(err, fs.ErrNotExist) {
		ui.Warn("Could not remove empty migration journal %s: %v.", p.work, err)
	}
	p.committed = true
	return nil
}
