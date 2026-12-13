package main

import (
	"archive/zip"
	"bufio"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"time"
	"unicode"
)

// repoSlug is the GitHub "owner/repo" the installer downloads releases from.
const repoSlug = "doom-snapmap/snapmap-plus"

// githubAPI is the GitHub REST API root every release lookup uses.
const githubAPI = "https://api.github.com"

// apiBaseEnv names a test seam: a loopback URL (http://127.0.0.1:<port>) that replaces githubAPI so
// the real executable can run against a local mock of the Releases API. It is unset in normal use,
// and any value that is not a loopback URL is ignored, so it cannot redirect downloads elsewhere.
const apiBaseEnv = "SNAPMAP_PLUS_API_BASE"

func loopbackHost(host string) bool {
	return host == "127.0.0.1" || host == "::1" || strings.EqualFold(host, "localhost")
}

// apiBase returns githubAPI, or the loopback override named by apiBaseEnv.
func apiBase() string {
	v := strings.TrimRight(strings.TrimSpace(os.Getenv(apiBaseEnv)), "/")
	if v == "" {
		return githubAPI
	}
	if u, err := url.Parse(v); err == nil && (u.Scheme == "http" || u.Scheme == "https") {
		if loopbackHost(u.Hostname()) {
			return v
		}
	}
	ui.Warn("ignoring %s=%q: only a loopback URL is accepted", apiBaseEnv, v)
	return githubAPI
}

// releasesURL is the Releases API collection for repoSlug.
func releasesURL() string { return apiBase() + "/repos/" + repoSlug + "/releases" }

// releaseAsset is the stable asset name CI publishes on every release (so latest/download works).
const releaseAsset = "snapmap-plus-bundle.zip"

// bundle is a ready-to-deploy overlay tree (a dist/ dir) plus its MANIFEST.sha256 file list.
type bundle struct {
	root    string
	files   []manifestEntry
	version string // the resolved release tag (e.g. v0.1.0-beta.1), or "local"
}

type manifestEntry struct {
	rel    string // overlay-relative path, e.g. "snapmap-plus\snapmap-plus-ui.dll"
	sha256 string
}

// acquireBundle returns a verified bundle (from --local, else a downloaded release) plus a cleanup func.
func acquireBundle(f flags) (*bundle, func(), error) {
	noop := func() {}
	if f.local != "" {
		b, err := loadBundle(f.local)
		if b != nil {
			b.version = "local"
		}
		return b, noop, err
	}
	dir, tag, cleanup, err := downloadReleaseFn(f)
	if err != nil {
		return nil, noop, err
	}
	b, err := loadBundle(dir)
	if err != nil {
		cleanup()
		return nil, noop, err
	}
	b.version = tag
	return b, cleanup, nil
}

// loadBundle validates every manifest-listed file before installation starts.
func loadBundle(root string) (*bundle, error) {
	missingManifest := fmt.Errorf("%q isn't a Snapmap+ build folder (no MANIFEST.sha256) -- point --local at a dist/ folder built by package.ps1", root)
	dir, err := os.OpenRoot(root)
	if err != nil {
		return nil, missingManifest
	}
	defer dir.Close()
	f, err := dir.Open("MANIFEST.sha256")
	if err != nil {
		return nil, missingManifest
	}
	defer f.Close()

	var entries []manifestEntry
	seen := make(map[string]bool)
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		line := strings.TrimLeftFunc(sc.Text(), unicode.IsSpace)
		if line == "" {
			continue
		}
		sep := strings.IndexFunc(line, unicode.IsSpace)
		if sep < 0 {
			return nil, fmt.Errorf("the build's MANIFEST is malformed (%q) -- re-download or rebuild with package.ps1", line)
		}
		rel, err := bundlePath(strings.TrimLeftFunc(line[sep:], unicode.IsSpace))
		if err != nil {
			return nil, fmt.Errorf("the build's MANIFEST contains %w", err)
		}
		key := strings.Map(foldBundleRune, rel)
		if seen[key] {
			return nil, fmt.Errorf("the build's MANIFEST lists %q more than once", rel)
		}
		seen[key] = true
		entries = append(entries, manifestEntry{
			rel:    rel,
			sha256: strings.ToLower(line[:sep]),
		})
	}
	if err := sc.Err(); err != nil {
		return nil, fmt.Errorf("couldn't read the build's MANIFEST: %w", err)
	}
	if len(entries) == 0 {
		return nil, fmt.Errorf("%q has an empty MANIFEST -- the build looks incomplete", root)
	}
	for _, e := range entries {
		member, err := dir.Open(e.rel)
		if err != nil {
			return nil, fmt.Errorf("the build is incomplete -- couldn't open %s in the bundle (%w). Rebuild with package.ps1, or re-download", e.rel, err)
		}
		got, err := readerSHA256(member)
		member.Close()
		if err != nil {
			return nil, fmt.Errorf("couldn't read %s in the bundle: %w", e.rel, err)
		}
		if got != e.sha256 {
			return nil, fmt.Errorf("integrity check failed on %s (hash mismatch) -- the download may be corrupted or tampered. Try again", e.rel)
		}
	}
	return &bundle{root: root, files: entries}, nil
}

