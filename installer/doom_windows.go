//go:build windows

package main

import (
	"fmt"
	"path/filepath"
	"strings"
	"syscall"
	"unsafe"
)

// A single snapshot covers both renderers. Detection is best effort.
func doomIsRunning() bool {
	snapshot, err := syscall.CreateToolhelp32Snapshot(syscall.TH32CS_SNAPPROCESS, 0)
	if err != nil {
		return false
	}
	defer syscall.CloseHandle(snapshot)
	var entry syscall.ProcessEntry32
	entry.Size = uint32(unsafe.Sizeof(entry))
	for err = syscall.Process32First(snapshot, &entry); err == nil; err = syscall.Process32Next(snapshot, &entry) {
		name := syscall.UTF16ToString(entry.ExeFile[:])
		for _, exe := range doomExes {
			if strings.EqualFold(name, exe) {
				return true
			}
		}
	}
	return false
}

func steamPath() (string, error) {
	path, _, err := regGetString(`Software\Valve\Steam`, "SteamPath")
	if err != nil {
		return "", fmt.Errorf("Steam registry key not readable: %w", err)
	}
	if path == "" {
		return "", fmt.Errorf("SteamPath value not present")
	}
	return filepath.FromSlash(path), nil
}
