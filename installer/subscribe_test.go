package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
)

func TestParseSubscribeURL(t *testing.T) {
	valid := map[string]string{
		"snapmapplus://subscribe/abcdefgh":  "abcdefgh",
		"snapmapplus://subscribe/a1234567/": "a1234567",
		"snapmapplus://subscribe/z0z0z0z0":  "z0z0z0z0",
	}
	for in, want := range valid {
		if got, err := parseSubscribeURL(in); err != nil || got != want {
			t.Errorf("parseSubscribeURL(%q) = %q, %v; want %q", in, got, err, want)
		}
	}
	invalid := []string{
		"",
		"snapmapplus://subscribe/",
		"snapmapplus://subscribe//",
		"https://subscribe/abcdefgh",
		"snapmap://subscribe/abcdefgh",
		"SNAPMAPPLUS://subscribe/abcdefgh",
		"snapmapplus:subscribe/abcdefgh",
		"snapmapplus:/subscribe/abcdefgh",
		"snapmapplus:///subscribe/abcdefgh",
		"snapmapplus://Subscribe/abcdefgh",
		"snapmapplus://unsubscribe/abcdefgh",
		"snapmapplus://install/abcdefgh",
		"snapmapplus://subscribe/x",
		"snapmapplus://subscribe/abc",
		"snapmapplus://subscribe/abcdefg",
		"snapmapplus://subscribe/abcdefghi",
		"snapmapplus://subscribe/1bcdefgh",
		"snapmapplus://subscribe/Abcdefgh",
		"snapmapplus://subscribe/abcdEfgh",
		"snapmapplus://subscribe/abcdefgh?a=b",
		"snapmapplus://subscribe/abcdefgh/?a=b",
		"snapmapplus://subscribe/abcdefgh#x",
		"snapmapplus://subscribe/%61bcdefgh",
		"snapmapplus://subscribe/abcdefg%68",
		"snapmapplus://subscribe/../x",
		"snapmapplus://subscribe/../abcdefgh",
		"snapmapplus://subscribe/abcdefgh/..",
		"snapmapplus://subscribe/abcdefgh/extra",
		"snapmapplus://subscribe/abcdefgh//",
		"snapmapplus://subscribe/abcd-fgh",
		"snapmapplus://subscribe/abcd_fgh",
		"snapmapplus://subscribe/abcd.fgh",
		" snapmapplus://subscribe/abcdefgh",
		"snapmapplus://subscribe/abcdefgh ",
		"snapmapplus://subscribe/abcd efg",
		"snapmapplus://subscribe/abcdefgh\n",
		"snapmapplus://subscribe/abcdefgh\x00",
		"snapmapplus://subscribe/abcd\u00e9fgh",
		"snapmapplus://subscribe/abcdefg\u0131",
		"snapmapplus://subscribe/\uff41bcdefgh",
		"snapmapplus://user@subscribe/abcdefgh",
		"snapmapplus://subscribe:80/abcdefgh",
		"snapmapplus://subscribe/abcdefgh/" + strings.Repeat("a", 40),
		strings.Repeat("snapmapplus://subscribe/abcdefgh", 3),
	}
	for _, in := range invalid {
		if got, err := parseSubscribeURL(in); err == nil {
			t.Errorf("parseSubscribeURL(%q) accepted %q", in, got)
		}
	}
}

func TestShownModNameStripsControlsAndTruncates(t *testing.T) {
	if got := shownModName("Big\x00 \x1b[31mGun\u202e\n", "abcdefgh"); got != "Big [31mGun" {
		t.Fatalf("got %q", got)
	}
	long := strings.Repeat("\u00e9", 150)
	if got := shownModName(long, "abcdefgh"); len([]rune(got)) != 100 {
		t.Fatalf("kept %d runes", len([]rune(got)))
	}
	if got := shownModName("\x01\x02 ", "abcdefgh"); got != "abcdefgh" {
		t.Fatalf("empty name fell back to %q", got)
	}
}