// package.ps1 writes backslashes in manifests; ZIP tools also emit slash-separated names.
func bundlePath(name string) (string, error) {
	slashed := strings.ReplaceAll(name, `\`, "/")
	rel, err := filepath.Localize(slashed)
	if err != nil || strings.ContainsAny(slashed, `:<>"|?*`) {
		return "", fmt.Errorf("an unsafe file path (%q)", name)
	}
	for part := range strings.SplitSeq(slashed, "/") {
		// Win32 can discard trailing dots and spaces from a path component.
		if strings.HasSuffix(part, ".") || strings.HasSuffix(part, " ") {
			return "", fmt.Errorf("an unsafe file path (%q)", name)
		}
	}
	return rel, nil
}

// Pick the smallest rune in each EqualFold class so duplicate checks also
// catch Unicode names with more than two case variants.
func foldBundleRune(r rune) rune {
	for {
		next := unicode.SimpleFold(r)
		if next <= r {
			return next
		}
		r = next
	}
}

func fileSHA256(path string) (string, error) {
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer f.Close()
	return readerSHA256(f)
}

func readerSHA256(r io.Reader) (string, error) {
	h := sha256.New()
	if _, err := io.Copy(h, r); err != nil {
		return "", err
	}
	return hex.EncodeToString(h.Sum(nil)), nil
}

// GitHub releases. Private repositories require a token; public beta releases do not.

type ghRelease struct {
	TagName     string    `json:"tag_name"`
	Name        string    `json:"name"`
	Draft       bool      `json:"draft"`
	Prerelease  bool      `json:"prerelease"`
	PublishedAt string    `json:"published_at"`
	Body        string    `json:"body"`
	HTMLURL     string    `json:"html_url"`
	Assets      []ghAsset `json:"assets"`
}

func (r *ghRelease) asset(name string) *ghAsset {
	for i := range r.Assets {
		if r.Assets[i].Name == name {
			return &r.Assets[i]
		}
	}
	return nil
}

type ghAsset struct {
	Name               string `json:"name"`
	URL                string `json:"url"`                  // API URL (token-authed private download)
	BrowserDownloadURL string `json:"browser_download_url"` // public URL
	Digest             string `json:"digest"`               // "sha256:<hex>" (may be empty)
	Size               int64  `json:"size"`                 // bytes (0 when unknown)
}

// downloadReleaseFn is the download step; tests replace it so routing runs without a network.
var downloadReleaseFn = downloadRelease

