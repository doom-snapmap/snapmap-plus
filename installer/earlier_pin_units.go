package main

import (
	"bytes"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"slices"
	"strings"
)

func (p *earlierPins) ready() error {
	if p.temp == "" {
		var err error
		p.temp, err = os.MkdirTemp("", "snapmap-plus-units-*")
		if err != nil {
			return err
		}
	}
	if p.tool == "" {
		if len(earlierUnitBinary) == 0 {
			return fmt.Errorf("the installer must be built with its mod unit helper")
		}
		tool := filepath.Join(p.temp, "units.exe")
		if err := os.WriteFile(tool, earlierUnitBinary, 0700); err != nil {
			return err
		}
		p.tool = tool
	}
	if p.doom == "" {
		p.doom, _ = resolveDoom("")
	}
	return nil
}
func (p *earlierPins) run(work string, args ...string) (string, error) {
	cmd := exec.Command(p.tool, append(args, "doom="+p.doom)...)
	cmd.Dir = work
	out, err := cmd.CombinedOutput()
	return string(out), err
}

// Read the installed archives once for all the original stock sources in this folder.
func (p *earlierPins) stockFiles(work string, files []earlierBlob) (map[string]string, error) {
	paths := map[string]string{}
	if len(files) == 0 {
		return paths, nil
	}
	if err := p.ready(); err != nil {
		return nil, err
	}
	dir, err := os.MkdirTemp(work, "stock-")
	if err != nil {
		return nil, err
	}
	var requests strings.Builder
	for _, f := range files {
		hash, source := f.Stock.SHA256, f.Stock.Source
		if !pinHash(hash) || !pinRelative(source) || strings.ContainsAny(source, "\r\n\t") {
			return nil, fmt.Errorf("invalid installed-game pointer for %s", f.Path)
		}
		if paths[hash] == "" {
			fmt.Fprintf(&requests, "%s\t%s\n", hash, source)
			paths[hash] = filepath.Join(dir, hash)
		}
	}
	if err = os.WriteFile(filepath.Join(dir, "requests.txt"), []byte(requests.String()), 0600); err != nil {
		return nil, err
	}
	if out, err := p.run(dir, "stocks=1"); err != nil {
		return nil, fmt.Errorf("could not restore the original stock files: %s (%w)", strings.TrimSpace(out), err)
	}
	return paths, nil
}

// Some betas removed the author's stock copies after recording their hashes in mod.json.
type prunedStock struct {
	build string
	paths map[string]bool
}

func prunedAuthorPaths(doc map[string]any) prunedStock {
	block, _ := doc["snapmap-plus"].(map[string]any)
	hash, _ := block["bundle"].(string)
	if !pinHash(hash) {
		return prunedStock{}
	}
	rows, _ := block["stock"].([]any)
	paths := map[string]bool{}
	for _, item := range rows {
		row, _ := item.(map[string]any)
		path, _ := row["path"].(string)
		if row["inAssets"] == false && row["closure"] != true {
			paths[path] = true
		}
	}
	return prunedStock{hash, paths}
}

func (p *earlierPins) prunedAuthorFiles(src, work string, b *earlierBundle, removed prunedStock) (map[string]string, error) {
	if len(removed.paths) == 0 {
		return nil, nil
	}
	if b == nil || !b.assets || b.hash != removed.build {
		return nil, fmt.Errorf("could not verify the earlier build of the stock files in %s", src)
	}
	var missing []earlierBlob
	for _, f := range b.files {
		if !removed.paths[f.Path] || f.Stock == nil || f.Closure {
			continue
		}
		path := filepath.Join(src, filepath.FromSlash(f.Path))
		if _, err := os.Lstat(path); err == nil {
			continue
		} else if !os.IsNotExist(err) {
			return nil, err
		}
		missing = append(missing, f)
	}
	sources, err := p.stockFiles(work, missing)
	if err != nil {
		return nil, err
	}
	recovered := map[string]string{}
	for _, f := range missing {
		recovered[f.Request] = sources[f.Stock.SHA256]
	}
	return recovered, nil
}

func (p *earlierPins) verifyInline(b *earlierBundle, work string) error {
	if err := p.ready(); err != nil {
		return err
	}
	var doc earlierObject
	if err := json.Unmarshal(b.descriptor, &doc); err != nil {
		return err
	}
	doc["snapmap-plus"] = b.block
	if err := os.WriteFile(filepath.Join(work, "original.json"), pinJSON(doc), 0600); err != nil {
		return err
	}
	if _, err := p.run(work, "verify="+b.hash); err != nil {
		return fmt.Errorf("earlier author and build data do not match %s", b.hash)
	}
	return nil
}

