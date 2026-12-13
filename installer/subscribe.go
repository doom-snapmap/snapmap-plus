package main

// The snapmapplus:// link handler: a signed-out player's Subscribe button on the website opens
// `snapmap-plus.exe url "snapmapplus://subscribe/<id>"`. The command checks the link, asks the Workshop
// for the mod's name, asks the player once in a Windows dialog, and records the subscription in the
// mods record (mods\snapmap-plus.json) under the store lock the product takes. Snapmap+ fetches the mod
// the next time DOOM starts, or at once when it is running.

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"time"
	"unicode"
	"unicode/utf8"
)

const (
	urlScheme          = "snapmapplus"
	subscribeURLPrefix = urlScheme + "://subscribe/"
	maxSubscribeURL    = 64
	defaultStoreBase   = "https://api.snapmapplus.com"
	storeEnv           = "SNAPMAP_PLUS_STORE" // a loopback store for tests and local Worker runs
	modsRecordFile     = "snapmap-plus.json"
	maxShownName       = 100 // runes of the mod name the dialog and the record carry
	maxWorkshopAnswer  = 64 * 1024
	storeLockPrefix    = `Local\snapmap-plus-mods-`
)

// fnv1aUTF16 is the 64-bit FNV-1a over UTF-16LE code units, low byte first.
func fnv1aUTF16(units []uint16) uint64 {
	h := uint64(0xcbf29ce484222325)
	for _, u := range units {
		h ^= uint64(u & 0xff)
		h *= 0x100000001b3
		h ^= uint64(u >> 8)
		h *= 0x100000001b3
	}
	return h
}

// urlClassesKey is the per-user class registration root (HKCU); writing there needs no administrator.
const urlClassesKey = `Software\Classes`

// registerURLHandler and unregisterURLHandler change the real registration; tests replace them.
var (
	registerURLHandler   = func(exe string) error { return registerURLHandlerAt(urlClassesKey, exe) }
	unregisterURLHandler = func(ours func(string) bool) error { return unregisterURLHandlerAt(urlClassesKey, ours) }
)

var errNotSubscribeLink = errors.New("This is not a Snapmap+ Subscribe link, so nothing was done.")

// parseSubscribeURL accepts exactly snapmapplus://subscribe/<id>, with one optional trailing slash, where id
// is a lowercase letter and seven lowercase letters or digits. Anything else is refused.
func parseSubscribeURL(s string) (string, error) {
	if len(s) > maxSubscribeURL || !strings.HasPrefix(s, subscribeURLPrefix) {
		return "", errNotSubscribeLink
	}
	id := strings.TrimSuffix(s[len(subscribeURLPrefix):], "/")
	if !validWorkshopID(id) {
		return "", errNotSubscribeLink
	}
	return id, nil
}

// validWorkshopID matches ^[a-z][a-z0-9]{7}$.
func validWorkshopID(id string) bool {
	if len(id) != 8 || id[0] < 'a' || id[0] > 'z' {
		return false
	}
	for i := 1; i < len(id); i++ {
		c := id[i]
		if !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') {
			return false
		}
	}
	return true
}

// storeBase is the Workshop address the product uses: SNAPMAP_PLUS_STORE when set, else the "mods.store"
// setting in config.json, else the public store. Only https is accepted, or http to this computer.
func storeBase() (string, error) {
	base := os.Getenv(storeEnv)
	if base == "" {
		base = configuredStore(appDataDir())
	}
	if base == "" {
		base = defaultStoreBase
	}
	// A bare IPv6 loopback needs brackets before URL parsing and HTTP use.
	if scheme, rest, ok := strings.Cut(base, "://"); ok && strings.EqualFold(scheme, "http") {
		if authority, path, _ := strings.Cut(rest, "/"); authority == "::1" {
			base = "http://[::1]/" + path
		}
	}
	u, err := url.Parse(base)
	if err != nil || u.Host == "" || u.User != nil || u.RawQuery != "" || u.Fragment != "" {
		return "", fmt.Errorf("The mod store address %q is not a web address Snapmap+ can use, so nothing was changed.", base)
	}
	switch {
	case u.Scheme == "https":
	case u.Scheme == "http" && loopbackHost(u.Hostname()):
	default:
		return "", fmt.Errorf("The mod store address %q does not use https, so nothing was changed.", base)
	}
	return strings.TrimRight(base, "/"), nil
}

