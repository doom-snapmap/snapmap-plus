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
	ui.Section("Checking earlier content")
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
			p.reportDeferred()
			if !p.ready() && len(p.Deferred) == 0 && len(p.Skipped) == 0 {
				ui.OK("No earlier content needs migration.")
				if p.alreadyUpdatedSaves > 0 {
					ui.Note("%d earlier My Maps save(s) already have updated copies in %s (My Maps opens them automatically).",
						p.alreadyUpdatedSaves, filepath.Join(data, "rawmaps", "Updated saves"))
				}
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
				if ierr := existing.inspect(true); ierr != nil {
					if err := archiveStale(ierr.Error()); err != nil {
						return nil, func() {}, err
					}
				} else {
					sameExport := (existing.Export == "" && p.Export == "") || samePath(existing.Export, p.Export)
					if !samePathSlice(existing.Roots, p.Roots) || !sameExport || existing.Scope != p.Scope {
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
		if !plainPath(explicit) || !isRegular(explicit) {
			err = fmt.Errorf("cannot read export %s", explicit)
		} else if err = p.previewPlacementOwners(explicit); err == nil {
			switch strings.ToLower(filepath.Ext(explicit)) {
			case ".zip":
				err = p.document(explicit, explicit, "", true, pins)
			case ".json":
				if strings.HasSuffix(strings.ToLower(explicit), ".meta.json") {
					err = fmt.Errorf("choose the prefab file beside %s", explicit)
				} else {
					err = p.document(explicit, explicit, "", false, pins)
				}
			default:
				err = fmt.Errorf("choose a Snapmap+ JSON or ZIP file")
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

func (p *migrationPlan) preferences() error {
	file := filepath.Join(p.data, "config.json")
	if !plainPath(file) {
		p.keepOverrides = true
		ui.Warn("Skipped linked config.json and its loose overrides.")
		return nil
	}
	src := file
	adopted := false
	f, err := os.Open(src)
	if errors.Is(err, fs.ErrNotExist) {
		for _, home := range p.legacyHomes() {
			if samePath(home, p.data) {
				continue
			}
			cand := filepath.Join(home, "config.json")
			if !plainPath(cand) || !isRegular(cand) {
				continue
			}
			if lf, lerr := os.Open(cand); lerr == nil {
				f, err, src, adopted = lf, nil, cand, true
				break
			}
		}
		if errors.Is(err, fs.ErrNotExist) {
			return nil
		}
	}
	var body []byte
	if err == nil {
		defer f.Close()
		body, err = io.ReadAll(io.LimitReader(f, maxConfigBytes+1))
	}
	if err != nil {
		p.keepOverrides = true
		ui.Warn("Could not read %s. Kept it and its loose overrides: %v.", src, err)
		return nil
	}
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
	next, keepLoose, err := migratePlayerConfig(body, hasLoose)
	p.keepOverrides = keepLoose
	if err != nil {
		p.keepOverrides = true
		ui.Warn("Kept config.json and its loose overrides: %v.", err)
		return nil
	}
	if keepLoose {
		ui.Note("Loose overrides were left in place because overrides.user_enabled is off in config.json; enable it or move them into mods/ to use them.")
	}
	if adopted || !bytes.Equal(body, next) {
		if err := p.putBytes(file, next, "Mods", !adopted); err != nil {
			p.keepOverrides = true
			ui.Warn("Could not stage updated config.json; kept it and its loose overrides: %v.", err)
			p.skipItem("config.json", file, err)
			return nil
		}
	}
	return nil
}

func (p *migrationPlan) ready() bool {
	return len(p.Changes) > 0 || samePath(p.work, migrationJournal(p.data))
}

func showMigrationCount(label string, n int, names []string) {
	color := ansiGrey
	if n > 0 {
		color = ansiCyan
	}
	value := fmt.Sprint(n)
	if len(names) > 0 {
		value += "\n" + strings.Join(names, "\n")
	}
	ui.field(label, value, color)
}

func (p *migrationPlan) consent(yes bool) bool {
	ui.Section("Migration summary")
	if samePath(p.work, migrationJournal(p.data)) {
		ui.Note("Resume the interrupted migration.")
	} else {
		preview := p.modPreview()
		showMigrationCount("Mods", len(preview.Names), preview.Names)
		if preview.Settings {
			ui.field("Settings", "Update config.json", ansiCyan)
		}
		if preview.Shared {
			ui.field("Shared mod data", "Update", ansiCyan)
		}
		showMigrationCount("Maps and rawmaps", p.Maps, nil)
		showMigrationCount("Prefabs", p.Prefabs, nil)
	}
	if len(p.VanillaMaps) > 0 {
		ui.field("Make vanilla", strings.Join(p.VanillaMaps, "\n"), ansiYellow)
		ui.Note("Earlier mod files are missing. These maps and prefabs will lose their mod content and keep their stock content.")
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
	if len(p.Skipped) > 0 {
		names := make([]string, 0, len(p.Skipped))
		for _, s := range p.Skipped {
			names = append(names, s.Name)
		}
		ui.field("Skipped (untouched)", strings.Join(names, "\n"), ansiYellow)
		ui.Note("These items could not be migrated and were left untouched; the rest will still migrate.")
	}
	if len(p.Deferred) > 0 {
		ui.field("Kept as they are", fmt.Sprint(len(p.Deferred)), ansiYellow)
		ui.Note("These earlier items were not updated; each is named above with its reason. The rest will still migrate.")
	}
	if p.BackupDir != "" {
		ui.PathField("Pre-1.0 backup", p.BackupDir)
	}
	if yes {
		if p.BackupDir != "" {
			ui.Note("Untouched pre-1.0 files will be backed up to %s before anything changes.", p.BackupDir)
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
	plan, done, err := preparePlayerMigration(earlierInstallDir(data), data, file)
	defer done()
	if err != nil {
		var missing *missingEarlierPins
		var prototype unavailablePrototype
		var catalog prefabCatalogError
		if errors.As(err, &catalog) {
			return catalog
		}
		if errors.As(err, &missing) {
			return fmt.Errorf("restore this export's original mod files and try again")
		}
		if errors.As(err, &prototype) {
			return fmt.Errorf("this export uses an unrecognized earlier mod record")
		}
		return err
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
// migrate one category (--mods, --maps, --rawmaps, --prefabs) or one file in isolation.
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
	if len(files) > 1 {
		return fmt.Errorf("choose at most one map, prefab or export file to migrate")
	}
	if len(files) == 1 {
		if scope.Mods || scope.Maps || scope.Rawmaps || scope.Prefabs {
			return fmt.Errorf("cannot combine a file path with --mods, --maps, --rawmaps or --prefabs")
		}
		if checkDoomRunning() {
			return fmt.Errorf("DOOM is running -- close it and run this again")
		}
		return convertWithConsent(appDataDir(), files[0], f.yes)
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
