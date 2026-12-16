package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"maps"
	"math"
	"path"
	"regexp"
	"slices"
	"strconv"
	"strings"
)

type earlierObject = map[string]json.RawMessage
type earlierRowResolver func(earlierObject) (earlierObject, error)

var earlierJSONString = regexp.MustCompile(`"(?:[^"\\]|\\.)*"`)

// SnapMap strings can contain single-byte text alongside UTF-8. Decode only
// JSON escapes, including paired surrogates, and copy all other bytes as-is.
var documentEscapes = regexp.MustCompile(`(?:\\(?:u[\da-fA-F]{4}|.))+`)

func documentString(raw []byte) string {
	if len(raw) < 2 || raw[0] != '"' || raw[len(raw)-1] != '"' {
		return ""
	}
	text := raw[1 : len(raw)-1]
	if !bytes.ContainsRune(text, '\\') {
		return string(text)
	}
	return string(documentEscapes.ReplaceAllFunc(text, func(esc []byte) []byte {
		var decoded string
		_ = json.Unmarshal([]byte(`"`+string(esc)+`"`), &decoded)
		return []byte(decoded)
	}))
}

func quoteDocumentString(s string) json.RawMessage {
	out := make([]byte, 1, len(s)+2)
	out[0] = '"'
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c < ' ' || c == '"' || c == '\\' {
			quoted := pinJSON(s[i : i+1])
			out = append(out, quoted[1:len(quoted)-1]...)
		} else {
			out = append(out, c)
		}
	}
	return append(out, '"')
}

func documentStrings(raw json.RawMessage) ([]string, error) {
	var items []json.RawMessage
	if err := json.Unmarshal(raw, &items); err != nil {
		return nil, err
	}
	values := make([]string, len(items))
	for i, item := range items {
		if item[0] != '"' && string(item) != "null" {
			return nil, fmt.Errorf("expected a string")
		}
		values[i] = documentString(item)
	}
	return values, nil
}

func quoteDocumentStrings(values []string) json.RawMessage {
	items := make([]json.RawMessage, len(values))
	for i, s := range values {
		items[i] = quoteDocumentString(s)
	}
	return pinJSON(items)
}

func isEarlierModelExt(ext string) bool {
	switch strings.ToLower(ext) {
	case ".lwo", ".ase", ".obj", ".bmodel":
		return true
	}
	return false
}

func asciiLower(s string) string {
	b := []byte(s)
	changed := false
	for i, c := range b {
		if c >= 'A' && c <= 'Z' {
			b[i] = c + ('a' - 'A')
			changed = true
		}
	}
	if !changed {
		return s
	}
	return string(b)
}

func keepsBeforeModNamespace(before string) bool {
	low := asciiLower(before)
	switch {
	case low == "md6" || strings.HasPrefix(low, "md6/"):
		return true
	case low == "swf" || strings.HasPrefix(low, "swf/"):
		return true
	case low == "maps/modules" || strings.HasPrefix(low, "maps/modules/"):
		return true
	case strings.HasPrefix(low, "cooked/") || strings.HasPrefix(low, "generated/"):
		return true
	}
	return false
}

func replaceEarlierNamespace(name, id, salt string) string {
	lowID := strings.ToLower(id)
	if lowID == "" {
		return name
	}
	prefixes := []string{"mods/" + lowID + "/"}
	if strings.Contains(lowID, "-") {
		prefixes = append(prefixes, "mods/"+strings.ReplaceAll(lowID, "-", "_")+"/")
	}
	for _, prefix := range prefixes {
		for pos := 0; pos < len(name); {
			hit := strings.Index(asciiLower(name[pos:]), prefix)
			if hit < 0 {
				break
			}
			start := pos + hit
			if start > 0 && name[start-1] == '/' {
				tokStart := start - 1
				for tokStart > 0 && !strings.ContainsRune("=\"' \t\r\n;,", rune(name[tokStart-1])) {
					tokStart--
				}
				tokEnd := start + len(prefix)
				for tokEnd < len(name) && !strings.ContainsRune("\"' \t\r\n;,", rune(name[tokEnd])) {
					tokEnd++
				}
				before := name[tokStart : start-1]
				after := name[start+len(prefix) : tokEnd]
				if before != "" && pinRelative(before) && !keepsBeforeModNamespace(before) && isEarlierModelExt(path.Ext(after)) {
					repl := "mods/" + salt + "/" + before + "/" + after
					name = name[:tokStart] + repl + name[tokEnd:]
					pos = tokStart + len(repl)
					continue
				}
			}
			if start == 0 || strings.ContainsRune("/=\"' \t\r\n", rune(name[start-1])) {
				repl := "mods/" + salt + "/"
				name = name[:start] + repl + name[start+len(prefix):]
				pos = start + len(repl)
			} else {
				pos = start + len(prefix)
			}
		}
	}
	return name
}