func (p *earlierPins) stage(b *earlierBundle, work string) (string, error) {
	if b.assets && b.inline {
		if err := p.verifyInline(b, work); err != nil {
			return "", err
		}
	}
	dir := "mod"
	if b.assets {
		dir = "old"
	}
	root := filepath.Join(work, dir)
	if e := os.MkdirAll(root, 0755); e != nil {
		return "", e
	}
	if b.assets {
		if e := os.Mkdir(filepath.Join(root, "assets"), 0755); e != nil {
			return "", e
		}
	}
	var wanted []earlierBlob
	for _, f := range b.files {
		if b.assets && f.Stock != nil && !f.Closure {
			wanted = append(wanted, f)
		}
	}
	sources, err := p.stockFiles(work, wanted)
	if err != nil {
		return "", err
	}
	for _, f := range b.files {
		dest := filepath.Join(root, filepath.FromSlash(f.Path))
		if f.Stock != nil {
			if f.Closure || !b.assets {
				continue
			}
			r, e := os.Open(sources[f.Stock.SHA256])
			if e != nil {
				return "", e
			}
			if e := copyPinFile(r, dest, f.Stock.SHA256, -1); e != nil {
				return "", e
			}
		} else if e := p.extract(b, f, dest); e != nil {
			return "", e
		}
	}
	filename := "mod.json"
	descriptor := b.descriptor
	if !b.inline {
		filename = "bundle.json"
		var doc earlierObject
		if err := json.Unmarshal(descriptor, &doc); err != nil {
			return "", err
		}
		var extra earlierObject
		if raw := doc["extra"]; raw != nil {
			if err := json.Unmarshal(raw, &extra); err != nil {
				return "", err
			}
			delete(doc, "extra")
			for k, v := range extra {
				if doc[k] != nil {
					return "", fmt.Errorf("ambiguous earlier author field %s", k)
				}
				doc[k] = v
			}
		}
		descriptor = pinJSON(doc)
	}
	if e := os.WriteFile(filepath.Join(root, filename), descriptor, 0644); e != nil {
		return "", e
	}
	if b.assets {
		if !b.inline {
			var e error
			b.added, e = p.globalNames(b, work)
			if e != nil {
				return "", e
			}
		}
		salt, e := translateEarlierModWithNames(root, filepath.Join(work, "mod"), b)
		if e != nil {
			return "", e
		}
		return salt, nil
	}
	if err := walkLibrary(filepath.Join(root, "materials"), func(path string, e fs.DirEntry, _ error) error {
		if e.IsDir() || !strings.EqualFold(filepath.Ext(path), ".decl") {
			return nil
		}
		raw, err := os.ReadFile(path)
		if err != nil {
			return err
		}
		next, err := upgradeEarlierMaterial(raw)
		if err != nil {
			return fmt.Errorf("%s: %w", path, err)
		}
		if !bytes.Equal(raw, next) {
			b.upgraded = true
			return os.WriteFile(path, next, 0644)
		}
		return nil
	}); err != nil {
		return "", err
	}
	if !b.upgraded {
		side := filepath.Join(root, ".build")
		if e := os.Mkdir(side, 0755); e != nil {
			return "", e
		}
		if e := os.WriteFile(filepath.Join(side, "manifest.json"), b.block, 0644); e != nil {
			return "", e
		}
	}
	return b.id, nil
}

type missingEarlierPin struct {
	mod, build, reason string
}

type missingEarlierPins struct {
	items   []missingEarlierPin
	sources []string
	rows    []earlierObject
	cause   error
}

func (e *missingEarlierPins) Error() string {
	items := make([]string, 0, len(e.items))
	for _, pin := range e.items {
		item := pin.mod + " @ " + pin.build
		if pin.reason != "" {
			item += " (" + pin.reason + ")"
		}
		items = append(items, item)
	}
	return "the original build files are unavailable: " + strings.Join(items, ", ")
}

func (p *earlierPins) candidatesForRow(row earlierObject) (string, []*earlierBundle, error) {
	if err := p.index(); err != nil {
		return "", nil, err
	}
	id, hash, salted := strings.Cut(pinString(row, "mod"), "@")
	version := pinString(row, "version")
	if !salted {
		id, hash = pinString(row, "id"), pinString(row, "bundle")
	}
	if !pinHash(hash) || !earlierID.MatchString(id) || (salted && !modSalt.MatchString(id)) {
		return "", nil, fmt.Errorf("invalid earlier mod identity %q", id)
	}
	var requestedBuild int64
	if row["build"] != nil && json.Unmarshal(row["build"], &requestedBuild) != nil {
		return "", nil, fmt.Errorf("invalid earlier build number")
	}

	if _, _, err := rowRoots(row); err != nil {
		return "", nil, err
	}
	var found []*earlierBundle
	for _, b := range p.candidates[hash] {
		if strings.EqualFold(b.id, id) && salted == b.inline && (salted || version == b.version) && (row["build"] == nil || requestedBuild == b.build) {
			found = append(found, b)
		}
	}
	if len(found) == 0 {
		if len(p.candidates[hash]) != 0 {
			return "", nil, fmt.Errorf("the pinned identity disagrees with the original build %s", hash)
		}
		return "", nil, &missingEarlierPins{items: []missingEarlierPin{{mod: id, build: hash}}}
	}
	return id, found, nil
}