// downloadRelease resolves the requested release, refuses one older than the installation in f.doom
// unless --release names it, then downloads its bundle zip (with the token if set) into a temp dir.
func downloadRelease(f flags) (dir string, tag string, cleanup func(), err error) {
	noop := func() {}
	token := resolveToken(f)

	rel, err := fetchRelease(f, token)
	if err != nil {
		return "", "", noop, err
	}
	if f.release == "" {
		if err := refuseDowngrade(f.doom, rel.TagName, f.beta); err != nil {
			return "", "", noop, err
		}
	}
	asset := rel.asset(releaseAsset)
	if asset == nil {
		return "", "", noop, fmt.Errorf("release %s is missing its download -- it may still be publishing, so try again in a minute", rel.TagName)
	}

	tmp, err := os.MkdirTemp("", "snapmap-plus-bundle-")
	if err != nil {
		return "", "", noop, err
	}
	cleanup = func() { os.RemoveAll(tmp) }
	zipPath := filepath.Join(tmp, releaseAsset)
	if err := downloadAsset(asset, token, zipPath); err != nil {
		cleanup()
		return "", "", noop, err
	}
	if err := unzip(zipPath, tmp); err != nil {
		cleanup()
		return "", "", noop, err
	}
	return tmp, rel.TagName, cleanup, nil
}

// fetchRelease picks the release to install: an explicit --release tag, else the newest release by
// version -- with --beta of either kind, otherwise the newest stable one (the newest beta while no
// stable release exists).
func fetchRelease(f flags, token string) (*ghRelease, error) {
	if f.release != "" {
		var r ghRelease
		if err := apiGet(releasesURL()+"/tags/"+url.PathEscape(f.release), token, &r); err != nil {
			return nil, err
		}
		return &r, nil
	}
	list, err := listReleases(token)
	if err != nil {
		return nil, err
	}
	if r := newestRelease(list, f.beta); r != nil {
		return r, nil
	}
	return nil, fmt.Errorf("no Snapmap+ release has been published yet -- try again later")
}

// releasePages bounds how many pages of 100 releases a listing reads.
const releasePages = 10

// listReleases returns every published release, newest version first.
func listReleases(token string) ([]ghRelease, error) {
	var all []ghRelease
	for page := 1; page <= releasePages; page++ {
		var batch []ghRelease
		if err := apiGet(fmt.Sprintf("%s?per_page=100&page=%d", releasesURL(), page), token, &batch); err != nil {
			return nil, err
		}
		all = append(all, batch...)
		if len(batch) < 100 {
			break
		}
	}
	published := all[:0]
	for _, r := range all {
		if !r.Draft {
			published = append(published, r)
		}
	}
	sortReleases(published)
	return published, nil
}

// sortReleases orders releases newest version first; a tag that is not a version goes last.
func sortReleases(list []ghRelease) {
	sort.SliceStable(list, func(i, j int) bool {
		vi, vj := releaseVersionRE.MatchString(list[i].TagName), releaseVersionRE.MatchString(list[j].TagName)
		if vi != vj || !vi {
			return vi
		}
		c, _ := compareVersions(list[i].TagName, list[j].TagName)
		return c > 0
	})
}

// newestRelease returns the newest published release by version: of either kind with beta, else
// the newest stable release, or the newest beta when none is stable. It returns nil when nothing is
// published.
func newestRelease(list []ghRelease, beta bool) *ghRelease {
	var newest, newestStable *ghRelease
	for i := range list {
		r := &list[i]
		if r.Draft || !releaseVersionRE.MatchString(r.TagName) {
			continue
		}
		if c, _ := compareVersions(r.TagName, tagOf(newest)); newest == nil || c > 0 {
			newest = r
		}
		if c, _ := compareVersions(r.TagName, tagOf(newestStable)); !r.Prerelease && (newestStable == nil || c > 0) {
			newestStable = r
		}
	}
	if beta || newestStable == nil {
		return newest
	}
	return newestStable
}

func tagOf(r *ghRelease) string {
	if r == nil {
		return ""
	}
	return r.TagName
}

// newerInstalled is a release choice older than the installed version: an install or update without
// --release never moves to an older version.
type newerInstalled struct {
	installed, chosen string
	beta              bool
}

