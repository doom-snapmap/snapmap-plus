package main

import (
	"errors"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
)

func TestWebView2ManualFallback(t *testing.T) {
	savedUI, savedDetect, savedSetup := ui, detectWebView2, setupWebView2
	t.Cleanup(func() { ui, detectWebView2, setupWebView2 = savedUI, savedDetect, savedSetup })
	c, output := testConsole(false)
	ui = c
	detectWebView2 = func() string { return "" }
	setupWebView2 = func() error { return errors.New("publisher verification failed") }
	ensureWebView2Runtime(flags{yes: true})
	for _, want := range []string{"publisher verification failed", "Snapmap+ is installed.",
		"https://developer.microsoft.com/microsoft-edge/webview2/", "Evergreen Standalone Installer"} {
		if !strings.Contains(output.String(), want) {
			t.Errorf("manual instructions missing %q in %s", want, output.String())
		}
	}
}

func TestWebView2Download(t *testing.T) {
	var plainVisited atomic.Bool
	plain := httptest.NewServer(http.HandlerFunc(func(http.ResponseWriter, *http.Request) {
		plainVisited.Store(true)
	}))
	defer plain.Close()
	server := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/redirect":
			http.Redirect(w, r, "/ok", http.StatusFound)
		case "/downgrade":
			http.Redirect(w, r, plain.URL, http.StatusFound)
		case "/loop":
			http.Redirect(w, r, "/loop", http.StatusFound)
		case "/truncated":
			w.Header().Set("Content-Length", "5")
			io.WriteString(w, "abc")
		case "/ok":
			io.WriteString(w, "12345")
		case "/large":
			io.WriteString(w, "123456")
		case "/chunked":
			w.(http.Flusher).Flush()
			io.WriteString(w, "123456")
		default:
			http.NotFound(w, r)
		}
	}))
	defer server.Close()

	for _, tt := range []struct{ route, failure string }{
		{"/redirect", ""}, {"/downgrade", "requires HTTPS"}, {"/loop", "too many"},
		{"/truncated", "unexpected EOF"}, {"/large", "exceeds"}, {"/chunked", "exceeds"},
		{"/absent", "404"},
	} {
		t.Run(tt.route[1:], func(t *testing.T) {
			dest := filepath.Join(t.TempDir(), "setup.exe")
			err := downloadWebView2(server.Client(), server.URL+tt.route, dest, 5)
			if tt.failure != "" {
				if err == nil || !strings.Contains(err.Error(), tt.failure) {
					t.Fatalf("download error = %v, want %q", err, tt.failure)
				}
				if st, err := os.Stat(dest); err == nil && st.Size() > 5 {
					t.Fatalf("wrote %d bytes past a 5-byte limit", st.Size())
				}
				return
			}
			if err != nil {
				t.Fatal(err)
			}
			if got, err := os.ReadFile(dest); err != nil || string(got) != "12345" {
				t.Fatalf("payload = %q, %v", got, err)
			}
		})
	}
	if err := downloadWebView2(plain.Client(), plain.URL, filepath.Join(t.TempDir(), "setup.exe"), 5); err == nil || plainVisited.Load() {
		t.Fatalf("plain HTTP reached the server or did not fail: %v", err)
	}
}

func TestWebView2CleansPartialDownload(t *testing.T) {
	root := t.TempDir()
	interrupted := errors.New("transfer interrupted")
	err := stageWebView2(root, func(path string) error {
		if filepath.Dir(filepath.Dir(path)) != root {
			t.Fatalf("bootstrapper is outside private staging directory: %s", path)
		}
		if err := os.WriteFile(path, []byte("partial download"), 0600); err != nil {
			t.Fatal(err)
		}
		return interrupted
	}, func(string) error { t.Fatal("launched partial download"); return nil })
	if !errors.Is(err, interrupted) {
		t.Fatal(err)
	}
	if entries, err := os.ReadDir(root); err != nil || len(entries) != 0 {
		t.Fatalf("staging directory after interruption = %v, %v", entries, err)
	}
}