type earlierRowCheck func([]earlierObject) error

func (p *earlierPins) checkRows(rows []earlierObject) error {
	var missing []missingEarlierPin
	for _, row := range rows {
		mod := pinString(row, "mod")
		salt, hash, salted := strings.Cut(mod, "@")
		if !salted && row["bundle"] == nil && row["id"] == nil {
			continue
		}
		if salted && modSalt.MatchString(salt) && hash == strings.Repeat("0", 64) && row["id"] == nil && row["bundle"] == nil {
			continue
		}
		if stored, e := p.retryFile(row); e != nil {
			return e
		} else if stored != "" {
			continue
		}
		_, _, err := p.candidatesForRow(row)
		if err == nil {
			continue
		}
		var absent *missingEarlierPins
		if !errors.As(err, &absent) {
			return err
		}
		missing = append(missing, absent.items...)
	}
	if len(missing) > 0 {
		slices.SortFunc(missing, func(a, b missingEarlierPin) int {
			if a.mod != b.mod {
				return strings.Compare(a.mod, b.mod)
			}
			return strings.Compare(a.build, b.build)
		})
		return &missingEarlierPins{items: slices.Compact(missing)}
	}
	return nil
}

type contentStage struct {
	pins        *earlierPins
	dir         string
	origOutput  string
	origContent map[string]string
	closed      bool
}

func (p *earlierPins) beginContentStage(prefix string) (*contentStage, error) {
	base := ""
	if p.temp != "" {
		base = p.temp
	}
	dir, err := os.MkdirTemp(base, prefix)
	if err != nil {
		return nil, err
	}
	s := &contentStage{
		pins:        p,
		dir:         dir,
		origOutput:  p.output,
		origContent: p.content,
	}
	p.output = dir
	p.content = map[string]string{}
	return s, nil
}

func (s *contentStage) discard() {
	if s.closed {
		return
	}
	s.closed = true
	s.pins.output = s.origOutput
	s.pins.content = s.origContent
	_ = os.RemoveAll(s.dir)
}

func (s *contentStage) promote() error {
	if s.closed {
		return nil
	}
	s.closed = true
	staged := s.pins.content
	s.pins.output = s.origOutput
	s.pins.content = s.origContent
	defer os.RemoveAll(s.dir)
	for name, src := range staged {
		if err := s.pins.promoteStagedUnit(s.dir, name, src); err != nil {
			return err
		}
	}
	return nil
}

// Must match SH_MB_RULES in src/backend/modbundle.h. Inline builds recorded under an earlier rule
// number are rebuilt instead of loaded with load=1 so Support vs. Map Rules edits classify cleanly.
const modBuildRules = 24

func (p *earlierPins) resolveBundleRow(row earlierObject, id string, b *earlierBundle, names []string, usesMap bool) (earlierObject, map[string]string, []earlierGlobalName, error) {
	if err := p.ready(); err != nil {
		return nil, nil, nil, err
	}
	if b.staged == "" {
		work, err := os.MkdirTemp(p.temp, "build-*")
		if err != nil {
			return nil, nil, nil, err
		}
		salt, err := p.stage(b, work)
		if err != nil {
			return nil, nil, nil, err
		}
		b.staged, b.salt = work, salt
		if b.inline && !b.assets && !b.upgraded && b.rules == modBuildRules {
			b.built = b.hash
		}
	}
	work, salt := b.staged, b.salt
	display := pinString(row, "name")
	if display == "" {
		var doc earlierObject
		_ = json.Unmarshal(b.descriptor, &doc)
		display = pinString(doc, "name")
	}
	translated := make([]string, len(names))
	origByTrans := make(map[string]string, len(names))
	var inlineRenames []earlierGlobalName
	for i, s := range names {
		t := replaceEarlierNamespace(s, id, salt)
		if f, _, ok := b.added.at(s, "entitydef"); ok {
			t = f.engine
		} else if b.inline && id != salt && p.placements != nil {
			if o := p.placements.owners[salt]; o != nil {
				low := strings.ToLower(s)
				if ref := o.Entities[low]; ref != "" {
					t = "mods/" + salt + "/" + strings.TrimPrefix(ref, "entities/")
					if !strings.EqualFold(s, t) && !strings.HasPrefix(low, "mods/") && !strings.Contains(low, "/mods/") {
						inlineRenames = append(inlineRenames, earlierGlobalName{
							kind:      "entitydef",
							name:      low,
							file:      ref + ".decl",
							reference: ref,
							engine:    t,
							build:     b.hash,
						})
					}
				}
			}
		}
		translated[i] = t
		origByTrans[strings.ToLower(t)] = s
	}
	next, err := p.slice(work, salt, display, translated, usesMap, b.built)
	if err != nil {
		return nil, nil, nil, err
	}
	if b.built == "" {
		raw, err := os.ReadFile(filepath.Join(work, "mod", ".build", "manifest.json"))
		if err != nil {
			return nil, nil, nil, err
		}
		var side earlierObject
		if json.Unmarshal(raw, &side) != nil || !pinHash(pinString(side, "build")) {
			return nil, nil, nil, fmt.Errorf("unreadable generated build")
		}
		b.built = pinString(side, "build")
	}
	for _, k := range []string{"choices", "labels", "modules"} {
		if row[k] != nil {
			next[k] = row[k]
		}
	}
	if b.inZIP {
		p.markCarriedObserved(b)
	} else {
		for _, cb := range p.carried {
			if cb.hash == b.hash {
				p.markCarriedObserved(cb)
				p.usedDiskFallback = true
			}
		}
	}
	return next, origByTrans, inlineRenames, nil
}

