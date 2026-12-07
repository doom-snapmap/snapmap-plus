package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// Test install/uninstall with a synthetic bundle: back up existing files, migrate
// legacy logs, remove installed files and restore the original.
func TestInstallUninstallRoundTrip(t *testing.T) {
	syntheticProcessGuard(t, false)
	tmp := t.TempDir()
	doom := filepath.Join(tmp, "DOOM")
	dist := filepath.Join(tmp, "dist")
	mkdirAll(t, doom)
	t.Setenv("LOCALAPPDATA", filepath.Join(tmp, "appdata"))

	// a pre-existing file to exercise backup/restore
	writeF(t, filepath.Join(doom, "DOOMx64vk.exe"), "exe")
	writeF(t, filepath.Join(doom, "XINPUT1_4.dll"), "ORIGINAL")

	// a legacy root-level logs dir from a previous install -- install must fold it into snapmap-plus\logs\
	writeF(t, filepath.Join(doom, "snaphak_logs", "old_backend.log"), "old log")

	// a synthetic dist with a MANIFEST.sha256 (matches package.ps1's "hash  relpath" format)
	overlay := map[string]string{
		"XINPUT1_4.dll": "backend",
		filepath.Join("snapmap-plus", "snapmap-plus-ui-13954591.dll"): "ui",
		filepath.Join("platforms", "qwindows.dll"):                    "qt",
	}
	manifest := ""
	for rel, content := range overlay {
		writeF(t, filepath.Join(dist, rel), content)
		sum := sha256.Sum256([]byte(content))
		manifest += hex.EncodeToString(sum[:]) + "  " + rel + "\n"
	}
	writeF(t, filepath.Join(dist, "MANIFEST.sha256"), manifest)

	if err := cmdInstall(flags{yes: true, doom: doom, local: dist}); err != nil {
		t.Fatalf("install: %v", err)
	}
	// The pre-existing XINPUT1_4.dll is not ours: it is kept in backups\installer, never in DOOM.
	saved := filepath.Join(installerBackupsDir(filepath.Join(tmp, "appdata", "snapmap-plus")), "XINPUT1_4.dll")
	if readF(t, saved) != "ORIGINAL" || exists(filepath.Join(doom, "XINPUT1_4.dll.snapmap-plus-bak")) {
		t.Error("expected the pre-existing XINPUT1_4.dll kept in backups\\installer")
	}
	if exists(filepath.Join(doom, "platforms")) {
		t.Error("a file outside the pair was installed")
	}
	if got := readF(t, filepath.Join(doom, "XINPUT1_4.dll")); got != "backend" {
		t.Errorf("deployed XINPUT1_4.dll = %q, want %q", got, "backend")
	}
	if exists(filepath.Join(doom, "snapmap-plus", "logs", "old_backend.log")) || exists(filepath.Join(doom, "snaphak_logs")) {
		t.Error("obsolete log tree was retained")
	}

	// simulate runtime logs written since install that uninstall must clean
	writeF(t, filepath.Join(doom, "snapmap-plus", "logs", "sh_backend.log"), "log")

	if err := cmdUninstall(flags{yes: true}); err != nil {
		t.Fatalf("uninstall: %v", err)
	}
	if got := readF(t, filepath.Join(doom, "XINPUT1_4.dll")); got != "ORIGINAL" {
		t.Errorf("after uninstall XINPUT1_4.dll = %q, want the restored %q", got, "ORIGINAL")
	}
	for _, p := range []string{"snapmap-plus", "platforms", "XINPUT1_4.dll.snapmap-plus-bak"} {
		if exists(filepath.Join(doom, p)) {
			t.Errorf("expected %q removed after uninstall", p)
		}
	}
	if exists(saved) || exists(filepath.Join(tmp, "appdata", "snapmap-plus", "cache")) {
		t.Error("uninstall left the restored backup or the installer cache")
	}
}

