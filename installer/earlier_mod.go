package main

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"hash/fnv"
	"io/fs"
	"maps"
	"os"
	"path"
	"path/filepath"
	"reflect"
	"regexp"
	"slices"
	"sort"
	"strings"
	"unicode/utf8"
)

var earlierID = regexp.MustCompile(`^[A-Za-z0-9][A-Za-z0-9._-]*$`)
var earlierRetiredModKeys = []string{"id", "key", "shadows", "stock", "scope", "player", "extends", "replaces", "legacy", "composes", "schema"}
var earlierBadKey = regexp.MustCompile(`[^a-zA-Z0-9_]`)
var earlierCalls = regexp.MustCompile(`[.:]?[a-zA-Z_][a-zA-Z0-9_]*[ \t\r\n]*\(`)
var earlierAnimationCall = regexp.MustCompile(`(^|[^a-zA-Z0-9_.])on\.anim([ \t\r\n]*\()`)
var earlierGlobals = map[string]string{"fx": "play_effect", "fx_move": "move_effect", "fx_stop": "stop_effect", "fx_hard_stops": "end_effects_at_once", "cvar": "console_variable", "anim_valid": "animation_fits", "anim_force_via": "force_animation_via", "anim_current": "current_animation", "anim_event": "animation_event", "anim_finished": "animation_finished", "anim_force": "force_animation", "anim_state": "animation_state", "nav_ground": "ground_below", "set_pos": "set_position", "event_args": "event_arguments"}
var earlierMethods = map[string]string{"pos": "position", "def": "definition", "event": "run_event", "post": "queue_event"}

func earlierLua(text string) string {
	out := earlierCalls.ReplaceAllStringFunc(text, func(call string) string {
		if call[0] == '.' {
			return call
		}
		prefix := ""
		if call[0] == ':' {
			prefix = ":"
			call = call[1:]
		}
		end := strings.IndexAny(call, " \t\r\n(")
		name := call[:end]
		next := earlierGlobals[name]
		if prefix == ":" && earlierMethods[name] != "" {
			next = earlierMethods[name]
		}
		if next == "" {
			return prefix + call
		}
		return prefix + next + call[end:]
	})
	return earlierAnimationCall.ReplaceAllString(out, "${1}on.animation${2}")
}

func earlierDescriptor(src string) (map[string]any, string, error) {
	for _, name := range []string{"mod.json", "package.json", "bundle.json"} {
		file := filepath.Join(src, name)
		if !plainPath(file) {
			return nil, name, fmt.Errorf("linked file %s", file)
		}
		b, err := os.ReadFile(file)
		if os.IsNotExist(err) {
			continue
		}
		if err != nil {
			return nil, name, err
		}
		if name == "package.json" && len(bytes.TrimSpace(b)) == 0 {
			// Beta 4 used the presence of this file as the package marker.
			for _, dir := range []string{"decls", "resources", "requirements", "images", "shaders", "strings", "hud"} {
				if info, e := os.Lstat(filepath.Join(src, dir)); e == nil && info.IsDir() && plainPath(filepath.Join(src, dir)) {
					return map[string]any{}, name, nil
				}
			}
		}
		var doc map[string]any
		r := json.NewDecoder(bytes.NewReader(bytes.TrimPrefix(b, []byte{0xef, 0xbb, 0xbf})))
		r.UseNumber()
		if err = r.Decode(&doc); err != nil {
			return nil, name, fmt.Errorf("unreadable %s: %w", file, err)
		}
		if doc == nil {
			return nil, name, fmt.Errorf("unreadable %s", file)
		}
		return doc, name, nil
	}
	return nil, "", nil
}

var earlierIDBadChars = regexp.MustCompile(`[^A-Za-z0-9._-]+`)

func sanitizeEarlierModID(raw string) string {
	s := strings.TrimSpace(raw)
	if s == "" {
		return ""
	}
	if earlierID.MatchString(s) {
		return s
	}
	s = earlierIDBadChars.ReplaceAllString(s, "-")
	s = strings.Trim(s, "._-")
	if s == "" || !earlierID.MatchString(s) {
		return "package-" + earlierSalt(raw)
	}
	return s
}

func isOSJunkFile(name string) bool {
	switch strings.ToLower(name) {
	case "thumbs.db", "desktop.ini", ".ds_store":
		return true
	}
	return false
}

