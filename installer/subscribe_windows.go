//go:build windows

package main

import (
	"errors"
	"fmt"
	"os"
	"runtime"
	"syscall"
	"time"
	"unsafe"
)

var (
	kernel32Subscribe   = syscall.NewLazyDLL("kernel32.dll")
	procCreateMutexW    = kernel32Subscribe.NewProc("CreateMutexW")
	procReleaseMutex    = kernel32Subscribe.NewProc("ReleaseMutex")
	procLCMapStringEx   = kernel32Subscribe.NewProc("LCMapStringEx")
	procMoveFileExW     = kernel32Subscribe.NewProc("MoveFileExW")
	advapi32Subscribe   = syscall.NewLazyDLL("advapi32.dll")
	procRegCreateKeyExW = advapi32Subscribe.NewProc("RegCreateKeyExW")
	procRegSetValueExW  = advapi32Subscribe.NewProc("RegSetValueExW")
	procRegDeleteTreeW  = advapi32Subscribe.NewProc("RegDeleteTreeW")
	procMessageBoxW     = syscall.NewLazyDLL("user32.dll").NewProc("MessageBoxW")
)

const (
	lcmapLowercase        = 0x00000100
	waitAbandoned         = 0x00000080
	storeLockWaitMillis   = 30000
	moveFileReplace       = 0x1
	moveFileWriteThrough  = 0x8
	mbOK                  = 0x00000000
	mbYesNo               = 0x00000004
	mbIconError           = 0x00000010
	mbIconQuestion        = 0x00000020
	mbSetForeground       = 0x00010000
	idYes                 = 6
	keyReadWrite          = 0x20019 | 0x20006 // KEY_READ | KEY_WRITE
	regSZ                 = 1
	errorFileNotFound     = syscall.Errno(2)
	errorAccessDenied     = syscall.Errno(5)
	errorSharingViolation = syscall.Errno(32)
	errorLockViolation    = syscall.Errno(33)
	sharingRetryAttempts  = 20
)

var (
	sharingRetryDelay = 50 * time.Millisecond
	moveFileExFunc    = moveFileExWriteThrough
	readFileFunc      = os.ReadFile
)

func isTransientSharingError(err error) bool {
	var errno syscall.Errno
	if !errors.As(err, &errno) {
		return false
	}
	return errno == errorSharingViolation || errno == errorAccessDenied || errno == errorLockViolation
}

func readFileWithSharingRetry(path string) ([]byte, error) {
	var data []byte
	var err error
	for attempt := 0; attempt < sharingRetryAttempts; attempt++ {
		data, err = readFileFunc(path)
		if err == nil || !isTransientSharingError(err) {
			return data, err
		}
		if attempt+1 < sharingRetryAttempts {
			time.Sleep(sharingRetryDelay)
		}
	}
	return nil, err
}