// Exercise log migration directly, without cmdInstall's running-game check.
// An update must retain the original backup decision. With no pre-existing DLL,
// uninstall should remove the mod without restoring an earlier mod version.
func TestUpdateDoesNotBackUpOwnDLL(t *testing.T) {
	syntheticProcessGuard(t, false)
	tmp := t.TempDir()
	doom := filepath.Join(tmp, "DOOM")
	mkdirAll(t, doom)
	t.Setenv("LOCALAPPDATA", filepath.Join(tmp, "appdata"))
	// A clean DOOM dir -- NO pre-existing XINPUT1_4.dll. Named for the OpenGL executable so the
	// install/update/uninstall lifecycle is exercised against that name too.
	writeF(t, filepath.Join(doom, "DOOMx64.exe"), "exe")

	if err := cmdInstall(flags{yes: true, doom: doom, local: synthDist(t, tmp, "v1")}); err != nil {
		t.Fatalf("install v1: %v", err)
	}
	if exists(filepath.Join(doom, "XINPUT1_4.dll.snapmap-plus-bak")) {
		t.Fatal("fresh install into a clean dir must not create a backup (there was no genuine file)")
	}
	if err := cmdInstall(flags{yes: true, doom: doom, local: synthDist(t, tmp, "v2")}); err != nil { // an update
		t.Fatalf("update: %v", err)
	}
	if exists(filepath.Join(doom, "XINPUT1_4.dll.snapmap-plus-bak")) {
		t.Error("update must not back up our own previously-installed DLL")
	}
	if err := cmdUninstall(flags{yes: true}); err != nil {
		t.Fatalf("uninstall: %v", err)
	}
	if exists(filepath.Join(doom, "XINPUT1_4.dll")) {
		t.Error("after uninstall a clean dir must have no XINPUT1_4.dll (nothing genuine to restore)")
	}
}

// TestRuntimeConfigSurvivesInstallerLifecycle locks the ownership boundary between the runtime and
// installer: config.json is player preference data, never an installed payload or cleanup target.
func TestRuntimeConfigSurvivesInstallerLifecycle(t *testing.T) {
	syntheticProcessGuard(t, false)
	tmp := t.TempDir()
	doom := filepath.Join(tmp, "DOOM")
	localAppData := filepath.Join(tmp, "appdata")
	mkdirAll(t, doom)
	t.Setenv("LOCALAPPDATA", localAppData)
	t.Setenv("USERPROFILE", filepath.Join(tmp, "profile"))
	writeF(t, filepath.Join(doom, "DOOMx64vk.exe"), "exe")

	if err := cmdInstall(flags{yes: true, doom: doom, local: synthDist(t, tmp, "config-v1")}); err != nil {
		t.Fatalf("install v1: %v", err)
	}
	configPath := filepath.Join(localAppData, "snapmap-plus", "config.json")
	configBytes := `{"schema_version":1,"settings":{"theme":"dark","future_setting":[1,true,null]},"future_root":{"keep":"exact"}}`
	writeF(t, configPath, configBytes)
	assertConfig := func(stage string) {
		t.Helper()
		if got := readF(t, configPath); got != configBytes {
			t.Fatalf("%s changed runtime config:\n got: %q\nwant: %q", stage, got, configBytes)
		}
	}

	if err := cmdUpdate(flags{yes: true, local: synthDist(t, tmp, "config-v2"), noSelf: true}); err != nil {
		t.Fatalf("update: %v", err)
	}
	assertConfig("update")

	if err := cmdUninstall(flags{yes: true}); err != nil {
		t.Fatalf("uninstall: %v", err)
	}
	if exists(filepath.Join(localAppData, "snapmap-plus", "install.json")) {
		t.Error("uninstall should remove installer-owned install.json")
	}
	assertConfig("uninstall")

	if err := cmdInstall(flags{yes: true, doom: doom, local: synthDist(t, tmp, "config-v3")}); err != nil {
		t.Fatalf("reinstall: %v", err)
	}
	assertConfig("reinstall")
}