// Released descriptors use "snapmap-plus". Keep a usable namespace even
// when only an older spelling has it. The canonical spelling takes priority.
var earlierIdentityKeys = []string{"snapmap_plus", "snapmapplus", "snapmapPlus"}

// Like sh_mb_format_refusal, only a whole number can announce a later
// release. Do not strip an identified newer mod's build or author data.
var newerModFormat = regexp.MustCompile(`^([3-9]|[1-9][0-9]+)$`)

func newerAuthorDescriptor(doc map[string]any) bool {
	block, _ := doc["snapmap-plus"].(map[string]any)
	format, _ := block["format"].(json.Number)
	salt, _ := block["salt"].(string)
	return modSalt.MatchString(salt) && newerModFormat.MatchString(string(format))
}

func descriptorFields(doc map[string]any) (salt string, campaign any) {
	read := func(key string) {
		block, _ := doc[key].(map[string]any)
		if candidate, _ := block["salt"].(string); salt == "" && modSalt.MatchString(candidate) {
			salt = candidate
		}
		if campaign == nil {
			campaign = block["campaign_cvars"]
		}
	}
	read("snapmap-plus")
	for _, key := range earlierIdentityKeys {
		read(key)
	}
	return
}

func earlierAuthorSettings(doc map[string]any) bool {
	if newerAuthorDescriptor(doc) {
		return false
	}
	for _, fields := range [][]string{earlierRetiredModKeys, earlierIdentityKeys} {
		for _, key := range fields {
			if _, ok := doc[key]; ok {
				return true
			}
		}
	}
	hud, _ := doc["hud"].(map[string]any)
	_, schema := hud["schema"]
	_, events := doc["clip_events"]
	block, present := doc["snapmap-plus"]
	identity, _ := block.(map[string]any)
	salt, _ := identity["salt"].(string)
	if len(identity) == 1 && modSalt.MatchString(salt) {
		return schema || events // Current author identity. Only the build needs a format.
	}
	// A damaged, nonempty format-2 salt alone is not an earlier identity.
	return schema || events || present && (identity["format"] != json.Number("2") || salt == "")
}

func setAuthorIdentity(dir string, doc map[string]any, salt string) {
	_, campaign := descriptorFields(doc)
	for _, keys := range [][]string{earlierRetiredModKeys, earlierIdentityKeys} {
		for _, key := range keys {
			delete(doc, key)
		}
	}
	if hud, ok := doc["hud"].(map[string]any); ok {
		delete(hud, "schema")
	}
	if events, ok := doc["clip_events"]; ok {
		if _, conflict := doc["animation_events"]; conflict {
			ui.Warn("Mod %s defines both clip_events and animation_events. Keeping animation_events.", dir)
		} else {
			doc["animation_events"] = events
		}
		delete(doc, "clip_events")
	}
	identity := map[string]any{"format": json.Number("2"), "salt": salt}
	if campaign != nil {
		identity["campaign_cvars"] = campaign
	}
	doc["snapmap-plus"] = identity
}

func earlierModIdentity(doc map[string]any) (string, string, error) {
	// Never infer the identity of an embedded package over a damaged salt.
	block, _ := doc["snapmap-plus"].(map[string]any)
	if s, _ := block["salt"].(string); s != "" && !modSalt.MatchString(s) {
		return "", "", fmt.Errorf("invalid namespace %q", s)
	}
	return authorModIdentity(doc)
}

func authorModIdentity(doc map[string]any) (string, string, error) {
	id, _ := doc["id"].(string)
	salt, _ := descriptorFields(doc)
	if salt != "" {
		if strings.TrimSpace(id) != "" {
			if !earlierID.MatchString(id) {
				id = sanitizeEarlierModID(id)
			}
			return strings.ToLower(id), salt, nil
		}
		return salt, salt, nil
	}
	if strings.TrimSpace(id) == "" {
		return "", "", fmt.Errorf("the earlier mod's original id is missing")
	}
	if !earlierID.MatchString(id) {
		id = sanitizeEarlierModID(id)
	}
	return strings.ToLower(id), earlierSalt(id), nil
}

