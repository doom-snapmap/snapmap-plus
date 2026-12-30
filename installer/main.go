// Snapmap+ installer: discover DOOM, verify and deploy the bundle, and record
// backups for uninstall.
package main

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

// version is set at build time: `go build -ldflags "-X main.version=v1.2.3" -o snapmap-plus.exe .`
var version = "dev"

func usage() {
	ui.Help(`snapmap-plus -- the Snapmap+ installer (`+version+`)

Usage:
  snapmap-plus install   [--doom <path>] [--local <dist-dir>] [--release <tag>] [--beta] [--force] [--yes]
  snapmap-plus update    [--doom <path>] [--release <tag>] [--beta] [--no-self] [--force] [--yes]
  snapmap-plus uninstall [--doom <path>] [--yes]
  snapmap-plus migrate   [--mods] [--maps] [--rawmaps] [--prefabs] [--doom <path>] [--yes]
  snapmap-plus migrate   <map or prefab.json|map.rawmap|export.zip|folder>... [--doom <path>] [--yes]
  snapmap-plus convert   <map or prefab.json|map.rawmap|export.zip|folder>... [--doom <path>] [--yes]
  snapmap-plus changelog [<version>|latest|all]
  snapmap-plus status
  snapmap-plus version
  snapmap-plus set-token <token>
  snapmap-plus url "snapmapplus://subscribe/<id>"
  snapmap-plus help

Options:
  --doom <path>       Your DOOM 2016 folder (the one with DOOMx64vk.exe and DOOMx64.exe).
                      Auto-detected from your Steam libraries if omitted.
  --local <dist-dir>  Install from a local dist/ tree (built by package.ps1) instead of
                      downloading a release.
  --release <tag>     Install that release version, older ones included.
  --beta              Install the newest release, beta or stable (without it, the newest stable).
  --no-self           With "update": don't also update snapmap-plus.exe itself (overlay only).
  --mods              With "migrate": migrate only mods, overrides, strings and settings.
  --maps              With "migrate": migrate only maps/ and DOOM native save slots.
  --rawmaps           With "migrate": migrate rawmaps/ and move earlier default files there.
  --prefabs           With "migrate": migrate only prefabs/.
  --force             Let this snapmap-plus.exe replace a newer copy kept in %LOCALAPPDATA%\snapmap-plus.
  --token <token>     A GitHub access token for this command only (set-token saves one).
  --yes, -y           Skip the "are you sure?" confirmation (for scripts / automation).
  --plain             Print without colour. Colour is also off when NO_COLOR is set or the
                      output is not a console.

Install and update never move to an older version unless --release names it.

With "changelog", a bare version shows just that release (the leading v is optional):
  snapmap-plus changelog v0.2.1-beta.4    that release's notes
  snapmap-plus changelog latest           the newest stable release
  snapmap-plus changelog all              every release in full
With no argument it shows the newest release and lists the earlier ones.

With "url", a website Subscribe link asks you once, then subscribes this computer to that mod;
install registers snapmapplus:// links to run it, and uninstall removes that registration.

With no --local, install/update download from GitHub. Uninstall restores any files it
replaced and leaves your Snapmap+ modding data untouched; with --doom it also works when
the install record is gone.

Running snapmap-plus with no arguments (a double-click) opens an interactive prompt: it offers
to install (or to update when a newer version is out), and takes any command above.
`, "Usage:", "Options:")
}

func main() {
	args, plain := stripPlain(os.Args[1:])
	setupOutput(plain)
	// Remove replaced installer images and remove bookkeeping files a previous install placed that this release does not ship, at every start.
	startupCleanup()
	// A stale installer updates itself before it touches the game, and the new image does the work.
	relaunched, code, checked := selfUpdateFirst(os.Args[1:])
	if relaunched {
		restoreConsole()
		os.Exit(code)
	}
	if len(args) < 1 {
		// No arguments opens the interactive prompt used when double-clicking the executable.
		interactiveMain(checked)
		restoreConsole()
		return
	}
	cmd := args[0]
	err := runCommand(cmd, args[1:], checked)
	if errors.Is(err, errUnknownCommand) {
		ui.Fail("unknown command %q", cmd)
		ui.Blank()
		usage()
		restoreConsole()
		os.Exit(2)
	}
	ui.finishCommand(err)
	if err != nil {
		restoreConsole()
		os.Exit(1)
	}
	restoreConsole()
}

