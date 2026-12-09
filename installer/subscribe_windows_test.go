//go:build windows

package main

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"
	"unsafe"
)

// referenceLockName re-derives the expected name from an already-normalized lowercase ASCII path: every
// UTF-16LE code unit is the character's byte followed by a zero byte.
func referenceLockName(path string) string {
	h := uint64(14695981039346656037)
	for i := 0; i < len(path); i++ {
		for _, b := range []byte{path[i], 0} {
			h ^= uint64(b)
			h *= 1099511628211
		}
	}
	return fmt.Sprintf(`Local\snapmap-plus-mods-%016x`, h)
}

func TestStoreLockNameVectors(t *testing.T) {
	for in, normalized := range map[string]string{
		`C:\Users\Player\AppData\Local\snapmap-plus\mods`:     `c:\users\player\appdata\local\snapmap-plus\mods`,
		`C:/Users/Player/AppData/Local/snapmap-plus/MODS///`:  `c:\users\player\appdata\local\snapmap-plus\mods`,
		`\\?\C:\Users\Player\AppData\Local\snapmap-plus\mods`: `c:\users\player\appdata\local\snapmap-plus\mods`,
		`\\?\UNC\Server\Share\Mods\`:                          `\\server\share\mods`,
		`\\Server\Share\Mods`:                                 `\\server\share\mods`,
		`D:\`:                                                 `d:\`,
		`C:\a\..\b\Mods`:                                      `c:\b\mods`,
	} {
		got, err := storeLockName(in)
		if err != nil {
			t.Fatalf("storeLockName(%q): %v", in, err)
		}
		if want := referenceLockName(normalized); got != want {
			t.Errorf("storeLockName(%q) = %s, want %s (%s)", in, got, want, normalized)
		}
	}
	// The literal vector tests/modlibrary_test.c checks the C lock name against: both sides name one mutex.
	if got, err := storeLockName(`C:\Users\Player\AppData\Local\snapmap-plus\mods`); err != nil || got != `Local\snapmap-plus-mods-f10b5a05a51ec3b3` {
		t.Fatalf("storeLockName shared vector = %s, %v", got, err)
	}
	// One literal vector pins the arithmetic itself, independent of either implementation.
	if got := referenceLockName("a"); got != `Local\snapmap-plus-mods-089be207b544f1e4` {
		t.Fatalf("FNV-1a reference drifted: %s", got)
	}
}

func TestStoreLockIsExclusiveAndReleased(t *testing.T) {
	mods := t.TempDir()
	unlock, err := lockStore(mods)
	if err != nil {
		t.Fatal(err)
	}
	name, _ := storeLockName(mods)
	wname, _ := syscall.UTF16PtrFromString(name)
	other := make(chan uint32)
	go func() { // another thread cannot take the held mutex
		h, _, _ := procCreateMutexW.Call(0, 0, uintptr(unsafe.Pointer(wname)))
		defer syscall.CloseHandle(syscall.Handle(h))
		r, _ := syscall.WaitForSingleObject(syscall.Handle(h), 50)
		if r == syscall.WAIT_OBJECT_0 || r == waitAbandoned {
			procReleaseMutex.Call(h)
		}
		other <- r
	}()
	if r := <-other; r != syscall.WAIT_TIMEOUT {
		t.Fatalf("a held lock was granted to another thread (%#x)", r)
	}
	unlock()
	again, err := lockStore(mods)
	if err != nil {
		t.Fatal(err)
	}
	again()
}

func scratchURLClasses(t *testing.T) string {
	t.Helper()
	scratch := fmt.Sprintf(`Software\snapmap-plus-test-%d-%d`, os.Getpid(), time.Now().UnixNano())
	t.Cleanup(func() {
		p, _ := syscall.UTF16PtrFromString(scratch)
		procRegDeleteTreeW.Call(uintptr(syscall.HKEY_CURRENT_USER), uintptr(unsafe.Pointer(p)))
		procRegDeleteKeyW := syscall.NewLazyDLL("advapi32.dll").NewProc("RegDeleteKeyW")
		procRegDeleteKeyW.Call(uintptr(syscall.HKEY_CURRENT_USER), uintptr(unsafe.Pointer(p)))
	})
	return scratch + `\Classes`
}

func TestURLHandlerRegistrationRoundTrip(t *testing.T) {
	classes := scratchURLClasses(t)
	exe := filepath.Join(t.TempDir(), "snapmap-plus.exe")
	for i := 0; i < 2; i++ { // registration is idempotent
		if err := registerURLHandlerAt(classes, exe); err != nil {
			t.Fatal(err)
		}
	}
	if got, err := urlHandlerCommandAt(classes); err != nil || got != `"`+exe+`" url "%1"` {
		t.Fatalf("command = %q, %v", got, err)
	}
	if v, found, err := regGetString(classes+`\snapmapplus`, ""); err != nil || !found || v != "URL:Snapmap+ Protocol" {
		t.Fatalf("protocol name = %q, %v, %v", v, found, err)
	}
	if !regHasValue(t, classes+`\snapmapplus`, "URL Protocol") {
		t.Fatal(`"URL Protocol" value is missing`)
	}
	notOurs := func(cmd string) bool { return false }
	if err := unregisterURLHandlerAt(classes, notOurs); err != nil {
		t.Fatal(err)
	}
	if got, _ := urlHandlerCommandAt(classes); got == "" {
		t.Fatal("another program's registration was removed")
	}
	ours := func(cmd string) bool { return strings.EqualFold(urlCommandExe(cmd), exe) }
	if err := unregisterURLHandlerAt(classes, ours); err != nil {
		t.Fatal(err)
	}
	if _, found, err := regGetString(classes+`\snapmapplus`, ""); err != nil || found {
		t.Fatalf("registration still present: found=%v err=%v", found, err)
	}
	if err := unregisterURLHandlerAt(classes, ours); err != nil {
		t.Fatalf("removing an absent registration: %v", err)
	}
}

func TestRemoteInstallURLHandlerOwnership(t *testing.T) {
	for _, tc := range []struct {
		name, stableBytes string
		collision, change bool
	}{
		{name: "new copy"},
		{name: "adopted copy", stableBytes: string(installerBytes("v1.0.0"))},
		{name: "foreign copy", stableBytes: "personal executable", collision: true},
		{name: "changed after install", change: true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			r := newUpdateRig(t, "v1.0.0")
			m := newMockGitHub(t)
			m.publish(goodRelease(t, "v1.0.0", true))
			stable := filepath.Join(r.data, selfExeAsset)
			if tc.stableBytes != "" {
				writeF(t, stable, tc.stableBytes)
			}

			classes := scratchURLClasses(t)
			foreign := filepath.Join(r.data, "other.exe")
			writeF(t, foreign, "another program")
			if err := registerURLHandlerAt(classes, foreign); err != nil {
				t.Fatal(err)
			}
			reg, unreg := registerURLHandler, unregisterURLHandler
			registerURLHandler = func(exe string) error { return registerURLHandlerAt(classes, exe) }
			unregisterURLHandler = func(ours func(string) bool) error { return unregisterURLHandlerAt(classes, ours) }
			t.Cleanup(func() { registerURLHandler, unregisterURLHandler = reg, unreg })

			if err := cmdInstall(flags{yes: true, doom: r.doom}); err != nil {
				t.Fatal(err)
			}
			want := urlCommandFor(stable)
			if tc.collision {
				want = urlCommandFor(foreign)
				if got := readF(t, stable); got != tc.stableBytes {
					t.Fatalf("collision changed the existing file to %q", got)
				}
			}
			if got, err := urlHandlerCommandAt(classes); err != nil || got != want {
				t.Fatalf("command after install = %q, %v; want %q", got, err, want)
			}
			if tc.change {
				writeF(t, stable, "replacement")
			}
			if err := cmdUninstall(flags{yes: true}); err != nil {
				t.Fatal(err)
			}
			switch {
			case tc.collision:
				if got := readF(t, stable); got != tc.stableBytes {
					t.Fatalf("uninstall changed the existing file to %q", got)
				}
			case tc.change:
				if got := readF(t, stable); got != "replacement" {
					t.Fatalf("uninstall changed the replacement to %q", got)
				}
			default:
				want = ""
				if exists(stable) {
					t.Fatal("uninstall left the owned stable copy")
				}
			}
			if got, err := urlHandlerCommandAt(classes); err != nil || got != want {
				t.Fatalf("command after uninstall = %q, %v; want %q", got, err, want)
			}
			if readF(t, foreign) != "another program" {
				t.Fatal("cleanup touched the unrelated executable")
			}
		})
	}
}

func TestUnregisterRetainsHandlerChangedDuringVerification(t *testing.T) {
	classes := scratchURLClasses(t)
	dir := t.TempDir()
	stable, other := filepath.Join(dir, selfExeAsset), filepath.Join(dir, "other.exe")
	if err := registerURLHandlerAt(classes, stable); err != nil {
		t.Fatal(err)
	}
	if err := unregisterURLHandlerAt(classes, func(cmd string) bool {
		if err := registerURLHandlerAt(classes, other); err != nil {
			t.Fatal(err)
		}
		return cmd == urlCommandFor(stable)
	}); err != nil {
		t.Fatal(err)
	}
	if got, err := urlHandlerCommandAt(classes); err != nil || got != urlCommandFor(other) {
		t.Fatalf("command = %q, %v; want %q", got, err, urlCommandFor(other))
	}
}

func regHasValue(t *testing.T, path, name string) bool {
	t.Helper()
	p, _ := syscall.UTF16PtrFromString(path)
	var h syscall.Handle
	if syscall.RegOpenKeyEx(syscall.HKEY_CURRENT_USER, p, 0, syscall.KEY_READ, &h) != nil {
		return false
	}
	defer syscall.RegCloseKey(h)
	n, _ := syscall.UTF16PtrFromString(name)
	var typ, size uint32
	return syscall.RegQueryValueEx(h, n, nil, &typ, nil, &size) == nil && typ == syscall.REG_SZ
}

func TestSharingRetryOnReadAndReplace(t *testing.T) {
	savedDelay := sharingRetryDelay
	savedRead := readFileFunc
	savedMove := moveFileExFunc
	sharingRetryDelay = time.Millisecond
	t.Cleanup(func() {
		sharingRetryDelay = savedDelay
		readFileFunc = savedRead
		moveFileExFunc = savedMove
	})

	t.Run("read_retries_transient_sharing_errors", func(t *testing.T) {
		errs := []error{errorSharingViolation, errorAccessDenied, errorLockViolation}
		attempts := 0
		readFileFunc = func(path string) ([]byte, error) {
			attempts++
			if attempts <= len(errs) {
				return nil, errs[attempts-1]
			}
			return []byte(`{"format":1}`), nil
		}
		got, err := readFileWithSharingRetry("dummy.json")
		if err != nil || string(got) != `{"format":1}` || attempts != 4 {
			t.Fatalf("got=%q err=%v attempts=%d", got, err, attempts)
		}
	})

	t.Run("read_does_not_retry_non_sharing_error", func(t *testing.T) {
		attempts := 0
		readFileFunc = func(path string) ([]byte, error) {
			attempts++
			return nil, os.ErrNotExist
		}
		if _, err := readFileWithSharingRetry("missing.json"); !os.IsNotExist(err) || attempts != 1 {
			t.Fatalf("err=%v attempts=%d", err, attempts)
		}
	})

	t.Run("replace_retries_transient_sharing_errors", func(t *testing.T) {
		dir := t.TempDir()
		src := filepath.Join(dir, "tmp.json")
		dst := filepath.Join(dir, "snapmap-plus.json")
		writeF(t, src, `{"format":1,"v":2}`)
		writeF(t, dst, `{"format":1,"v":1}`)

		errs := []error{errorSharingViolation, errorAccessDenied, errorLockViolation}
		attempts := 0
		moveFileExFunc = func(s, d string) error {
			attempts++
			if attempts <= len(errs) {
				return errs[attempts-1]
			}
			return moveFileExWriteThrough(s, d)
		}
		if err := replaceFileWriteThrough(src, dst); err != nil {
			t.Fatalf("replaceFileWriteThrough: %v", err)
		}
		if attempts != 4 || readF(t, dst) != `{"format":1,"v":2}` || exists(src) {
			t.Fatalf("attempts=%d dst=%q srcExists=%v", attempts, readF(t, dst), exists(src))
		}
	})

	t.Run("replace_gives_up_after_max_attempts", func(t *testing.T) {
		attempts := 0
		moveFileExFunc = func(s, d string) error {
			attempts++
			return errorSharingViolation
		}
		if err := replaceFileWriteThrough("a", "b"); err != errorSharingViolation || attempts != sharingRetryAttempts {
			t.Fatalf("err=%v attempts=%d, want %d", err, attempts, sharingRetryAttempts)
		}
	})

	t.Run("recordSubscription_waits_out_real_handle_lock", func(t *testing.T) {
		readFileFunc = os.ReadFile
		moveFileExFunc = moveFileExWriteThrough
		sharingRetryDelay = 10 * time.Millisecond

		mods := filepath.Join(t.TempDir(), "mods")
		path := filepath.Join(mods, modsRecordFile)
		writeF(t, path, `{"format":1}`)
		// Hold the file open without FILE_SHARE_DELETE so MoveFileExW fails with sharing violation until released.
		wpath, err := syscall.UTF16PtrFromString(path)
		if err != nil {
			t.Fatal(err)
		}
		h, err := syscall.CreateFile(wpath, syscall.GENERIC_READ, syscall.FILE_SHARE_READ, nil, syscall.OPEN_EXISTING, syscall.FILE_ATTRIBUTE_NORMAL, 0)
		if err != nil {
			t.Fatal(err)
		}
		go func() {
			time.Sleep(35 * time.Millisecond)
			syscall.CloseHandle(h)
		}()
		written, err := recordSubscription(mods, "abcdefgh", "Gun", 123)
		if err != nil || !written {
			t.Fatalf("recordSubscription under brief handle lock: written=%v err=%v", written, err)
		}
		e := subscriptionEntry(t, []byte(readF(t, path)), "abcdefgh")
		if e["state"] != "subscribed" {
			t.Fatalf("entry = %#v", e)
		}
	})
}

func TestResolveLocalAppDataUsesKnownFolder(t *testing.T) {
	savedDir := localAppDataDir
	savedKnown := localAppDataKnownFolder
	savedProfile := profileKnownFolder
	t.Cleanup(func() {
		localAppDataDir = savedDir
		localAppDataKnownFolder = savedKnown
		profileKnownFolder = savedProfile
	})
	localAppDataDir = resolveLocalAppData

	realKnown, err := winLocalAppDataDir()
	if err != nil || realKnown == "" {
		t.Fatalf("winLocalAppDataDir failed: %q, %v", realKnown, err)
	}

	t.Run("stripped_env_uses_known_folder", func(t *testing.T) {
		t.Setenv("LOCALAPPDATA", "")
		t.Setenv("USERPROFILE", "")
		if got := resolveLocalAppData(); !samePath(got, realKnown) {
			t.Fatalf("resolveLocalAppData = %q, want %q", got, realKnown)
		}
		if got := appDataDir(); !samePath(got, filepath.Join(realKnown, "snapmap-plus")) {
			t.Fatalf("appDataDir = %q", got)
		}
	})

	t.Run("mismatched_env_prefers_known_folder", func(t *testing.T) {
		t.Setenv("LOCALAPPDATA", t.TempDir())
		t.Setenv("USERPROFILE", "")
		if got := resolveLocalAppData(); !samePath(got, realKnown) {
			t.Fatalf("resolveLocalAppData = %q, want %q", got, realKnown)
		}
	})

	t.Run("falls_back_to_env_when_known_folder_fails", func(t *testing.T) {
		fallback := t.TempDir()
		t.Setenv("LOCALAPPDATA", fallback)
		t.Setenv("USERPROFILE", "")
		localAppDataKnownFolder = func() (string, error) { return "", fmt.Errorf("shell failure") }
		t.Cleanup(func() { localAppDataKnownFolder = winLocalAppDataDir })
		if got := resolveLocalAppData(); !samePath(got, fallback) {
			t.Fatalf("resolveLocalAppData fallback = %q, want %q", got, fallback)
		}
	})

	t.Run("sandboxed_userprofile_honors_localappdata", func(t *testing.T) {
		sandboxLocal := t.TempDir()
		sandboxProfile := t.TempDir()
		t.Setenv("LOCALAPPDATA", sandboxLocal)
		t.Setenv("USERPROFILE", sandboxProfile)
		if got := resolveLocalAppData(); !samePath(got, sandboxLocal) {
			t.Fatalf("sandboxed resolveLocalAppData = %q, want %q", got, sandboxLocal)
		}
	})
}

func TestUninstallDoesNotClaimVanillaWhenRemovalFails(t *testing.T) {
	syntheticProcessGuard(t, false)
	tmp := t.TempDir()
	doom := filepath.Join(tmp, "DOOM")
	t.Setenv("LOCALAPPDATA", filepath.Join(tmp, "appdata"))
	writeF(t, filepath.Join(doom, "DOOMx64vk.exe"), "exe")
	writeF(t, filepath.Join(doom, "XINPUT1_4.dll"), "ORIGINAL")
	dist := synthDist(t, tmp, "lock-test")
	if err := cmdInstall(flags{yes: true, doom: doom, local: dist}); err != nil {
		t.Fatalf("install: %v", err)
	}

	unregistered := false
	savedUnreg := unregisterURLHandler
	unregisterURLHandler = func(func(string) bool) error { unregistered = true; return nil }
	t.Cleanup(func() { unregisterURLHandler = savedUnreg })

	// Hold XINPUT1_4.dll open without FILE_SHARE_DELETE so removal fails.
	dllPath := filepath.Join(doom, "XINPUT1_4.dll")
	wpath, err := syscall.UTF16PtrFromString(dllPath)
	if err != nil {
		t.Fatal(err)
	}
	h, err := syscall.CreateFile(wpath, syscall.GENERIC_READ, syscall.FILE_SHARE_READ, nil, syscall.OPEN_EXISTING, syscall.FILE_ATTRIBUTE_NORMAL, 0)
	if err != nil {
		t.Fatal(err)
	}
	closed := false
	defer func() {
		if !closed {
			syscall.CloseHandle(h)
		}
	}()

	var uninstallErr error
	out := allOutput(t, func() {
		uninstallErr = cmdUninstall(flags{yes: true})
	})
	if uninstallErr == nil || !strings.Contains(uninstallErr.Error(), "XINPUT1_4.dll") {
		t.Fatalf("expected uninstall error naming XINPUT1_4.dll, got %v", uninstallErr)
	}
	if strings.Contains(out, "DOOM restored to vanilla") {
		t.Fatalf("uninstall claimed vanilla restoration despite failed DLL removal:\n%s", out)
	}
	if unregistered {
		t.Fatal("uninstall unregistered URL handler despite failed DLL removal")
	}
	state := statePath(appDataDir())
	if !exists(state) {
		t.Fatal("uninstall deleted install.json despite failed DLL removal")
	}
	rec, err := loadRecord()
	if err != nil || len(rec.Files) != 1 || rec.Files[0] != "XINPUT1_4.dll" || len(rec.Backups) != 1 {
		t.Fatalf("remaining record after failed uninstall = %+v, %v", rec, err)
	}

	// Release lock and retry uninstall: now it must succeed cleanly and restore ORIGINAL.
	syscall.CloseHandle(h)
	closed = true
	if err := cmdUninstall(flags{yes: true}); err != nil {
		t.Fatalf("retry uninstall: %v", err)
	}
	if readF(t, dllPath) != "ORIGINAL" || exists(state) || !unregistered {
		t.Fatalf("retry uninstall incomplete: dll=%q stateExists=%v unregistered=%v", readF(t, dllPath), exists(state), unregistered)
	}
}
