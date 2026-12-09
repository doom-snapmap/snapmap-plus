//go:build !windows

package main

import "errors"

func doomIsRunning() bool { return false }

func steamPath() (string, error) { return "", errors.New("Steam registry requires Windows") }