func (p *earlierPins) row(row earlierObject) (earlierObject, error) {
	id, candidates, err := p.candidatesForRow(row)
	if err != nil {
		return nil, err
	}
	names, usesMap, err := rowRoots(row)
	if err != nil {
		return nil, err
	}
	var last error
	for _, b := range candidates {
		attempt, stageErr := p.beginContentStage("row-*")
		if stageErr != nil {
			return nil, stageErr
		}
		next, _, _, err := p.resolveBundleRow(row, id, b, names, usesMap)
		if err != nil {
			attempt.discard()
			last = err
			continue
		}
		if err := attempt.promote(); err != nil {
			return nil, err
		}
		return next, nil
	}
	if last == nil {
		last = fmt.Errorf("the original build files are unavailable")
	}
	return nil, &missingEarlierPins{items: []missingEarlierPin{{mod: id, build: candidates[0].hash, reason: last.Error()}}, cause: last}
}

func isHistoricalBundleFolder(folder string) bool {
	low := strings.ToLower(filepath.ToSlash(folder))
	return strings.Contains(low, "/.builds/") || strings.Contains(low, "/legacy-builds/") || strings.Contains(low, "/backups/")
}

func (p *earlierPins) fallbackCandidatesForRow(row earlierObject) (string, []*earlierBundle, error) {
	if err := p.index(); err != nil {
		return "", nil, err
	}
	id, hash, salted := strings.Cut(pinString(row, "mod"), "@")
	if !salted {
		id, hash = pinString(row, "id"), pinString(row, "bundle")
	}
	if !pinHash(hash) || !earlierID.MatchString(id) || (salted && !modSalt.MatchString(id)) {
		return "", nil, fmt.Errorf("invalid earlier mod identity %q", id)
	}
	if _, _, err := rowRoots(row); err != nil {
		return "", nil, err
	}
	var found []*earlierBundle
	for _, b := range p.candidatesByID[strings.ToLower(id)] {
		if b.inZIP || b.hash == hash || b.inline != salted {
			continue
		}
		found = append(found, b)
	}
	if !salted && len(found) == 0 {
		for _, b := range p.candidatesByID[strings.ToLower(earlierSalt(id))] {
			if b.inZIP || b.hash == hash || !b.inline {
				continue
			}
			found = append(found, b)
		}
	}
	slices.SortFunc(found, func(a, b *earlierBundle) int {
		if a.inline != b.inline {
			if !a.inline {
				return -1
			}
			return 1
		}
		if a.build != b.build {
			if a.build > b.build {
				return -1
			}
			return 1
		}
		ha, hb := isHistoricalBundleFolder(a.folder), isHistoricalBundleFolder(b.folder)
		if ha != hb {
			if !ha {
				return -1
			}
			return 1
		}
		return strings.Compare(strings.ToLower(a.folder), strings.ToLower(b.folder))
	})
	return id, found, nil
}

type recoverableRowResult struct {
	row           earlierObject
	fallback      bool
	origID        string
	salt          string
	resolvedNames []string
	missingNames  []string
}

func uniqueObjectRootCount(names []string) int {
	seen := map[string]bool{mapRoot: true, supportRoot: true}
	count := 0
	for _, n := range names {
		if n == "" || seen[n] {
			continue
		}
		seen[n] = true
		count++
	}
	return count
}

