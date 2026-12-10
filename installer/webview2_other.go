//go:build !windows

package main

import "errors"

func webview2Version() string { return "" }

func runVerifiedWebView2(path string, run func(string) error) error {
	return errors.New("WebView2 publisher verification requires Windows")
}