func decodeRecord(t *testing.T, data []byte) map[string]json.RawMessage {
	t.Helper()
	var m map[string]json.RawMessage
	if err := json.Unmarshal(data, &m); err != nil {
		t.Fatalf("record is not an object: %v\n%s", err, data)
	}
	return m
}

func subscriptionEntry(t *testing.T, data []byte, id string) map[string]any {
	t.Helper()
	var subs map[string]map[string]any
	if err := json.Unmarshal(decodeRecord(t, data)["subscriptions"], &subs); err != nil {
		t.Fatalf("subscriptions: %v\n%s", err, data)
	}
	return subs[id]
}

func TestMergeSubscriptionIntoAbsentRecord(t *testing.T) {
	out, changed, err := mergeSubscription([]byte(`{"format":1}`), "abcdefgh", "Big & <Gun>", 1700000000123)
	if err != nil || !changed {
		t.Fatalf("changed=%v err=%v", changed, err)
	}
	want := `{"format":1,"subscriptions":{"abcdefgh":{"state":"subscribed","changed_at":1700000000123,"name":"Big & <Gun>","updates":"auto"}}}`
	if string(out) != want {
		t.Fatalf("got  %s\nwant %s", out, want)
	}
}

func TestMergeSubscriptionKeepsOtherSectionsAndFields(t *testing.T) {
	in := `{"format":1,"claims":{"a1234567":{"x":[1, 2.50, "\u00e9"]}},"links":{},` +
		`"subscriptions":{"zzzzzzzz":{"state":"subscribed","name":"Other"},` +
		`"abcdefgh":{"state":"unsubscribed","active":{"seq":3,"unit":"0000000000000000000000000000000000000000000000000000000000000003"},"previous":{"seq":2,"unit":"0000000000000000000000000000000000000000000000000000000000000002"},"staged":{"seq":4,"unit":"0000000000000000000000000000000000000000000000000000000000000004"},"turn_off":1,"listing":"removed","breaking":1,"paused_seq":3,"removed_roots":["a"],"changed_roots":["b"],"updates":"ask","owned":1,"published":{"local":2},"custom":true}},` +
		`"my-note":3}`
	out, changed, err := mergeSubscription([]byte(in), "abcdefgh", "Gun", 42)
	if err != nil || !changed {
		t.Fatalf("changed=%v err=%v", changed, err)
	}
	rec := decodeRecord(t, out)
	if string(rec["claims"]) != `{"a1234567":{"x":[1, 2.50, "\u00e9"]}}` || string(rec["links"]) != `{}` ||
		string(rec["my-note"]) != `3` || string(rec["format"]) != `1` {
		t.Fatalf("other sections changed: %s", out)
	}
	if !strings.HasPrefix(string(out), `{"format":1,"claims":`) || !strings.HasSuffix(string(out), `,"my-note":3}`) {
		t.Fatalf("section order changed: %s", out)
	}
	if !strings.Contains(string(out), `"zzzzzzzz":{"state":"subscribed","name":"Other"}`) {
		t.Fatalf("another subscription changed: %s", out)
	}
	e := subscriptionEntry(t, out, "abcdefgh")
	if e["state"] != "subscribed" || e["changed_at"] != float64(42) || e["name"] != "Gun" ||
		e["updates"] != "ask" || e["owned"] != float64(1) || e["published"] == nil || e["custom"] != true {
		t.Fatalf("entry = %#v", e)
	}
	for _, cleared := range staleResetKeys {
		if _, present := e[cleared]; present {
			t.Errorf("stale key %q was not cleared on re-subscribe: %#v", cleared, e)
		}
	}
}

