package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
)

type migrationScope struct {
	Mods    bool `json:"mods,omitempty"`
	Maps    bool `json:"maps,omitempty"`
	Rawmaps bool `json:"rawmaps,omitempty"`
	Prefabs bool `json:"prefabs,omitempty"`
}

func (s migrationScope) normalized() migrationScope {
	if !s.Mods && !s.Maps && !s.Rawmaps && !s.Prefabs {
		return migrationScope{Mods: true, Maps: true, Rawmaps: true, Prefabs: true}
	}
	return s
}

func (s migrationScope) all() bool {
	return s.Mods && s.Maps && s.Rawmaps && s.Prefabs
}

func (s migrationScope) anyDocuments() bool {
	return s.Maps || s.Rawmaps || s.Prefabs
}

func (s migrationScope) label() string {
	s = s.normalized()
	if s.all() {
		return "mods, maps, rawmaps and prefabs"
	}
	var parts []string
	if s.Mods {
		parts = append(parts, "mods")
	}
	if s.Maps {
		parts = append(parts, "maps")
	}
	if s.Rawmaps {
		parts = append(parts, "rawmaps")
	}
	if s.Prefabs {
		parts = append(parts, "prefabs")
	}
	return joinAnd(parts)
}

func preparePlayerMigration(doom, data, explicit string) (*migrationPlan, func(), error) {
	return preparePlayerMigrationWithScope(doom, data, explicit, migrationScope{})
}

func preparePlayerMigrationWithScope(doom, data, explicit string, scope migrationScope) (*migrationPlan, func(), error) {
	ui.beginMigration()
	ui.LazySection("Preparing migration")
	if explicit == "" {
		scope = scope.normalized()
		if !scope.all() {
			ui.Field("Scope", scope.label())
		}
	}
	progress := startMigrationProgress()
	defer progress.stop()
	held := map[string]bool{}
	for {
		p, cleanup, err := planPlayerMigration(doom, data, explicit, scope, held, progress)
		if err != nil {
			return p, cleanup, err
		}
		retry := false
		for folder := range p.needed {
			if p.converting[folder] && !held[folder] {
				held[folder] = true
				retry = true
			}
		}
		if !retry {
			if !p.ready() {
				ui.Section("Migrating content")
				p.reportDeferred()
			}
			if !p.ready() && len(p.Deferred) == 0 && len(p.Skipped) == 0 && len(p.Unchanged) == 0 {
				ui.OK("No earlier content needs migration.")
			}
			return p, cleanup, nil
		}
		cleanup()
	}
}

