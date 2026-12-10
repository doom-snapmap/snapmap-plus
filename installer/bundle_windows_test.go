package main

import (
	"path/filepath"
	"testing"
)

func TestBundleManifestRefusesExternalJunction(t *testing.T) {
	root, outside := t.TempDir(), t.TempDir()
	writeF(t, filepath.Join(outside, "payload.dll"), "outside")
	makeDirectoryJunction(t, filepath.Join(root, "linked"), outside)
	writeF(t, filepath.Join(root, "MANIFEST.sha256"), digestOf("outside")+"  linked/payload.dll\n")
	if _, err := loadBundle(root); err == nil {
		t.Fatal("manifest accepted a file reached through a junction outside the bundle")
	}
}