func earlierMapNamespaces(src []byte, ids map[string]string) []byte {
	if len(ids) == 0 {
		return src
	}
	view := earlierJSONText(src)
	opaque := earlierOpaqueVariableSpans(view)
	var out bytes.Buffer
	last := 0
	for at := 0; at < len(view); {
		span := earlierJSONString.FindIndex(view[at:])
		if span == nil {
			break
		}
		span[0] += at
		span[1] += at
		at = span[1]
		for len(opaque) > 0 && opaque[0][1] <= span[0] {
			opaque = opaque[1:]
		}
		if len(opaque) > 0 && span[0] >= opaque[0][0] {
			at = opaque[0][1]
			continue
		}
		raw := src[span[0]:span[1]]
		if !bytes.Contains(bytes.ToLower(raw), []byte("mods")) {
			continue
		}
		name := documentString(raw)
		before := name
		for _, id := range slices.Sorted(maps.Keys(ids)) {
			name = replaceEarlierNamespace(name, id, ids[id])
		}
		if name == before {
			continue
		}
		out.Write(src[last:span[0]])
		out.Write(quoteDocumentString(name))
		last = span[1]
	}
	if last == 0 {
		return src
	}
	out.Write(src[last:])
	return out.Bytes()
}

// The engine serializes some maps with comments. Spaces keep the JSON decoder's byte offsets valid.
func earlierJSONText(src []byte) []byte {
	if !bytes.Contains(src, []byte("//")) && !bytes.Contains(src, []byte("/*")) {
		return src
	}
	out := bytes.Clone(src)
	quoted := false
	for i := 0; i < len(out); i++ {
		if quoted {
			if out[i] == '\\' {
				i++
			} else if out[i] == '"' {
				quoted = false
			}
			continue
		}
		if out[i] == '"' {
			quoted = true
			continue
		}
		if out[i] != '/' || i+1 >= len(out) {
			continue
		}
		last := i
		switch out[i+1] {
		case '/':
			for last < len(out) && out[last] != '\n' && out[last] != '\r' {
				last++
			}
		case '*':
			end := bytes.Index(out[i+2:], []byte("*/"))
			if end < 0 {
				return src
			}
			last = i + end + 4
		default:
			continue
		}
		for j := i; j < last; j++ {
			out[j] = ' '
		}
		i = last - 1
	}
	return out
}

func earlierSetting(key, value string) (string, error) {
	bad := func() (string, error) { return "", fmt.Errorf("unrecognized %s setting %q", key, value) }
	parts := strings.Split(value, ";")
	var offset int
	switch {
	case key == "bounds" && len(parts) == 2 && parts[0] == "1":
		offset = 1
	case key == "render" && len(parts) == 2 && parts[0] == "4":
		offset = 1
	case key == "render" && len(parts) == 8 && (parts[0] == "1" || parts[0] == "3"):
		offset = 1
	case key == "render" && len(parts) == 9 && parts[0] == "2" && (parts[1] == "0" || parts[1] == "1"):
		offset = 2
	default:
		return bad()
	}
	var distance float64
	for i := offset; i < len(parts); i++ {
		f, err := strconv.ParseFloat(strings.TrimSpace(parts[i]), 32)
		if err != nil || math.IsInf(f, 0) || math.IsNaN(f) {
			return bad()
		}
		if i == offset {
			distance = f
		}
	}
	if key == "bounds" {
		if distance < 0 {
			return bad()
		}
		if math.Floor(distance) > 16000 {
			return "1;32671", nil
		}
		return "", nil
	}
	if distance != 0 && (distance < 256 || distance > 200000) {
		return bad()
	}
	if distance == 8192 || (offset == 2 && parts[1] == "0") {
		return "", nil
	}
	return "4;0", nil
}