func planPlayerMigration(doom, data, explicit string, scope migrationScope, held map[string]bool, progress *migrationProgress) (*migrationPlan, func(), error) {
	if data == "" || !plainPath(data) {
		return nil, func() {}, fmt.Errorf("unavailable Snapmap+ data directory")
	}
	if explicit == "" {
		scope = scope.normalized()
	} else {
		scope = migrationScope{}
	}
	p := &migrationPlan{Doom: doom, Scope: scope, progress: progress, data: data, destinations: map[string]int{}, held: held, needed: map[string]bool{}, converting: map[string]bool{}}
	for _, home := range p.legacyHomes() {
		p.Roots = append(p.Roots, home)
	}
	if explicit != "" {
		abs, err := filepath.Abs(explicit)
		if err != nil {
			return nil, func() {}, err
		}
		explicit = abs
		p.Export = explicit
		if plainPath(explicit) {
			if info, statErr := os.Lstat(explicit); statErr == nil && info.IsDir() {
				p.ExportDir = true
			}
		}
	} else if scope.Rawmaps {
		p.RawmapDirs = p.configuredRawmapDirs()
	}
	pending := migrationJournal(data)
	if !plainPath(pending) {
		return nil, func() {}, fmt.Errorf("linked migration journal %s", pending)
	}
	if earlierPathExists(pending) && !emptyMigrationJournal(pending) {
		archiveStale := func(reason string) error {
			dst, err := archiveStaleMigrationJournal(pending)
			if err != nil {
				return fmt.Errorf("previous migration journal %s is stale (%s) and could not be archived: %w", pending, reason, err)
			}
			ui.Warn("Archived stale migration journal to %s (%s); planning a fresh migration.", dst, reason)
			return nil
		}
		file := filepath.Join(pending, "plan.json")
		if !plainPath(file) {
			return nil, func() {}, fmt.Errorf("linked migration plan %s", file)
		}
		body, readErr := os.ReadFile(file)
		if readErr != nil {
			if err := archiveStale(fmt.Sprintf("could not read plan.json: %v", readErr)); err != nil {
				return nil, func() {}, err
			}
		} else {
			var existing migrationPlan
			if uerr := json.Unmarshal(body, &existing); uerr != nil {
				if err := archiveStale(fmt.Sprintf("corrupt plan.json: %v", uerr)); err != nil {
					return nil, func() {}, err
				}
			} else {
				existing.data, existing.work = data, pending
				existing.journalHash = journalHash(body)
				if ierr := existing.inspect(true, nil); ierr != nil {
					if err := archiveStale(ierr.Error()); err != nil {
						return nil, func() {}, err
					}
				} else {
					sameExport := (existing.Export == "" && p.Export == "") || (samePath(existing.Export, p.Export) && existing.ExportDir == p.ExportDir)
					if !samePathSlice(existing.Roots, p.Roots) || !samePathSlice(existing.RawmapDirs, p.RawmapDirs) || !sameExport || existing.Scope != p.Scope {
						return nil, func() {}, fmt.Errorf("another migration is pending; run its original command to finish")
					}
					return &existing, func() {}, nil
				}
			}
		}
	}
	var tmpRoot string
	usedCacheTmp := false
	if !plainPath(os.TempDir()) {
		tmpRoot = installerCacheDir(data)
		if !plainPath(tmpRoot) {
			return nil, func() {}, fmt.Errorf("linked temporary directory %s", tmpRoot)
		}
		if err := os.MkdirAll(tmpRoot, 0o700); err != nil {
			return nil, func() {}, err
		}
		usedCacheTmp = true
	}
	tmp, err := os.MkdirTemp(tmpRoot, "snapmap-migration-*")
	if err != nil {
		if usedCacheTmp {
			removeIfEmpty(tmpRoot)
			removeIfEmpty(filepath.Join(data, "cache"))
		}
		return nil, func() {}, err
	}
	cleanup := func() {
		os.RemoveAll(tmp)
		if usedCacheTmp {
			removeIfEmpty(tmpRoot)
			removeIfEmpty(filepath.Join(data, "cache"))
		}
	}
	p.work = tmp
	pins := newEarlierPins(data, doom, nil)
	p.pins = pins
	if explicit == "" {
		pins.keepMissing = p.keepMissingPins
	}
	progress.step("Checking mod libraries and settings")
	pins.placements, err = p.readPlacements()
	if err != nil {
		ui.Warn("Could not read earlier placement inventory (%v); continuing without it.", err)
		p.skipItem("earlier placement inventory", filepath.Join(data, "cache", "legacy-placements.json"), err)
		pins.placements = &earlierPlacements{plan: p, owners: map[string]*earlierOwner{}, byName: map[string][]string{}, staged: map[string]string{}}
		err = nil
	}
	defer pins.close()
	pins.output = filepath.Join(tmp, "pins")
	for _, home := range p.legacyHomes() {
		if !samePath(home, data) {
			for _, sub := range []string{"mods", "overrides"} {
				pins.libraries = append(pins.libraries, filepath.Join(home, sub))
			}
		}
	}
	if explicit != "" {
		progress.step("Checking selected export")
		if !plainPath(explicit) {
			err = fmt.Errorf("cannot read export %s", explicit)
		} else if p.ExportDir {
			pins.keepMissing = p.keepMissingPins
			pins.placements.preview = p.stagePlacementOwners
			err = p.externalRawmapDir(explicit, true, pins)
		} else if !isRegular(explicit) {
			err = fmt.Errorf("cannot read export %s", explicit)
		} else if err = p.previewPlacementOwners(explicit); err == nil {
			switch strings.ToLower(filepath.Ext(explicit)) {
			case ".zip":
				err = p.document(explicit, explicit, "", true, pins)
			case ".json", ".rawmap":
				if strings.HasSuffix(strings.ToLower(explicit), ".meta.json") {
					err = fmt.Errorf("choose the prefab file beside %s", explicit)
				} else {
					err = p.document(explicit, explicit, "", false, pins)
				}
			default:
				err = fmt.Errorf("choose a Snapmap+ JSON, rawmap or ZIP file")
			}
		}
	} else {
		if scope.Mods {
			cp := p.checkpoint()
			if serr := p.preferences(); serr != nil {
				p.rollback(cp)
				p.keepOverrides = true
				ui.Warn("Could not prepare settings migration (%v); continuing with remaining content.", serr)
				p.skipItem("settings", filepath.Join(data, "config.json"), serr)
			}
			cp = p.checkpoint()
			if serr := p.mods(); serr != nil {
				p.rollback(cp)
				ui.Warn("Could not prepare mod migration (%v); continuing with remaining content.", serr)
				p.skipItem("mods", filepath.Join(data, "mods"), serr)
			}
			cp = p.checkpoint()
			if serr := p.pins.placements.save(); serr != nil {
				p.rollback(cp)
				ui.Warn("Could not save earlier placement inventory (%v); continuing.", serr)
				p.skipItem("earlier placement inventory", filepath.Join(data, "cache", "legacy-placements.json"), serr)
			}
		}
		if scope.anyDocuments() {
			progress.step("Checking maps, rawmaps and prefabs")
			p.selfHealed = true
			_ = p.restoreCacheFromArchives(pins)
			cp := p.checkpoint()
			if serr := p.documents(pins); serr != nil {
				p.rollback(cp)
				ui.Warn("Could not prepare maps, rawmaps and prefabs migration (%v); continuing with remaining content.", serr)
				p.skipItem("maps, rawmaps and prefabs", data, serr)
			}
			_ = p.cleanSpuriousMigratedMaps(pins)
		}
		if scope.Maps && doom != "" {
			progress.step("Checking DOOM save slots")
			cp := p.checkpoint()
			if serr := p.native(pins); serr != nil {
				p.rollback(cp)
				ui.Warn("Could not check DOOM save slots (%v); continuing with remaining content.", serr)
				p.skipItem("DOOM save slots", doom, serr)
			}
		}
	}
	if err == nil && explicit == "" && scope.all() {
		progress.step("Checking earlier mod builds")
		cp := p.checkpoint()
		if serr := p.retireBuildHistory(); serr != nil {
			p.rollback(cp)
			ui.Warn("Could not retire earlier mod builds (%v); continuing.", serr)
		}
	}
	if err == nil && earlierPathExists(pins.output) {
		err = p.transferTree(pins.output, data, "Mods", false)
	}
	if err == nil {
		err = p.compactNoopChanges()
	}
	if err == nil {
		err = p.prepareBackupDir()
	}
	if err != nil {
		cleanup()
		return nil, func() {}, err
	}
	return p, cleanup, nil
}

