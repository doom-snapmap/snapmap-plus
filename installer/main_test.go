package main

import (
	"io"
	"os"
	"testing"
)

// TestMain keeps every test offline and non-interactive: run from a console, stdin is a terminal, and the
// lifecycle tests must not depend on how an unanswered prompt resolves.
func TestMain(m *testing.M) {
	confirmationInput = func() io.ReadCloser { return nil }
	// No test reaches GitHub: an unmocked release lookup goes to a closed loopback port.
	os.Setenv(apiBaseEnv, "http://127.0.0.1:1")
	// Install lifecycle tests must not download or launch the Evergreen bootstrapper.
	detectWebView2 = func() string { return "1.0.0.0" }
	// No test changes the player's snapmapplus:// registration; registry tests use a scratch key.
	registerURLHandler = func(string) error { return nil }
	unregisterURLHandler = func(func(string) bool) error { return nil }
	// Keep tests isolated from the real user profile and native dialogs; dedicated tests restore these.
	localAppDataDir = func() string { return os.Getenv("LOCALAPPDATA") }
	notifySubscribeError = func(string) {}
	os.Exit(m.Run())
}
