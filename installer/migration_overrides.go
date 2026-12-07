package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io/fs"
	"maps"
	"os"
	"path/filepath"
	"slices"
	"strings"
)

func looseGameRequest(rel string) bool {
	rel = strings.ToLower(filepath.ToSlash(rel))
	if strings.HasPrefix(rel, "generated/decls/") && strings.HasSuffix(rel, ".decl") && strings.Count(rel, "/") >= 3 {
		return true
	}
	if strings.HasPrefix(rel, "shader_includes/") && strings.HasSuffix(rel, ".inc") {
		return true
	}
	if strings.HasPrefix(rel, "sound/soundbanks/pc/") && strings.HasSuffix(rel, ".bnk") {
		return true
	}
	for _, a := range earlierAssetTypes {
		if strings.HasPrefix(rel, a.root) && strings.HasSuffix(rel, a.extension) {
			return true
		}
	}
	return false
}

// Beta 4 treated generated as a package. Later transitional layouts also used assets/.
func loosePackageRequest(rel string) string {
	lower := strings.ToLower(rel)
	if inner, ok := strings.CutPrefix(lower, "assets/"); ok && looseGameRequest(inner) && !strings.HasPrefix(inner, "shader_includes/") {
		return inner
	}
	for _, layout := range []struct{ old, current string }{
		{"generated/images/", "generated/image/"},
		{"generated/shaders/generated/spirv/", "generated/spirv/"},
		{"generated/shaders/generated/renderprogs/", "generated/renderprogs/"},
	} {
		if rest, ok := strings.CutPrefix(lower, layout.old); ok && looseGameRequest(layout.current+rest) {
			return layout.current + rest
		}
	}
	return ""
}

func loosePolicyRowValid(bank, line string) bool {
	v := strings.Split(line, "\t")
	if len(v) != 3 {
		return false
	}
	if bank == "resources" {
		provider := v[2]
		if provider == "" {
			provider = v[1]
		}
		return (earlierResource{v[0], v[1], provider, v[2] == ""}).valid()
	}
	return v[0] == "cvar" && (v[1] == "g_useResourceBlackList" || v[1] == "g_useImageBlackList") && v[2] == "0"
}

func filterLoosePolicy(name string, data []byte) []byte {
	bank := strings.ToLower(filepath.Base(filepath.Dir(name)))
	var lines []string
	for _, line := range strings.Split(string(data), "\n") {
		trimmed := strings.TrimSuffix(line, "\r")
		if trimmed == "" || strings.HasPrefix(trimmed, "#") {
			continue
		}
		if loosePolicyRowValid(bank, trimmed) {
			lines = append(lines, trimmed)
		}
	}
	return []byte(strings.Join(lines, "\n") + "\n")
}

// Only typed manifests and requirements at the historical package root establish policy.
func loosePolicy(root, name string) (bool, error) {
	rel, err := filepath.Rel(root, name)
	if err != nil {
		return false, err
	}
	parts := strings.Split(filepath.ToSlash(rel), "/")
	if len(parts) != 3 || !strings.EqualFold(parts[0], "generated") {
		return false, nil
	}
	bank := strings.ToLower(parts[1])
	ext := strings.ToLower(filepath.Ext(parts[2]))
	if !(bank == "resources" && ext == ".manifest" || bank == "requirements" && ext == ".requirements") {
		return false, nil
	}
	data, err := os.ReadFile(name)
	if err != nil {
		return false, err
	}
	seen, bad := false, false
	for _, line := range strings.Split(string(data), "\n") {
		line = strings.TrimSuffix(line, "\r")
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		if loosePolicyRowValid(bank, line) {
			seen = true
		} else {
			bad = true
		}
	}
	if seen && bad {
		ui.Warn("Dropped unrecognized rows in earlier policy %s.", name)
	}
	return seen, nil
}

