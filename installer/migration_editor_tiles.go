package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io/fs"
	"maps"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
)

var editorDeclTokens = regexp.MustCompile(`(?s)/\*.*?\*/|//[^\r\n]*|"(?:\\.|[^"\\])*"|[{}=;]|[^\s{}=;"]+`)
var editorNativeID = regexp.MustCompile(`^[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*$`)

// Read direct edit scalars only. The original declaration remains the tile's native template.
func legacyTileFields(raw []byte) map[string]string {
	var t []string
	for _, token := range editorDeclTokens.FindAllString(string(raw), -1) {
		if !strings.HasPrefix(token, "//") && !strings.HasPrefix(token, "/*") {
			t = append(t, token)
		}
	}
	fields := map[string]string{}
	depth, edit := 0, false
	for i, token := range t {
		switch token {
		case "{":
			if depth == 1 {
				edit = i >= 2 && t[i-1] == "=" && t[i-2] == "edit"
			}
			depth++
		case "}":
			depth--
			if depth == 1 {
				edit = false
			}
		default:
			if !edit || depth != 2 || i+3 >= len(t) || t[i+1] != "=" || t[i+3] != ";" {
				continue
			}
			v := t[i+2]
			if len(v) > 2 && v[0] == '"' && v[len(v)-1] == '"' {
				fields[token] = v[1 : len(v)-1]
			}
		}
	}
	return fields
}

func campaignTabOwner(salt string) bool {
	for _, id := range []string{"campaign-interactables", "campaign-interactables-2", "campaign-interactables-doors",
		"campaign-interactables-panels", "campaign-interactables-progression", "campaign-interactables-weapons"} {
		if salt == earlierSalt(id) {
			return true
		}
	}
	return false
}

func mergeImportedTilesJSON(existingRaw, incomingRaw []byte) ([]byte, error) {
	var existing, incoming map[string]any
	if err := json.Unmarshal(bytes.TrimPrefix(existingRaw, []byte{0xef, 0xbb, 0xbf}), &existing); err != nil || existing == nil {
		return nil, fmt.Errorf("unreadable existing editor/imported-tiles.json")
	}
	if err := json.Unmarshal(bytes.TrimPrefix(incomingRaw, []byte{0xef, 0xbb, 0xbf}), &incoming); err != nil || incoming == nil {
		return nil, fmt.Errorf("unreadable incoming editor/imported-tiles.json")
	}
	merged := maps.Clone(existing)
	mergeSection := func(section string) {
		incMap, ok := incoming[section].(map[string]any)
		if !ok || len(incMap) == 0 {
			return
		}
		dstMap, ok := merged[section].(map[string]any)
		if !ok || dstMap == nil {
			dstMap = map[string]any{}
		} else {
			dstMap = maps.Clone(dstMap)
		}
		for _, k := range slices.Sorted(maps.Keys(incMap)) {
			if _, exists := dstMap[k]; exists {
				ui.Warn("Kept existing %s entry %q in editor/imported-tiles.json.", section, k)
				continue
			}
			dstMap[k] = incMap[k]
		}
		merged[section] = dstMap
	}
	mergeSection("tiles")
	mergeSection("tabs")
	data, err := json.MarshalIndent(merged, "", "  ")
	if err != nil {
		return nil, err
	}
	return append(data, '\n'), nil
}