func TestMergeSubscriptionResetsStaleTurnOffAndRemovedListing(t *testing.T) {
	cases := []struct {
		name string
		in   string
	}{
		{
			name: "subscribed_taken_down",
			in:   `{"format":1,"subscriptions":{"abcdefgh":{"state":"subscribed","name":"Old","turn_off":1,"listing":"removed","active":{"seq":1,"unit":"0000000000000000000000000000000000000000000000000000000000000001"},"updates":"ask"}}}`,
		},
		{
			name: "subscribed_turn_off_only",
			in:   `{"format":1,"subscriptions":{"abcdefgh":{"state":"subscribed","name":"Old","turn_off":1,"active":{"seq":1,"unit":"0000000000000000000000000000000000000000000000000000000000000001"}}}}`,
		},
		{
			name: "subscribed_listing_removed_only",
			in:   `{"format":1,"subscriptions":{"abcdefgh":{"state":"subscribed","name":"Old","listing":"removed","paused_seq":2}}}`,
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			out, changed, err := mergeSubscription([]byte(tc.in), "abcdefgh", "Restored", 99)
			if err != nil || !changed {
				t.Fatalf("changed=%v err=%v", changed, err)
			}
			e := subscriptionEntry(t, out, "abcdefgh")
			if e["state"] != "subscribed" || e["name"] != "Restored" || e["changed_at"] != float64(99) {
				t.Fatalf("entry = %#v", e)
			}
			for _, cleared := range staleResetKeys {
				if _, present := e[cleared]; present {
					t.Errorf("stale key %q was not cleared: %#v", cleared, e)
				}
			}
		})
	}
}

func TestMergeSubscriptionAddsFormatAndSection(t *testing.T) {
	out, changed, err := mergeSubscription([]byte(`{"claims":{}}`), "abcdefgh", "Gun", 1)
	if err != nil || !changed || !strings.HasPrefix(string(out), `{"format":1,"claims":{},"subscriptions":`) {
		t.Fatalf("got %s changed=%v err=%v", out, changed, err)
	}
}

func TestMergeSubscriptionAlreadySubscribedIsUnchanged(t *testing.T) {
	in := []byte(`{"format":1,"subscriptions":{"abcdefgh":{"state":"subscribed","changed_at":5,"name":"Old"}}}`)
	out, changed, err := mergeSubscription(in, "abcdefgh", "New", 9)
	if err != nil || changed || string(out) != string(in) {
		t.Fatalf("got %s changed=%v err=%v", out, changed, err)
	}
}

func TestMergeSubscriptionRefusesUnreadableRecords(t *testing.T) {
	for _, in := range []string{
		``, `[]`, `"text"`, `3`, `null`, `{"format":1`, `not json`, `{"a":1}{"b":2}`,
		`{"format":1,"format":1}`,
		`{"format":1,"subscriptions":[]}`,
		`{"format":1,"subscriptions":{"abcdefgh":"subscribed"}}`,
	} {
		if out, _, err := mergeSubscription([]byte(in), "abcdefgh", "Gun", 1); err == nil {
			t.Errorf("accepted %q -> %s", in, out)
		}
	}
}

func TestRecordSubscriptionWritesAndRefuses(t *testing.T) {
	mods := filepath.Join(t.TempDir(), "mods")
	written, err := recordSubscription(mods, "abcdefgh", "Gun", 7)
	if err != nil || !written {
		t.Fatalf("written=%v err=%v", written, err)
	}
	path := filepath.Join(mods, modsRecordFile)
	if e := subscriptionEntry(t, []byte(readF(t, path)), "abcdefgh"); e["state"] != "subscribed" {
		t.Fatalf("entry = %#v", e)
	}
	before, _ := os.Stat(path)
	if written, err = recordSubscription(mods, "abcdefgh", "Gun", 8); err != nil || written {
		t.Fatalf("second subscribe rewrote: written=%v err=%v", written, err)
	}
	if after, _ := os.Stat(path); !after.ModTime().Equal(before.ModTime()) {
		t.Fatal("record was rewritten")
	}
	writeF(t, path, `["not", "an", "object"]`)
	if _, err := recordSubscription(mods, "abcdefgh", "Gun", 9); err == nil || !strings.Contains(err.Error(), "left as it is") {
		t.Fatalf("err = %v", err)
	}
	if readF(t, path) != `["not", "an", "object"]` {
		t.Fatal("an unreadable record was overwritten")
	}
	entries, _ := os.ReadDir(mods)
	if len(entries) != 1 {
		t.Fatalf("temporary files left behind: %v", entries)
	}
}

