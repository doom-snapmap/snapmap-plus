package main

import (
	"io"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func TestMigrationShowsCurrentWorkAndStopsBeforeConsent(t *testing.T) {
	oldUI, oldInput := ui, confirmationInput
	t.Cleanup(func() { ui, confirmationInput = oldUI, oldInput })
	c, output := testConsole(false)
	ui = c
	progress := startMigrationProgress()
	progress.step("Checking DOOM save slots")
	progress.detail("Map\nTitle")
	progress.report(time.Now().Add(8 * time.Second))
	progress.stop()
	if !strings.Contains(output.String(), "Checking DOOM save slots  Map Title  (8s)") {
		t.Fatal(output.String())
	}

	p := &migrationPlan{data: t.TempDir(), work: t.TempDir(), Maps: 1}
	p.keepMissingPins(filepath.Join(t.TempDir(), "Room.json"), &missingEarlierPins{items: []missingEarlierPin{
		{mod: "doors", build: strings.Repeat("a", 64)}, {mod: "doors", build: strings.Repeat("b", 64)},
	}})
	p.reportDeferred()
	confirmationInput = func() io.ReadCloser { return io.NopCloser(strings.NewReader("n\n")) }
	if p.consent(false) {
		t.Fatal("accepted a declined migration")
	}
	screen := output.String()
	if !strings.Contains(screen, fieldLabel("Items to migrate")+"1") ||
		!strings.Contains(screen, "Room.json") || !strings.Contains(screen, "SKIPPED") ||
		!strings.Contains(screen, "Original mod files unavailable: doors\n") ||
		!strings.HasSuffix(strings.TrimSpace(screen), "Continue with migration? [Y/N]") ||
		strings.Contains(screen, "file change") || strings.Contains(screen, p.data) ||
		strings.Contains(screen, strings.Repeat("a", 64)) || strings.ContainsAny(screen, "\r\x1b") {
		t.Fatal(screen)
	}
}

func TestTerminalClearsActivityBeforeWritingResult(t *testing.T) {
	c, b := testConsole(true)
	c.activity("Reading a map")
	c.OK("Done")
	if !strings.Contains(b.String(), "\r\x1b[2K") || c.activityOn {
		t.Fatal(b.String())
	}
	plain, output := testConsole(true)
	plain.setPlain(true)
	plain.activity("Reading a map")
	if output.String() != indent+"Reading a map\n" {
		t.Fatal(output.String())
	}
}

func TestMigrationRowsKeepStatusNameAndReasonWithoutColor(t *testing.T) {
	c, output := testConsole(true)
	item := migrationItem{Kind: "Rawmap", Name: "Rooms/Air\nLock.json"}
	for _, tc := range []struct{ status, color string }{
		{"MIGRATED", ansiGreen}, {"MADE VANILLA", ansiYellow}, {"SKIPPED", ansiYellow}, {"FAILED", ansiRed},
	} {
		output.Reset()
		c.migrationResult(item, tc.status, "Example reason.")
		if !strings.Contains(output.String(), tc.color+tc.status+ansiReset) ||
			!strings.Contains(output.String(), "Rooms/Air Lock.json") {
			t.Fatal(output.String())
		}
	}
	output.Reset()
	c.setPlain(true)
	c.migrationResult(item, "FAILED", "Malformed JSON.")
	if strings.ContainsAny(output.String(), "\x1b\r") || !strings.Contains(output.String(), "FAILED\n") ||
		!strings.Contains(output.String(), "Malformed JSON.") {
		t.Fatal(output.String())
	}
}

func TestMigrationSummaryEndsCommandWithActualCountsOnly(t *testing.T) {
	c, output := testConsole(false)
	c.beginMigration()
	c.migrationResult(migrationItem{Kind: "Mod", Name: "Airlock"}, "MIGRATED", "")
	c.migrationResult(migrationItem{Kind: "Map", Name: "Transit Annex"}, "MADE VANILLA", "Original mod files unavailable: doors. Kept the stock content.")
	c.migrationResult(migrationItem{Kind: "Rawmap", Name: "Silos"}, "SKIPPED", "Already current.")
	c.Note("Installer update finished.")
	c.finishCommand(&migrationFileError{file: "Doors.json", err: io.ErrUnexpectedEOF})
	before, summary, ok := strings.Cut(output.String(), "Migration summary\n")
	if !ok || !strings.Contains(before, "Installer update finished.") || !strings.Contains(before, "Doors.json") {
		t.Fatal(output.String())
	}
	got := strings.Join(strings.Fields(summary), " ")
	want := "----------------- Migrated Made vanilla Skipped Failed Mods 1 0 0 0 Maps 0 1 0 0 Rawmaps 0 0 1 0 Exports 0 0 0 1 Total 1 1 1 1"
	if got != want {
		t.Fatalf("summary: %q", got)
	}
	output.Reset()
	c.finishCommand(nil)
	if output.Len() != 0 {
		t.Fatalf("summary leaked into next command: %q", output.String())
	}
}