func earlierStringTables(doc map[string]any, n *earlierModNames) error {
	table, _ := doc["strings"].(map[string]any)
	if table == nil {
		return nil
	}
	langs := map[string]any{}
	direct := map[string]any{}
	for k, v := range table {
		if _, ok := v.(map[string]any); ok {
			langs[k] = v
		} else {
			direct[k] = v
		}
	}
	langs[""] = direct
	// A key written "#str_<name>" is the string <name>: the builder reads both spellings as one key. A key that
	// begins with '#' and another prefix ("#swf_guis_bfgmarq3") is a whole key of the game's table and stays as
	// written: the builder edits that row and never renames it.
	shortName := func(key string) string {
		if len(key) > 5 && strings.EqualFold(key[:5], "#str_") {
			key = key[5:]
		}
		for _, prefix := range []string{"mods/" + n.id + "/", n.id + "_"} {
			if len(key) >= len(prefix) && strings.EqualFold(key[:len(prefix)], prefix) {
				key = key[len(prefix):]
			}
		}
		return key
	}
	wholeKey := func(key string) bool {
		return len(key) > 1 && key[0] == '#' && !(len(key) >= 5 && strings.EqualFold(key[:5], "#str_")) &&
			strings.TrimSpace(key) == key
	}
	defined := map[string]bool{}
	for _, raw := range langs {
		table, _ := raw.(map[string]any)
		for key := range table {
			if !wholeKey(key) {
				defined[strings.ToLower(shortName(key))] = true
			}
		}
	}
	for _, lang := range slices.Sorted(maps.Keys(langs)) {
		table, ok := langs[lang].(map[string]any)
		if !ok {
			continue
		}
		keys := make([]string, 0, len(table))
		for key := range table {
			keys = append(keys, key)
		}
		sort.Strings(keys)
		for _, key := range keys {
			if strings.TrimSpace(key) == "" {
				ui.Warn("Dropped empty string key in %s catalog.", lang)
				delete(table, key)
				continue
			}
			if wholeKey(key) {
				continue
			}
			next := shortName(key)
			if !earlierKey.MatchString(next) {
				trimmed := strings.TrimSpace(next)
				// Keep significant padding when the unpadded key is separately defined, including in another language.
				if trimmed == "" || !defined[strings.ToLower(trimmed)] {
					next = trimmed
				}
				next = earlierBadKey.ReplaceAllString(next, "_")
			}
			if next == "" {
				ui.Warn("Dropped empty normalized string key %q in %s catalog.", key, lang)
				delete(table, key)
				continue
			}
			name := key
			if len(name) > 5 && strings.EqualFold(name[:5], "#str_") {
				name = name[5:]
			}
			n.keys[strings.ToLower(name)] = next
			if key == next {
				continue
			}
			if existing, ok := table[next]; ok {
				if !reflect.DeepEqual(existing, table[key]) {
					ui.Warn("String keys %q and %q coincide in %s catalog; keeping existing value for %q.", key, next, lang, next)
				}
				delete(table, key)
				continue
			}
			table[next] = table[key]
			delete(table, key)
		}
	}
	delete(langs, "")
	// A normalized direct key can also be a bucket name. Keep both sets
	// separate until the last merge so that neither masks unrelated text.
	words := catalogWords(direct)
	mergeWords(words, catalogWords(langs))
	doc["strings"] = words
	return nil
}

func earlierEvent(s string) uint32 {
	h := fnv.New32()
	_, _ = h.Write([]byte(strings.ToLower("play_" + s)))
	return h.Sum32()
}

func earlierBankEvents(b []byte, ids map[uint32]uint32) error {
	for offset := 0; offset < len(b); {
		if len(b)-offset < 8 {
			if len(bytes.Trim(b[offset:], "\x00")) == 0 {
				return nil
			}
			return fmt.Errorf("unreadable sound bank header")
		}
		length := int(binary.LittleEndian.Uint32(b[offset+4:]))
		if length < 0 || length > len(b)-offset-8 {
			return fmt.Errorf("truncated sound bank")
		}
		end := offset + 8 + length
		if string(b[offset:offset+4]) == "HIRC" {
			if length < 4 {
				return fmt.Errorf("unreadable HIRC section")
			}
			n := binary.LittleEndian.Uint32(b[offset+8:])
			pos := offset + 12
			for j := uint32(0); j < n; j++ {
				if end-pos < 5 {
					return fmt.Errorf("truncated HIRC entry")
				}
				size := int(binary.LittleEndian.Uint32(b[pos+1:]))
				if size < 0 || size > end-pos-5 {
					return fmt.Errorf("truncated HIRC object")
				}
				if b[pos] == 4 && size >= 4 {
					original := binary.LittleEndian.Uint32(b[pos+5:])
					if next, ok := ids[original]; ok {
						binary.LittleEndian.PutUint32(b[pos+5:], next)
					}
				}
				pos += 5 + size
			}
		}
		offset = end
	}
	return nil
}

