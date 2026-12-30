package main

import (
	"errors"
	"fmt"
	"path/filepath"
	"strings"
	"unicode/utf8"
)

type migrationFileError struct {
	file string
	err  error
}

func (e *migrationFileError) Error() string { return fmt.Sprintf("%s: %v", e.file, e.err) }
func (e *migrationFileError) Unwrap() error { return e.err }

func (c *console) commandError(err error) {
	var e *migrationFileError
	if errors.As(err, &e) {
		c.migrationResult(migrationItem{Kind: "Export", Name: filepath.Base(e.file), Path: e.file}, "FAILED", e.err.Error())
		return
	}
	c.Fail("%v", err)
}

// One player item can own several file changes, including a ZIP or a prefab sidecar.
// Path identifies the item across planning, confirmation and journal recovery.
type migrationItem struct {
	Kind          string
	Name          string
	Path          string
	VanillaReason string `json:",omitempty"`
}

type migrationNotice struct {
	Item   migrationItem
	Reason string
	Status string
}

// The command owns the tally until installation, self-update and error output have finished.
type migrationTally map[string][4]int

func (c *console) beginMigration() {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.migration = make(migrationTally)
}

func (c *console) finishCommand(err error) {
	if err != nil {
		c.commandError(err)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	tally := c.migration
	c.migration = nil
	if tally == nil {
		return
	}
	w := c.stdout()
	c.pending = "Migration summary"
	c.flushPending(w)
	c.writeLines(w, indent+fmt.Sprintf("%-10s %8s %12s %8s %8s", "", "Migrated", "Made vanilla", "Skipped", "Failed"))
	printRow := func(label string, counts [4]int) {
		line := indent + fmt.Sprintf("%-10s", label)
		widths := [...]int{8, 12, 8, 8}
		for i, color := range []string{ansiGreen, ansiYellow, ansiYellow, ansiRed} {
			if counts[i] == 0 {
				color = ansiGrey
			}
			line += " " + c.paint(w, color, fmt.Sprintf("%*d", widths[i], counts[i]))
		}
		c.writeLines(w, line)
	}
	var total [4]int
	for _, kind := range []string{"Mod", "Map", "Rawmap", "Prefab", "Export", "Other"} {
		counts, ok := tally[kind]
		if !ok {
			continue
		}
		label := kind
		if kind != "Other" {
			label += "s"
		}
		printRow(label, counts)
		for i, n := range counts {
			total[i] += n
		}
	}
	printRow("Total", total)
}

func (p *migrationPlan) describeItem(kind, name, path string) migrationItem {
	if name == "" {
		name = filepath.Base(path)
	}
	for _, home := range p.Roots {
		rel, err := filepath.Rel(home, path)
		if err != nil || !filepath.IsLocal(rel) {
			continue
		}
		dir, rest, _ := strings.Cut(filepath.ToSlash(rel), "/")
		switch strings.ToLower(dir) {
		case "mods", "overrides":
			if kind == "" {
				kind = "Mod"
			}
		case "rawmaps", "rawmap.json", "rawmap.zip":
			kind = "Rawmap"
		case "prefabs":
			kind = "Prefab"
		case "maps":
			kind = "Map"
		}
		if rest != "" && filepath.Base(path) == name {
			name = rest
		}
		break
	}
	if kind != "Prefab" && p.inRawmapDir(path) {
		kind = "Rawmap"
	}
	if kind == "" {
		kind = "Item"
	}
	return migrationItem{Kind: kind, Name: name, Path: path}
}

func (p *migrationPlan) markItem(item migrationItem, start int) {
	cache := filepath.Join(p.data, "cache")
	slotRecords := filepath.Join(cache, "migrated-saves")
	for i := start; i < len(p.Changes); i++ {
		// Pinned content and recovery archives can serve several items. Only the
		// native-save receipts in the cache are private to an individual slot.
		path := p.Changes[i].Path
		if under(cache, path) && !under(slotRecords, path) {
			continue
		}
		p.Changes[i].Item = &item
	}
}

func (p *migrationPlan) unchangedItem(kind, name, path, reason string) {
	p.Unchanged = append(p.Unchanged, migrationNotice{p.describeItem(kind, name, path), reason, "SKIPPED"})
}

func (p *migrationPlan) failedChecks() int {
	n := 0
	for _, entry := range p.Skipped {
		if !entry.Kept {
			n++
		}
	}
	return n
}

// Report only the final plan. Checking dependencies can cause the planner to discard a
// pass, and a later editor-catalog pass can still change a mod that initially looked current.
func (p *migrationPlan) itemNotices() []migrationNotice {
	var notices []migrationNotice
	seen := make(map[string]bool)
	for _, c := range p.Changes {
		if c.Item != nil {
			seen[strings.ToLower(c.Item.Path)] = true
		}
	}
	emit := func(item migrationItem, status, reason string) {
		notices = append(notices, migrationNotice{item, reason, status})
		seen[strings.ToLower(item.Path)] = true
	}
	for _, entry := range p.Skipped {
		status := "FAILED"
		if entry.Kept {
			status = "SKIPPED"
		}
		emit(p.describeItem(entry.Kind, entry.Name, entry.Path), status, entry.Reason)
	}
	for _, note := range p.Deferred {
		info, known := p.DeferredItems[note]
		if !known {
			path, reason, _ := strings.Cut(note, ": ")
			info = migrationNotice{p.describeItem("", "", path), reason, "SKIPPED"}
		}
		emit(info.Item, "SKIPPED", info.Reason)
	}
	for _, entry := range p.Unchanged {
		if !seen[strings.ToLower(entry.Item.Path)] {
			emit(entry.Item, "SKIPPED", entry.Reason)
		}
	}
	return notices
}

func (p *migrationPlan) reportDeferred() {
	for _, note := range p.itemNotices() {
		ui.migrationResult(note.Item, note.Status, note.Reason)
	}
}

func (c *console) migrationResult(item migrationItem, status, reason string) {
	c.mu.Lock()
	defer c.mu.Unlock()
	w := c.writer(status == "FAILED")
	color, column := ansiYellow, 2
	switch status {
	case "MIGRATED":
		color, column = ansiGreen, 0
	case "MADE VANILLA":
		color, column = ansiYellow, 1
	case "FAILED":
		color, column = ansiRed, 3
	}
	if c.migration != nil {
		kind := item.Kind
		switch kind {
		case "Mod", "Map", "Rawmap", "Prefab", "Export":
		default:
			kind = "Other"
		}
		row := c.migration[kind]
		row[column]++
		c.migration[kind] = row
	}
	name := modPreviewLabel(item.Name)
	kind := modPreviewLabel(item.Kind)
	label := fmt.Sprintf("%-7s %s", kind, name)
	dots := strings.Repeat(".", max(2, 48-utf8.RuneCountInString(label)))
	row := indent + c.paint(w, ansiGrey, fmt.Sprintf("%-7s", kind)) + " " + name +
		" " + c.paint(w, ansiGrey, dots) + " " + c.paint(w, color, status)
	lines := []string{row}
	showPath := status == "FAILED" && filepath.IsAbs(item.Path)
	if showPath {
		reason = strings.ReplaceAll(reason, item.Path+string(filepath.Separator), "")
		reason = strings.ReplaceAll(reason, item.Path, filepath.Base(item.Path))
	}
	if reason != "" {
		lines = append(lines, markerIndent+modPreviewLabel(reason))
	}
	if showPath {
		lines = append(lines, markerIndent+c.paint(w, ansiGrey, modPreviewLabel(item.Path)))
	}
	c.emitLocked(status == "FAILED", lines...)
}