// configuredStore reads settings["mods.store"] from the product's config.json, or "" when it is absent or
// the file cannot be read.
func configuredStore(data string) string {
	if data == "" {
		return ""
	}
	raw, err := os.ReadFile(filepath.Join(data, "config.json"))
	if err != nil || len(raw) > maxConfigBytes {
		return ""
	}
	var cfg struct {
		SchemaVersion json.Number                `json:"schema_version"`
		Settings      map[string]json.RawMessage `json:"settings"`
	}
	if json.Unmarshal(bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf}), &cfg) != nil || cfg.SchemaVersion != "1" {
		return ""
	}
	var store string
	if json.Unmarshal(cfg.Settings["mods.store"], &store) != nil {
		return ""
	}
	return strings.TrimSpace(store)
}

// workshopClient never follows a redirect: a 3xx answer is reported, not obeyed.
var workshopClient = &http.Client{
	Timeout:       10 * time.Second,
	CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse },
}

// workshopMod is the part of GET /workshop/mods/<id> the link handler reads.
type workshopMod struct {
	Name  string
	State string
}

// fetchWorkshopMod asks the Workshop about one mod and turns every refusal into a plain sentence.
func fetchWorkshopMod(base, id string) (*workshopMod, error) {
	req, err := http.NewRequest(http.MethodGet, base+"/workshop/mods/"+id, nil)
	if err != nil {
		return nil, fmt.Errorf("The Workshop address could not be used (%v), so nothing was changed.", err)
	}
	req.Header.Set("User-Agent", "snapmap-plus-installer/"+version)
	req.Header.Set("Accept", "application/json")
	resp, err := workshopClient.Do(req)
	if err != nil {
		return nil, fmt.Errorf("Snapmap+ could not reach the Workshop. Check your connection and try again; nothing was changed.")
	}
	defer resp.Body.Close()
	switch resp.StatusCode {
	case http.StatusOK:
	case http.StatusNotFound:
		return nil, errors.New("This mod is not on the Workshop.")
	case http.StatusUnavailableForLegalReasons:
		return nil, errors.New("This mod was removed from the Workshop.")
	default:
		return nil, fmt.Errorf("The Workshop could not answer right now (HTTP %d). Try again later; nothing was changed.", resp.StatusCode)
	}
	body, err := io.ReadAll(io.LimitReader(resp.Body, maxWorkshopAnswer+1))
	if err != nil || len(body) > maxWorkshopAnswer {
		return nil, errors.New("The Workshop's answer could not be read, so nothing was changed.")
	}
	var answer struct {
		Name  *string `json:"name"`
		State string  `json:"state"`
	}
	if json.Unmarshal(body, &answer) != nil || answer.Name == nil {
		return nil, errors.New("The Workshop's answer could not be read, so nothing was changed.")
	}
	switch answer.State {
	case "listed", "unlisted":
	case "removed":
		return nil, errors.New("This mod was removed from the Workshop.")
	default: // "unpublished", or a state this installer does not know
		return nil, errors.New("This mod is not on the Workshop.")
	}
	return &workshopMod{Name: *answer.Name, State: answer.State}, nil
}

// shownModName strips control and bidirectional-override characters and keeps at most 100 runes, so the
// name cannot reshape the dialog or the console. An empty result falls back to the mod's id.
func shownModName(name, id string) string {
	var b strings.Builder
	n := 0
	for _, r := range name {
		if r == utf8.RuneError || unicode.IsControl(r) || bidiControl(r) {
			continue
		}
		if n == maxShownName {
			break
		}
		b.WriteRune(r)
		n++
	}
	if s := strings.TrimSpace(b.String()); s != "" {
		return s
	}
	return id
}

func bidiControl(r rune) bool {
	return r == 0x061c || r == 0x200e || r == 0x200f || (r >= 0x202a && r <= 0x202e) || (r >= 0x2066 && r <= 0x2069)
}

// confirmSubscribe shows the Yes/No question and reports whether the player chose Yes. Tests replace it.
var confirmSubscribe = showSubscribeDialog