func earlierBankRewrite(src []byte, prefix string, sounds map[string]string) ([]byte, bool, error) {
	forward, back := map[uint32]uint32{}, map[uint32]uint32{}
	for _, s := range sounds {
		if !strings.HasPrefix(s, "sounds/") {
			continue
		}
		leaf := path.Base(s)
		a, b := earlierEvent(prefix+"_"+leaf), earlierEvent(leaf)
		forward[a] = b
		back[b] = a
	}
	if len(forward) == 0 {
		return src, false, nil
	}
	out := bytes.Clone(src)
	if err := earlierBankEvents(out, forward); err != nil {
		return nil, false, err
	}
	if bytes.Equal(out, src) {
		return src, false, nil
	}
	proof := bytes.Clone(out)
	if err := earlierBankEvents(proof, back); err != nil {
		return nil, false, err
	}
	if !bytes.Equal(proof, src) {
		return nil, false, fmt.Errorf("sound bank events collide in the new namespace")
	}
	return out, true, nil
}

func earlierBank(src []byte, n earlierModNames) ([]byte, error) {
	prefixes := []string{n.id}
	if cooked := strings.ReplaceAll(n.id, "-", "_"); cooked != n.id {
		prefixes = append(prefixes, cooked)
	}
	for _, prefix := range prefixes {
		out, changed, err := earlierBankRewrite(src, prefix, n.sounds)
		if err != nil {
			ui.Warn("Could not rewrite sound bank (%v); preserving original bytes.", err)
			return src, nil
		}
		if changed {
			return out, nil
		}
	}
	return src, nil
}

func earlierModJSONValue(v any, n earlierModNames) (any, error) {
	switch a := v.(type) {
	case map[string]any:
		out := make(map[string]any, len(a))
		for _, k := range slices.Sorted(maps.Keys(a)) {
			key := n.authorText(k)
			next, err := earlierModJSONValue(a[k], n)
			if err != nil {
				return nil, err
			}
			if existing, exists := out[key]; exists {
				if !reflect.DeepEqual(existing, next) {
					ui.Warn("Descriptor keys coincide at %q; keeping first value.", key)
				}
				continue
			}
			out[key] = next
		}
		return out, nil
	case []any:
		for i, v := range a {
			next, err := earlierModJSONValue(v, n)
			if err != nil {
				return nil, err
			}
			a[i] = next
		}
	case string:
		return n.authorText(a), nil
	}
	return v, nil
}