// An absent member has an empty span immediately before the closing brace.
func earlierMemberSpan(text []byte, name string) (int, int, bool, error) {
	start := len(text) - len(bytes.TrimPrefix(text, []byte{0xef, 0xbb, 0xbf}))
	d := json.NewDecoder(bytes.NewReader(earlierJSONText(text[start:])))
	if token, err := d.Token(); err != nil || token != json.Delim('{') {
		return 0, 0, false, fmt.Errorf("expected an object")
	}
	pairs, begin, end := 0, -1, -1
	for d.More() {
		k, err := d.Token()
		if err != nil {
			return 0, 0, false, err
		}
		var raw json.RawMessage
		if err = d.Decode(&raw); err != nil {
			return 0, 0, false, err
		}
		if k == name {
			if begin >= 0 {
				return 0, 0, false, fmt.Errorf("duplicate member %q", name)
			}
			end = start + int(d.InputOffset())
			begin = end - len(raw)
		}
		pairs++
	}
	if _, err := d.Token(); err != nil {
		return 0, 0, false, err
	}
	if begin < 0 {
		begin = start + int(d.InputOffset()) - 1
		end = begin
	}
	return begin, end, pairs > 0, nil
}

// Replace one root member, preserving the bytes and order of the engine's own fields.
func earlierSetMember(text []byte, name string, value json.RawMessage) ([]byte, error) {
	begin, end, hasMembers, err := earlierMemberSpan(text, name)
	if err != nil {
		return nil, err
	}
	replacement := []byte(value)
	if begin == end {
		replacement = nil
		if hasMembers {
			replacement = append(replacement, ',')
		}
		quoted, _ := json.Marshal(name)
		replacement = append(replacement, quoted...)
		replacement = append(replacement, ':')
		replacement = append(replacement, value...)
	}
	out := make([]byte, 0, len(text)+len(replacement))
	out = append(out, text[:begin]...)
	out = append(out, replacement...)
	return append(out, text[end:]...), nil
}

// Remove one root member and its separator, preserving every other byte. An absent member leaves the text as is.
func earlierDeleteMember(text []byte, name string) ([]byte, error) {
	start := len(text) - len(bytes.TrimPrefix(text, []byte{0xef, 0xbb, 0xbf}))
	view := earlierJSONText(text[start:])
	d := json.NewDecoder(bytes.NewReader(view))
	if token, err := d.Token(); err != nil || token != json.Delim('{') {
		return nil, fmt.Errorf("expected an object")
	}
	prevEnd := int(d.InputOffset())
	first := true
	for d.More() {
		k, err := d.Token()
		if err != nil {
			return nil, err
		}
		var raw json.RawMessage
		if err = d.Decode(&raw); err != nil {
			return nil, err
		}
		end := int(d.InputOffset())
		if k != name {
			prevEnd, first = end, false
			continue
		}
		from, to := prevEnd, end
		if first {
			// The first member: also remove the comma after it, when another member follows.
			next := end
			for next < len(view) && strings.ContainsRune(" \t\r\n", rune(view[next])) {
				next++
			}
			if next < len(view) && view[next] == ',' {
				to = next + 1
			}
		}
		out := make([]byte, 0, len(text)-(to-from))
		out = append(out, text[:start+from]...)
		return append(out, text[start+to:]...), nil
	}
	return text, nil
}

// The value of one root member, nil when absent.
func earlierMemberValue(text []byte, name string) (json.RawMessage, error) {
	begin, end, _, err := earlierMemberSpan(text, name)
	if err != nil || begin == end {
		return nil, err
	}
	return json.RawMessage(earlierJSONText(text[begin:end])), nil
}

type prefabMetadataConflict string

func (e prefabMetadataConflict) Error() string { return string(e) }

// Bring a prefab's sidecar metadata into the block it already carries: each prefab part the block lacks is added
// (true when one was), preferring inline block values over stale sidecar metadata.
func mergePrefabBlock(block, expected earlierObject) (bool, error) {
	added := false
	for _, key := range []string{"description", "tags", "summary", "mods"} {
		_, have := block[key]
		_, want := expected[key]
		if !have && want {
			block[key], added = expected[key], true
		}
	}
	return added, nil
}