func (e *newerInstalled) Error() string {
	msg := fmt.Sprintf("Snapmap+ %s is installed, which is newer than %s, the newest ", e.installed, e.chosen)
	if e.beta {
		msg += "published release; nothing was changed."
	} else {
		msg += "stable release; nothing was changed. For the newest beta, run: snapmap-plus update --beta."
	}
	return msg + fmt.Sprintf(" To install %s anyway, run: snapmap-plus update --release %s", e.chosen, e.chosen)
}

// refuseDowngrade returns a newerInstalled when doom's recorded installation is newer than tag.
func refuseDowngrade(doom, tag string, beta bool) error {
	rec, err := loadRecord()
	if err != nil || !samePath(rec.DoomPath, doom) {
		return nil
	}
	if c, ok := compareVersions(tag, rec.Version); ok && c < 0 {
		return &newerInstalled{installed: rec.Version, chosen: tag, beta: beta}
	}
	return nil
}

// apiClient bounds every Releases API request, so a stalled network fails with a message.
var apiClient = &http.Client{Timeout: 30 * time.Second}

// downloadClient bounds a download: the wait for the server to answer, and the whole transfer.
var downloadClient = func() *http.Client {
	t := http.DefaultTransport.(*http.Transport).Clone()
	t.ResponseHeaderTimeout = 30 * time.Second
	return &http.Client{Transport: t, Timeout: 15 * time.Minute}
}()

func apiGet(url, token string, out interface{}) error {
	return apiGetWith(apiClient, url, token, out)
}