// notifySubscribeError shows a link-handler error in a native dialog so it does not vanish when
// Windows closes the transient protocol-handler console. Tests replace it.
var notifySubscribeError = showSubscribeErrorDialog

func subscribeQuestion(name string) string {
	return "Subscribe to " + name + " on this computer?\n\nSnapmap+ gets it the next time DOOM starts, or now if it is running."
}

// cmdURL handles `snapmap-plus url "<link>"`, the command the snapmapplus:// registration runs.
func cmdURL(args []string) error {
	err := runURL(args)
	if err != nil {
		notifySubscribeError(err.Error())
	}
	return err
}

func runURL(args []string) error {
	if len(args) != 1 {
		return errNotSubscribeLink
	}
	return subscribeFromLink(args[0])
}

// subscribeFromLink checks the link before any network or dialog, then asks the Workshop and the player
// before it writes.
func subscribeFromLink(link string) error {
	id, err := parseSubscribeURL(link)
	if err != nil {
		return err
	}
	data := appDataDir()
	if data == "" {
		return errors.New("Snapmap+ could not find your local app-data folder (LOCALAPPDATA is not set), so nothing was changed.")
	}
	base, err := storeBase()
	if err != nil {
		return err
	}
	mod, err := fetchWorkshopMod(base, id)
	if err != nil {
		return err
	}
	name := shownModName(mod.Name, id)
	if !confirmSubscribe(subscribeQuestion(name)) {
		ui.Skip("Nothing was changed.")
		return nil
	}
	written, err := recordSubscription(filepath.Join(data, "mods"), id, name, time.Now().UnixMilli())
	if err != nil {
		return err
	}
	if !written {
		ui.OK("You are already subscribed to %s.", name)
		return nil
	}
	ui.OK("Subscribed to %s.", name)
	return nil
}

// recordSubscription sets subscriptions[id] in <mods>\snapmap-plus.json under the store lock. It keeps every
// other section and every other field of the entry, and reports false without writing when the entry is
// already subscribed.
func recordSubscription(mods, id, name string, changedAt int64) (bool, error) {
	if err := os.MkdirAll(mods, 0o755); err != nil {
		return false, fmt.Errorf("Snapmap+ could not create your mods folder %s (%v), so nothing was changed.", mods, err)
	}
	unlock, err := lockStore(mods)
	if err != nil {
		return false, err
	}
	defer unlock()
	path := filepath.Join(mods, modsRecordFile)
	current, err := readFileWithSharingRetry(path)
	if os.IsNotExist(err) {
		current, err = []byte(`{"format":1}`), nil
	}
	if err != nil {
		return false, fmt.Errorf("Snapmap+ could not read your mods record %s (%v), so nothing was changed.", path, err)
	}
	next, changed, err := mergeSubscription(current, id, name, changedAt)
	if err != nil {
		return false, fmt.Errorf("Your mods record %s is not one Snapmap+ can read (%v), so it was left as it is.", path, err)
	}
	if !changed {
		return false, nil
	}
	if err := writeRecordAtomic(path, next); err != nil {
		return false, fmt.Errorf("Snapmap+ could not save your mods record %s (%v), so nothing was changed.", path, err)
	}
	return true, nil
}

// jsonMember is one member of a JSON object, its value kept as the exact bytes read.
type jsonMember struct {
	name string
	raw  []byte
}

// objectMembers reads a JSON object's members in order. Anything but one object, or a repeated key, is
// refused.
func objectMembers(data []byte) ([]jsonMember, error) {
	data = bytes.TrimPrefix(data, []byte{0xef, 0xbb, 0xbf})
	if !json.Valid(data) {
		return nil, errors.New("it is not JSON")
	}
	if t := bytes.TrimLeft(data, " \t\r\n"); len(t) == 0 || t[0] != '{' {
		return nil, errors.New("it is not a JSON object")
	}
	dec := json.NewDecoder(bytes.NewReader(data))
	dec.UseNumber()
	if err := checkConfigValue(dec, 0); err != nil {
		return nil, err
	}
	found, err := configMembers(data)
	if err != nil {
		return nil, err
	}
	out := make([]jsonMember, 0, len(found))
	for _, m := range found {
		out = append(out, jsonMember{m.name, data[m.value:m.end]})
	}
	return out, nil
}

