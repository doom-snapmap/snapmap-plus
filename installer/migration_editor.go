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
	"regexp"
	"slices"
	"strings"
	"unicode/utf8"
)

var editorLocale = regexp.MustCompile(`^[a-z]{2,3}(-([A-Z]{2}|[0-9]{3}|[A-Z][a-z]{3}))*$`)
var editorLanguageCodes = map[string]string{
	"english": "en", "french": "fr", "german": "de", "italian": "it", "spanish": "es", "latin_spanish": "es-419",
	"portuguese": "pt", "polish": "pl", "russian": "ru", "japanese": "ja", "chinese": "zh-Hant",
}

func normalizeEditorLocale(raw string) (string, bool) {
	s := strings.TrimSpace(raw)
	if s == "" {
		return "", false
	}
	if normal, ok := editorLanguageCodes[strings.ToLower(s)]; ok {
		return normal, true
	}
	s = strings.ReplaceAll(s, "_", "-")
	parts := strings.Split(s, "-")
	parts[0] = strings.ToLower(parts[0])
	for i := 1; i < len(parts); i++ {
		seg := parts[i]
		switch len(seg) {
		case 2:
			parts[i] = strings.ToUpper(seg)
		case 4:
			parts[i] = strings.ToUpper(seg[:1]) + strings.ToLower(seg[1:])
		}
	}
	code := strings.Join(parts, "-")
	if !editorLocale.MatchString(code) || !filepath.IsLocal(code+".json") {
		return "", false
	}
	return code, true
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
		return nil, fmt.Errorf("expected an object of translated strings")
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
		var catalogs map[string]json.RawMessage
		if json.Unmarshal(stringsRaw, &catalogs) != nil || catalogs == nil {
			return fmt.Errorf("expected language catalogs in mod.json strings")
		}
		locales := make([]string, 0, len(catalogs))
		for lang := range catalogs {
			locales = append(locales, lang)
		}
		slices.Sort(locales)
		mergedByCode := map[string]map[string]string{}
		for _, lang := range locales {
			words, err := editorWords(catalogs[lang])
			if err != nil {
				return fmt.Errorf("mod.json strings.%s: %w", lang, err)
			}
			code, ok := normalizeEditorLocale(lang)
			if !ok {
				return fmt.Errorf("cannot identify editor language %q in mod.json", lang)
			}
			if mergedByCode[code] == nil {
				mergedByCode[code] = map[string]string{}
			}
			for _, key := range slices.Sorted(maps.Keys(words)) {
				val := words[key]
				if prev, exists := mergedByCode[code][key]; exists && prev != val {
					ui.Warn("Duplicate language %q in mod.json strings disagrees on %q; keeping earlier value.", code, key)
					continue
				}
				mergedByCode[code][key] = val
			}
		}
		// Validate and prepare every catalog write before mutating any staged file.
		type stagedCatalog struct {
			target, current string
			body            []byte
		}
		var pending []stagedCatalog
		for _, code := range slices.Sorted(maps.Keys(mergedByCode)) {
			words := mergedByCode[code]
			target := filepath.Join(dir, "editor", "strings", code+".json")
			current, err := p.plannedAuthorFile(target)
			if err != nil {
				return err
			}
			old, err := os.ReadFile(current)
			if err == nil {
				existing, err := editorWords(old)
				if err != nil {
					return fmt.Errorf("%s: %w", target, err)
				}
				added := false
				for _, key := range slices.Sorted(maps.Keys(words)) {
					value := words[key]
					previous, ok := existing[key]
					if ok && previous != value {
						ui.Warn("Kept existing translation for %q in %s (differs from mod.json).", key, target)
						continue
					}
					added = added || !ok
					existing[key] = value
				}
				if !added {
					continue
				}
				words = existing
			} else if !errors.Is(err, fs.ErrNotExist) {
				return err
			}
			pretty, err := json.MarshalIndent(words, "", "  ")
			if err != nil {
				return err
			}
			pending = append(pending, stagedCatalog{target: target, current: current, body: append(pretty, '\n')})
		}
		start, end := field.start, field.end
		if i == 0 && len(fields) > 1 {
			end += bytes.IndexByte(body[end:fields[1].value], ',') + 1
		}
		prefix := len(raw) - len(body)
		next := append(slices.Clone(raw[:prefix+start]), body[end:]...)
		for _, cat := range pending {
			if err = p.updateAuthorFile(cat.target, cat.current, cat.body); err != nil {
				return err
			}
		}
		return p.updateAuthorFile(path, source, next)
	}
	return nil
}