// errUnknownCommand distinguishes "no such command" from a command that ran and failed.
var errUnknownCommand = errors.New("unknown command")

// runCommand dispatches one command; shared by the CLI entry point and the interactive prompt so both
// surfaces stay identical.
func runCommand(cmd string, args []string, installerChecked bool) error {
	args, plain := stripPlain(args)
	ui.setPlain(plain)
	for _, arg := range args {
		if arg == "--help" || arg == "-h" {
			usage()
			return nil
		}
	}
	f := parseFlags(args)
	var err error
	switch cmd {
	case "install":
		err = cmdInstall(f)
	case "update":
		f.noSelf = f.noSelf || installerChecked
		err = cmdUpdate(f)
	case "uninstall":
		return cmdUninstall(f)
	case "migrate":
		return cmdMigrate(f, args)
	case "convert":
		files := []string{}
		for i := 0; i < len(args); i++ {
			switch args[i] {
			case "--doom":
				i++
			case "--yes", "-y", "--plain":
			default:
				files = append(files, args[i])
			}
		}
		if len(files) < 1 {
			return fmt.Errorf("choose a map, prefab, export file or rawmaps folder to update")
		}
		if checkDoomRunning() {
			return fmt.Errorf("DOOM is running -- close it and run this again")
		}
		for _, target := range files {
			if err := convertWithConsentDoom(f.doom, appDataDir(), target, f.yes); err != nil {
				return err
			}
		}
		return nil
	case "status":
		return cmdStatus(f)
	case "changelog":
		return cmdChangelog(f, args)
	case "set-token":
		return cmdSetToken(args)
	case "url":
		return cmdURL(args)
	case "version", "--version", "-v":
		cmdVersion()
		return nil
	case "help", "-h", "--help":
		usage()
		return nil
	default:
		if len(args) == 0 && isMigrationFile(cmd) {
			if checkDoomRunning() {
				return fmt.Errorf("DOOM is running -- close it and run this again")
			}
			return convertWithConsent(appDataDir(), cmd, false)
		}
		return errUnknownCommand
	}
	if err == errInstallDeclined {
		return nil
	}
	return err
}

func isMigrationFile(path string) bool {
	ext := strings.ToLower(filepath.Ext(path))
	if ext == ".json" || ext == ".rawmap" || ext == ".zip" {
		return true
	}
	if path == "" || strings.HasPrefix(path, "-") || !plainPath(path) {
		return false
	}
	info, err := os.Stat(path)
	return err == nil && info.IsDir()
}

// flags holds the parsed command-line options.
type flags struct {
	doom    string
	local   string
	release string
	beta    bool
	token   string
	yes     bool
	noSelf  bool // with `update`: skip refreshing snapmap-plus.exe itself
	force   bool // replace a newer stable copy of snapmap-plus.exe with this older one
	mods    bool // with `migrate`: migrate mods, overrides, strings and settings
	maps    bool // with `migrate`: migrate maps/ and DOOM save slots
	rawmaps bool // with `migrate`: migrate rawmaps/ and earlier defaults
	prefabs bool // with `migrate`: migrate prefabs/
}

// parseFlags is a tiny "--key value" parser (the tool's option surface is small + fixed).
func parseFlags(a []string) flags {
	var f flags
	for i := 0; i < len(a); i++ {
		switch a[i] {
		case "--doom":
			if i+1 < len(a) {
				i++
				f.doom = a[i]
			}
		case "--local":
			if i+1 < len(a) {
				i++
				f.local = a[i]
			}
		case "--release":
			if i+1 < len(a) {
				i++
				f.release = a[i]
			}
		case "--beta":
			f.beta = true
		case "--no-self":
			f.noSelf = true
		case "--force":
			f.force = true
		case "--mods":
			f.mods = true
		case "--maps":
			f.maps = true
		case "--rawmaps":
			f.rawmaps = true
		case "--prefabs":
			f.prefabs = true
		case "--yes", "-y":
			f.yes = true
		case "--token":
			if i+1 < len(a) {
				i++
				f.token = a[i]
			}
		}
	}
	return f
}
