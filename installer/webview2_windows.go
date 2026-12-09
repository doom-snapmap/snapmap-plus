package main

import (
	"fmt"
	"strings"
	"syscall"
	"unsafe"
)

const webview2ClientKey = `SOFTWARE\Microsoft\EdgeUpdate\Clients\` + webview2ClientGUID

func webview2Version() string {
	return probeWebView2(readWebView2Version)
}

func probeWebView2(read func(syscall.Handle, uint32) string) string {
	// The 32-bit machine view is SOFTWARE\WOW6432Node on 64-bit Windows.
	for _, key := range []struct {
		hive syscall.Handle
		view uint32
	}{
		{syscall.HKEY_LOCAL_MACHINE, syscall.KEY_WOW64_32KEY},
		{syscall.HKEY_CURRENT_USER, 0},
		{syscall.HKEY_LOCAL_MACHINE, syscall.KEY_WOW64_64KEY},
	} {
		v := strings.TrimSpace(read(key.hive, key.view))
		if v != "" && v != "0.0.0.0" {
			return v
		}
	}
	return ""
}

func readWebView2Version(hive syscall.Handle, view uint32) string {
	path, _ := syscall.UTF16PtrFromString(webview2ClientKey)
	var key syscall.Handle
	if err := syscall.RegOpenKeyEx(hive, path, 0, syscall.KEY_QUERY_VALUE|view, &key); err != nil {
		return ""
	}
	defer syscall.RegCloseKey(key)
	name, _ := syscall.UTF16PtrFromString("pv")
	var buf [256]uint16 // Room for a dotted product version and its terminator.
	var typ uint32
	size := uint32(unsafe.Sizeof(buf))
	if err := syscall.RegQueryValueEx(key, name, nil, &typ, (*byte)(unsafe.Pointer(&buf[0])), &size); err != nil || typ != syscall.REG_SZ || size%2 != 0 {
		return ""
	}
	return syscall.UTF16ToString(buf[:size/2])
}

func runVerifiedWebView2(path string, run func(string) error) error {
	name, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return err
	}
	// Hold a read handle that denies writes and deletion until the verified image finishes.
	file, err := syscall.CreateFile(name, syscall.GENERIC_READ, syscall.FILE_SHARE_READ, nil, syscall.OPEN_EXISTING, 0, 0)
	if err != nil {
		return err
	}
	defer syscall.CloseHandle(file)
	if err := verifyWebView2Publisher(name, file); err != nil {
		return fmt.Errorf("WebView2 publisher verification failed: %w", err)
	}
	return run(path)
}