func (p *earlierPins) unitManifestCovers(units map[string]string) map[string]bool {
	covered := map[string]bool{}
	for _, root := range []string{supportRoot, mapRoot} {
		hash := units[root]
		if !pinHash(hash) {
			continue
		}
		file := p.content["units/"+hash+".json"]
		if file == "" {
			file = filepath.Join(p.output, "cache", "content", "units", hash+".json")
		}
		raw, err := os.ReadFile(file)
		if err != nil {
			continue
		}
		var u struct {
			Files []struct{ Path string }
			Game  []struct{ Path, At string }
		}
		if json.Unmarshal(raw, &u) != nil {
			continue
		}
		addPath := func(s string) {
			s = strings.TrimPrefix(strings.ToLower(strings.TrimSpace(s)), "native/")
			if s == "" {
				return
			}
			covered[s] = true
			if rest, ok := strings.CutPrefix(s, "generated/decls/"); ok && strings.HasSuffix(rest, ".decl") {
				if _, name, ok := strings.Cut(strings.TrimSuffix(rest, ".decl"), "/"); ok && name != "" {
					covered[name] = true
				}
			} else if rest, ok := strings.CutPrefix(s, "cooked/model/"); ok && strings.HasSuffix(rest, ".bmodel") {
				stem := strings.TrimSuffix(rest, ".bmodel")
				covered[stem] = true
				covered[stem+".lwo"] = true
				covered[stem+".bmodel"] = true
				covered[stem+".ase"] = true
				covered[stem+".obj"] = true
			} else if rest, ok := strings.CutPrefix(s, "generated/image/"); ok && strings.HasSuffix(rest, ".bimage") {
				stem := strings.TrimSuffix(rest, ".bimage")
				covered[stem] = true
				if base, _, hasDollar := strings.Cut(stem, "$"); hasDollar {
					covered[base] = true
				}
			}
		}
		for _, f := range u.Files {
			addPath(f.Path)
		}
		for _, g := range u.Game {
			addPath(g.Path)
			addPath(g.At)
		}
	}
	return covered
}

func namespacedFallbackRoots(b *earlierBundle, id, salt string, names []string) ([]string, []earlierGlobalName) {
	if b.inline || len(names) == 0 {
		return names, nil
	}
	lowID := strings.ToLower(id)
	ownPrefix := "mods/" + lowID + "/"
	entityDefs := map[string]bool{}
	models := map[string]bool{}
	for _, f := range b.files {
		req := earlierOwnSpelling(lowID, strings.ToLower(strings.TrimPrefix(f.Path, "assets/")))
		if rest, ok := strings.CutPrefix(req, "generated/decls/entitydef/"+ownPrefix); ok && strings.HasSuffix(rest, ".decl") {
			entityDefs[strings.TrimSuffix(rest, ".decl")] = true
		} else if rest, ok := strings.CutPrefix(req, "cooked/model/"+ownPrefix); ok && strings.HasSuffix(rest, ".bmodel") {
			models[strings.TrimSuffix(rest, ".bmodel")] = true
		}
	}
	if len(entityDefs) == 0 && len(models) == 0 {
		return names, nil
	}
	out := make([]string, len(names))
	var renames []earlierGlobalName
	for i, s := range names {
		out[i] = s
		low := strings.ToLower(s)
		if strings.HasPrefix(low, "mods/") || strings.Contains(low, "/mods/") || isNonObjectRoot(low) {
			continue
		}
		if entityDefs[low] {
			out[i] = "mods/" + id + "/" + s
			renames = append(renames, earlierGlobalName{
				kind: "entitydef", name: low,
				file: "entities/" + low + ".decl", reference: "entities/" + low,
				engine: "mods/" + salt + "/" + low, build: b.hash,
			})
			continue
		}
		for _, ext := range []string{".lwo", ".bmodel", ".ase", ".obj"} {
			if stem, ok := strings.CutSuffix(low, ext); ok && models[stem] {
				out[i] = "meshes/" + stem + ".bmodel"
				renames = append(renames, earlierGlobalName{
					kind: "model", name: low,
					file: "meshes/" + stem + ".bmodel", reference: "meshes/" + stem + ".bmodel",
					engine: "mods/" + salt + "/" + low, build: b.hash,
				})
				break
			}
		}
	}
	return out, renames
}

func cloneGlobalNames(g *earlierGlobalNames) earlierGlobalNames {
	var out earlierGlobalNames
	if g == nil {
		return out
	}
	if g.files != nil {
		out.files = make(map[string]earlierGlobalName, len(g.files))
		for k, v := range g.files {
			out.files[k] = v
		}
	}
	if g.names != nil {
		out.names = make(map[string]map[string]earlierGlobalName, len(g.names))
		for k, inner := range g.names {
			cp := make(map[string]earlierGlobalName, len(inner))
			for ik, iv := range inner {
				cp[ik] = iv
			}
			out.names[k] = cp
		}
	}
	if g.kinds != nil {
		out.kinds = make(map[string]string, len(g.kinds))
		for k, v := range g.kinds {
			out.kinds[k] = v
		}
	}
	return out
}