func TestStoreBase(t *testing.T) {
	data := t.TempDir()
	t.Setenv("LOCALAPPDATA", data)
	t.Setenv(storeEnv, "")
	if got, err := storeBase(); err != nil || got != defaultStoreBase {
		t.Fatalf("default = %q, %v", got, err)
	}
	writeF(t, filepath.Join(data, "snapmap-plus", "config.json"), `{"schema_version":1,"settings":{"mods.store":"https://store.example/base/"}}`)
	if got, err := storeBase(); err != nil || got != "https://store.example/base" {
		t.Fatalf("configured = %q, %v", got, err)
	}
	for base, ok := range map[string]bool{
		"http://127.0.0.1:8787":       true,
		"http://localhost:8787/":      true,
		"http://[::1]:8787/":          true,
		"http://[::1]":                true,
		"http://::1":                  true,
		"http://[::2]":                false,
		"http://[::1]@remote.test":    false,
		"http://localhost.test":       false,
		"https://api.snapmapplus.com": true,
		"http://store.example":        false,
		"http://127.0.0.2":            false,
		"ftp://127.0.0.1":             false,
		"https://user@store.example":  false,
		"https://store.example/?a=b":  false,
		"https://store.example/#x":    false,
		"store.example":               false,
		"file:///C:/store":            false,
	} {
		t.Setenv(storeEnv, base)
		if _, err := storeBase(); (err == nil) != ok {
			t.Errorf("storeBase(%q) err = %v", base, err)
		}
	}
	t.Setenv(storeEnv, "http://::1/local/")
	if got, err := storeBase(); err != nil || got != "http://[::1]/local" {
		t.Fatalf("unbracketed loopback: %q, %v", got, err)
	}
}

// workshopStub serves GET /workshop/mods/<id> with one fixed answer and counts the requests.
func workshopStub(t *testing.T, status int, body string) (*httptest.Server, *int32) {
	t.Helper()
	var hits int32
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		atomic.AddInt32(&hits, 1)
		if r.Method != http.MethodGet || r.URL.Path != "/workshop/mods/abcdefgh" ||
			r.Header.Get("User-Agent") != "snapmap-plus-installer/"+version {
			http.Error(w, "unexpected request", http.StatusBadRequest)
			return
		}
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(status)
		w.Write([]byte(body))
	}))
	t.Cleanup(srv.Close)
	return srv, &hits
}

// subscribeScene points the data folder, the store and the dialog at test doubles.
func subscribeScene(t *testing.T, status int, body string, answer bool) (record string, hits *int32, asked *[]string) {
	t.Helper()
	data := t.TempDir()
	t.Setenv("LOCALAPPDATA", data)
	srv, hits := workshopStub(t, status, body)
	t.Setenv(storeEnv, srv.URL)
	var questions []string
	saved := confirmSubscribe
	confirmSubscribe = func(text string) bool { questions = append(questions, text); return answer }
	t.Cleanup(func() { confirmSubscribe = saved })
	return filepath.Join(data, "snapmap-plus", "mods", modsRecordFile), hits, &questions
}

func TestSubscribeLinkYesWritesTheSubscription(t *testing.T) {
	record, hits, asked := subscribeScene(t, 200, `{"id":"abcdefgh","name":"Big\u0007 Gun","state":"listed"}`, true)
	if err := runCommand("url", []string{"snapmapplus://subscribe/abcdefgh/"}, false); err != nil {
		t.Fatal(err)
	}
	if *hits != 1 || len(*asked) != 1 {
		t.Fatalf("hits=%d asked=%v", *hits, *asked)
	}
	want := "Subscribe to Big Gun on this computer?\n\nSnapmap+ gets it the next time DOOM starts, or now if it is running."
	if (*asked)[0] != want {
		t.Fatalf("dialog text %q", (*asked)[0])
	}
	e := subscriptionEntry(t, []byte(readF(t, record)), "abcdefgh")
	if e["state"] != "subscribed" || e["name"] != "Big Gun" || e["updates"] != "auto" || e["changed_at"] == nil {
		t.Fatalf("entry = %#v", e)
	}
}