// pm_earlier_file checks the matching filename, even for an empty file.
// nil means absent. A present but unreadable JSON value contributes no
// metadata. The migration journal backs up the original before retirement.
func prefabSideMetadata(raw []byte) earlierObject {
	var side earlierObject
	if json.Unmarshal(bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf}), &side) != nil {
		return nil
	}
	for _, key := range []string{"desc", "description"} {
		if v := side[key]; len(v) > 0 && v[0] != '"' {
			delete(side, key)
		}
	}
	var tags []json.RawMessage
	if json.Unmarshal(side["tags"], &tags) != nil || tags == nil {
		delete(side, "tags")
	} else {
		// As in sh_prefab_mods_block, keep the strings in a mixed list.
		tags = slices.DeleteFunc(tags, func(tag json.RawMessage) bool { return tag[0] != '"' })
		side["tags"] = pinJSON(tags)
	}
	if v := side["mods"]; len(v) > 0 && v[0] != '[' {
		delete(side, "mods")
	}
	return side
}

func earlierPrefabBlock(side earlierObject) (earlierObject, error) {
	block := earlierObject{"format": pinJSON(carrierFormat), "description": json.RawMessage(`""`),
		"tags": json.RawMessage("[]"), "mods": json.RawMessage("[]")}
	summary := earlierObject{}
	if raw, ok := side["summary"]; ok {
		var parsed earlierObject
		if json.Unmarshal(raw, &parsed) == nil && parsed != nil {
			summary = parsed
		}
	}
	for key, raw := range side {
		switch key {
		case "format", "summary":
		case "description":
			block["description"] = raw
		case "desc":
			if _, ok := side["description"]; !ok {
				block["description"] = raw
			}
		case "tags", "mods":
			block[key] = raw
		default:
			if _, ok := summary[key]; !ok {
				summary[key] = raw
			}
		}
	}
	if len(summary) > 0 {
		raw, err := json.Marshal(summary)
		if err != nil {
			return nil, err
		}
		block["summary"] = raw
	}
	return block, nil
}

func earlierRowsMode(block earlierObject, resolve earlierRowResolver, check earlierRowCheck, recoverable bool) (bool, error) {
	data := block["mods"]
	if data == nil {
		return false, nil
	}
	var rawRows []json.RawMessage
	if err := json.Unmarshal(data, &rawRows); err != nil {
		if recoverable {
			delete(block, "mods")
			return true, nil
		}
		return false, err
	}
	rows := make([]earlierObject, 0, len(rawRows))
	droppedMalformed := false
	for _, r := range rawRows {
		var row earlierObject
		if err := json.Unmarshal(r, &row); err != nil || row == nil {
			if recoverable {
				droppedMalformed = true
				continue
			}
			return false, fmt.Errorf("invalid earlier mod row")
		}
		rows = append(rows, row)
	}
	if check != nil {
		if err := check(rows); err != nil {
			return false, err
		}
	}
	changed := droppedMalformed
	out := make([]earlierObject, 0, len(rows))
	for _, row := range rows {
		var mod string
		_ = json.Unmarshal(row["mod"], &mod)
		salt, hash, old := strings.Cut(mod, "@")
		preSalt := row["id"] != nil || row["bundle"] != nil
		if !old && !preSalt {
			out = append(out, row)
			continue
		}
		if preSalt || !modSalt.MatchString(salt) || hash != strings.Repeat("0", 64) {
			if resolve == nil {
				return false, fmt.Errorf("the original mod files are needed to keep this map's pinned content")
			}
			next, err := resolve(row)
			if err != nil {
				if recoverable {
					changed = true
					continue
				}
				return false, err
			}
			if next == nil {
				changed = true
				continue
			}
			out = append(out, next)
			changed = true
			continue
		}
		row["mod"], _ = json.Marshal(salt)
		row["local"] = json.RawMessage("true")
		next, err := currentRowShape(row)
		if err != nil {
			if recoverable {
				changed = true
				continue
			}
			return false, err
		}
		if next == nil {
			changed = true
			continue
		}
		if next["roots"] == nil {
			next["roots"] = json.RawMessage("[]")
		}
		if next["size"] == nil {
			next["size"] = json.RawMessage("0")
		}
		out = append(out, next)
		changed = true
	}
	if changed {
		block["mods"], _ = json.Marshal(out)
	}
	return changed, nil
}