// storeLockName is the name of the mods folder's named mutex, computed as src/common/store_lock.h does:
// "Local\snapmap-plus-mods-" and the 64-bit FNV-1a, as 16 lowercase hex digits, of the UTF-16LE bytes (low
// byte first) of the full path with no \\?\ prefix (\\?\UNC\ read as \\), '/' as '\', no trailing
// separators past the third character, lowercased invariantly.
func storeLockName(mods string) (string, error) {
	in, err := syscall.UTF16PtrFromString(mods)
	if err != nil {
		return "", err
	}
	full := make([]uint16, 32768)
	n, err := syscall.GetFullPathName(in, uint32(len(full)), &full[0], nil)
	if err != nil || n == 0 || n >= uint32(len(full)) {
		return "", fmt.Errorf("the mods folder path %s could not be resolved", mods)
	}
	p := full[:n]
	switch {
	case hasUTF16Prefix(p, `\\?\UNC\`):
		p = append([]uint16{'\\', '\\'}, p[8:]...)
	case hasUTF16Prefix(p, `\\?\`):
		p = p[4:]
	}
	for i := range p {
		if p[i] == '/' {
			p[i] = '\\'
		}
	}
	for len(p) > 3 && p[len(p)-1] == '\\' {
		p = p[:len(p)-1]
	}
	if len(p) == 0 {
		return "", fmt.Errorf("the mods folder path %s is empty", mods)
	}
	invariant := uint16(0) // LOCALE_NAME_INVARIANT is the empty string
	lower := make([]uint16, len(p))
	k, _, _ := procLCMapStringEx.Call(uintptr(unsafe.Pointer(&invariant)), lcmapLowercase,
		uintptr(unsafe.Pointer(&p[0])), uintptr(len(p)), uintptr(unsafe.Pointer(&lower[0])), uintptr(len(lower)), 0, 0, 0)
	if int(k) != len(p) {
		return "", fmt.Errorf("the mods folder path %s could not be lowercased", mods)
	}
	return storeLockPrefix + fmt.Sprintf("%016x", fnv1aUTF16(lower)), nil
}

func hasUTF16Prefix(p []uint16, prefix string) bool {
	if len(p) < len(prefix) {
		return false
	}
	for i := 0; i < len(prefix); i++ {
		if p[i] != uint16(prefix[i]) {
			return false
		}
	}
	return true
}

// lockStore holds the mods folder's named mutex until the returned function runs. A mutex is owned by a
// thread, so the goroutine stays on its thread until the release.
func lockStore(mods string) (func(), error) {
	name, err := storeLockName(mods)
	if err != nil {
		return nil, fmt.Errorf("Snapmap+ could not lock your mods folder (%v), so nothing was changed.", err)
	}
	wname, err := syscall.UTF16PtrFromString(name)
	if err != nil {
		return nil, err
	}
	runtime.LockOSThread()
	h, _, cerr := procCreateMutexW.Call(0, 0, uintptr(unsafe.Pointer(wname)))
	if h == 0 {
		runtime.UnlockOSThread()
		return nil, fmt.Errorf("Snapmap+ could not lock your mods folder (%v), so nothing was changed.", cerr)
	}
	r, werr := syscall.WaitForSingleObject(syscall.Handle(h), storeLockWaitMillis)
	if werr != nil || (r != syscall.WAIT_OBJECT_0 && r != waitAbandoned) {
		syscall.CloseHandle(syscall.Handle(h))
		runtime.UnlockOSThread()
		return nil, errors.New("Snapmap+ is busy with your mods in another window. Try the link again in a moment; nothing was changed.")
	}
	return func() {
		procReleaseMutex.Call(h)
		syscall.CloseHandle(syscall.Handle(h))
		runtime.UnlockOSThread()
	}, nil
}

func moveFileExWriteThrough(src, dst string) error {
	from, err := syscall.UTF16PtrFromString(src)
	if err != nil {
		return err
	}
	to, err := syscall.UTF16PtrFromString(dst)
	if err != nil {
		return err
	}
	if ok, _, e := procMoveFileExW.Call(uintptr(unsafe.Pointer(from)), uintptr(unsafe.Pointer(to)), moveFileReplace|moveFileWriteThrough); ok == 0 {
		return e
	}
	return nil
}

// replaceFileWriteThrough moves src over dst in one step and returns once the move is on disk,
// retrying transient sharing/access/lock errors from AV, the indexer, or a concurrent reader.
func replaceFileWriteThrough(src, dst string) error {
	var err error
	for attempt := 0; attempt < sharingRetryAttempts; attempt++ {
		err = moveFileExFunc(src, dst)
		if err == nil || !isTransientSharingError(err) {
			return err
		}
		if attempt+1 < sharingRetryAttempts {
			time.Sleep(sharingRetryDelay)
		}
	}
	return err
}

// showSubscribeDialog is the native Yes/No question; only Yes returns true.
func showSubscribeDialog(text string) bool {
	body, err := syscall.UTF16PtrFromString(text)
	if err != nil {
		return false
	}
	title, _ := syscall.UTF16PtrFromString("Snapmap+")
	r, _, _ := procMessageBoxW.Call(0, uintptr(unsafe.Pointer(body)), uintptr(unsafe.Pointer(title)), mbYesNo|mbIconQuestion|mbSetForeground)
	return r == idYes
}

// showSubscribeErrorDialog displays a link-handler error in a native dialog so it stays visible after
// Windows closes the transient protocol-handler console.
func showSubscribeErrorDialog(text string) {
	if text == "" {
		return
	}
	body, err := syscall.UTF16PtrFromString(text)
	if err != nil {
		return
	}
	title, _ := syscall.UTF16PtrFromString("Snapmap+")
	procMessageBoxW.Call(0, uintptr(unsafe.Pointer(body)), uintptr(unsafe.Pointer(title)), mbOK|mbIconError|mbSetForeground)
}

// regCreateKey opens or creates HKCU\path for reading and writing.
func regCreateKey(path string) (syscall.Handle, error) {
	p, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return 0, err
	}
	var h syscall.Handle
	r, _, _ := procRegCreateKeyExW.Call(uintptr(syscall.HKEY_CURRENT_USER), uintptr(unsafe.Pointer(p)), 0, 0, 0,
		keyReadWrite, 0, uintptr(unsafe.Pointer(&h)), 0)
	if r != 0 {
		return 0, syscall.Errno(r)
	}
	return h, nil
}

// regSetString sets a REG_SZ value; an empty name is the key's default value.
func regSetString(h syscall.Handle, name, value string) error {
	var np *uint16
	if name != "" {
		var err error
		if np, err = syscall.UTF16PtrFromString(name); err != nil {
			return err
		}
	}
	data, err := syscall.UTF16FromString(value)
	if err != nil {
		return err
	}
	r, _, _ := procRegSetValueExW.Call(uintptr(h), uintptr(unsafe.Pointer(np)), 0, regSZ,
		uintptr(unsafe.Pointer(&data[0])), uintptr(len(data)*2))
	if r != 0 {
		return syscall.Errno(r)
	}
	return nil
}

// An empty name selects the key's default value.
func regGetString(path, name string) (value string, found bool, err error) {
	p, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return "", false, err
	}
	var h syscall.Handle
	if err := syscall.RegOpenKeyEx(syscall.HKEY_CURRENT_USER, p, 0, syscall.KEY_READ, &h); err != nil {
		if err == errorFileNotFound {
			return "", false, nil
		}
		return "", false, err
	}
	defer syscall.RegCloseKey(h)
	n, err := syscall.UTF16PtrFromString(name)
	if err != nil {
		return "", false, err
	}
	var typ, size uint32
	if err := syscall.RegQueryValueEx(h, n, nil, &typ, nil, &size); err != nil {
		if err == errorFileNotFound {
			return "", false, nil
		}
		return "", false, err
	}
	if typ != syscall.REG_SZ && typ != syscall.REG_EXPAND_SZ {
		return "", true, nil
	}
	buf := make([]uint16, size/2+1)
	size = uint32(len(buf) * 2)
	if err := syscall.RegQueryValueEx(h, n, nil, &typ, (*byte)(unsafe.Pointer(&buf[0])), &size); err != nil {
		return "", false, err
	}
	return syscall.UTF16ToString(buf), true, nil
}

func registerURLHandlerAt(classes, exe string) error {
	root := classes + `\` + urlScheme
	h, err := regCreateKey(root)
	if err != nil {
		return err
	}
	err = errors.Join(regSetString(h, "", "URL:Snapmap+ Protocol"), regSetString(h, "URL Protocol", ""))
	syscall.RegCloseKey(h)
	if err != nil {
		return err
	}
	cmd, err := regCreateKey(root + `\shell\open\command`)
	if err != nil {
		return err
	}
	defer syscall.RegCloseKey(cmd)
	return regSetString(cmd, "", urlCommandFor(exe))
}

// urlHandlerCommandAt is the registered open command, or "" when there is none.
func urlHandlerCommandAt(classes string) (string, error) {
	cmd, _, err := regGetString(classes+`\`+urlScheme+`\shell\open\command`, "")
	return cmd, err
}

// unregisterURLHandlerAt removes the scheme's whole key when its open command runs one of ours, and leaves
// another program's registration alone.
func unregisterURLHandlerAt(classes string, ours func(string) bool) error {
	cmd, err := urlHandlerCommandAt(classes)
	if err != nil || cmd == "" || !ours(cmd) {
		return err
	}
	// Ownership verification hashes the target. A registration changed during that read belongs to its writer.
	if current, err := urlHandlerCommandAt(classes); err != nil || current != cmd {
		return err
	}
	p, err := syscall.UTF16PtrFromString(classes + `\` + urlScheme)
	if err != nil {
		return err
	}
	if r, _, _ := procRegDeleteTreeW.Call(uintptr(syscall.HKEY_CURRENT_USER), uintptr(unsafe.Pointer(p))); r != 0 && syscall.Errno(r) != errorFileNotFound {
		return syscall.Errno(r)
	}
	return nil
}
