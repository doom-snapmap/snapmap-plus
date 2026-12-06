//go:build !windows

package main

import "os"

// Elsewhere there is no registry, named mutex or dialog: the link handler is a Windows feature.

func lockStore(string) (func(), error) { return func() {}, nil }

func readFileWithSharingRetry(path string) ([]byte, error) { return os.ReadFile(path) }

func replaceFileWriteThrough(src, dst string) error { return os.Rename(src, dst) }

func showSubscribeDialog(string) bool { return false }

func showSubscribeErrorDialog(string) {}

func registerURLHandlerAt(string, string) error { return nil }

func unregisterURLHandlerAt(string, func(string) bool) error { return nil }
