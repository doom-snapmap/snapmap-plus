package main

import (
	"bufio"
	"compress/zlib"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"math"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"
)

var stdin = bufio.NewReader(os.Stdin)

// interactiveMain opens the no-argument prompt. Enter installs when absent or
// updates when a newer release is known; named commands remain available.
func interactiveMain(installerChecked bool) {
	ui.Section("snapmap-plus " + version + " (installer)")

	rec, err := loadRecord()
	installed := err == nil
	installedVersion := ""
	if installed {
		installedVersion = rec.Version
		ui.Field("Version", rec.Version)
		ui.PathField("Folder", rec.DoomPath)
	} else {
		ui.Note("Snapmap+ is not installed yet.")
		if doom, derr := resolveDoom(""); derr == nil {
			ui.PathField("Found DOOM", doom)
		} else {
			ui.Warn("couldn't find DOOM automatically -- you can type:  install --doom \"C:\\path\\to\\DOOM\"")
		}
	}

	latest := ""
	if installed {
		latest = latestDefaultTag(strings.Contains(installedVersion, "-"))
	}
	enter := enterDefault(installed, installedVersion, latest)
	legacyFix := false
	if installed {
		if b, err := scanDoomExes(rec.DoomPath).identify(rec.DoomPath); err == nil && legacyNeedsUpdate(b, installedVersion) {
			enter, legacyFix = "update", true
		}
	}
	switch {
	case legacyFix:
		ui.Blank()
		ui.Note("Your DOOM is the %s, whose release is Snapmap+ %s; the install record says %s.",
			label2018, legacyReleaseTag, installedVersion)
		ui.Note("Press Enter to update now (this restores that release's files only), or type a command.")
		commandLoop(enter, installerChecked)
		return
	}
	if enter == "" && installed && hasPendingOrPre10Content(rec.DoomPath, appDataDir()) {
		enter = "migrate"
	}
	switch enter {
	case "install":
		ui.Blank()
		ui.Note("Press Enter to install now, or type a command (help lists them).")
	case "update":
		ui.Blank()
		ui.Note("A new version of Snapmap+ is available: %s (you have %s).", latest, installedVersion)
		ui.Note("Press Enter to update now, or type a command (help lists them).")
	case "migrate":
		if installed && latest != "" {
			ui.OK("You're up to date.")
		}
		ui.Blank()
		ui.Note("Earlier Snapmap+ content still needs migration. Press Enter to migrate now, or type a command.")
	default:
		if installed && latest != "" {
			ui.OK("You're up to date.")
		}
		ui.Blank()
		ui.Note("Type a command (help lists them), or quit to close.")
	}
	commandLoop(enter, installerChecked)
}

func dirHasEntries(dir string) bool {
	if !plainPath(dir) {
		return false
	}
	entries, err := os.ReadDir(dir)
	return err == nil && len(entries) > 0
}