type configUpdate struct {
	next, current    []byte
	adopt, keepLoose bool
}

// The current file always wins. In its absence, look for the first supported
// legacy file, in the same order for the interactive prompt and the plan.
func (p *migrationPlan) configUpdate(preview bool) configUpdate {
	hasLoose := false
	for _, home := range p.legacyHomes() {
		if earlierPathExists(filepath.Join(home, "overrides")) || earlierPathExists(filepath.Join(home, "strings")) {
			hasLoose = true
			break
		}
	}
	if !hasLoose && p.Doom != "" && earlierPathExists(filepath.Join(p.Doom, "base", "overrides")) {
		hasLoose = true
	}
	var result configUpdate
	for _, home := range p.legacyHomes() {
		src := filepath.Join(home, "config.json")
		adopt := !samePath(home, p.data)
		var body []byte
		var err error
		if !plainPath(src) {
			err = fmt.Errorf("linked or inaccessible path")
		} else {
			var f *os.File
			f, err = os.Open(src)
			if errors.Is(err, fs.ErrNotExist) {
				continue
			}
			if err == nil {
				body, err = io.ReadAll(io.LimitReader(f, maxConfigBytes+1))
				f.Close()
			}
		}
		keep, supported := hasLoose, false
		var next []byte
		if err == nil {
			next, keep, supported, err = migratePlayerConfig(body, hasLoose)
		}
		if !supported {
			if !preview {
				if err == nil {
					err = fmt.Errorf("unsupported or ambiguous preferences")
				}
				ui.Warn("Left %s unchanged (%v).", src, err)
			}
			if adopt {
				result.keepLoose = hasLoose
				continue
			}
			return configUpdate{keepLoose: keep}
		}
		if !preview && keep {
			ui.Note("Loose overrides were left in place because overrides.user_enabled is off in config.json. Enable it or move them into mods/ to use them.")
		}
		if !adopt && bytes.Equal(body, next) {
			next = nil
		}
		return configUpdate{next: next, current: body, adopt: adopt, keepLoose: keep}
	}
	return result
}

