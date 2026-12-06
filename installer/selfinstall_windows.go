//go:build windows

package main

import (
	"os"
	"path/filepath"
	"strings"
	"syscall"
)

var (
	localAppDataKnownFolder = winLocalAppDataDir
	profileKnownFolder      = winProfileDir
)

func winLocalAppDataDir() (string, error) {
	// FOLDERID_LocalAppData = {F1B32785-6FBA-4FCF-9D55-7B8E7F157091}
	id := syscall.GUID{Data1: 0xF1B32785, Data2: 0x6FBA, Data3: 0x4FCF, Data4: [8]byte{0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91}}
	return winKnownFolder(&id)
}

func winProfileDir() (string, error) {
	// FOLDERID_Profile = {5E6C858F-0E22-4760-9AFE-EA3317B67173}
	id := syscall.GUID{Data1: 0x5e6c858f, Data2: 0x0e22, Data3: 0x4760, Data4: [8]byte{0x9a, 0xfe, 0xea, 0x33, 0x17, 0xb6, 0x71, 0x73}}
	return winKnownFolder(&id)
}

// resolveLocalAppData resolves FOLDERID_LocalAppData via SHGetKnownFolderPath so the installer matches
// the C backend (src/common/profile_dir.h) even when launched from a stripped protocol environment,
// falling back to LOCALAPPDATA only if the shell query fails. When USERPROFILE is redirected away from
// the real Windows profile alongside LOCALAPPDATA (e.g. installer/sim/run.ps1), LOCALAPPDATA is honored.
func resolveLocalAppData() string {
	env := os.Getenv("LOCALAPPDATA")
	if env != "" {
		if up := os.Getenv("USERPROFILE"); up != "" {
			if profile, err := profileKnownFolder(); err == nil && profile != "" &&
				!strings.EqualFold(filepath.Clean(up), filepath.Clean(profile)) {
				return env
			}
		}
	}
	if known, err := localAppDataKnownFolder(); err == nil && known != "" {
		return known
	}
	return env
}