func memberValue(ms []jsonMember, name string) ([]byte, bool) {
	for _, m := range ms {
		if m.name == name {
			return m.raw, true
		}
	}
	return nil, false
}

// setMember replaces name's value in place, or appends the member.
func setMember(ms []jsonMember, name string, raw []byte) []jsonMember {
	for i := range ms {
		if ms[i].name == name {
			ms[i].raw = raw
			return ms
		}
	}
	return append(ms, jsonMember{name, raw})
}

// deleteMember removes name from ms while keeping the remaining members in order.
func deleteMember(ms []jsonMember, name string) []jsonMember {
	out := ms[:0]
	for _, m := range ms {
		if m.name != name {
			out = append(out, m)
		}
	}
	return out
}

// staleResetKeys are the release/takedown fields cleared when re-subscribing to an unsubscribed or
// turned-off/removed entry so the game downloads fresh state instead of staying stuck off.
var staleResetKeys = []string{
	"turn_off",
	"listing",
	"active",
	"previous",
	"staged",
	"breaking",
	"paused_seq",
	"removed_roots",
	"changed_roots",
}

func entryStaleOff(entry []jsonMember) bool {
	if raw, ok := memberValue(entry, "turn_off"); ok {
		var n int64
		var b bool
		if (json.Unmarshal(raw, &n) == nil && n != 0) || (json.Unmarshal(raw, &b) == nil && b) {
			return true
		}
	}
	if raw, ok := memberValue(entry, "listing"); ok {
		var l string
		if json.Unmarshal(raw, &l) == nil && l == "removed" {
			return true
		}
	}
	return false
}

func encodeMembers(ms []jsonMember) []byte {
	var b bytes.Buffer
	b.WriteByte('{')
	for i, m := range ms {
		if i > 0 {
			b.WriteByte(',')
		}
		b.Write(jsonText(m.name))
		b.WriteByte(':')
		b.Write(m.raw)
	}
	b.WriteByte('}')
	return b.Bytes()
}

// jsonText encodes a string without HTML escaping.
func jsonText(s string) []byte {
	var b bytes.Buffer
	enc := json.NewEncoder(&b)
	enc.SetEscapeHTML(false)
	enc.Encode(s)
	return bytes.TrimRight(b.Bytes(), "\n")
}

// mergeSubscription returns the record with subscriptions[id] subscribed. changed is false when the entry
// already says "subscribed"; the record is then returned unchanged.
func mergeSubscription(record []byte, id, name string, changedAt int64) (next []byte, changed bool, err error) {
	root, err := objectMembers(record)
	if err != nil {
		return nil, false, err
	}
	if _, ok := memberValue(root, "format"); !ok {
		root = append([]jsonMember{{"format", []byte("1")}}, root...)
	}
	var subs []jsonMember
	if raw, ok := memberValue(root, "subscriptions"); ok {
		if subs, err = objectMembers(raw); err != nil {
			return nil, false, fmt.Errorf("its subscriptions section: %v", err)
		}
	}
	var entry []jsonMember
	if raw, ok := memberValue(subs, id); ok {
		if entry, err = objectMembers(raw); err != nil {
			return nil, false, fmt.Errorf("its subscription to %s: %v", id, err)
		}
		alreadySubscribed := false
		if state, ok := memberValue(entry, "state"); ok {
			var s string
			if json.Unmarshal(state, &s) == nil && s == "subscribed" {
				alreadySubscribed = true
			}
		}
		if alreadySubscribed && !entryStaleOff(entry) {
			return record, false, nil
		}
		for _, key := range staleResetKeys {
			entry = deleteMember(entry, key)
		}
	}
	entry = setMember(entry, "state", jsonText("subscribed"))
	entry = setMember(entry, "changed_at", []byte(fmt.Sprint(changedAt)))
	entry = setMember(entry, "name", jsonText(name))
	if _, ok := memberValue(entry, "updates"); !ok {
		entry = setMember(entry, "updates", jsonText("auto"))
	}
	subs = setMember(subs, id, encodeMembers(entry))
	root = setMember(root, "subscriptions", encodeMembers(subs))
	return encodeMembers(root), true, nil
}