func TestSubscribeLinkUnlistedIsAllowed(t *testing.T) {
	record, _, _ := subscribeScene(t, 200, `{"name":"Hidden","state":"unlisted"}`, true)
	if err := subscribeFromLink("snapmapplus://subscribe/abcdefgh"); err != nil || !exists(record) {
		t.Fatalf("err=%v written=%v", err, exists(record))
	}
}

func TestSubscribeLinkNoWritesNothing(t *testing.T) {
	record, _, asked := subscribeScene(t, 200, `{"name":"Gun","state":"listed"}`, false)
	if err := subscribeFromLink("snapmapplus://subscribe/abcdefgh"); err != nil {
		t.Fatal(err)
	}
	if len(*asked) != 1 || exists(record) || exists(filepath.Dir(record)) {
		t.Fatal("declining still wrote")
	}
}

func TestSubscribeLinkRefusals(t *testing.T) {
	for _, c := range []struct {
		name, body, want string
		status           int
	}{
		{"missing", `{"error":"not found"}`, "This mod is not on the Workshop.", 404},
		{"legal", `{}`, "This mod was removed from the Workshop.", 451},
		{"removed", `{"name":"Gun","state":"removed"}`, "This mod was removed from the Workshop.", 200},
		{"unpublished", `{"name":"Gun","state":"unpublished"}`, "This mod is not on the Workshop.", 200},
		{"server", `oops`, "HTTP 500", 500},
		{"redirect", ``, "HTTP 302", 302},
		{"garbled", `{"state":"listed"}`, "could not be read", 200},
	} {
		t.Run(c.name, func(t *testing.T) {
			record, hits, asked := subscribeScene(t, c.status, c.body, true)
			err := subscribeFromLink("snapmapplus://subscribe/abcdefgh")
			if err == nil || !strings.Contains(err.Error(), c.want) {
				t.Fatalf("err = %v, want %q", err, c.want)
			}
			if *hits != 1 || len(*asked) != 0 || exists(record) {
				t.Fatalf("hits=%d asked=%v written=%v", *hits, *asked, exists(record))
			}
		})
	}
}

func TestSubscribeLinkRejectsBadLinksOffline(t *testing.T) {
	record, hits, asked := subscribeScene(t, 200, `{"name":"Gun","state":"listed"}`, true)
	for _, args := range [][]string{
		{"snapmapplus://subscribe/abcdefgh?x=1"},
		{"snapmapplus://other/abcdefgh"},
		{},
		{"snapmapplus://subscribe/abcdefgh", "snapmapplus://subscribe/abcdefgh"},
	} {
		if err := runCommand("url", args, false); err == nil {
			t.Errorf("accepted %q", args)
		}
	}
	if *hits != 0 || len(*asked) != 0 || exists(record) {
		t.Fatalf("a rejected link reached the network or the dialog: hits=%d asked=%v", *hits, *asked)
	}
}

func TestSubscribeLinkNetworkFailure(t *testing.T) {
	record, _, asked := subscribeScene(t, 200, `{}`, true)
	t.Setenv(storeEnv, "http://127.0.0.1:1")
	if err := subscribeFromLink("snapmapplus://subscribe/abcdefgh"); err == nil || !strings.Contains(err.Error(), "could not reach") {
		t.Fatalf("err = %v", err)
	}
	if len(*asked) != 0 || exists(record) {
		t.Fatal("a failed request asked or wrote")
	}
}