func (p *migrationPlan) pickOverridesTarget() (string, string, bool, error) {
	modsDir := filepath.Join(p.data, "mods")
	warned := false
	for i := 1; i <= 1000; i++ {
		name := "my-overrides"
		if i > 1 {
			name = fmt.Sprintf("my-overrides-%d", i)
		}
		cand := filepath.Join(modsDir, name)
		if !plainPath(cand) {
			if !warned {
				ui.Warn("Folder %s is linked; selecting another folder for loose overrides.", cand)
				warned = true
			}
			continue
		}
		descriptor := filepath.Join(cand, "mod.json")
		source, err := p.plannedAuthorFile(descriptor)
		if err == nil && isRegular(source) {
			old, rerr := os.ReadFile(source)
			if rerr == nil {
				var original earlierObject
				if json.Unmarshal(bytes.TrimPrefix(old, []byte{0xef, 0xbb, 0xbf}), &original) == nil {
					block := earlierObject{}
					_ = json.Unmarshal(original["snapmap-plus"], &block)
					if pinString(block, "salt") == earlierSalt(name) {
						return name, cand, true, nil
					}
				}
			}
			if !warned {
				ui.Warn("Another mod occupies %s; selecting another folder for loose overrides.", cand)
				warned = true
			}
			continue
		}
		info, statErr := os.Lstat(cand)
		if os.IsNotExist(statErr) {
			return name, cand, false, nil
		}
		if statErr == nil && info.IsDir() {
			if entries, rerr := os.ReadDir(cand); rerr == nil && len(entries) == 0 {
				return name, cand, false, nil
			}
		}
		if !warned {
			ui.Warn("An existing folder occupies %s; selecting another folder for loose overrides.", cand)
			warned = true
		}
	}
	return "", "", false, fmt.Errorf("no free my-overrides folder under %s", modsDir)
}

func (p *migrationPlan) targetConflicts(dst, src string) (bool, error) {
	next, err := migrationFileHash(src)
	if err != nil {
		return false, err
	}
	key := strings.ToLower(filepath.Clean(dst))
	if i, ok := p.destinations[key]; ok {
		return p.Changes[i].After != next, nil
	}
	old, err := migrationFileHash(dst)
	if err != nil {
		return false, err
	}
	return old != "" && old != next, nil
}

func (p *migrationPlan) loose(home string) error {
	return p.looseAt(filepath.Join(home, "overrides"), filepath.Join(home, "strings"))
}