func earlierSourceFiles(src, descriptor string, doc map[string]any, stock *earlierResourceRoot, consumed map[string]bool) (map[string]string, error) {
	if descriptor == "package.json" {
		files, err := earlierPackageFiles(src, doc, stock)
		if err == nil && len(files) == 0 && doc["requirements"] == nil && doc["strings"] == nil && doc["hud"] == nil {
			return nil, fmt.Errorf("the package contains no usable assets")
		}
		return files, err
	}
	files := map[string]string{}
	assets := filepath.Join(src, "assets")
	err := filepath.WalkDir(assets, func(file string, e fs.DirEntry, err error) error {
		if err != nil {
			if file == assets {
				return err
			}
			ui.Warn("Skipped unreadable asset %s: %v.", file, err)
			if e != nil && e.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		if !plainPath(file) {
			ui.Warn("Skipped linked mod asset %s.", file)
			if e.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		if e.IsDir() {
			return nil
		}
		if isOSJunkFile(e.Name()) || strings.HasSuffix(strings.ToLower(e.Name()), ".materials.txt") {
			if consumed != nil {
				consumed[file] = true
			}
			return nil
		}
		if !e.Type().IsRegular() {
			ui.Warn("Skipped non-regular asset %s.", file)
			return nil
		}
		rel, err := filepath.Rel(assets, file)
		if err != nil {
			return err
		}
		files[filepath.ToSlash(rel)] = file
		return nil
	})
	return files, err
}

// Translate a private copy of an earlier folder or the verification source for a map's pinned build.
func translateEarlierMod(src, dst string) (string, error) {
	return translateEarlierModWithNames(src, dst, nil)
}

func translateEarlierModWithNames(src, dst string, bundle *earlierBundle) (string, error) {
	return translateEarlierAuthor(src, dst, bundle, nil, nil)
}

func translateEarlierAuthor(src, dst string, bundle *earlierBundle, consumed map[string]bool, recovered map[string]string) (string, error) {
	var additions earlierGlobalNames
	if bundle != nil {
		additions = bundle.added
	}
	return translateEarlierFiles(src, dst, additions, consumed, recovered, nil, "")
}
func translateEarlierFiles(src, dst string, additions earlierGlobalNames, consumed map[string]bool, recovered map[string]string, discover func(string, []string) (earlierGlobalNames, error), doom string) (string, error) {
	if !plainPath(src) || !plainPath(dst) {
		return "", fmt.Errorf("linked mod folder")
	}
	if _, err := os.Lstat(dst); !os.IsNotExist(err) {
		return "", fmt.Errorf("conversion destination already exists: %s", dst)
	}
	doc, descriptor, err := earlierDescriptor(src)
	if err != nil {
		return "", err
	}
	if consumed != nil {
		consumed[filepath.Join(src, descriptor)] = true
	}
	// ID-less asset folders follow the same naming rule as early packages.
	if old, _ := doc["id"].(string); strings.TrimSpace(old) == "" {
		if salt, _ := descriptorFields(doc); descriptor == "package.json" || descriptor == "mod.json" && salt == "" {
			doc["id"] = sanitizeEarlierModID(filepath.Base(src))
		}
	}
	id, salt, err := authorModIdentity(doc)
	if err != nil {
		return "", err
	}
	n := earlierModNames{id: id, salt: salt, files: map[string]string{}, sounds: map[string]string{}, keys: map[string]string{}, images: map[string]string{}, models: map[string]string{}}
	stock := &earlierResourceRoot{doom: doom, work: filepath.Dir(dst)}
	sourceFiles, err := earlierSourceFiles(src, descriptor, doc, stock, consumed)
	if err != nil && !(descriptor != "package.json" && os.IsNotExist(err) && len(recovered) != 0 && !earlierPathExists(filepath.Join(src, "assets"))) {
		return "", err
	}
	if err = earlierStringTables(doc, &n); err != nil {
		return "", err
	}
	type asset struct {
		src, request, author, kind string
		extra, dropped             bool
	}
	var items []asset
	used := map[string]bool{}
	for _, files := range []map[string]string{sourceFiles, recovered} {
		for _, rel := range slices.Sorted(maps.Keys(files)) {
			author, err := earlierAuthorPath(id, rel)
			extra := false
			if err != nil {
				if errors.Is(err, errUntranslatableEarlierAsset) {
					// No path DOOM reads: the earlier mod carried it without the game ever asking for it. It is kept
					// beside the mod, where a build does not look, so the mod builds as it worked.
					author = earlierUnusedFolder + strings.ToLower(rel)
					extra = true
					ui.Warn("Kept %s in %s, outside the migrated mod: DOOM reads no file at that path.", rel, author)
				} else {
					return "", err
				}
			}
			items = append(items, asset{src: files[rel], request: rel, author: author, extra: extra})
		}
	}
	if discover != nil {
		var requests []string
		for _, item := range items {
			if !item.extra {
				requests = append(requests, item.request)
			}
		}
		additions, err = discover(id, requests)
		if err != nil {
			return "", err
		}
	}
	for i := range items {
		item := &items[i]
		request := strings.ToLower(item.request)
		if !item.extra && additions.dropped[request] {
			// DOOM's own file under another name: the mod names DOOM's file (earlier_global_names.go).
			item.dropped = true
			if consumed != nil {
				consumed[item.src] = true
			}
			continue
		}
		if !item.extra && additions.unused[request] {
			item.author, item.extra = earlierUnusedFolder+request, true
			ui.Warn("Kept %s in %s, outside the migrated mod: it is not one of DOOM's files and no mod folder serves that path.", item.request, item.author)
		}
		if !item.extra {
			item.kind = additions.kinds[request]
			if add, ok := additions.files[request]; ok {
				item.author = add.file
			}
		}
		if !filepath.IsLocal(filepath.FromSlash(item.author)) || used[item.author] {
			return "", fmt.Errorf("conflicting asset %s", item.request)
		}
		used[item.author] = true
		if consumed != nil {
			consumed[item.src] = true
		}
		if !item.extra {
			n.add(item.request, item.author)
		}
	}
	if err = os.Mkdir(dst, 0755); err != nil {
		return "", err
	}
	cookedID := strings.ReplaceAll(id, "-", "_")
	for _, item := range items {
		if item.dropped {
			continue
		}
		b, err := os.ReadFile(item.src)
		if err != nil {
			return "", err
		}
		if !item.extra {
			ext := strings.ToLower(path.Ext(item.author))
			if item.kind != "" && ext != ".decl" && ext != ".bimage" && ext != ".bnk" {
				if stock.verified[item.src] {
					err = additions.retailOpaqueFile(b)
				} else {
					err = additions.opaqueFile(b)
				}
				if err != nil {
					return "", fmt.Errorf("%s: %w", item.author, err)
				}
			}
			switch {
			case ext == ".decl":
				text := n.authorText(string(b))
				if item.kind != "" {
					text, err = additions.decl(text, item.kind)
					if err != nil {
						return "", fmt.Errorf("%s: %w", item.author, err)
					}
				}
				b = []byte(text)
				if strings.HasPrefix(item.author, "materials/") {
					upgraded, uerr := upgradeEarlierMaterial(b)
					if uerr != nil {
						ui.Warn("Could not upgrade material %s: %v; keeping original bytes.", item.author, uerr)
					} else {
						b = upgraded
					}
				}
			case ext == ".lua":
				b = []byte(earlierLua(strings.ReplaceAll(n.stringReferences(string(b)), "mods/"+id+"/", "mods/"+salt+"/")))
			case ext == ".bnk":
				if strings.HasPrefix(item.author, "sounds/") {
					rewritten, berr := earlierBank(b, n)
					if berr != nil {
						ui.Warn("Could not rewrite sound bank %s (%v); preserving original bytes.", item.author, berr)
					} else {
						b = rewritten
					}
				}
			case ext == ".inc" || ext == ".txt" || ext == ".json" || ext == ".cfg":
				if id != salt {
					b = bytes.ReplaceAll(b, []byte("mods/"+id+"/"), []byte("mods/"+salt+"/"))
					if cookedID != id {
						b = bytes.ReplaceAll(b, []byte("mods/"+cookedID+"/"), []byte("mods/"+salt+"/"))
					}
				}
			case id != salt && (bytes.Contains(b, []byte("mods/"+id+"/")) ||
				bytes.Contains(b, []byte("mods/"+cookedID+"/"))):
				if utf8.Valid(b) && bytes.IndexByte(b, 0) < 0 {
					ui.Warn("Non-decl text file %s references earlier namespace mods/%s/; preserving bytes.", item.author, id)
				} else {
					return "", fmt.Errorf("%s embeds its earlier namespace inside binary data", item.author)
				}
			}
		}
		filename := filepath.Join(dst, filepath.FromSlash(item.author))
		if err = os.MkdirAll(filepath.Dir(filename), 0755); err != nil {
			return "", err
		}
		if err = os.WriteFile(filename, b, 0644); err != nil {
			return "", err
		}
	}
	if descriptor == "package.json" {
		delete(doc, "schema")
		delete(doc, "contents")
		if _, ok := doc["restart_required"].(bool); ok {
			delete(doc, "restart_required")
		}
	}
	if descriptor == "bundle.json" {
		// The verified earlier build recorded these. Today's build derives the edited game paths from native/.
		for _, k := range []string{"files", "bundle", "build"} {
			delete(doc, k)
		}
	}
	delete(doc, "format")
	setAuthorIdentity(src, doc, salt)
	for k, v := range doc {
		if k != "strings" && k != "snapmap-plus" {
			doc[k], err = earlierModJSONValue(v, n)
			if err != nil {
				return "", err
			}
		}
	}
	data, err := json.MarshalIndent(doc, "", "  ")
	if err != nil {
		return "", err
	}
	if err = os.WriteFile(filepath.Join(dst, "mod.json"), append(data, '\n'), 0644); err != nil {
		return "", err
	}
	return salt, nil
}