func TestURLCommandOwnership(t *testing.T) {
	r := newUpdateRig(t, "v1.0.0")
	ours := filepath.Join(r.data, selfExeAsset)
	if got := urlCommandExe(urlCommandFor(ours)); got != ours {
		t.Fatalf("urlCommandExe = %q", got)
	}
	if !ourURLCommand(urlCommandFor(r.exe)) {
		t.Fatal("running executable was not recognized")
	}
	if err := installSelfCopy(r.exe, ours); err != nil {
		t.Fatal(err)
	}
	if !ourURLCommand(urlCommandFor(ours)) {
		t.Fatal("a stable copy from an older install record was not recognized")
	}
	registerInstalledURLHandler(ours)
	renamed := filepath.Join(r.data, "renamed.exe")
	if err := installSelfCopy(r.exe, renamed); err != nil {
		t.Fatal(err)
	}
	for _, cmd := range []string{
		urlCommandFor(filepath.Join(r.data, "other.exe")), urlCommandFor(filepath.Join(r.tmp, selfExeAsset)),
		urlCommandFor(renamed), `"` + ours + `" install "%1"`, urlCommandFor(ours) + " --other", "", `"unterminated`,
	} {
		if ourURLCommand(cmd) {
			t.Errorf("claimed foreign command %q", cmd)
		}
	}
	writeF(t, r.exe, "updated installer")
	if err := installSelfCopy(r.exe, ours); err != nil {
		t.Fatal(err)
	}
	if !ourURLCommand(urlCommandFor(ours)) {
		t.Fatal("an updated stable copy was not recognized")
	}
	writeF(t, ours, "replacement")
	noteCopyVersion(ours, "v1.0.1")
	if ourURLCommand(urlCommandFor(ours)) {
		t.Fatal("a replacement executable was claimed from its stale ownership record")
	}
	savedReg := registerURLHandler
	registerURLHandler = func(string) error { t.Fatal("registered a changed file"); return nil }
	t.Cleanup(func() { registerURLHandler = savedReg })
	registerInstalledURLHandler(ours)
}

func TestCmdURLSurfacesErrorsViaDialog(t *testing.T) {
	var shown []string
	saved := notifySubscribeError
	notifySubscribeError = func(text string) { shown = append(shown, text) }
	t.Cleanup(func() { notifySubscribeError = saved })

	// Invalid link -> dialog receives the error.
	subscribeScene(t, 200, `{"name":"Gun","state":"listed"}`, true)
	if err := runCommand("url", []string{"snapmapplus://other/abcdefgh"}, false); err == nil {
		t.Fatal("expected error for invalid link")
	}
	if len(shown) != 1 || !strings.Contains(shown[0], "not a Snapmap+ Subscribe link") {
		t.Fatalf("dialog errors = %q", shown)
	}

	// Missing mod (404) -> dialog receives the error.
	shown = nil
	subscribeScene(t, 404, `{"error":"not found"}`, true)
	if err := runCommand("url", []string{"snapmapplus://subscribe/abcdefgh"}, false); err == nil {
		t.Fatal("expected error for 404 mod")
	}
	if len(shown) != 1 || !strings.Contains(shown[0], "not on the Workshop") {
		t.Fatalf("dialog errors = %q", shown)
	}

	// Corrupt snapmap-plus.json -> dialog receives the error.
	shown = nil
	record, _, _ := subscribeScene(t, 200, `{"name":"Gun","state":"listed"}`, true)
	writeF(t, record, "not json")
	if err := runCommand("url", []string{"snapmapplus://subscribe/abcdefgh"}, false); err == nil {
		t.Fatal("expected error for corrupt record")
	}
	if len(shown) != 1 || !strings.Contains(shown[0], "left as it is") {
		t.Fatalf("dialog errors = %q", shown)
	}

	// Successful subscribe and user decline do not show an error dialog.
	shown = nil
	subscribeScene(t, 200, `{"name":"Gun","state":"listed"}`, true)
	if err := runCommand("url", []string{"snapmapplus://subscribe/abcdefgh"}, false); err != nil {
		t.Fatal(err)
	}
	subscribeScene(t, 200, `{"name":"Gun","state":"listed"}`, false)
	if err := runCommand("url", []string{"snapmapplus://subscribe/abcdefgh"}, false); err != nil {
		t.Fatal(err)
	}
	if len(shown) != 0 {
		t.Fatalf("unexpected error dialogs on success/decline: %q", shown)
	}
}

