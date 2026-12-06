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

func TestURLHandlerRegistrationRoundTrip(t *testing.T) {
	scratch := fmt.Sprintf(`Software\snapmap-plus-test-%d-%d`, os.Getpid(), time.Now().UnixNano())
	t.Cleanup(func() {
		p, _ := syscall.UTF16PtrFromString(scratch)
		procRegDeleteTreeW.Call(uintptr(syscall.HKEY_CURRENT_USER), uintptr(unsafe.Pointer(p)))
		procRegDeleteKeyW := syscall.NewLazyDLL("advapi32.dll").NewProc("RegDeleteKeyW")
		procRegDeleteKeyW.Call(uintptr(syscall.HKEY_CURRENT_USER), uintptr(unsafe.Pointer(p)))
	})
	classes := scratch + `\Classes`
	exe := filepath.Join(t.TempDir(), "snapmap-plus.exe")
	for i := 0; i < 2; i++ { // registration is idempotent
		if err := registerURLHandlerAt(classes, exe); err != nil {
			t.Fatal(err)
		}
	}
	if got, err := urlHandlerCommandAt(classes); err != nil || got != `"`+exe+`" url "%1"` {
		t.Fatalf("command = %q, %v", got, err)
	}
	if v, found, err := regGetDefault(classes + `\snapmapplus`); err != nil || !found || v != "URL:Snapmap+ Protocol" {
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
	if _, found, err := regGetDefault(classes + `\snapmapplus`); err != nil || found {
		t.Fatalf("registration still present: found=%v err=%v", found, err)
	}
	if err := unregisterURLHandlerAt(classes, ours); err != nil {
		t.Fatalf("removing an absent registration: %v", err)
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
