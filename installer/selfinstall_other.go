//go:build !windows

package main

import "os"

func resolveLocalAppData() string {
	return os.Getenv("LOCALAPPDATA")
}