// Either renderer executable identifies a DOOM directory; neither means refusal.
func TestResolveDoomAcceptsEitherExecutable(t *testing.T) {
	for _, exe := range []string{"DOOMx64vk.exe", "DOOMx64.exe"} {
		dir := filepath.Join(t.TempDir(), "DOOM")
		mkdirAll(t, dir)
		writeF(t, filepath.Join(dir, exe), "exe")
		got, err := resolveDoom(dir)
		if err != nil {
			t.Errorf("resolveDoom with only %s: %v", exe, err)
		} else if got != dir {
			t.Errorf("resolveDoom with only %s = %q, want %q", exe, got, dir)
		}
	}

	empty := filepath.Join(t.TempDir(), "NotDOOM")
	mkdirAll(t, empty)
	_, err := resolveDoom(empty)
	if err == nil {
		t.Fatal("resolveDoom accepted a folder with no DOOM executable")
	}
	for _, exe := range []string{"DOOMx64vk.exe", "DOOMx64.exe"} {
		if !strings.Contains(err.Error(), exe) {
			t.Errorf("refusal %q does not mention %s", err, exe)
		}
	}
}

// synthDist writes a synthetic dist/ (the 3 overlay files + a matching MANIFEST.sha256) whose content varies by
// tag, so installing two different tags exercises the update path (distinct bytes -> distinct hashes).
func synthDist(t *testing.T, dir, tag string) string {
	t.Helper()
	dist := filepath.Join(dir, "dist-"+tag)
	overlay := map[string]string{
		"XINPUT1_4.dll": "backend-" + tag,
		filepath.Join("snapmap-plus", "snapmap-plus-ui-13954591.dll"): "ui-" + tag,
		filepath.Join("platforms", "qwindows.dll"):                    "qt-" + tag,
	}
	manifest := ""
	for rel, content := range overlay {
		writeF(t, filepath.Join(dist, rel), content)
		sum := sha256.Sum256([]byte(content))
		manifest += hex.EncodeToString(sum[:]) + "  " + rel + "\n"
	}
	writeF(t, filepath.Join(dist, "MANIFEST.sha256"), manifest)
	return dist
}

func mkdirAll(t *testing.T, dir string) {
	t.Helper()
	if err := os.MkdirAll(dir, 0o755); err != nil {
		t.Fatal(err)
	}
}

// saveRecord replaces install.json with rec, as a test's starting state.
func saveRecord(rec *installRecord) error {
	p, err := recordPath()
	if err != nil {
		return err
	}
	return saveStateAt(filepath.Dir(p), rec)
}

func writeF(t *testing.T, path, content string) {
	t.Helper()
	mkdirAll(t, filepath.Dir(path))
	if err := os.WriteFile(path, []byte(content), 0o644); err != nil {
		t.Fatal(err)
	}
}

func readF(t *testing.T, path string) string {
	t.Helper()
	b, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	return string(b)
}

func exists(path string) bool {
	_, err := os.Stat(path)
	return err == nil
}

func syntheticProcessGuard(t *testing.T, running bool) {
	t.Helper()
	previous := checkDoomRunning
	checkDoomRunning = func() bool { return running }
	t.Cleanup(func() { checkDoomRunning = previous })
	t.Setenv("USERPROFILE", t.TempDir())
}

func TestRunningGameRefusesInstallAndUninstall(t *testing.T) {
	syntheticProcessGuard(t, true)
	newDataDirs(t)
	doom := filepath.Join(t.TempDir(), "DOOM")
	writeF(t, filepath.Join(doom, "DOOMx64vk.exe"), "game")
	writeF(t, filepath.Join(doom, "XINPUT1_4.dll"), "original")
	if err := cmdInstall(flags{doom: doom, local: "missing-bundle"}); err == nil || !strings.Contains(err.Error(), "DOOM is running") {
		t.Fatalf("install did not refuse the running game: %v", err)
	}
	if err := saveRecord(&installRecord{DoomPath: doom, Files: []string{"XINPUT1_4.dll"}}); err != nil {
		t.Fatal(err)
	}
	if err := cmdUninstall(flags{}); err == nil || !strings.Contains(err.Error(), "DOOM is running") {
		t.Fatalf("uninstall did not refuse the running game: %v", err)
	}
	if got := readF(t, filepath.Join(doom, "XINPUT1_4.dll")); got != "original" {
		t.Fatalf("guard changed game files: %q", got)
	}
}

