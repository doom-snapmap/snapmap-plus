package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"maps"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"unicode/utf8"
)

// Compare file names and legacy bucket names without the machine's locale.
func catalogOrder(a, b string) int {
	if d := strings.Compare(strings.ToLower(a), strings.ToLower(b)); d != 0 {
		return d
	}
	return strings.Compare(a, b)
}

func catalogKey(key string) string {
	key = strings.ToLower(key)
	if len(key) > 5 {
		key = strings.TrimPrefix(key, "#str_")
	}
	return key
}

// Earlier inputs win even when a later file uses another case or #str_.
func mergeWords(dst, src map[string]string) {
	seen := make(map[string]bool, len(dst))
	for k := range dst {
		seen[catalogKey(k)] = true
	}
	for _, key := range slices.Sorted(maps.Keys(src)) {
		id := catalogKey(key)
		if !seen[id] {
			dst[key] = src[key]
			seen[id] = true
		}
	}
}

// A published unit can mix direct labels with old tables. No bucket name
// becomes a path. Preserve the direct value, then en, then other names.
func catalogWords(table map[string]any) map[string]string {
	words := map[string]string{}
	var buckets []string
	for _, k := range slices.Sorted(maps.Keys(table)) {
		switch v := table[k].(type) {
		case string:
			words[k] = v
		case map[string]any:
			buckets = append(buckets, k)
		}
	}
	slices.SortFunc(buckets, func(a, b string) int {
		if strings.EqualFold(a, "en") != strings.EqualFold(b, "en") {
			if strings.EqualFold(a, "en") {
				return -1
			}
			return 1
		}
		return catalogOrder(a, b)
	})
	for _, bucket := range buckets {
		rows := map[string]string{}
		for key, val := range table[bucket].(map[string]any) {
			if text, ok := val.(string); ok {
				rows[key] = text
			}
		}
		mergeWords(words, rows)
	}
	return words
}

func catalogFiles(entries []os.DirEntry) []string {
	var names []string
	for _, e := range entries {
		if !e.IsDir() && strings.EqualFold(filepath.Ext(e.Name()), ".json") {
			names = append(names, e.Name())
		}
	}
	slices.SortFunc(names, func(a, b string) int {
		if strings.EqualFold(a, "en.json") != strings.EqualFold(b, "en.json") {
			if strings.EqualFold(a, "en.json") {
				return -1
			}
			return 1
		}
		return catalogOrder(a, b)
	})
	return names
}

// A converted mod and loose overrides can both contribute to the same staged author file.
func (p *migrationPlan) plannedAuthorFile(path string) (string, error) {
	if !plainPath(path) {
		return "", fmt.Errorf("linked author file %s", path)
	}
	if i, ok := p.destinations[strings.ToLower(path)]; ok {
		if p.Changes[i].After == "" || p.Changes[i].Move != "" {
			return "", fmt.Errorf("author file is being moved or removed: %s", path)
		}
		return filepath.Join(p.work, fmt.Sprintf("new-%d", i)), nil
	}
	return path, nil
}

func (p *migrationPlan) updateAuthorFile(path, source string, body []byte) error {
	if samePath(source, path) {
		return p.putBytes(path, body, "Mods", true)
	}
	if err := writeAtomicFile(source, body); err != nil {
		return err
	}
	hash, err := fileSHA256(source)
	if err == nil {
		p.Changes[p.destinations[strings.ToLower(path)]].After = hash
	}
	return err
}

func editorJSON(raw []byte) ([]byte, error) {
	body := bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf})
	if !utf8.Valid(body) || !json.Valid(body) || !configSurrogatesValid(body) {
		return nil, fmt.Errorf("invalid UTF-8 JSON")
	}
	d := json.NewDecoder(bytes.NewReader(body))
	d.UseNumber()
	return body, checkConfigValue(d, 0)
}

func editorWords(raw []byte) (map[string]string, error) {
	return readEditorWords(raw, true)
}

func readEditorWords(raw []byte, report bool) (map[string]string, error) {
	body, err := editorJSON(raw)
	if err != nil {
		return nil, err
	}
	var words map[string]json.RawMessage
	if json.Unmarshal(body, &words) != nil || words == nil {
		return nil, fmt.Errorf("expected an object of names and text")
	}
	result := make(map[string]string, len(words))
	for _, key := range slices.Sorted(maps.Keys(words)) {
		value := bytes.TrimSpace(words[key])
		var text string
		if len(value) == 0 || value[0] != '"' || json.Unmarshal(value, &text) != nil {
			if report {
				ui.Warn("Skipped non-string catalog entry %q.", key)
			}
			continue
		}
		result[key] = text
	}
	return result, nil
}

func (p *migrationPlan) editorCatalogs(dir string) error {
	path := filepath.Join(dir, "mod.json")
	source, err := p.plannedAuthorFile(path)
	if err != nil {
		return err
	}
	raw, err := os.ReadFile(source)
	if err != nil {
		return err
	}
	body := bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf})
	fields, err := configMembers(body)
	if err != nil {
		return err
	}
	for i, field := range fields {
		if field.name != "strings" {
			continue
		}
		stringsRaw := body[field.value:field.end]
		if _, err = editorJSON(stringsRaw); err != nil {
			return err
		}
		var table map[string]any
		if json.Unmarshal(stringsRaw, &table) != nil || table == nil {
			return fmt.Errorf("expected an object in mod.json strings")
		}
		editor := filepath.Join(dir, "editor")
		// A current author can keep a flat table inline without editor/.
		if samePath(path, source) && !earlierPathExists(editor) {
			flat := true
			for _, v := range table {
				if _, ok := v.(string); !ok {
					flat = false
					break
				}
			}
			if flat {
				return nil
			}
		}
		target := filepath.Join(editor, "strings.json")
		current, err := p.plannedAuthorFile(target)
		if err != nil {
			return err
		}
		words := map[string]string{}
		legacy := filepath.Join(editor, "strings")
		if !plainPath(legacy) {
			return fmt.Errorf("linked strings folder %s", legacy)
		}
		entries, err := os.ReadDir(legacy)
		if err != nil && !errors.Is(err, fs.ErrNotExist) {
			return err
		}
		// Existing files win. Leave legacy files alone so older installations
		// and user edits remain intact.
		for _, name := range append([]string{""}, catalogFiles(entries)...) {
			file := current
			if name != "" {
				file, err = p.plannedAuthorFile(filepath.Join(legacy, name))
				if err != nil {
					return err
				}
			}
			old, err := os.ReadFile(file)
			if errors.Is(err, fs.ErrNotExist) {
				continue
			}
			if err != nil {
				return err
			}
			existing, err := editorWords(old)
			if err != nil {
				return fmt.Errorf("%s: %w", file, err)
			}
			mergeWords(words, existing)
		}
		mergeWords(words, catalogWords(table))
		pretty, err := json.MarshalIndent(words, "", "  ")
		if err != nil {
			return err
		}
		start, end := field.start, field.end
		if i == 0 && len(fields) > 1 {
			end += bytes.IndexByte(body[end:fields[1].value], ',') + 1
		}
		prefix := len(raw) - len(body)
		next := append(slices.Clone(raw[:prefix+start]), body[end:]...)
		if err = p.updateAuthorFile(target, current, append(pretty, '\n')); err != nil {
			return err
		}
		return p.updateAuthorFile(path, source, next)
	}
	return nil
}