func apiGetWith(client *http.Client, url, token string, out interface{}) error {
	req, err := http.NewRequest("GET", url, nil)
	if err != nil {
		return err
	}
	req.Header.Set("User-Agent", "snapmap-plus-installer")
	req.Header.Set("Accept", "application/vnd.github+json")
	if token != "" {
		req.Header.Set("Authorization", "Bearer "+token)
	}
	resp, err := client.Do(req)
	if err != nil {
		return fmt.Errorf("couldn't reach GitHub (%v) -- check your internet connection and try again", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return fmt.Errorf("%s", friendlyHTTP(resp.StatusCode, token))
	}
	return json.NewDecoder(resp.Body).Decode(out)
}

// friendlyHTTP turns a GitHub API status code into a plain-English, actionable message.
func friendlyHTTP(code int, token string) string {
	switch code {
	case http.StatusUnauthorized: // 401
		return "your access token was rejected (401) -- double-check it with whoever gave it to you, then run: snapmap-plus set-token <token>"
	case http.StatusForbidden: // 403
		return "GitHub denied or rate-limited the request (403) -- wait a few minutes and try again"
	case http.StatusNotFound: // 404
		if token == "" {
			return "couldn't find that release (404) -- list the published versions with: snapmap-plus changelog all"
		}
		return "couldn't find that release (404) -- check the version, or your token may not have access to this repository"
	default:
		return fmt.Sprintf("GitHub returned an error (HTTP %d) -- try again in a moment", code)
	}
}

// downloadAsset fetches the asset: with a token, the API asset URL + octet-stream (the only way to pull a
// private-repo asset); without, the public browser_download_url.
func downloadAsset(a *ghAsset, token, dest string) error {
	url, accept := a.BrowserDownloadURL, ""
	if token != "" {
		url, accept = a.URL, "application/octet-stream"
	}
	req, err := http.NewRequest("GET", url, nil)
	if err != nil {
		return err
	}
	req.Header.Set("User-Agent", "snapmap-plus-installer")
	if accept != "" {
		req.Header.Set("Accept", accept)
	}
	if token != "" {
		req.Header.Set("Authorization", "Bearer "+token)
	}
	resp, err := downloadClient.Do(req)
	if err != nil {
		return fmt.Errorf("couldn't download %s (%v) -- check your internet connection and try again", a.Name, err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return fmt.Errorf("couldn't download %s (HTTP %d) -- try again in a moment", a.Name, resp.StatusCode)
	}
	out, err := os.Create(dest)
	if err != nil {
		return err
	}
	h := sha256.New()
	n, copyErr := io.Copy(io.MultiWriter(out, h), resp.Body)
	closeErr := out.Close()
	if err := assetCheck(a, n, hex.EncodeToString(h.Sum(nil)), errors.Join(copyErr, closeErr)); err != nil {
		os.Remove(dest)
		return err
	}
	return nil
}

// assetCheck refuses an incomplete or altered download: a transfer error, a byte count that
// differs from the release's asset size, or bytes whose SHA-256 differs from the asset digest.
func assetCheck(a *ghAsset, n int64, sum string, transferErr error) error {
	if transferErr != nil {
		return fmt.Errorf("the download of %s did not complete (%v) -- check your internet connection and try again", a.Name, transferErr)
	}
	if a.Size > 0 && n != a.Size {
		return fmt.Errorf("the download of %s is incomplete (%d of %d bytes) -- try again", a.Name, n, a.Size)
	}
	if want, ok := strings.CutPrefix(a.Digest, "sha256:"); ok && want != "" && !strings.EqualFold(want, sum) {
		return fmt.Errorf("integrity check failed on %s (SHA-256 differs from the release) -- the download may be corrupted or tampered. Try again", a.Name)
	}
	return nil
}

// Token storage.

func tokenPath() (string, error) {
	dir := appDataDir()
	if dir == "" {
		return "", fmt.Errorf("couldn't find your local app-data folder (the LOCALAPPDATA environment variable is not set)")
	}
	return filepath.Join(dir, "token"), nil
}

// resolveToken: --token flag > SNAPMAP_PLUS_TOKEN env > the saved token file.
func resolveToken(f flags) string {
	if f.token != "" {
		return f.token
	}
	if t := os.Getenv("SNAPMAP_PLUS_TOKEN"); t != "" {
		return t
	}
	if p, err := tokenPath(); err == nil {
		if b, err := os.ReadFile(p); err == nil {
			return strings.TrimSpace(string(b))
		}
	}
	return ""
}

// cmdSetToken saves a GitHub token so install/update can pull from a private repo (closed beta).
func cmdSetToken(args []string) error {
	if len(args) < 1 || strings.TrimSpace(args[0]) == "" {
		return fmt.Errorf("usage: snapmap-plus set-token <github-token>")
	}
	if _, err := selfInstall(false); err != nil { // a tester's first command -> keep a stable copy of snapmap-plus.exe
		ui.Warn("%v", err)
	}
	p, err := tokenPath()
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
		return fmt.Errorf("couldn't create the Snapmap+ settings folder (%v)", err)
	}
	if err := os.WriteFile(p, []byte(strings.TrimSpace(args[0])), 0o600); err != nil {
		return fmt.Errorf("couldn't save your token (%v)", err)
	}
	ui.OK("Token saved. Run: snapmap-plus update")
	return nil
}

// cmdChangelog shows the newest release in full and indexes older releases, or selects a requested
// version; it fetches current release bodies, so it shows notes newer than the installed version.
func cmdChangelog(f flags, args []string) error {
	list, err := listReleases(resolveToken(f))
	if err != nil {
		return err
	}
	if len(list) == 0 {
		ui.Skip("No releases have been published yet.")
		return nil
	}

	installed := ""
	if rec, err := loadRecord(); err == nil {
		installed = rec.Version
	}
	ui.Raw(formatChangelog(list, installed, changelogArg(f, args), terminalWidth()))
	return nil
}

// changelogArg picks the version the user asked for: a bare positional ("changelog v0.2.1-beta.4"),
// or --release, which already means "this specific version" on install.
func changelogArg(f flags, args []string) string {
	if f.release != "" {
		return f.release
	}
	for _, a := range args {
		if !strings.HasPrefix(a, "-") {
			return a
		}
	}
	return ""
}

// formatChangelog renders the history. Pure (no I/O) so it is unit-testable. `list` is newest-first
// (the GitHub API order), `installed` is the currently-installed tag, `want` is the requested
// version ("" for the default view, "all" for every entry in full).
func formatChangelog(list []ghRelease, installed, want string, width int) string {
	var b strings.Builder

	if strings.EqualFold(strings.TrimSpace(want), "all") {
		for i, r := range list {
			if i > 0 {
				b.WriteString("\n")
			}
			renderEntry(&b, headerFor(r, installed), parseEntry(r.Body), width)
		}
		return b.String()
	}

	chosen, err := selectRelease(list, want)
	if err != nil {
		return wrap(err.Error(), width, margin, margin) + "\n"
	}
	renderEntry(&b, headerFor(chosen, installed), parseEntry(chosen.Body), width)
	fmt.Fprintf(&b, "  %s\n", chosen.HTMLURL)

	// A specific version was asked for: show that one and stop.
	if strings.TrimSpace(want) != "" {
		return b.String()
	}

	var rows []indexRow
	for _, r := range list {
		if r.TagName == chosen.TagName {
			continue
		}
		rows = append(rows, indexRow{Tag: r.TagName, Date: r.PublishedAt,
			Headline: parseEntry(r.Body).Headline, Installed: r.TagName == installed})
	}
	if len(rows) > 0 {
		b.WriteString("\n")
		renderIndex(&b, rows, width)
	}
	return b.String()
}

func headerFor(r ghRelease, installed string) releaseHeader {
	return releaseHeader{
		Tag:       r.TagName,
		Beta:      r.Prerelease,
		Date:      r.PublishedAt,
		Installed: r.TagName == installed,
		URL:       r.HTMLURL,
	}
}

// A release contains two DLLs and their manifest. Allow room for larger releases
// while bounding both the number of filesystem entries and their combined size.
const (
	maxBundleEntries = 64
	maxBundleBytes   = 256 << 20
)

func checkBundleLimits(files []*zip.File) error {
	if len(files) > maxBundleEntries {
		return fmt.Errorf("the bundle exceeds the limit of %d ZIP entries", maxBundleEntries)
	}
	remaining := uint64(maxBundleBytes)
	for _, zf := range files {
		if zf.UncompressedSize64 > remaining {
			return fmt.Errorf("the extracted bundle exceeds the limit of %d MiB", maxBundleBytes>>20)
		}
		remaining -= zf.UncompressedSize64
	}
	return nil
}

// unzip extracts a downloaded release into its temporary staging directory.
func unzip(src, dest string) error {
	r, err := zip.OpenReader(src)
	if err != nil {
		return err
	}
	defer r.Close()
	if err := checkBundleLimits(r.File); err != nil {
		return err
	}
	dir, err := os.OpenRoot(dest)
	if err != nil {
		return err
	}
	defer dir.Close()
	for _, zf := range r.File {
		name := zf.Name
		if zf.FileInfo().IsDir() {
			name = strings.TrimSuffix(strings.ReplaceAll(name, `\`, "/"), "/")
		}
		target, err := bundlePath(name)
		if err != nil {
			return fmt.Errorf("the download contains %w", err)
		}
		if zf.FileInfo().IsDir() {
			if err := dir.MkdirAll(target, 0o755); err != nil {
				return err
			}
			continue
		}
		if err := dir.MkdirAll(filepath.Dir(target), 0o755); err != nil {
			return err
		}
		rc, err := zf.Open()
		if err != nil {
			return err
		}
		out, err := dir.OpenFile(target, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o644)
		if err != nil {
			rc.Close()
			return err
		}
		// Bound writes by the checked size, then read through EOF for the ZIP checksum.
		_, copyErr := io.CopyN(out, rc, int64(zf.UncompressedSize64))
		if copyErr == nil {
			_, endErr := io.CopyN(io.Discard, rc, 1)
			switch endErr {
			case io.EOF:
			case nil:
				copyErr = fmt.Errorf("the bundle entry %q exceeds its declared size", name)
			default:
				copyErr = endErr
			}
		}
		if err := errors.Join(copyErr, out.Close(), rc.Close()); err != nil {
			return err
		}
	}
	return nil
}