func (p *migrationPlan) preferences() error {
	cfg := p.configUpdate(false)
	p.keepOverrides = cfg.keepLoose
	pins := filepath.Join(p.data, "pinned.json")
	var retire string
	if plainPath(pins) && isRegular(pins) {
		raw, err := os.ReadFile(pins)
		if err != nil {
			p.skipItem("pinned.json", pins, err)
		} else if err = cfg.foldAssetPins(raw, p.data); err != nil {
			p.skipItem("pinned.json", pins, err)
		} else {
			retire = journalHash(raw)
		}
	}
	if cfg.next != nil {
		file := filepath.Join(p.data, "config.json")
		if err := p.putBytes(file, cfg.next, "Mods", !cfg.adopt); err != nil {
			p.keepOverrides = true
			ui.Warn("Could not stage updated config.json. Kept it and its loose overrides: %v.", err)
			p.skipItem("config.json", file, err)
			return nil
		}
	}
	if retire != "" {
		return p.record(pins, retire, "", "", "Mods")
	}
	return nil
}

func (p *migrationPlan) ready() bool {
	return len(p.Changes) > 0 || samePath(p.work, migrationJournal(p.data))
}

func (p *migrationPlan) consent(yes bool) bool {
	ui.LazySection("Before migration")
	if samePath(p.work, migrationJournal(p.data)) {
		ui.Note("Resume the interrupted migration.")
	} else if !yes {
		preview := p.modPreview()
		ui.Field("Items to migrate", fmt.Sprint(len(preview.Names)+p.Maps+p.Prefabs))
		if preview.Settings {
			ui.field("Settings", "Update config.json", ansiCyan)
		}
		if preview.Shared {
			ui.field("Shared mod data", "Update", ansiCyan)
		}
	}
	if len(p.VanillaMaps) > 0 {
		ui.field("Make vanilla", strings.Join(p.VanillaMaps, "\n"), ansiYellow)
		ui.Note("These maps and prefabs will keep their stock content and lose their earlier mod content.")
	}
	if len(p.PrefabStock) > 0 {
		ui.field("Uses DOOM files", strings.Join(p.PrefabStock, "\n"), ansiCyan)
		ui.Note("Earlier mod files are missing, and DOOM's own files provide everything these prefabs took from them. They need no mod now.")
	}
	if len(p.PrefabMissing) > 0 {
		ui.field("Missing a mod", strings.Join(p.PrefabMissing, "\n"), ansiYellow)
		ui.Note("Earlier mod files are missing. These prefabs keep everything they place, and the Prefabs tab names the mod each one needs.")
		if p.BackupDir != "" {
			ui.Note("To convert one from its original mod files later, restore them, copy the prefab back from the pre-1.0 backup and run the installer again.")
		}
	}
	prompt := "Continue with migration?"
	if p.BackupDir != "" {
		prompt = fmt.Sprintf("Untouched pre-1.0 files will be backed up to\n  %s\nbefore anything changes. Continue?", p.BackupDir)
	}
	return confirm(yes, prompt)
}