// hasPendingOrPre10Content performs a lightweight check for a pending migration journal or
// pre-1.0 layout markers so an up-to-date install still offers migration on Enter.
func hasPendingOrPre10Content(doom, data string) bool {
	if data == "" || !plainPath(data) {
		return false
	}
	pending := migrationJournal(data)
	if plainPath(pending) && earlierPathExists(pending) && !emptyMigrationJournal(pending) {
		return true
	}
	p := &migrationPlan{Doom: doom, data: data}
	for _, name := range []string{"pinned.json", "rawmap.json", "rawmap.zip"} {
		if file := filepath.Join(data, name); plainPath(file) && isRegular(file) {
			return true
		}
	}
	cfg := p.configUpdate(true)
	if cfg.next != nil {
		return true
	}
	keepOverrides := cfg.keepLoose
	errFound := errors.New("found")
	homes := p.legacyHomes()
	for _, home := range homes {
		if !keepOverrides {
			if dirHasEntries(filepath.Join(home, "overrides")) {
				return true
			}
			if catalogs, _ := looseStringCatalogs(filepath.Join(home, "strings"), true); len(catalogs) > 0 {
				return true
			}
		}
		modsDir := filepath.Join(home, "mods")
		for _, sub := range []string{".content", ".served", ".builds"} {
			if dirHasEntries(filepath.Join(modsDir, sub)) {
				return true
			}
		}
		if plainPath(modsDir) {
			err := walkLibrary(modsDir, func(dir string, e fs.DirEntry, _ error) error {
				if !e.IsDir() || dir == modsDir {
					return nil
				}
				if strings.HasPrefix(e.Name(), ".") || modWorkFolder.MatchString(e.Name()) ||
					(filepath.Dir(dir) == modsDir && strings.EqualFold(e.Name(), "maps")) {
					return filepath.SkipDir
				}
				if isRegular(filepath.Join(dir, "package.json")) {
					return errFound
				}
				modJSON := filepath.Join(dir, "mod.json")
				if isRegular(modJSON) {
					doc, _, err := earlierDescriptor(dir)
					if err != nil || newerAuthorDescriptor(doc) {
						return filepath.SkipDir
					}
					block, _ := doc["snapmap-plus"].(map[string]any)
					salt, _ := block["salt"].(string)
					inline := block["format"] == json.Number("2") && modSalt.MatchString(salt) && block["rules"] != nil
					if earlierPathExists(filepath.Join(dir, "assets")) || samePath(home, data) && (inline || earlierAuthorSettings(doc)) {
						return errFound
					}
					return filepath.SkipDir
				}
				return nil
			})
			if errors.Is(err, errFound) {
				return true
			}
		}
		for _, sub := range []string{"rawmaps", "maps", "prefabs"} {
			root := filepath.Join(home, sub)
			if !plainPath(root) {
				continue
			}
			stage := "Maps"
			if sub == "prefabs" {
				stage = "Prefabs"
			}
			err := walkLibrary(root, func(file string, e fs.DirEntry, _ error) error {
				if e.IsDir() {
					if sub == "rawmaps" && samePath(file, filepath.Join(root, "Updated saves", ".local")) {
						return filepath.SkipDir
					}
					return nil
				}
				low := strings.ToLower(file)
				if strings.HasSuffix(low, ".meta.json") {
					return nil
				}
				ext := strings.ToLower(filepath.Ext(file))
				if ext == ".zip" {
					if st, zerr := olderArchive(file, nil); zerr == nil && st != "" {
						return errFound
					}
					return nil
				}
				if ext != ".json" && !(sub != "prefabs" && ext == ".rawmap") {
					return nil
				}
				info, statErr := os.Stat(file)
				if statErr != nil || info.Size() <= 0 || info.Size() > math.MaxInt32 {
					return nil
				}
				var side []byte
				if sub == "prefabs" && ext == ".json" {
					sideFile := strings.TrimSuffix(file, filepath.Ext(file)) + ".meta.json"
					if plainPath(sideFile) && isRegular(sideFile) {
						side, _ = os.ReadFile(sideFile)
					}
				}
				raw, readErr := os.ReadFile(file)
				if readErr != nil {
					return nil
				}
				if documentEvidence(raw, side) {
					return errFound
				}
				if !samePath(home, data) {
					rel, relErr := filepath.Rel(home, file)
					if relErr == nil && !earlierPathExists(filepath.Join(data, rel)) && isSnapMapDocument(raw, stage) {
						return errFound
					}
				}
				return nil
			})
			if errors.Is(err, errFound) {
				return true
			}
		}
		if !samePath(home, data) {
			for _, name := range []string{"rawmap.json", "rawmap.zip"} {
				file := filepath.Join(home, name)
				if plainPath(file) && isRegular(file) && !earlierPathExists(filepath.Join(data, "rawmaps", name)) {
					return true
				}
			}
		}
	}
	for _, dir := range p.configuredRawmapDirs() {
		entries, err := os.ReadDir(dir)
		if err != nil {
			continue
		}
		for _, e := range entries {
			if e.IsDir() {
				continue
			}
			file := filepath.Join(dir, e.Name())
			low := strings.ToLower(file)
			if strings.HasSuffix(low, ".meta.json") || !plainPath(file) || !isRegular(file) {
				continue
			}
			ext := strings.ToLower(filepath.Ext(file))
			switch {
			case ext == ".zip":
				if st, zerr := olderArchive(file, nil); zerr == nil && st == "Maps" {
					return true
				}
			case isRawmapDocExt(ext):
				info, statErr := os.Stat(file)
				if statErr != nil || info.Size() <= 0 || info.Size() > math.MaxInt32 {
					continue
				}
				if raw, readErr := os.ReadFile(file); readErr == nil && documentEvidence(raw, nil) && exportStage(raw, nil) == "Maps" {
					return true
				}
			}
		}
	}
	if !keepOverrides && doom != "" && dirHasEntries(filepath.Join(doom, "base", "overrides")) {
		return true
	}
	if doom != "" && hasPendingNativeSaves(p) {
		return true
	}
	return false
}

