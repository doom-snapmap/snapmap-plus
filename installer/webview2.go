package main

import (
	"fmt"
	"io"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
)

// The stable client GUID of the Microsoft Edge WebView2 *Runtime* (Evergreen). When the runtime is installed
// it registers under EdgeUpdate\Clients\{GUID} with a non-empty "pv" (product version) -- machine-wide under
// HKLM (EdgeUpdate is 32-bit, so WOW6432Node on 64-bit Windows) or per-user under HKCU.
const webview2ClientGUID = `{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}`

// Microsoft's Evergreen bootstrapper downloads and installs WebView2.
// See https://developer.microsoft.com/microsoft-edge/webview2/ .
const webview2BootstrapURL = "https://go.microsoft.com/fwlink/p/?LinkId=2124703"

// The Evergreen bootstrapper is normally about 2 MiB.
const maxWebView2Download = 64 << 20

var (
	detectWebView2 = webview2Version
	setupWebView2  = installWebView2Runtime
)

// ensureWebView2Runtime offers setup only when the runtime is missing.
// The mod is already installed, so setup failure does not undo the bundle install.
func ensureWebView2Runtime(f flags) {
	if v := detectWebView2(); v != "" {
		ui.OK("WebView2 runtime: present (%s).", v)
		return
	}
	ui.Section("WebView2 runtime")
	ui.Note("The Snapmap+ UI renders in Microsoft's Edge WebView2 runtime, which isn't installed on this machine.")
	if !confirm(f.yes, "Install the WebView2 runtime now (a ~2 MB download from Microsoft)?") {
		ui.Skip("Snapmap+ is installed, but its window won't appear until the runtime is present.\n" +
			"Get it later from https://developer.microsoft.com/microsoft-edge/webview2/ (the \"Evergreen\" runtime).")
		return
	}
	ui.Note("Installing it now (a ~2 MB download from Microsoft)...")
	if err := setupWebView2(); err != nil {
		ui.Warn("couldn't install the WebView2 runtime automatically (%v).\n"+
			"Snapmap+ is installed. Get the runtime from https://developer.microsoft.com/microsoft-edge/webview2/\n"+
			"(the \"Evergreen Standalone Installer\") and the UI will work on the next launch.", err)
		return
	}
	if v := detectWebView2(); v != "" {
		ui.OK("WebView2 runtime installed (%s).", v)
	} else {
		ui.OK("WebView2 runtime installer finished.")
	}
}

// installWebView2Runtime downloads Microsoft's evergreen bootstrapper and runs it with the documented
// unattended flags (/silent /install).
func installWebView2Runtime() error {
	return stageWebView2("", func(path string) error {
		return downloadWebView2(downloadClient, webview2BootstrapURL, path, maxWebView2Download)
	}, runWebView2)
}

func stageWebView2(tempRoot string, download, run func(string) error) error {
	dir, err := os.MkdirTemp(tempRoot, "snapmap-plus-webview2-*")
	if err != nil {
		return err
	}
	defer os.RemoveAll(dir)
	path := filepath.Join(dir, "MicrosoftEdgeWebview2Setup.exe")
	if err := download(path); err != nil {
		return fmt.Errorf("download failed: %w", err)
	}
	return runVerifiedWebView2(path, run)
}

func runWebView2(path string) error {
	if out, err := exec.Command(path, "/silent", "/install").CombinedOutput(); err != nil {
		if s := strings.TrimSpace(string(out)); s != "" {
			return fmt.Errorf("%v: %s", err, s)
		}
		return err
	}
	return nil
}

// The fwlink redirects to a rotating download. Require TLS at every hop.
func downloadWebView2(base *http.Client, url, path string, limit int64) error {
	req, err := http.NewRequest("GET", url, nil)
	if err != nil {
		return err
	}
	if req.URL.Scheme != "https" {
		return fmt.Errorf("WebView2 download requires HTTPS")
	}
	client := http.Client{Transport: base.Transport, Timeout: base.Timeout,
		CheckRedirect: func(next *http.Request, via []*http.Request) error {
			if next.URL.Scheme != "https" {
				return fmt.Errorf("WebView2 redirect requires HTTPS")
			}
			if len(via) >= 10 {
				return fmt.Errorf("too many WebView2 download redirects")
			}
			return nil
		},
	}
	req.Header.Set("User-Agent", "snapmap-plus-installer")
	resp, err := client.Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return fmt.Errorf("HTTP %d", resp.StatusCode)
	}
	if resp.ContentLength > limit {
		return fmt.Errorf("WebView2 download exceeds %d bytes", limit)
	}
	out, err := os.OpenFile(path, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	if err != nil {
		return err
	}
	n, cerr := io.Copy(out, io.LimitReader(resp.Body, limit))
	if n == limit && cerr == nil {
		_, err := io.CopyN(io.Discard, resp.Body, 1)
		switch err {
		case nil:
			cerr = fmt.Errorf("WebView2 download exceeds %d bytes", limit)
		case io.EOF:
		default:
			cerr = err
		}
	}
	if closeErr := out.Close(); cerr == nil {
		cerr = closeErr
	}
	return cerr
}
