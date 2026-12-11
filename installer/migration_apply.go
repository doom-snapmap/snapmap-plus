package main

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

// Each player item owns all of its destination, companion and retirement changes.
// Paths can repeat across different libraries, so names are only for display.
type migrationBatch struct {
	item    *migrationItem
	changes []int
	err     error
}

type migrationRun struct {
	byChange []*migrationBatch
	items    []*migrationBatch
	prepare  migrationBatch
	retire   migrationBatch
}

func (p *migrationPlan) newMigrationRun() *migrationRun {
	run := &migrationRun{byChange: make([]*migrationBatch, len(p.Changes))}
	byPath := make(map[string]*migrationBatch)
	for _, stage := range []string{"Mods", "Maps", "Prefabs"} {
		for i, change := range p.Changes {
			if change.Stage != stage {
				continue
			}
			batch := &run.prepare
			if item := change.Item; item != nil && item.Path != "" {
				key := strings.ToLower(filepath.Clean(item.Path))
				batch = byPath[key]
				if batch == nil {
					batch = &migrationBatch{item: item}
					run.items = append(run.items, batch)
					byPath[key] = batch
				}
			}
			batch.changes = append(batch.changes, i)
			run.byChange[i] = batch
		}
	}
	// Old journals without item identities retain the original stage sequence.
	// In a new journal, keep shared history and recovery files until all dependent
	// items have committed. Shared cache installs have to precede those items.
	if len(run.items) != 0 {
		keep := run.prepare.changes[:0]
		for _, i := range run.prepare.changes {
			if p.Changes[i].After == "" {
				run.retire.changes = append(run.retire.changes, i)
				run.byChange[i] = &run.retire
			} else {
				keep = append(keep, i)
			}
		}
		run.prepare.changes = keep
	}
	return run
}

// Shared prerequisites and journal integrity failures still stop the transaction.
func (run *migrationRun) itemFailure(i int, err error) error {
	if run == nil || run.byChange[i].item == nil {
		return err
	}
	if batch := run.byChange[i]; batch.err == nil {
		batch.err = err
	}
	return nil
}

func (p *migrationPlan) applyMigrationItems(run *migrationRun) error {
	// Place scan outcomes alongside their peers without changing the order of writes.
	notices := p.itemNotices()
	byKind := make(map[string][]migrationNotice)
	for _, note := range notices {
		byKind[note.Item.Kind] = append(byKind[note.Item.Kind], note)
	}
	reportKind := func(kind string) {
		for _, note := range byKind[kind] {
			ui.migrationResult(note.Item, note.Status, note.Reason)
		}
		delete(byKind, kind)
	}
	// Also show categories with no writable items, including on a shared storage error.
	defer func() {
		for _, note := range notices {
			reportKind(note.Item.Kind)
		}
	}()
	if len(run.prepare.changes) > 0 {
		p.progress.step("Updating migration files")
		if _, err := p.applyBatch(&run.prepare); err != nil {
			return err
		}
	}

	var failed int
	if len(run.items) > 0 {
		p.progress.step("Migrating content")
	}
	for _, batch := range run.items {
		item := *batch.item
		reportKind(item.Kind)
		p.progress.detail(item.Name)
		changed := false
		if batch.err == nil {
			changed, batch.err = p.applyBatch(batch)
		}
		switch {
		case batch.err != nil:
			failed++
			ui.migrationResult(item, "FAILED", batch.err.Error())
		case changed && item.VanillaReason != "":
			ui.migrationResult(item, "MADE VANILLA", item.VanillaReason)
		case changed:
			ui.migrationResult(item, "MIGRATED", "")
		default:
			ui.migrationResult(item, "SKIPPED", "Already migrated.")
		}
	}
	if failed == 1 {
		return fmt.Errorf("one item could not finish migrating. Its journal was kept for retry")
	}
	if failed > 1 {
		return fmt.Errorf("%d items could not finish migrating. The journal was kept for retry", failed)
	}

	if len(run.retire.changes) > 0 {
		p.progress.step("Retiring earlier files")
		_, err := p.applyBatch(&run.retire)
		return err
	}
	return nil
}

func (p *migrationPlan) applyBatch(batch *migrationBatch) (bool, error) {
	changed := false
	for _, index := range batch.changes {
		c := p.Changes[index]
		if batch.item == nil {
			p.progress.detail(filepath.Base(c.Path))
		}
		current, err := migrationFileHashRetry(c.Path)
		if err != nil {
			return changed, err
		}
		if current == c.After {
			continue
		}
		if current != c.Before {
			return changed, fmt.Errorf("%s was edited during migration", c.Path)
		}
		if c.Move != "" {
			if err = os.MkdirAll(filepath.Dir(c.Path), 0755); err == nil {
				err = retryMigrationAccess(func() error { return moveMigrationFile(c.Move, c.Path) })
			}
		} else if c.After == "" {
			err = retryMigrationAccess(func() error { return removeMigrationFile(c.Path) })
		} else {
			err = copyMigrationFile(filepath.Join(p.work, fmt.Sprintf("new-%d", index)), c.Path, c.Before)
		}
		if err != nil {
			return changed, fmt.Errorf("could not update %s: %w", c.Path, err)
		}
		changed = true
	}
	for _, index := range batch.changes {
		c := p.Changes[index]
		got, err := migrationFileHashRetry(c.Path)
		if err != nil {
			return changed, err
		}
		if got != c.After {
			return changed, fmt.Errorf("could not verify %s", c.Path)
		}
	}
	return changed, nil
}