func (p *earlierPins) resolveRowRecoverable(row earlierObject, added *earlierGlobalNames) (recoverableRowResult, error) {
	if retryStage, stageErr := p.beginContentStage("retry-*"); stageErr == nil {
		trialAdded := cloneGlobalNames(added)
		prior, err := p.restoreRetry(row, &trialAdded)
		if err == nil && prior != nil {
			if err := retryStage.promote(); err == nil {
				*added = trialAdded
				res := recoverableRowResult{row: prior, salt: pinString(prior, "mod")}
				if units, e := rowUnits(prior); e == nil {
					for k := range units {
						if !isNonObjectRoot(k) {
							res.resolvedNames = append(res.resolvedNames, k)
						}
					}
				}
				return res, nil
			}
		}
		retryStage.discard()
	}
	origID, origHash, salted := strings.Cut(pinString(row, "mod"), "@")
	if !salted {
		origID, origHash = pinString(row, "id"), pinString(row, "bundle")
	}
	names, usesMap, err := rowRoots(row)
	if err != nil {
		return recoverableRowResult{}, err
	}
	exactAttempt, stageErr := p.beginContentStage("exact-*")
	if stageErr != nil {
		return recoverableRowResult{}, stageErr
	}
	next, err := p.row(row)
	if err == nil {
		salt := pinString(next, "mod")
		res := recoverableRowResult{row: next, origID: origID, salt: salt}
		for _, n := range names {
			if !isNonObjectRoot(n) {
				res.resolvedNames = append(res.resolvedNames, n)
			}
		}
		if units, e := rowUnits(next); e == nil {
			for k := range units {
				if !isNonObjectRoot(k) {
					res.resolvedNames = append(res.resolvedNames, k)
				}
			}
		}
		trialAdded := cloneGlobalNames(added)
		var collideErr error
		for _, b := range p.candidates[pinString(row, "bundle")] {
			if b.salt != salt {
				continue
			}
			for _, f := range b.added.files {
				if e := trialAdded.add(f); e != nil {
					collideErr = e
					break
				}
				res.resolvedNames = append(res.resolvedNames, f.name, f.engine)
			}
			if collideErr != nil {
				break
			}
		}
		if collideErr == nil {
			if e := exactAttempt.promote(); e == nil {
				*added = trialAdded
				return res, nil
			} else {
				err = e
			}
		} else {
			err = collideErr
		}
	}
	exactAttempt.discard()
	var missing *missingEarlierPins
	if !errors.As(err, &missing) {
		missing = &missingEarlierPins{
			items: []missingEarlierPin{{mod: origID, build: origHash, reason: err.Error()}},
			cause: err,
		}
	}
	id, fallbacks, fbErr := p.fallbackCandidatesForRow(row)
	if fbErr != nil {
		return recoverableRowResult{}, missing
	}
	requestedCount := uniqueObjectRootCount(names)
	for _, b := range fallbacks {
		attempt, stageErr := p.beginContentStage("fallback-*")
		if stageErr != nil {
			continue
		}
		saltGuess := b.id
		if !b.inline {
			saltGuess = earlierSalt(id)
		}
		adjustedNames, extraRenames := namespacedFallbackRoots(b, id, saltGuess, names)
		candRow, origByTrans, inlineRenames, e := p.resolveBundleRow(row, id, b, adjustedNames, usesMap)
		if e != nil {
			attempt.discard()
			continue
		}
		// Map any adjusted names back to their original pre-salt names from the map row.
		origByAdjusted := make(map[string]string, len(names))
		for i, adj := range adjustedNames {
			origByAdjusted[strings.ToLower(adj)] = names[i]
		}
		var unavail []string
		if raw := candRow["unavailable"]; raw != nil {
			_ = json.Unmarshal(raw, &unavail)
		}
		units, _ := rowUnits(candRow)
		covered := p.unitManifestCovers(units)
		var trulyMissing []string
		coveredCount := 0
		trulyMissingSet := map[string]bool{}
		for _, u := range unavail {
			low := strings.ToLower(u)
			orig := origByTrans[low]
			if mapped := origByAdjusted[strings.ToLower(orig)]; mapped != "" {
				orig = mapped
			}
			if covered[low] || (orig != "" && covered[strings.ToLower(orig)]) {
				coveredCount++
				continue
			}
			trulyMissingSet[low] = true
			trulyMissing = append(trulyMissing, u)
			if orig != "" && !strings.EqualFold(orig, u) {
				trulyMissingSet[strings.ToLower(orig)] = true
				trulyMissing = append(trulyMissing, orig)
			}
		}
		resolvedObjCount := requestedCount - len(unavail)
		if requestedCount > 0 && resolvedObjCount <= 0 && coveredCount == 0 && !usesMap {
			attempt.discard()
			continue
		}
		delete(candRow, "unavailable")
		salt := pinString(candRow, "mod")
		res := recoverableRowResult{
			row:          candRow,
			fallback:     true,
			origID:       id,
			salt:         salt,
			missingNames: trulyMissing,
		}
		for _, n := range names {
			if !isNonObjectRoot(n) && !trulyMissingSet[strings.ToLower(n)] {
				res.resolvedNames = append(res.resolvedNames, n)
			}
		}
		for k := range units {
			if !isNonObjectRoot(k) {
				res.resolvedNames = append(res.resolvedNames, k)
			}
		}
		trialAdded := cloneGlobalNames(added)
		collide := false
		for _, f := range b.added.files {
			if e := trialAdded.add(f); e != nil {
				collide = true
				break
			}
			res.resolvedNames = append(res.resolvedNames, f.name, f.engine)
		}
		if !collide {
			for _, f := range append(extraRenames, inlineRenames...) {
				if trulyMissingSet[f.name] {
					continue
				}
				if e := trialAdded.add(f); e != nil {
					collide = true
					break
				}
				res.resolvedNames = append(res.resolvedNames, f.name, f.engine)
			}
		}
		if collide {
			attempt.discard()
			continue
		}
		if e := attempt.promote(); e != nil {
			continue
		}
		*added = trialAdded
		return res, nil
	}
	return recoverableRowResult{}, missing
}

