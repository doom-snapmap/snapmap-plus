package main

import (
	"fmt"
	"os"
	"path/filepath"
)

// localAppDataDir resolves the user's local app-data folder; on Windows it prefers
// SHGetKnownFolderPath(FOLDERID_LocalAppData) to match the C backend. Tests override it.
var localAppDataDir = resolveLocalAppData

// appDataDir holds installer metadata and player content under the local app-data folder.
// The backend owns config.json.
func appDataDir() string {
	base := localAppDataDir()
	if base == "" {
		return ""
	}
	return filepath.Join(base, "snapmap-plus")
}

// sameFile reports whether two paths are the same on-disk file (so we never try to overwrite/delete the exe
// we're currently running from).
func sameFile(a, b string) bool {
	sa, ea := os.Stat(a)
	sb, eb := os.Stat(b)
	return ea == nil && eb == nil && os.SameFile(sa, sb)
}

// selfInstall keeps a stable executable copy in app data. Unless force is set it refuses when that
// copy is a newer release than this one; copy failures are ignored so the launch can continue.
func selfInstall(force bool) error {
	dir := appDataDir()
	if dir == "" {
		return nil
	}
	exe, err := executablePath()
	if err != nil {
		return nil
	}
	// Preserve the running executable's name.
	target := filepath.Join(dir, filepath.Base(exe))
	if sameFile(exe, target) {
		if installSelfCopy(exe, target) == nil {
			noteCopyVersion(target, version)
		}
		return nil // already running from the installed location
	}
	if installed := copyVersionOf(target); installed != "" && !force {
		if c, ok := compareVersions(version, installed); ok && c < 0 {
			return fmt.Errorf("this snapmap-plus.exe is %s, older than the %s installed at %s -- run that one instead, "+
				"or pass --force to replace it with this one. Nothing was changed", version, installed, target)
		}
	}
	_, existed := os.Stat(target)
	if os.MkdirAll(dir, 0o755) != nil {
		return nil
	}
	if installSelfCopy(exe, target) != nil {
		return nil
	}
	noteCopyVersion(target, version)
	if existed != nil { // first copy: tell the user where it went
		ui.OK("snapmap-plus is now installed at %s -- run it from there in future, or add that folder to your PATH.", target)
	}
	return nil
}

// cleanupAppData removes the installer's bookkeeping and the unchanged executables it placed, except
// the running image, which stays recorded in an install.json that holds nothing else. Unrecorded files
// and the player's content remain untouched.
func cleanupAppData() {
	dir := appDataDir()
	if dir == "" {
		return
	}
	os.Remove(filepath.Join(dir, "token"))
	exe, _ := executablePath()
	cleanupOwnedExecutables(dir, exe)
	if rec, err := loadStateAt(dir); err == nil {
		rest := &installRecord{Executables: rec.Executables}
		if rec.SelfUpdate != nil && len(rec.SelfUpdate.SetAside) > 0 {
			rest.SelfUpdate = &selfUpdateState{SetAside: rec.SelfUpdate.SetAside}
		}
		if len(rest.Executables) == 0 && rest.SelfUpdate == nil {
			os.Remove(statePath(dir))
		} else {
			saveStateAt(dir, rest)
		}
	}
	for _, name := range []string{retiredExecutableRecord, retiredVersionsRecord} {
		os.Remove(filepath.Join(dir, name))
	}
	tidyInstallerCache()
	// Remove only empty content folders, then the parent if empty.
	for _, sub := range userContentSubdirs {
		removeIfEmpty(filepath.Join(dir, sub))
	}
	removeIfEmpty(dir)
}