func editorTiles(dir string, put func(string, []byte) error, remove func(string) error) error {
	if err := editorNativeDecls(dir, put, remove); err != nil {
		return err
	}
	var doc struct {
		Build modSourceIdentity `json:"snapmap-plus"`
	}
	raw, err := os.ReadFile(filepath.Join(dir, "mod.json"))
	if err != nil {
		return err
	}
	if err = json.Unmarshal(bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf}), &doc); err != nil {
		return err
	}
	shared := campaignTabOwner(doc.Build.Salt)
	tiles := map[string]map[string]string{}
	root := filepath.Join(dir, "decls", "snapeditorentitydef")
	out := map[string]any{"tiles": tiles}
	err = walkLibrary(root, func(path string, entry fs.DirEntry, _ error) error {
		if entry.IsDir() || !strings.EqualFold(filepath.Ext(path), ".decl") {
			return nil
		}
		rel, err := filepath.Rel(root, path)
		if err != nil {
			ui.Warn("Skipped editor tile %s: %v.", path, err)
			return nil
		}
		name := filepath.ToSlash(strings.TrimSuffix(rel, filepath.Ext(rel)))
		raw, err := os.ReadFile(path)
		if err != nil {
			ui.Warn("Skipped unreadable editor tile %s: %v.", path, err)
			return nil
		}
		fields := legacyTileFields(raw)
		entity := fields["entityDef"]
		if !strings.HasPrefix(entity, "entities/") || !editorNativeID.MatchString(entity) ||
			!editorNativeID.MatchString(name) || strings.Contains(name, "..") {
			return nil
		}
		template := "editor/templates/" + name + ".decl"
		templatePath := filepath.Join(dir, filepath.FromSlash(template))
		if !plainPath(templatePath) {
			ui.Warn("Skipped editor tile %s: linked template path %s.", path, templatePath)
			return nil
		}
		if existing, rerr := os.ReadFile(templatePath); rerr == nil && !bytes.Equal(existing, raw) {
			ui.Warn("Template %s already exists with different content; keeping existing template and skipping %s.", templatePath, path)
			return nil
		}
		if err = put(templatePath, raw); err != nil {
			ui.Warn("Skipped colliding editor template %s: %v.", path, err)
			return nil
		}
		tile := map[string]string{"entity": entity, "template": template}
		for native, key := range map[string]string{"displayNameTag": "title", "displayDescriptionTag": "description"} {
			if tag, ok := strings.CutPrefix(fields[native], "#str_"); ok && editorNativeID.MatchString(tag) {
				tile[key] = tag
			}
		}
		if icon := fields["previewImage"]; editorNativeID.MatchString(icon) {
			tile["icon"] = icon
		}
		if shared && fields["categoryNameTag"] == "#str_ci_tab" {
			const id = "shared/campaign-interactables"
			tile["tab"] = id
			out["tabs"] = map[string]any{id: map[string]string{"title": "ci_tab"}}
		}
		tiles[name] = tile
		return remove(path)
	})
	if err != nil || len(tiles) == 0 {
		return err
	}
	data, err := json.MarshalIndent(out, "", "  ")
	if err != nil {
		return err
	}
	data = append(data, '\n')
	importedPath := filepath.Join(dir, "editor", "imported-tiles.json")
	if existingRaw, rerr := os.ReadFile(importedPath); rerr == nil {
		merged, merr := mergeImportedTilesJSON(existingRaw, data)
		if merr != nil {
			ui.Warn("Could not merge into existing %s: %v; keeping existing file.", importedPath, merr)
			return nil
		}
		data = merged
	}
	return put(importedPath, data)
}

func editorNativeDecls(dir string, put func(string, []byte) error, remove func(string) error) error {
	native := filepath.Join(dir, "native")
	decls := filepath.Join(native, "generated", "decls")
	if !plainPath(decls) {
		ui.Warn("Skipped linked native editor source %s.", decls)
		return nil
	}
	kinds, err := os.ReadDir(decls)
	if os.IsNotExist(err) {
		return nil
	}
	if err != nil {
		ui.Warn("Could not read native editor decls %s: %v.", decls, err)
		return nil
	}
	for _, kind := range kinds {
		name := strings.ToLower(kind.Name())
		if !kind.IsDir() || !(strings.HasPrefix(name, "snapeditor") || strings.HasPrefix(name, "snappropertyinspector") || strings.HasPrefix(name, "snappalette")) {
			continue
		}
		err := walkLibrary(filepath.Join(decls, kind.Name()), func(path string, e fs.DirEntry, _ error) error {
			if e.IsDir() {
				if strings.EqualFold(e.Name(), "mods") {
					return filepath.SkipDir
				}
				return nil
			}
			if !strings.EqualFold(filepath.Ext(path), ".decl") {
				return nil
			}
			rel, err := filepath.Rel(native, path)
			if err != nil {
				ui.Warn("Skipped native editor decl %s: %v.", path, err)
				return nil
			}
			raw, err := os.ReadFile(path)
			if err != nil {
				ui.Warn("Skipped unreadable native editor decl %s: %v.", path, err)
				return nil
			}
			dst := filepath.Join(dir, "editor", "native", rel)
			if !plainPath(dst) {
				ui.Warn("Skipped linked native editor destination %s.", dst)
				return nil
			}
			if existing, rerr := os.ReadFile(dst); rerr == nil && !bytes.Equal(existing, raw) {
				ui.Warn("Native editor decl %s already exists with different content; keeping existing file and skipping %s.", dst, path)
				return nil
			}
			if err = put(dst, raw); err != nil {
				ui.Warn("Skipped colliding native editor decl %s: %v.", path, err)
				return nil
			}
			return remove(path)
		})
		if err != nil {
			return err
		}
	}
	return nil
}

// This folder is private installer staging. The journal handles all writes to the player folder.
func stageEditorTiles(dir string) error {
	importedTiles := filepath.Join(dir, "editor", "imported-tiles.json")
	return editorTiles(dir, func(path string, body []byte) error {
		if !plainPath(path) {
			return fmt.Errorf("linked editor file %s", path)
		}
		current, err := os.ReadFile(path)
		if err == nil {
			if bytes.Equal(current, body) {
				return nil
			}
			if !samePath(path, importedTiles) {
				return fmt.Errorf("different editor content at %s", path)
			}
		} else if !os.IsNotExist(err) {
			return err
		}
		if err = os.MkdirAll(filepath.Dir(path), 0755); err != nil {
			return err
		}
		return os.WriteFile(path, body, 0644)
	}, os.Remove)
}