// The caller has verified and translated this embedded package in a private folder.
func (p *earlierPins) pinCarried(folder, id, display string, names []string) (earlierObject, error) {
	if err := p.ready(); err != nil {
		return nil, err
	}
	work, err := os.MkdirTemp(p.temp, "package-*")
	if err != nil {
		return nil, err
	}
	if err = copyEarlierPinTree(folder, filepath.Join(work, "mod")); err != nil {
		return nil, err
	}
	doc, _, err := earlierDescriptor(filepath.Join(work, "mod"))
	if err != nil {
		return nil, err
	}
	_, salt, err := earlierModIdentity(doc)
	if err != nil {
		return nil, err
	}
	if id != salt && earlierSalt(id) != salt {
		return nil, fmt.Errorf("embedded package has a different namespace")
	}
	roots := make([]string, len(names))
	for i, s := range names {
		roots[i] = replaceEarlierNamespace(s, id, salt)
	}
	return p.slice(work, salt, display, roots, false, "")
}
func copyEarlierPinTree(src, dst string) error {
	return filepath.WalkDir(src, func(name string, e os.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if !plainPath(name) {
			return fmt.Errorf("linked package file %s", name)
		}
		rel, err := filepath.Rel(src, name)
		if err != nil {
			return err
		}
		to := filepath.Join(dst, rel)
		if e.IsDir() {
			return os.MkdirAll(to, 0755)
		}
		if !e.Type().IsRegular() {
			return fmt.Errorf("invalid package file %s", name)
		}
		if isRegular(to) {
			if identicalFiles(name, to) {
				return nil
			}
			return fmt.Errorf("different files provide %s", rel)
		}
		return copyFile(name, to)
	})
}