func (p *migrationPlan) looseAt(root, stringsDir string) error {
	start := len(p.Changes)
	var files, policies, candidates, wrapped []string
	var inactive []string
	requests := map[string][]string{}
	err := walkLibrary(root, func(path string, e fs.DirEntry, _ error) error {
		if e.IsDir() {
			if path != root {
				for _, name := range []string{"package.json", "mod.json", "bundle.json"} {
					if isRegular(filepath.Join(path, name)) {
						return filepath.SkipDir
					}
				}
			}
			return nil
		}
		rel, err := filepath.Rel(root, path)
		if err != nil {
			ui.Warn("Skipped loose override %s: %v.", path, err)
			return nil
		}
		rel = filepath.ToSlash(rel)
		if looseGameRequest(rel) && !strings.HasPrefix(strings.ToLower(rel), "shader_includes/") {
			requests[path] = []string{rel}
			files = append(files, path)
		} else if request := loosePackageRequest(rel); request != "" {
			requests[path] = []string{request}
			wrapped = append(wrapped, path)
		} else if policy, err := loosePolicy(root, path); err != nil {
			ui.Warn("Skipped unreadable policy %s: %v.", path, err)
		} else if policy {
			policies = append(policies, path)
		} else if pinRelative(rel) {
			candidates = append(candidates, rel)
		}
		return nil
	})
	if err != nil {
		return err
	}
	if len(candidates) > 0 {
		exact, err := earlierLooseCatalog(p.pins.doom, candidates)
		if err != nil {
			ui.Warn("Could not inspect loose override catalog: %v; skipping catalog-only loose files.", err)
		} else {
			for _, rel := range candidates {
				if names := exact[rel]; len(names) > 0 {
					file := filepath.Join(root, filepath.FromSlash(rel))
					requests[file] = names
					files = append(files, file)
				}
			}
		}
	}
	// A direct file shadow had priority over its packaged copy.
	direct := map[string]bool{}
	for _, file := range files {
		for _, request := range requests[file] {
			direct[strings.ToLower(request)] = true
		}
	}
	for _, file := range wrapped {
		if direct[strings.ToLower(requests[file][0])] {
			inactive = append(inactive, file)
		} else {
			files = append(files, file)
		}
	}
	langPairs := map[string]map[string]string{}
	var stringFiles []string
	if stringsDir != "" && plainPath(stringsDir) {
		addStrings := func(code, path string, words map[string]string) {
			if len(words) == 0 {
				return
			}
			if langPairs[code] == nil {
				langPairs[code] = map[string]string{}
			}
			for _, id := range slices.Sorted(maps.Keys(words)) {
				val := words[id]
				if current, ok := langPairs[code][id]; ok && current != val {
					ui.Warn("String %q in %s differs from higher-priority catalog; keeping higher-priority value.", id, path)
					continue
				}
				langPairs[code][id] = val
			}
			stringFiles = append(stringFiles, path)
		}
		// Read locale files (e.g. en.json) before strids.json so en.json takes precedence.
		if entries, err := os.ReadDir(stringsDir); err == nil {
			for _, e := range entries {
				if e.IsDir() || !strings.EqualFold(filepath.Ext(e.Name()), ".json") || strings.EqualFold(e.Name(), "strids.json") {
					continue
				}
				stem := strings.TrimSuffix(e.Name(), filepath.Ext(e.Name()))
				code, ok := normalizeEditorLocale(stem)
				if !ok {
					continue
				}
				path := filepath.Join(stringsDir, e.Name())
				if !plainPath(path) || !isRegular(path) {
					continue
				}
				raw, err := os.ReadFile(path)
				if err != nil {
					ui.Warn("Skipped unreadable string file %s: %v.", path, err)
					continue
				}
				words, err := editorWords(raw)
				if err != nil {
					ui.Warn("Skipped invalid string file %s: %v.", path, err)
					continue
				}
				if len(words) == 0 {
					continue
				}
				addStrings(code, path, words)
			}
		} else if !os.IsNotExist(err) {
			ui.Warn("Could not read strings folder %s: %v.", stringsDir, err)
		}
		stridsFile := filepath.Join(stringsDir, "strids.json")
		if plainPath(stridsFile) && isRegular(stridsFile) {
			raw, err := os.ReadFile(stridsFile)
			if err != nil {
				ui.Warn("Skipped unreadable string file %s: %v.", stridsFile, err)
			} else if words, werr := editorWords(raw); werr != nil {
				ui.Warn("Skipped invalid string file %s: %v.", stridsFile, werr)
			} else if len(words) > 0 {
				addStrings("en", stridsFile, words)
			}
		}
	}
	if len(files) == 0 && len(policies) == 0 && len(langPairs) == 0 {
		return nil
	}
	overrideID, target, _, err := p.pickOverridesTarget()
	if err != nil {
		return err
	}
	temp, err := os.MkdirTemp(p.work, "overrides-*")
	if err != nil {
		return err
	}
	defer os.RemoveAll(temp)

	stageInput := func(inputDir string, activeFiles, activePolicies []string) ([]string, map[string][]string, error) {
		if err := os.MkdirAll(filepath.Join(inputDir, "assets"), 0755); err != nil {
			return nil, nil, err
		}
		desc := map[string]any{"id": overrideID, "name": "My overrides"}
		if len(langPairs) > 0 {
			desc["strings"] = langPairs
		}
		encoded, err := json.Marshal(desc)
		if err != nil {
			return nil, nil, err
		}
		marker := "mod.json"
		if len(activePolicies) > 0 {
			marker = "package.json"
		}
		if err := os.WriteFile(filepath.Join(inputDir, marker), encoded, 0600); err != nil {
			return nil, nil, err
		}
		var staged []string
		authorToSource := map[string][]string{}
		for _, file := range activeFiles {
			okFile := true
			for _, request := range requests[file] {
				if _, aerr := earlierAuthorPath(overrideID, request); aerr != nil {
					ui.Warn("Skipped untranslatable loose override %s: %v.", file, aerr)
					okFile = false
					break
				}
			}
			if !okFile {
				continue
			}
			collided := false
			for _, request := range requests[file] {
				dst := filepath.Join(inputDir, "assets", filepath.FromSlash(request))
				if earlierPathExists(dst) && !identicalFiles(file, dst) {
					ui.Warn("Duplicate loose override for %s at %s; keeping higher-priority file and leaving duplicate untouched.", request, file)
					collided = true
					break
				}
			}
			if collided {
				continue
			}
			copied := true
			for _, request := range requests[file] {
				dst := filepath.Join(inputDir, "assets", filepath.FromSlash(request))
				if earlierPathExists(dst) {
					continue
				}
				if err := os.MkdirAll(filepath.Dir(dst), 0755); err != nil {
					ui.Warn("Skipped loose override %s: %v.", file, err)
					copied = false
					break
				}
				if err := copyFile(file, dst); err != nil {
					ui.Warn("Skipped loose override %s: %v.", file, err)
					copied = false
					break
				}
			}
			if !copied {
				continue
			}
			staged = append(staged, file)
			for _, request := range requests[file] {
				if author, aerr := earlierAuthorPath(overrideID, request); aerr == nil {
					low := strings.ToLower(author)
					authorToSource[low] = append(authorToSource[low], file)
					if rest, ok := strings.CutPrefix(low, "decls/snapeditorentitydef/"); ok {
						authorToSource["editor/templates/"+rest] = append(authorToSource["editor/templates/"+rest], file)
					} else if rest, ok := strings.CutPrefix(low, "native/"); ok {
						authorToSource["editor/native/"+rest] = append(authorToSource["editor/native/"+rest], file)
					}
				}
			}
		}
		for _, file := range activePolicies {
			rel, _ := filepath.Rel(filepath.Join(root, "generated"), file)
			dst := filepath.Join(inputDir, rel)
			raw, rerr := os.ReadFile(file)
			if rerr != nil {
				ui.Warn("Skipped unreadable policy %s: %v.", file, rerr)
				continue
			}
			if err := os.MkdirAll(filepath.Dir(dst), 0755); err != nil {
				return nil, nil, err
			}
			if err := os.WriteFile(dst, filterLoosePolicy(file, raw), 0600); err != nil {
				return nil, nil, err
			}
		}
		return staged, authorToSource, nil
	}

	input := filepath.Join(temp, "source")
	stagedFiles, authorToSource, err := stageInput(input, files, policies)
	if err != nil {
		return err
	}
	if len(stagedFiles) == 0 && len(policies) == 0 && len(langPairs) == 0 {
		return nil
	}
	converted := filepath.Join(temp, "converted")
	if _, err = p.translateLocalAuthor(input, converted, target, nil, nil, nil); err != nil {
		// Isolate individual failing loose files so all valid loose files and strings still migrate.
		var goodFiles []string
		for idx, file := range stagedFiles {
			probeIn := filepath.Join(temp, fmt.Sprintf("probe-in-%d", idx))
			probeOut := filepath.Join(temp, fmt.Sprintf("probe-out-%d", idx))
			if err := os.MkdirAll(filepath.Join(probeIn, "assets"), 0755); err != nil {
				continue
			}
			probeDesc, _ := json.Marshal(map[string]any{"id": overrideID, "name": "My overrides"})
			_ = os.WriteFile(filepath.Join(probeIn, "mod.json"), probeDesc, 0600)
			for _, request := range requests[file] {
				dst := filepath.Join(probeIn, "assets", filepath.FromSlash(request))
				_ = os.MkdirAll(filepath.Dir(dst), 0755)
				_ = copyFile(file, dst)
			}
			if _, perr := p.translateLocalAuthor(probeIn, probeOut, target, nil, nil, nil); perr != nil {
				ui.Warn("Skipped loose override %s (%v); leaving it untouched.", file, perr)
				continue
			}
			goodFiles = append(goodFiles, file)
		}
		var goodPolicies []string
		for idx, file := range policies {
			probeIn := filepath.Join(temp, fmt.Sprintf("probe-pol-in-%d", idx))
			probeOut := filepath.Join(temp, fmt.Sprintf("probe-pol-out-%d", idx))
			if err := os.MkdirAll(filepath.Join(probeIn, "assets"), 0755); err != nil {
				continue
			}
			probeDesc, _ := json.Marshal(map[string]any{"id": overrideID, "name": "My overrides"})
			_ = os.WriteFile(filepath.Join(probeIn, "package.json"), probeDesc, 0600)
			rel, _ := filepath.Rel(filepath.Join(root, "generated"), file)
			dst := filepath.Join(probeIn, rel)
			if raw, rerr := os.ReadFile(file); rerr == nil {
				_ = os.MkdirAll(filepath.Dir(dst), 0755)
				_ = os.WriteFile(dst, filterLoosePolicy(file, raw), 0600)
				if _, perr := p.translateLocalAuthor(probeIn, probeOut, target, nil, nil, nil); perr != nil {
					ui.Warn("Skipped loose policy %s (%v); leaving it untouched.", file, perr)
					continue
				}
				goodPolicies = append(goodPolicies, file)
			}
		}
		if len(goodFiles) == 0 && len(goodPolicies) == 0 && len(langPairs) == 0 {
			ui.Warn("No loose overrides could be translated from %s: %v.", root, err)
			return nil
		}
		input = filepath.Join(temp, "source-filtered")
		converted = filepath.Join(temp, "converted-filtered")
		stagedFiles, authorToSource, err = stageInput(input, goodFiles, goodPolicies)
		if err != nil {
			return err
		}
		policies = goodPolicies
		if _, err = p.translateLocalAuthor(input, converted, target, nil, nil, nil); err != nil {
			return err
		}
	}
	if err = stageEditorTiles(converted); err != nil {
		ui.Warn("Could not stage editor tiles for %s: %v.", target, err)
	}
	for _, file := range append(inactive, policies...) {
		rel, _ := filepath.Rel(root, file)
		dst := filepath.Join(converted, rel)
		if err = os.MkdirAll(filepath.Dir(dst), 0755); err != nil {
			ui.Warn("Could not copy %s: %v.", file, err)
			continue
		}
		if err = copyFile(file, dst); err != nil {
			ui.Warn("Could not copy %s: %v.", file, err)
			continue
		}
		low := strings.ToLower(filepath.ToSlash(rel))
		authorToSource[low] = append(authorToSource[low], file)
	}
	descriptor := filepath.Join(target, "mod.json")
	source, err := p.plannedAuthorFile(descriptor)
	if err != nil {
		return err
	}
	mergedExisting := isRegular(source)
	if mergedExisting {
		old, err := os.ReadFile(source)
		if err != nil {
			return err
		}
		var original earlierObject
		if json.Unmarshal(bytes.TrimPrefix(old, []byte{0xef, 0xbb, 0xbf}), &original) != nil {
			return fmt.Errorf("could not read %s", descriptor)
		}
		if len(langPairs) > 0 || len(policies) > 0 {
			var normalized earlierObject
			raw, err := os.ReadFile(filepath.Join(converted, "mod.json"))
			if err != nil {
				return err
			}
			if err = json.Unmarshal(raw, &normalized); err != nil {
				return err
			}
			newRaw := old
			if normalized["requirements"] != nil {
				var a, b map[string]any
				a = map[string]any{}
				if v := original["requirements"]; v != nil {
					if err = json.Unmarshal(v, &a); err != nil || a == nil {
						ui.Warn("Skipped merging requirements into %s: invalid existing requirements.", descriptor)
						a = nil
					}
				}
				if a != nil && json.Unmarshal(normalized["requirements"], &b) == nil {
					if dst, serr := earlierSection(a, "cvars"); serr == nil {
						src, _ := b["cvars"].(map[string]any)
						for _, key := range slices.Sorted(maps.Keys(src)) {
							if _, exists := dst[key]; exists {
								if err = earlierAddSetting(dst, key, src[key]); err != nil {
									ui.Warn("Kept higher-priority requirement %q in %s.", key, descriptor)
								}
							} else {
								dst[key] = src[key]
							}
						}
						if updated, serr := earlierSetMember(newRaw, "requirements", pinJSON(a)); serr == nil {
							newRaw = updated
						}
					}
				}
			}
			if len(langPairs) > 0 {
				var languages map[string]map[string]string
				if raw := original["strings"]; raw != nil && json.Unmarshal(raw, &languages) != nil {
					ui.Warn("Skipped merging strings into %s: invalid existing strings.", descriptor)
				} else {
					if languages == nil {
						languages = map[string]map[string]string{}
					}
					var additions map[string]map[string]string
					if json.Unmarshal(normalized["strings"], &additions) == nil {
						for _, lang := range slices.Sorted(maps.Keys(additions)) {
							words := additions[lang]
							if languages[lang] == nil {
								languages[lang] = map[string]string{}
							}
							for _, id := range slices.Sorted(maps.Keys(words)) {
								val := words[id]
								if current, ok := languages[lang][id]; ok && current != val {
									ui.Warn("String %q differs from existing %s; keeping higher-priority value.", id, descriptor)
									continue
								}
								languages[lang][id] = val
							}
						}
						val, _ := json.Marshal(languages)
						if updated, serr := earlierSetMember(newRaw, "strings", val); serr == nil {
							newRaw = updated
						}
					}
				}
			}
			if !bytes.Equal(newRaw, old) {
				if err = p.updateAuthorFile(descriptor, source, newRaw); err != nil {
					return err
				}
			}
		}
		if err = os.Remove(filepath.Join(converted, "mod.json")); err != nil {
			return err
		}
	}
	keepSource := map[string]bool{}
	transferred := 0
	var deferredDescriptor string
	if err = filepath.WalkDir(converted, func(path string, e fs.DirEntry, werr error) error {
		if werr != nil {
			return werr
		}
		if !plainPath(path) {
			return fmt.Errorf("linked content at %s", path)
		}
		if e.IsDir() {
			return nil
		}
		rel, err := filepath.Rel(converted, path)
		if err != nil {
			return err
		}
		slashRel := strings.ToLower(filepath.ToSlash(rel))
		if !mergedExisting && slashRel == "mod.json" {
			deferredDescriptor = path
			return nil
		}
		dst := filepath.Join(target, rel)
		if slashRel == "editor/imported-tiles.json" {
			current, cerr := p.plannedAuthorFile(dst)
			if cerr == nil && isRegular(current) {
				existingRaw, r1 := os.ReadFile(current)
				incomingRaw, r2 := os.ReadFile(path)
				if r1 == nil && r2 == nil {
					if merged, merr := mergeImportedTilesJSON(existingRaw, incomingRaw); merr == nil {
						if err := p.updateAuthorFile(dst, current, merged); err != nil {
							return err
						}
						transferred++
						return nil
					}
				}
			}
		}
		conflicts, cerr := p.targetConflicts(dst, path)
		if cerr != nil {
			ui.Warn("Skipped loose override %s: %v.", rel, cerr)
			for _, sf := range authorToSource[slashRel] {
				keepSource[sf] = true
			}
			return nil
		}
		if conflicts {
			ui.Warn("Loose override %s conflicts with higher-priority %s; keeping higher-priority file and leaving source untouched.", rel, dst)
			for _, sf := range authorToSource[slashRel] {
				keepSource[sf] = true
			}
			return nil
		}
		if err := p.put(dst, path, "Mods", false); err != nil {
			ui.Warn("Skipped loose override %s: %v.", rel, err)
			for _, sf := range authorToSource[slashRel] {
				keepSource[sf] = true
			}
			return nil
		}
		transferred++
		return nil
	}); err != nil {
		return err
	}
	if deferredDescriptor != "" && (transferred > 0 || len(langPairs) > 0 || len(policies) > 0) {
		if err = p.put(descriptor, deferredDescriptor, "Mods", false); err != nil {
			return err
		}
	}
	for _, file := range append(append(stagedFiles, policies...), inactive...) {
		if keepSource[file] {
			continue
		}
		if err = p.remove(file, "Mods"); err != nil {
			ui.Warn("Could not remove migrated loose file %s: %v.", file, err)
			continue
		}
		for d := filepath.Dir(file); under(root, d); d = filepath.Dir(d) {
			p.empty(d)
		}
	}
	p.empty(root)
	for _, sf := range stringFiles {
		if err = p.remove(sf, "Mods"); err != nil {
			ui.Warn("Could not remove migrated string file %s: %v.", sf, err)
			continue
		}
		p.empty(filepath.Dir(sf))
	}
	if len(p.Changes) > start {
		p.noteModChanges(target, start)
		p.editorAuthors = append(p.editorAuthors, target)
	}
	return nil
}