func migratingRelease(t *testing.T, tag string, prerelease bool) *mockRelease {
	t.Helper()
	files := map[string]string{
		"XINPUT1_4.dll": "backend-" + tag + " " + modBuildManifest,
		"snapmap-plus/snapmap-plus-ui-13954591.dll": "ui-" + tag,
	}
	manifest := ""
	for _, rel := range []string{"XINPUT1_4.dll", "snapmap-plus/snapmap-plus-ui-13954591.dll"} {
		sum := sha256Hex([]byte(files[rel]))
		manifest += strings.ToUpper(sum) + "  " + strings.ReplaceAll(rel, "/", `\`) + "\r\n"
	}
	files["MANIFEST.sha256"] = manifest
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	for _, name := range []string{"MANIFEST.sha256", "XINPUT1_4.dll", "snapmap-plus/snapmap-plus-ui-13954591.dll"} {
		f, err := zw.Create(name)
		if err != nil {
			t.Fatal(err)
		}
		f.Write([]byte(files[name]))
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	z, exe := buf.Bytes(), installerBytes(tag)
	return &mockRelease{tag: tag, prerelease: prerelease, assets: map[string]*mockAsset{
		releaseAsset: {body: z, digest: "sha256:" + sha256Hex(z)},
		selfExeAsset: {body: exe, digest: "sha256:" + sha256Hex(exe)},
	}}
}

func TestInstallDoesNotCommitMigrationBeforeSelfInstallAndSwap(t *testing.T) {
	origConfig := `{"schema_version":1,"settings":{"mods.upload_confirmed":true,"theme":"dark"}}`

	t.Run("older_selfInstall_warns_keeps_newer_copy_and_installs", func(t *testing.T) {
		r := newUpdateRig(t, "v1.0.0-beta.2")
		m := newMockGitHub(t)
		m.publish(migratingRelease(t, "v1.0.0-beta.2", true))
		if err := cmdInstall(flags{yes: true, doom: r.doom}); err != nil {
			t.Fatalf("seed install: %v", err)
		}
		stable := filepath.Join(r.data, selfExeAsset)
		cfgPath := filepath.Join(r.data, "config.json")
		writeF(t, cfgPath, origConfig)

		// Run an older installer without --force: warns, keeps the newer stable copy, and still installs.
		writeF(t, r.exe, string(installerBytes("v1.0.0-beta.1")))
		version = "v1.0.0-beta.1"
		warnOut := captureStderr(t, func() {
			if err := cmdInstall(flags{yes: true, doom: r.doom}); err != nil {
				t.Fatalf("older installer aborted install: %v", err)
			}
		})
		if !strings.Contains(warnOut, "older than") {
			t.Fatalf("expected older installer warning, got %q", warnOut)
		}
		if readF(t, stable) != string(installerBytes("v1.0.0-beta.2")) || copyVersionOf(stable) != "v1.0.0-beta.2" {
			t.Fatal("older installer overwrote the newer stable copy")
		}
		if strings.Contains(readF(t, cfgPath), "mods.upload_confirmed") {
			t.Fatalf("config.json did not migrate: %s", readF(t, cfgPath))
		}
	})

	t.Run("swap_failure_leaves_pre10_data_untouched", func(t *testing.T) {
		r := newUpdateRig(t, "v1.0.0-beta.2")
		m := newMockGitHub(t)
		m.publish(migratingRelease(t, "v1.0.0-beta.2", true))
		writeF(t, filepath.Join(r.doom, "XINPUT1_4.dll"), "pre10-dll snapmap-plus")
		cfgPath := filepath.Join(r.data, "config.json")
		writeF(t, cfgPath, origConfig)

		savedRename := pairRename
		pairRename = func(src, dst string) error {
			if strings.HasPrefix(filepath.Base(src), stagedPrefix) {
				return errors.New("injected swap failure")
			}
			return os.Rename(src, dst)
		}
		t.Cleanup(func() { pairRename = savedRename })

		err := cmdInstall(flags{yes: true, doom: r.doom})
		if err == nil || !strings.Contains(err.Error(), "injected swap failure") {
			t.Fatalf("expected swap failure, got %v", err)
		}
		if got := readF(t, cfgPath); got != origConfig {
			t.Fatalf("config.json was migrated despite DLL swap failure:\n got: %s\nwant: %s", got, origConfig)
		}
		if exists(pre10BackupsDir(r.data)) || exists(migrationJournal(r.data)) {
			t.Fatal("migration left backup or journal after swap failure")
		}
		if got := readF(t, filepath.Join(r.doom, "XINPUT1_4.dll")); got != "pre10-dll snapmap-plus" {
			t.Fatalf("existing DLL changed on swap failure: %q", got)
		}

		// Once swap succeeds, migration commits cleanly.
		pairRename = os.Rename
		if err := cmdInstall(flags{yes: true, doom: r.doom}); err != nil {
			t.Fatalf("install after recovery: %v", err)
		}
		if strings.Contains(readF(t, cfgPath), "mods.upload_confirmed") {
			t.Fatalf("config.json did not migrate after successful swap: %s", readF(t, cfgPath))
		}
	})
}

func TestReadOnlyFilesRemovedAcrossSwapRollbackUninstallLegacyAndSelfUpdate(t *testing.T) {
	syntheticProcessGuard(t, false)

	t.Run("uninstall_removes_readonly_dlls_leftovers_and_backups", func(t *testing.T) {
		tmp := t.TempDir()
		doom := filepath.Join(tmp, "DOOM")
		t.Setenv("LOCALAPPDATA", filepath.Join(tmp, "appdata"))
		writeF(t, filepath.Join(doom, "DOOMx64vk.exe"), "exe")
		dist := synthDist(t, tmp, "ro")
		if err := cmdInstall(flags{yes: true, doom: doom, local: dist}); err != nil {
			t.Fatalf("install: %v", err)
		}
		leftover := filepath.Join(doom, replacePrefix+"stale")
		ourBak := filepath.Join(doom, "XINPUT1_4.dll.snapmap-plus-bak")
		writeF(t, leftover, "stale")
		writeF(t, ourBak, ourStandIn("old"))
		for _, p := range []string{
			filepath.Join(doom, currentProxy),
			filepath.Join(doom, currentUIDll),
			leftover,
			ourBak,
		} {
			if err := os.Chmod(p, 0o444); err != nil {
				t.Fatal(err)
			}
		}
		if err := cmdUninstall(flags{yes: true}); err != nil {
			t.Fatalf("uninstall with read-only files: %v", err)
		}
		for _, p := range []string{
			filepath.Join(doom, currentProxy),
			filepath.Join(doom, currentUIDll),
			leftover,
			ourBak,
		} {
			if exists(p) {
				t.Errorf("read-only file remained after uninstall: %s", p)
			}
		}
	})

	t.Run("swap_and_rollback_remove_readonly_files", func(t *testing.T) {
		doom, root, files := pairRig(t)
		for _, rel := range []string{currentProxy, currentUIDll} {
			if err := os.Chmod(filepath.Join(doom, rel), 0o444); err != nil {
				t.Fatal(err)
			}
		}
		staged, err := stagePair(doom, root, files)
		if err != nil {
			t.Fatal(err)
		}
		if err := swapPair(staged); err != nil {
			t.Fatalf("swapPair with read-only existing files: %v", err)
		}
		if got := pairContents(t, doom); got[0] != "new "+currentProxy || got[1] != "new "+currentUIDll {
			t.Fatalf("pair = %q", got)
		}

		// Rollback when the newly placed first file is read-only.
		doom2, root2, files2 := pairRig(t)
		staged2, err := stagePair(doom2, root2, files2)
		if err != nil {
			t.Fatal(err)
		}
		if err := os.Chmod(staged2[0].staged, 0o444); err != nil {
			t.Fatal(err)
		}
		saved := pairRename
		pairRename = func(src, dst string) error {
			if strings.HasPrefix(filepath.Base(src), stagedPrefix) && strings.EqualFold(filepath.Base(dst), filepath.Base(currentUIDll)) {
				return errors.New("injected rollback failure")
			}
			return os.Rename(src, dst)
		}
		t.Cleanup(func() { pairRename = saved })
		err = swapPair(staged2)
		discardStaged(staged2)
		if err == nil || !strings.Contains(err.Error(), "injected rollback failure") {
			t.Fatalf("expected rollback failure, got %v", err)
		}
		if got := pairContents(t, doom2); got[0] != "old "+currentProxy || got[1] != "old "+currentUIDll {
			t.Fatalf("pair after read-only rollback = %q", got)
		}
	})

	t.Run("legacy_and_replaceExe_remove_readonly_files", func(t *testing.T) {
		tmp := t.TempDir()
		doom := filepath.Join(tmp, "DOOM")
		t.Setenv("LOCALAPPDATA", filepath.Join(tmp, "appdata"))
		legacyFile := filepath.Join(doom, "snaphak_algo.dll")
		writeF(t, legacyFile, "legacy")
		if err := os.Chmod(legacyFile, 0o444); err != nil {
			t.Fatal(err)
		}
		removeLegacy(doom, []string{"snaphak_algo.dll"})
		if exists(legacyFile) {
			t.Fatal("read-only legacy file was not removed")
		}

		exeDir := filepath.Join(tmp, "bin")
		oldExe := filepath.Join(exeDir, selfExeAsset)
		newExe := filepath.Join(tmp, "new.exe")
		writeF(t, oldExe, "old-exe")
		writeF(t, newExe, "new-exe")
		if err := os.Chmod(oldExe, 0o444); err != nil {
			t.Fatal(err)
		}
		if err := replaceExe(oldExe, newExe); err != nil {
			t.Fatalf("replaceExe with read-only exe: %v", err)
		}
		if readF(t, oldExe) != "new-exe" {
			t.Fatalf("replaced exe = %q", readF(t, oldExe))
		}
		entries, _ := os.ReadDir(exeDir)
		if len(entries) != 1 {
			t.Fatalf("leftover files beside replaced read-only exe: %v", entries)
		}
	})
}

func TestInstallResilientToMigrationFailuresAndDecline(t *testing.T) {
	origConfig := `{"schema_version":1,"settings":{"mods.upload_confirmed":true,"theme":"dark"}}`

	t.Run("prepare_failure_warns_and_still_installs_dlls", func(t *testing.T) {
		r := newUpdateRig(t, "v1.0.0")
		m := newMockGitHub(t)
		m.publish(migratingRelease(t, "v1.0.0", false))
		// Seed a valid pending migration for a different scope so preparePlayerMigration returns an error.
		cfgPath := filepath.Join(r.data, "config.json")
		writeF(t, cfgPath, origConfig)
		otherPlan, done, err := preparePlayerMigrationWithScope(r.doom, r.data, "", migrationScope{Mods: true})
		defer done()
		if err != nil {
			t.Fatal(err)
		}
		if err := otherPlan.persist(); err != nil {
			t.Fatal(err)
		}

		warnOut := captureStderr(t, func() {
			if err := cmdInstall(flags{yes: true, doom: r.doom}); err != nil {
				t.Fatalf("cmdInstall aborted on migration prepare failure: %v", err)
			}
		})
		if !strings.Contains(warnOut, "snapmap-plus migrate") {
			t.Fatalf("expected migrate guidance warning, got:\n%s", warnOut)
		}
		if rec, err := loadRecord(); err != nil || rec.Version != "v1.0.0" {
			t.Fatalf("install record missing after prepare failure: %+v, %v", rec, err)
		}
		if readF(t, cfgPath) != origConfig {
			t.Fatal("config.json changed despite skipped migration")
		}
	})

	t.Run("decline_migration_can_still_install_without_migrating", func(t *testing.T) {
		r := newUpdateRig(t, "v1.0.0")
		m := newMockGitHub(t)
		m.publish(migratingRelease(t, "v1.0.0", false))
		cfgPath := filepath.Join(r.data, "config.json")
		writeF(t, cfgPath, origConfig)

		oldInput := confirmationInput
		t.Cleanup(func() { confirmationInput = oldInput })
		answers := []string{"n\n", "y\n"}
		confirmationInput = func() io.ReadCloser {
			if len(answers) == 0 {
				return io.NopCloser(strings.NewReader("n\n"))
			}
			a := answers[0]
			answers = answers[1:]
			return io.NopCloser(strings.NewReader(a))
		}

		if err := cmdInstall(flags{doom: r.doom}); err != nil {
			t.Fatalf("cmdInstall after declining migration and confirming install: %v", err)
		}
		if rec, err := loadRecord(); err != nil || rec.Version != "v1.0.0" {
			t.Fatalf("Snapmap+ was not installed: %+v, %v", rec, err)
		}
		if readF(t, cfgPath) != origConfig {
			t.Fatal("declined migration still modified config.json")
		}
	})

	t.Run("commit_failure_still_registers_url_and_reports_install", func(t *testing.T) {
		r := newUpdateRig(t, "v1.0.0")
		m := newMockGitHub(t)
		m.publish(migratingRelease(t, "v1.0.0", false))
		cfgPath := filepath.Join(r.data, "config.json")
		writeF(t, cfgPath, origConfig)

		// Hold the migration lock so commit() fails after saveInstall succeeds.
		unlock, err := lockMigration(r.data)
		if err != nil {
			t.Fatal(err)
		}
		defer unlock()

		urlRegistered := false
		savedReg := registerURLHandler
		registerURLHandler = func(string) error { urlRegistered = true; return nil }
		t.Cleanup(func() { registerURLHandler = savedReg })

		var warnOut string
		stdout := captureStdout(t, func() {
			warnOut = captureStderr(t, func() {
				if err := cmdInstall(flags{yes: true, doom: r.doom}); err != nil {
					t.Fatalf("cmdInstall failed after saveInstall when commit failed: %v", err)
				}
			})
		})
		if !urlRegistered {
			t.Fatal("registerInstalledURLHandler did not run after commit failure")
		}
		if !strings.Contains(stdout, "Snapmap+ v1.0.0 installed.") {
			t.Fatalf("missing install confirmation in stdout:\n%s", stdout)
		}
		if !strings.Contains(warnOut, "snapmap-plus migrate") {
			t.Fatalf("missing migrate retry warning in stderr:\n%s", warnOut)
		}
	})
}

func TestUpdateFallsBackWhenRecordedDoomPathGone(t *testing.T) {
	r := newUpdateRig(t, "v1.0.0")
	stale := filepath.Join(r.tmp, "removed-DOOM")
	if err := saveRecord(&installRecord{Version: "v0.9.0", DoomPath: stale, DoomBuild: build2024}); err != nil {
		t.Fatal(err)
	}
	savedResolve := resolveDoomFn
	resolveDoomFn = func(explicit string) (string, error) {
		if explicit == "" {
			return r.doom, nil
		}
		return resolveDoom(explicit)
	}
	t.Cleanup(func() { resolveDoomFn = savedResolve })

	dist := synthDist(t, r.tmp, "fallback")
	warnOut := captureStderr(t, func() {
		if err := cmdUpdate(flags{yes: true, local: dist, noSelf: true}); err != nil {
			t.Fatalf("cmdUpdate with stale DoomPath failed: %v", err)
		}
	})
	if !strings.Contains(warnOut, "no longer available") {
		t.Fatalf("expected stale path warning, got:\n%s", warnOut)
	}
	if rec, err := loadRecord(); err != nil || !samePath(rec.DoomPath, r.doom) {
		t.Fatalf("install record did not update to fallback DOOM path: %+v, %v", rec, err)
	}
}

func TestConvertAndDropRefuseWhenDoomRunning(t *testing.T) {
	syntheticProcessGuard(t, true)
	newDataDirs(t)
	file := filepath.Join(t.TempDir(), "map.json")
	writeF(t, file, `{}`)
	if err := runCommand("convert", []string{file, "--yes"}, false); err == nil || !strings.Contains(err.Error(), "DOOM is running") {
		t.Fatalf("convert did not refuse running DOOM: %v", err)
	}
	if err := runCommand(file, nil, false); err == nil || !strings.Contains(err.Error(), "DOOM is running") {
		t.Fatalf("drag-and-drop convert did not refuse running DOOM: %v", err)
	}
}