func carrierBlockNonEmpty(block earlierObject) bool {
	for _, k := range []string{"mods", "settings", "nav", "options", "choices", "objects"} {
		var values any
		if json.Unmarshal(block[k], &values) == nil {
			switch v := values.(type) {
			case []any:
				if len(v) > 0 {
					return true
				}
			case map[string]any:
				if len(v) > 0 {
					return true
				}
			}
		}
	}
	return false
}

func earlierMapBlock(raw json.RawMessage, resolve earlierRowResolver, check earlierRowCheck) (json.RawMessage, bool, error) {
	return earlierMapBlockMode(raw, resolve, check, false)
}

func earlierMapBlockMode(raw json.RawMessage, resolve earlierRowResolver, check earlierRowCheck, recoverable bool) (json.RawMessage, bool, error) {
	var block earlierObject
	if err := json.Unmarshal(raw, &block); err != nil || block == nil {
		return nil, false, fmt.Errorf("unreadable Snapmap+ map member")
	}
	var format int
	if err := json.Unmarshal(block["format"], &format); err != nil || (format != 1 && !currentCarrierFormat(format)) {
		return nil, false, nil
	}
	navChanged := false
	if format == 1 && block["nav"] != nil {
		var rawNav []json.RawMessage
		if json.Unmarshal(block["nav"], &rawNav) == nil {
			keptNav := make([]json.RawMessage, 0, len(rawNav))
			for _, item := range rawNav {
				var set earlierNav
				if json.Unmarshal(item, &set) == nil && set.Module != "" && set.Class != "" && set.Digest != "" && set.Data != nil {
					if e := set.check(); e != nil {
						if recoverable {
							navChanged = true
							continue
						}
						return nil, false, e
					}
				}
				keptNav = append(keptNav, item)
			}
			if navChanged {
				if len(keptNav) == 0 {
					delete(block, "nav")
				} else {
					block["nav"], _ = json.Marshal(keptNav)
				}
			}
		} else if recoverable {
			delete(block, "nav")
			navChanged = true
		}
	}
	retired := retiredRows(block["mods"])
	oldRows, err := earlierRowsMode(block, resolve, check, recoverable)
	if err != nil {
		return nil, false, err
	}
	hasContent := carrierBlockNonEmpty(block)
	if !hasContent && !navChanged {
		if oldRows && block["description"] == nil {
			return nil, true, nil
		}
		return nil, false, nil
	}
	// The product reads format 3 alone: a member of an earlier format is rewritten whatever its rows say.
	changed := format != carrierFormat || oldRows || retired || navChanged
	if settings, ok := block["settings"]; ok {
		var values earlierObject
		if err := json.Unmarshal(settings, &values); err != nil || values == nil {
			delete(block, "settings")
			changed = true
		} else {
			var settingsChanged bool
			for _, key := range []string{"render", "bounds"} {
				entry, ok := values[key]
				if !ok {
					continue
				}
				if len(entry) == 0 || entry[0] != '"' {
					delete(values, key)
					settingsChanged = true
					continue
				}
				old := documentString(entry)
				next, err := earlierSetting(key, old)
				if err != nil {
					delete(values, key)
					settingsChanged = true
					continue
				}
				if next == old {
					continue
				}
				if next == "" {
					delete(values, key)
				} else {
					values[key] = quoteDocumentString(next)
				}
				settingsChanged = true
			}
			if settingsChanged {
				if len(values) == 0 {
					delete(block, "settings")
				} else {
					block["settings"], _ = json.Marshal(values)
				}
				changed = true
			}
		}
	}
	if !changed {
		return nil, false, nil
	}
	if (oldRows || navChanged) && !carrierBlockNonEmpty(block) && block["description"] == nil {
		return nil, true, nil
	}
	// A block rewritten for any reason is written whole in the current shape.
	block["format"] = pinJSON(carrierFormat)
	if err := currentBlockRowsMode(block, recoverable); err != nil {
		return nil, false, err
	}
	out, err := json.Marshal(block)
	return out, true, err
}