func TestLocalInstallURLHandlerRegistration(t *testing.T) {
	syntheticProcessGuard(t, false)
	savedReg := registerURLHandler
	savedExe := executablePath
	t.Cleanup(func() {
		registerURLHandler = savedReg
		executablePath = savedExe
	})

	setupLocal := func(t *testing.T) (tmp, doom, dist, data string) {
		t.Helper()
		tmp = t.TempDir()
		doom = filepath.Join(tmp, "DOOM")
		t.Setenv("LOCALAPPDATA", filepath.Join(tmp, "appdata"))
		writeF(t, filepath.Join(doom, "DOOMx64vk.exe"), "exe")
		dist = synthDist(t, tmp, "local")
		data = filepath.Join(tmp, "appdata", "snapmap-plus")
		return
	}

	t.Run("fresh_pc_skips_registration_with_notice", func(t *testing.T) {
		tmp, doom, dist, _ := setupLocal(t)
		devExe := filepath.Join(tmp, "dev", "snapmap-plus.exe")
		writeF(t, devExe, "dev-exe")
		executablePath = func() (string, error) { return devExe, nil }
		var registered []string
		registerURLHandler = func(exe string) error { registered = append(registered, exe); return nil }

		out := allOutput(t, func() {
			if err := cmdInstall(flags{yes: true, doom: doom, local: dist}); err != nil {
				t.Fatalf("install: %v", err)
			}
		})
		if len(registered) != 0 {
			t.Fatalf("--local registered %q on fresh PC", registered)
		}
		if !strings.Contains(out, "snapmapplus:// links were not registered") {
			t.Fatalf("expected skip notice in output:\n%s", out)
		}
	})

	t.Run("upgrade_from_pre10_does_not_register_stale_exe", func(t *testing.T) {
		tmp, doom, dist, data := setupLocal(t)
		staleExe := filepath.Join(data, selfExeAsset)
		writeF(t, staleExe, "old pre-1.0 binary")
		devExe := filepath.Join(tmp, "dev", "snapmap-plus.exe")
		writeF(t, devExe, "new dev binary")
		executablePath = func() (string, error) { return devExe, nil }
		var registered []string
		registerURLHandler = func(exe string) error { registered = append(registered, exe); return nil }

		if err := cmdInstall(flags{yes: true, doom: doom, local: dist}); err != nil {
			t.Fatalf("install: %v", err)
		}
		if len(registered) != 0 {
			t.Fatalf("--local registered stale exe %q", registered)
		}
	})

	t.Run("running_from_installed_copy_registers_it", func(t *testing.T) {
		tmp, doom, dist, data := setupLocal(t)
		installedExe := filepath.Join(data, selfExeAsset)
		writeF(t, installedExe, "installed binary")
		executablePath = func() (string, error) { return installedExe, nil }
		var registered []string
		registerURLHandler = func(exe string) error { registered = append(registered, exe); return nil }

		if err := cmdInstall(flags{yes: true, doom: doom, local: dist}); err != nil {
			t.Fatalf("install: %v", err)
		}
		if len(registered) != 1 || !samePath(registered[0], installedExe) {
			t.Fatalf("registered = %q, want %q", registered, installedExe)
		}
		running := filepath.Join(tmp, "bin", selfExeAsset)
		writeF(t, running, "another copy of the installer")
		executablePath = func() (string, error) { return running, nil }
		if !ourURLCommand(urlCommandFor(installedExe)) {
			t.Fatal("another installer could not recognize the local install's handler")
		}
		if err := cmdUninstall(flags{yes: true}); err != nil {
			t.Fatal(err)
		}
		if got := readF(t, installedExe); got != "installed binary" {
			t.Fatalf("uninstall touched the manually placed executable: %q", got)
		}
	})
}