func hasPendingNativeSaves(p *migrationPlan) bool {
	saveRoot, err := nativeSaveRoot()
	if err != nil || saveRoot == "" || !plainPath(saveRoot) {
		return false
	}
	profiles, err := os.ReadDir(saveRoot)
	if err != nil {
		return false
	}
	for _, profile := range profiles {
		dir := filepath.Join(saveRoot, profile.Name())
		if _, err := strconv.ParseUint(profile.Name(), 10, 64); err != nil || !profile.IsDir() || !plainPath(dir) {
			continue
		}
		slots, err := os.ReadDir(dir)
		if err != nil {
			continue
		}
		for _, slot := range slots {
			name := slot.Name()
			if !slot.IsDir() || len(name) != 28 || !strings.EqualFold(name[:8], "SNAPMAPS") {
				continue
			}
			id := name[8:]
			if _, err := hex.DecodeString(id); err != nil {
				continue
			}
			slotDir := filepath.Join(dir, name)
			if !plainPath(slotDir) {
				continue
			}
			title, err := nativeSlotTitle(slotDir, id)
			if err != nil || title == "" {
				continue
			}
			declPath := filepath.Join(slotDir, "map.decl")
			if !plainPath(declPath) || !isRegular(declPath) {
				continue
			}
			f, err := os.Open(declPath)
			if err != nil {
				continue
			}
			var scan nativeMapMarker
			var original []byte
			func() {
				defer f.Close()
				source := bufio.NewReader(f)
				if _, err := source.Discard(4); err != nil {
					return
				}
				z, err := zlib.NewReader(source)
				if err != nil {
					return
				}
				defer z.Close()
				size, err := io.Copy(&scan, io.LimitReader(z, math.MaxInt32+1))
				if err != nil || size > math.MaxInt32 || !scan.found {
					return
				}
				if _, err := f.Seek(4, io.SeekStart); err != nil {
					return
				}
				source.Reset(f)
				if err := z.(zlib.Resetter).Reset(source, nil); err != nil {
					return
				}
				raw, err := io.ReadAll(io.LimitReader(z, size+1))
				if err == nil && int64(len(raw)) == size {
					original = raw
				}
			}()
			if len(original) == 0 || !documentEvidence(original, nil) {
				continue
			}
			digest := fmt.Sprintf("%x", sha256.Sum256(original))
			locFile, err := p.vanillaSlotFile(slotDir, digest)
			if err != nil {
				continue
			}
			if !plainPath(locFile) || !isRegular(locFile) {
				return true
			}
		}
	}
	return false
}

// enterDefault selects install, update (only to a newer version), or no action for a bare Enter.
func enterDefault(installed bool, installedVersion, latestTag string) string {
	if !installed {
		return "install"
	}
	if c, ok := compareVersions(latestTag, installedVersion); ok && c > 0 {
		return "update"
	}
	return ""
}