func (p *migrationPlan) commit() error {
	if !p.ready() {
		return nil
	}
	unlock, err := lockMigration(p.data)
	if err != nil {
		return err
	}
	defer unlock()
	p.progress = startMigrationProgress()
	defer p.progress.stop()
	p.progress.step("Preparing migration")
	if samePath(p.work, migrationJournal(p.data)) {
		hash, err := migrationFileHash(filepath.Join(p.work, "plan.json"))
		if err != nil || hash != p.journalHash {
			return fmt.Errorf("the pending migration changed before confirmation; run the command again")
		}
	} else if err := p.persist(); err != nil {
		return err
	}
	return p.apply()
}

func convertWithConsent(data, file string, yes bool) error {
	return convertWithConsentDoom("", data, file, yes)
}

func convertWithConsentDoom(doom, data, file string, yes bool) error {
	if doom == "" {
		doom = earlierInstallDir(data)
		if doom == "" && samePath(data, appDataDir()) {
			if found, err := resolveDoom(""); err == nil {
				doom = found
			}
		}
	}
	plan, done, err := preparePlayerMigration(doom, data, file)
	defer done()
	if err != nil {
		var missing *missingEarlierPins
		var prototype unavailablePrototype
		var catalog prefabCatalogError
		switch {
		case errors.As(err, &catalog):
			err = catalog
		case errors.As(err, &missing):
			err = fmt.Errorf("restore this export's original mod files and try again")
		case errors.As(err, &prototype):
			err = fmt.Errorf("this export uses an unrecognized earlier mod record")
		}
		return &migrationFileError{file, err}
	}
	if !plan.ready() {
		return nil
	}
	if !plan.consent(yes) {
		ui.Skip("Migration cancelled.")
		return nil
	}
	return plan.commit()
}

// cmdMigrate runs pre-1.0 data migration directly, for players already on 1.0 or wanting to
// migrate one category (--mods, --maps, --rawmaps, --prefabs) or one file or folder in isolation.
func cmdMigrate(f flags, args []string) error {
	var files []string
	for i := 0; i < len(args); i++ {
		switch args[i] {
		case "--doom", "--local", "--release", "--token":
			i++
		case "--mods", "--maps", "--rawmaps", "--prefabs", "--yes", "-y", "--no-self", "--force", "--beta", "--plain":
		default:
			if strings.HasPrefix(args[i], "-") {
				return fmt.Errorf("unknown migrate option %q (use --mods, --maps, --rawmaps, --prefabs, --doom or --yes)", args[i])
			}
			files = append(files, args[i])
		}
	}
	scope := migrationScope{Mods: f.mods, Maps: f.maps, Rawmaps: f.rawmaps, Prefabs: f.prefabs}
	if len(files) > 0 {
		if scope.Mods || scope.Maps || scope.Rawmaps || scope.Prefabs {
			return fmt.Errorf("cannot combine a file or folder path with --mods, --maps, --rawmaps or --prefabs")
		}
		if checkDoomRunning() {
			return fmt.Errorf("DOOM is running -- close it and run this again")
		}
		for _, target := range files {
			if err := convertWithConsentDoom(f.doom, appDataDir(), target, f.yes); err != nil {
				return err
			}
		}
		return nil
	}
	if checkDoomRunning() {
		return fmt.Errorf("DOOM is running -- close it and run this again (Snapmap+'s data can't be migrated while the game has it open)")
	}
	data := appDataDir()
	if data == "" {
		return fmt.Errorf("couldn't find your local app-data folder (the LOCALAPPDATA environment variable is not set)")
	}
	doom := f.doom
	if doom == "" {
		if rec, err := loadRecord(); err == nil && rec.DoomPath != "" {
			doom = rec.DoomPath
		} else if found, err := resolveDoom(""); err == nil {
			doom = found
		}
	}
	if doom == "" && scope.normalized().Maps {
		ui.Warn("DOOM folder was not found -- skipping DOOM save slots and base overrides (pass --doom to include them).")
	}
	plan, done, err := preparePlayerMigrationWithScope(doom, data, "", scope)
	defer done()
	if err != nil {
		return err
	}
	if !plan.ready() {
		return nil
	}
	if !plan.consent(f.yes) {
		ui.Skip("Migration cancelled.")
		return nil
	}
	return plan.commit()
}