// writeRecordAtomic writes <path>.tmp-<pid> beside the record, flushes it to disk and moves it over the
// record in one step.
func writeRecordAtomic(path string, data []byte) error {
	tmp := fmt.Sprintf("%s.tmp-%d", path, os.Getpid())
	f, err := os.OpenFile(tmp, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0o644)
	if err != nil {
		return err
	}
	_, werr := f.Write(data)
	serr := f.Sync()
	cerr := f.Close()
	if err = errors.Join(werr, serr, cerr); err == nil {
		err = replaceFileWriteThrough(tmp, path)
	}
	if err != nil {
		removeFile(tmp)
	}
	return err
}

// A remote install passes only the path selfInstall accepted. Recheck its bytes after overlay installation.
func registerInstalledURLHandler(exe string) {
	if exe == "" {
		return
	}
	if e := verifiedCopyEntry(exe); e.SHA256 != "" {
		registerVerifiedURLHandler(exe, e.SHA256)
	}
}

func registerVerifiedURLHandler(exe, digest string) {
	if err := registerURLHandler(exe); err != nil {
		ui.Warn("couldn't register snapmapplus:// links (%v); the website's Subscribe button will not open Snapmap+", err)
		return
	}
	if err := updateStateAt(filepath.Dir(exe), func(r *installRecord) {
		r.URLHandler = &urlHandlerTarget{Name: filepath.Base(exe), SHA256: digest}
	}); err != nil {
		ui.Warn("couldn't record the snapmapplus:// link handler for uninstall (%v)", err)
	}
}

// registerLocalURLHandler registers snapmapplus:// for a --local install only when already running from
// the installed copy in app data; otherwise --local did not install a stable executable, so registering
// a missing, temporary, or older pre-1.0 binary would break links.
func registerLocalURLHandler() {
	dir := appDataDir()
	running, err := executablePath()
	if dir != "" && err == nil {
		for _, name := range []string{filepath.Base(running), selfExeAsset} {
			exe, err := filepath.Abs(filepath.Join(dir, name))
			if err != nil || !executableName(name) || !isRegular(exe) {
				continue
			}
			if !plainPath(exe) || !sameFile(running, exe) {
				break
			}
			if sum, err := fileSHA256(exe); err == nil {
				registerVerifiedURLHandler(exe, sum)
				return
			}
			break
		}
	}
	ui.Skip("snapmapplus:// links were not registered (--local does not install a stable snapmap-plus.exe).")
}

// urlCommandFor is the registered open command for exe.
func urlCommandFor(exe string) string {
	return `"` + exe + `" url "%1"`
}

// Only the exact command shape Snapmap+ writes is ours to remove.
func urlCommandExe(command string) string {
	path, quoted := strings.CutPrefix(command, `"`)
	path, args := strings.CutSuffix(path, `" url "%1"`)
	if quoted && args && !strings.Contains(path, `"`) && filepath.IsAbs(path) {
		return path
	}
	return ""
}

func ourURLCommand(command string) bool {
	exe := urlCommandExe(command)
	if exe == "" {
		return false
	}
	if running, err := executablePath(); err == nil && samePath(running, exe) && sameFile(running, exe) {
		return true
	}
	dir := appDataDir()
	if dir == "" {
		return false
	}
	dir, err := filepath.Abs(dir)
	if err != nil || !samePath(filepath.Dir(exe), dir) || !executableName(filepath.Base(exe)) {
		return false
	}
	rec, err := loadStateAt(dir)
	if err != nil {
		return false
	}
	if target := rec.URLHandler; target != nil {
		if !strings.EqualFold(filepath.Base(exe), target.Name) {
			return false
		}
		if ownsExecutable(exe, target.SHA256) {
			return true
		}
	}
	// Older records and self-updates can prove the current bytes through the executable manifest.
	for name, e := range rec.Executables {
		if strings.EqualFold(name, filepath.Base(exe)) && ownsExecutable(exe, e.SHA256) {
			return true
		}
	}
	return false
}

// unregisterInstalledURLHandler removes the snapmapplus:// registration while it still runs our copy.
func unregisterInstalledURLHandler() {
	if err := unregisterURLHandler(ourURLCommand); err != nil {
		ui.Warn("couldn't remove the snapmapplus:// link registration (%v)", err)
	}
}