// Pin a built mod's units for the names a map places, matching modpin.c: each placed object/rule root,
// the mod's support unit (always requested; included when non-empty or when nothing else is selected),
// and the default map rule unit only when the row opted into it (usesMap) or is a legacy whole-mod row
// placing no individual objects and no named rules. A name no unit has is recorded as unavailable.
func (p *earlierPins) slice(work, salt, display string, names []string, usesMap bool, expected string) (earlierObject, error) {
	var roots []string
	var badRoots []string
	seen := map[string]bool{mapRoot: true, supportRoot: true}
	for _, name := range names {
		if name == mapRoot {
			usesMap = true
			continue
		}
		if name == "" || seen[name] {
			continue
		}
		if strings.ContainsAny(name, "\r\n\t\x00") {
			seen[name] = true
			badRoots = append(badRoots, name)
			continue
		}
		seen[name] = true
		roots = append(roots, name)
	}
	wholeMod := !usesMap && len(roots) == 0 && len(badRoots) == 0
	wantMap := usesMap || wholeMod
	request := append(slices.Clone(roots), supportRoot)
	if wantMap {
		request = append(request, mapRoot)
	}
	if err := os.WriteFile(filepath.Join(work, "roots.txt"), []byte(strings.Join(request, "\n")), 0600); err != nil {
		return nil, err
	}
	args := []string{"mod=mod", "out=out", "names=@lines"}
	if expected != "" {
		args = append(args, "load=1")
	}
	output, runErr := p.run(work, args...)
	type madeUnit struct {
		hash, root string
		empty      bool
	}
	found := map[string]madeUnit{}
	built := false
	for _, line := range strings.Split(output, "\n") {
		line = strings.TrimSuffix(line, "\r")
		columns := strings.Split(line, "\t")
		if strings.HasPrefix(line, "build ") && len(columns) >= 2 {
			built = columns[0] == "build "+salt && pinHash(columns[1]) && (expected == "" || expected == columns[1])
		}
		if !strings.HasPrefix(line, "unit ") || !(len(columns) == 7 || len(columns) == 8 && columns[7] == "empty") {
			continue
		}
		if pinHash(columns[1]) && columns[6] != "" {
			found[strings.TrimPrefix(columns[0], "unit ")] = madeUnit{columns[1], columns[6], len(columns) == 8}
		}
	}
	if !built {
		return nil, fmt.Errorf("the earlier build could not be verified and sliced: %s", strings.TrimSpace(output))
	}
	support, ok := found[supportRoot]
	if !ok || support.root != supportRoot {
		// Every build has a support unit, empty or not: without it the tool did not finish.
		if runErr == nil {
			runErr = fmt.Errorf("no support unit")
		}
		return nil, fmt.Errorf("the earlier build cannot supply its support unit: %s (%w)", strings.TrimSpace(output), runErr)
	}
	var mapUnit madeUnit
	if wantMap {
		mapUnit, ok = found[mapRoot]
		if !ok || mapUnit.root != mapRoot {
			if runErr == nil {
				runErr = fmt.Errorf("no map unit")
			}
			return nil, fmt.Errorf("the earlier build cannot supply its map rule unit: %s (%w)", strings.TrimSpace(output), runErr)
		}
	}
	var selected []madeUnit
	unavailable := append([]string{}, badRoots...)
	for _, name := range roots {
		if u, ok := found[name]; ok {
			selected = append(selected, u)
		} else {
			unavailable = append(unavailable, name)
		}
	}
	if wantMap && (usesMap || !mapUnit.empty) {
		selected = append(selected, mapUnit)
	}
	if !support.empty || (len(selected) == 0 && len(unavailable) == 0) {
		selected = append(selected, support)
	}
	row := earlierObject{"mod": pinJSON(salt), "name": pinJSON(display)}
	units := map[string]string{}
	covered := map[string]bool{}
	var size int64
	for _, made := range selected {
		hash := made.hash
		if prior, ok := units[made.root]; ok {
			if prior != hash {
				return nil, fmt.Errorf("two units for %s", made.root)
			}
			continue
		}
		manifest := filepath.Join(work, "out", "units", hash+".json")
		raw, err := os.ReadFile(manifest)
		if err != nil {
			return nil, err
		}
		if fmt.Sprintf("%x", sha256.Sum256(raw)) != hash {
			return nil, fmt.Errorf("unit manifest differs from %s", hash)
		}
		var unit struct {
			Files []earlierBlob
			Root  struct{ Name string }
		}
		if err = json.Unmarshal(raw, &unit); err != nil || unit.Root.Name != made.root {
			return nil, fmt.Errorf("invalid generated unit %s", hash)
		}
		units[made.root] = hash
		for _, f := range unit.Files {
			if !pinHash(f.SHA256) || !pinRelative(f.Path) || f.Size < 0 {
				return nil, fmt.Errorf("invalid generated file %s", f.Path)
			}
			if covered[f.SHA256] {
				continue
			}
			if err = p.store(filepath.Join(work, "mod", filepath.FromSlash(f.Path)), f.SHA256, f.Size, false); err != nil {
				return nil, err
			}
			covered[f.SHA256] = true
			size += f.Size
		}
		if err = p.store(manifest, hash, int64(len(raw)), true); err != nil {
			return nil, err
		}
	}
	row["units"], row["size"] = pinJSON(units), pinJSON(size)
	if len(unavailable) > 0 {
		covered := p.unitManifestCovers(units)
		filtered := make([]string, 0, len(unavailable))
		for _, u := range unavailable {
			if !covered[strings.ToLower(u)] {
				filtered = append(filtered, u)
			}
		}
		if len(filtered) > 0 {
			row["unavailable"] = pinJSON(filtered)
		}
	}
	// Under Support vs. Map Rules, "map" in "units" itself turns the default map rule on (modmanifest.c:169).
	if usesMap && units[mapRoot] == "" && len(roots) > 0 {
		row["roots"] = pinJSON([]string{mapRoot})
	}
	return row, nil
}
func (p *earlierPins) store(file, hash string, size int64, unit bool) error {
	entry, rel := "files/"+hash, "files/"+hash[:2]+"/"+hash
	if unit {
		entry = "units/" + hash + ".json"
		rel = entry
	}
	dst := filepath.Join(p.output, "cache", "content", filepath.FromSlash(rel))
	if !plainPath(dst) || !plainPath(file) {
		return fmt.Errorf("linked mod content %s", entry)
	}
	r, e := os.Open(file)
	if e != nil {
		return e
	}
	if e = copyPinFile(r, dst, hash, size); e == nil {
		p.content[entry] = dst
	}
	return e
}