// legacyNeedsUpdate reports a 2018 install whose record names a release other than legacyReleaseTag;
// the next update restores a clean legacyReleaseTag install.
func legacyNeedsUpdate(b doomBuild, installedVersion string) bool {
	return b.build == build2018 && installedVersion != legacyReleaseTag
}

// commandLoop reads and runs commands until quit / EOF. enterCmd is what the first bare Enter runs
// (the pre-selected obvious action); after firing once, a bare Enter just re-prompts.
func commandLoop(enterCmd string, installerChecked bool) {
	for {
		ui.CommandPrompt("snapmap-plus>")
		line, ok := readLineEOF()
		ui.Answered(!ok)
		if !ok {
			return // stdin closed (piped input ran out) -- never spin on EOF
		}
		fields := splitArgs(line)
		if len(fields) == 0 {
			if enterCmd == "" {
				continue
			}
			fields = []string{enterCmd}
		}
		enterCmd = ""
		cmd := fields[0]
		if cmd == "quit" || cmd == "exit" || cmd == "q" {
			return
		}
		checked := false
		if cmd == "update" {
			checked = installerChecked
			installerChecked = false
		}
		err := runCommand(cmd, fields[1:], checked)
		if errors.Is(err, errUnknownCommand) {
			ui.Warn("Unknown command %q -- type help for the list, or quit to close.", cmd)
			continue
		}
		ui.finishCommand(err)
	}
}

// splitArgs keeps double-quoted paths together and removes their delimiters.
func splitArgs(line string) []string {
	var out []string
	var cur strings.Builder
	inQuote := false
	flush := func() {
		if cur.Len() > 0 {
			out = append(out, cur.String())
			cur.Reset()
		}
	}
	for _, r := range line {
		switch {
		case r == '"':
			inQuote = !inQuote
		case !inQuote && (r == ' ' || r == '\t'):
			flush()
		default:
			cur.WriteRune(r)
		}
	}
	flush()
	return out
}

// noticeClient bounds the best-effort update check -- a double-click must never hang on a dead network.
var noticeClient = &http.Client{Timeout: 5 * time.Second}

// latestDefaultTag returns the default release tag, or an empty string when
// the bounded update check fails. Failure suppresses only the notice.
func latestDefaultTag(beta bool) string {
	var list []ghRelease
	if apiGetWith(noticeClient, releasesURL()+"?per_page=100", resolveToken(flags{}), &list) != nil {
		return ""
	}
	sortReleases(list)
	if pick := newestRelease(list, beta); pick != nil {
		return pick.TagName
	}
	return ""
}

// readLineEOF reads a line and additionally reports whether stdin is still open -- false means EOF with
// nothing read (the interactive loop must stop rather than treat EOF as an endless bare Enter).
func readLineEOF() (string, bool) {
	s, err := stdin.ReadString('\n')
	if err != nil && s == "" {
		return "", false
	}
	return cleanLine(s), true
}

// cleanLine trims whitespace and any UTF-8 BOM (U+FEFF) that pasted or piped input can carry.
func cleanLine(s string) string {
	s = strings.TrimSpace(s)
	s = strings.TrimPrefix(s, string(rune(0xFEFF)))
	return strings.TrimSpace(s)
}

var confirmationInput = openConfirmationInput

func confirm(yes bool, prompt string) bool {
	if yes {
		return true
	}
	input := confirmationInput()
	if input == nil {
		return false
	}
	defer input.Close()
	ui.Ask(prompt)
	line, err := bufio.NewReader(input).ReadString('\n')
	ui.Answered(err != nil)
	ans := cleanLine(line)
	return (err == nil || errors.Is(err, io.EOF)) && (strings.EqualFold(ans, "y") || strings.EqualFold(ans, "yes"))
}
