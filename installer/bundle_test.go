package main

import (
	"archive/zip"
	"bytes"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

// TestNewestRelease covers the channel choice by version, whatever order the list is in: the
// default takes the newest stable release (the newest beta while none is stable); --beta takes the
// newest release of either kind, so a stable release newer than every beta wins there too.
func TestNewestRelease(t *testing.T) {
	stable := func(tag string) ghRelease { return ghRelease{TagName: tag} }
	beta := func(tag string) ghRelease { return ghRelease{TagName: tag, Prerelease: true} }
	draft := func(tag string) ghRelease { return ghRelease{TagName: tag, Draft: true} }

	cases := []struct {
		name    string
		list    []ghRelease
		beta    bool
		wantTag string // "" = expect nil
	}{
		{"empty list", nil, false, ""},
		{"only betas -> newest beta", []ghRelease{beta("v0.2.0-beta.9"), beta("v0.2.0-beta.10")}, false, "v0.2.0-beta.10"},
		{"newer beta above a stable -> still the stable", []ghRelease{beta("v0.4.0-beta.1"), stable("v0.3.0")}, false, "v0.3.0"},
		{"stables out of order -> the highest", []ghRelease{stable("v0.3.0"), stable("v0.3.1"), stable("v0.2.9")}, false, "v0.3.1"},
		{"--beta after 1.0 -> the stable, not an older beta", []ghRelease{beta("v1.0.0-beta.26"), stable("v1.0.0")}, true, "v1.0.0"},
		{"--beta with a newer beta -> the beta", []ghRelease{stable("v1.0.0"), beta("v1.1.0-beta.1")}, true, "v1.1.0-beta.1"},
		{"drafts and other tags are skipped", []ghRelease{draft("v9.0.0"), stable("nightly"), stable("v1.0.0")}, true, "v1.0.0"},
	}
	for _, c := range cases {
		got := newestRelease(c.list, c.beta)
		if got == nil && c.wantTag == "" {
			continue
		}
		if got == nil || got.TagName != c.wantTag {
			t.Errorf("%s: got %v, want %q", c.name, got, c.wantTag)
		}
	}
}

// The changelog and the channel choice read releases newest version first.
func TestSortReleasesByVersion(t *testing.T) {
	list := []ghRelease{{TagName: "v1.0.0-beta.9"}, {TagName: "other"}, {TagName: "v1.0.0"}, {TagName: "v1.0.0-beta.10"}}
	sortReleases(list)
	want := []string{"v1.0.0", "v1.0.0-beta.10", "v1.0.0-beta.9", "other"}
	for i, r := range list {
		if r.TagName != want[i] {
			t.Fatalf("sorted = %v, want %v", list, want)
		}
	}
}

func TestBundleManifestValidatesPathsBeforeHashing(t *testing.T) {
	for _, name := range []string{
		".", "../outside", `dir\..\payload`, "dir/./payload", "dir//payload", "dir/",
		"/rooted", `\rooted`, `\\server\share\file`, `C:\rooted`, "C:relative",
		"file:stream", "dir./file", "dir /file", "dir/file ",
	} {
		t.Run(name, func(t *testing.T) {
			root := t.TempDir()
			writeF(t, filepath.Join(root, "MANIFEST.sha256"), "0  missing.dll\n0  "+name+"\n")
			_, err := loadBundle(root)
			if err == nil || !strings.Contains(err.Error(), "unsafe file path") {
				t.Fatalf("manifest containing %q: %v; want path refusal before opening missing.dll", name, err)
			}
		})
	}
}

func TestBundleManifestRejectsDuplicatePaths(t *testing.T) {
	for _, names := range [][2]string{
		{"a.dll", "a.dll"},
		{"Snapmap-Plus/UI.dll", `snapmap-plus\ui.DLL`},
		{"\u03a3.dll", "\u03c2.dll"},
	} {
		root := t.TempDir()
		writeF(t, filepath.Join(root, "MANIFEST.sha256"), "0  "+names[0]+"\n1  "+names[1]+"\n")
		if _, err := loadBundle(root); err == nil || !strings.Contains(err.Error(), "more than once") {
			t.Errorf("manifest names %q: %v; want duplicate refusal before hashing", names, err)
		}
	}
}

func TestBundleManifestRejectsUnreadableTail(t *testing.T) {
	root := t.TempDir()
	writeF(t, filepath.Join(root, "ok.dll"), "ok")
	writeF(t, filepath.Join(root, "MANIFEST.sha256"), digestOf("ok")+"  ok.dll\n"+strings.Repeat("x", 1<<17))
	if _, err := loadBundle(root); err == nil {
		t.Fatal("accepted a partial manifest after its scanner failed")
	}
}

func TestBundleZIPEntryLimit(t *testing.T) {
	entries := map[string][]byte{"nested/": nil}
	for i := 1; i < maxBundleEntries; i++ {
		entries[fmt.Sprintf("nested/%d", i)] = []byte("ok")
	}
	src := filepath.Join(t.TempDir(), releaseAsset)
	writeCustomZip(t, src, entries)
	if err := unzip(src, t.TempDir()); err != nil {
		t.Fatalf("exact entry limit: %v", err)
	}
	entries["extra/"] = nil
	writeCustomZip(t, src, entries)
	dest := t.TempDir()
	if err := unzip(src, dest); err == nil || !strings.Contains(err.Error(), "ZIP entries") {
		t.Fatalf("over entry limit: %v", err)
	}
	if out, err := os.ReadDir(dest); err != nil || len(out) != 0 {
		t.Fatalf("over-limit archive wrote entries: %v, %v", out, err)
	}
}

func TestBundleZIPExpansionLimit(t *testing.T) {
	file := func(size uint64) *zip.File {
		return &zip.File{FileHeader: zip.FileHeader{UncompressedSize64: size}}
	}
	for _, tc := range []struct {
		name  string
		files []*zip.File
		ok    bool
	}{
		{"exact", []*zip.File{file(17), file(maxBundleBytes - 17)}, true},
		{"combined", []*zip.File{file(17), file(maxBundleBytes - 16)}, false},
		{"oversized", []*zip.File{file(maxBundleBytes + 1)}, false},
		{"zip64", []*zip.File{file(1), file(^uint64(0))}, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if err := checkBundleLimits(tc.files); (err == nil) != tc.ok {
				t.Errorf("bundle size check: %v, want accepted=%v", err, tc.ok)
			}
		})
	}
}

func TestBundleZIPRefusesUnderstatedSize(t *testing.T) {
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	data := bytes.Repeat([]byte("a"), 4096)
	w, err := zw.CreateRaw(&zip.FileHeader{
		Name: "data", Method: zip.Store, UncompressedSize64: 16, CompressedSize64: uint64(len(data)),
	})
	if err != nil {
		t.Fatal(err)
	}
	if _, err = w.Write(data); err != nil {
		t.Fatal(err)
	}
	if err := zw.Close(); err != nil {
		t.Fatal(err)
	}
	src, dest := filepath.Join(t.TempDir(), releaseAsset), t.TempDir()
	if err := os.WriteFile(src, buf.Bytes(), 0644); err != nil {
		t.Fatal(err)
	}
	if err := unzip(src, dest); err == nil {
		t.Fatal("accepted an entry whose data exceeds its header")
	}
	info, err := os.Stat(filepath.Join(dest, "data"))
	if err != nil || info.Size() > 16 {
		t.Fatalf("entry exceeded its declared expansion budget: %v, %v", info, err)
	}
}
