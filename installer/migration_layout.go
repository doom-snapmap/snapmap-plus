package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"unicode/utf8"
)

type assetPin struct {
	Type string `json:"type"`
	Name string `json:"name"`
}

func parseAssetPin(item json.RawMessage) (assetPin, bool) {
	var fields earlierObject
	if json.Unmarshal(item, &fields) != nil {
		return assetPin{}, false
	}
	pin := assetPin{Type: pinString(fields, "type"), Name: pinString(fields, "name")}
	return pin, pin.Type != "" && pin.Name != "" && !strings.ContainsRune(pin.Type, 0) && !strings.ContainsRune(pin.Name, 0)
}

func populatedPins(raw []byte) bool {
	var list []json.RawMessage
	if json.Unmarshal(raw, &list) != nil || len(list) == 0 {
		return false
	}
	for _, item := range list {
		if _, ok := parseAssetPin(item); !ok {
			return false
		}
	}
	return true
}

func assetPins(raw []byte) []assetPin {
	raw = bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf})
	if !utf8.Valid(raw) || !json.Valid(raw) || !configSurrogatesValid(raw) {
		return nil
	}
	var doc map[string]json.RawMessage
	if json.Unmarshal(raw, &doc) == nil {
		raw = doc["pins"]
	}
	var list []json.RawMessage
	if json.Unmarshal(raw, &list) != nil {
		return nil
	}
	var pins []assetPin
	seen := make(map[string]bool)
	for _, item := range list {
		pin, ok := parseAssetPin(item)
		if !ok {
			continue
		}
		key := strings.ToLower(pin.Name)
		if !seen[key] {
			pins = append(pins, pin)
			seen[key] = true
		}
	}
	return pins
}

// Edit only the value span in the already checked config. Keep unknown
// extensions, number spellings and any earlier settings migration intact.
func (cfg *configUpdate) foldAssetPins(raw []byte, data string) error {
	pins := assetPins(raw)
	if len(pins) == 0 {
		return nil
	}
	body := cfg.next
	if body == nil {
		body = cfg.current
	}
	if body == nil {
		if earlierPathExists(filepath.Join(data, "config.json")) {
			return fmt.Errorf("left favorites beside unsupported settings")
		}
		body = []byte("{\"schema_version\":1,\"settings\":{}}")
	}
	base := bytes.TrimPrefix(body, []byte{0xef, 0xbb, 0xbf})
	root, err := configMembers(base)
	if err != nil {
		return err
	}
	for _, f := range root {
		if f.name != "settings" {
			continue
		}
		fields, err := configMembers(base[f.value:f.end])
		if err != nil {
			return err
		}
		value, err := json.Marshal(pins)
		if err != nil {
			return err
		}
		start := len(body) - len(base) + f.value
		left, right := start+1, start+1
		for _, field := range fields {
			if field.name == "assets.pins" {
				left, right = start+field.value, start+field.end
				if populatedPins(body[left:right]) {
					return nil
				}
				break
			}
		}
		if left == right {
			value = append([]byte("\"assets.pins\":"), value...)
			if len(fields) > 0 {
				value = append(value, ',')
			}
		}
		if len(body)+len(value)-(right-left) > 256*1024 {
			return fmt.Errorf("favorites would exceed the config.json size limit")
		}
		cfg.next = bytes.Join([][]byte{body[:left], value, body[right:]}, nil)
		return nil
	}
	return fmt.Errorf("missing settings object")
}

// Only the known empty skeletons are disposable. Treat unreadable JSON,
// duplicate fields and anything carrying extra metadata as user content.
func emptyRawmap(file string) bool {
	info, err := os.Stat(file)
	if err != nil || info.Size() > 4096 {
		return false
	}
	raw, err := os.ReadFile(file)
	raw = bytes.TrimPrefix(raw, []byte{0xef, 0xbb, 0xbf})
	if err != nil || !json.Valid(raw) || checkConfigValue(json.NewDecoder(bytes.NewReader(raw)), 0) != nil {
		return false
	}
	var doc earlierObject
	if json.Unmarshal(raw, &doc) != nil || doc["entities"] == nil && doc["instances"] == nil {
		return false
	}
	for key, value := range doc {
		switch key {
		case "~type":
			if pinString(doc, key) != "idSnapMap" {
				return false
			}
		case "entities", "instances":
			var rows []json.RawMessage
			if json.Unmarshal(value, &rows) != nil || rows == nil || len(rows) != 0 {
				return false
			}
		default:
			return false
		}
	}
	return true
}

// Reserve a single destination stem for a map and its companion. Earlier
// homes supply missing defaults only. Current player files always survive.
func (p *migrationPlan) defaultRawmap(home string, pins *earlierPins) error {
	local := samePath(home, p.data)
	files := []struct{ ext, src, hash, dst, existing string }{
		{ext: ".zip"}, {ext: ".json"},
	}
	for i := range files {
		f := &files[i]
		f.src = filepath.Join(home, "rawmap"+f.ext)
		h, err := migrationFileHash(f.src)
		if err != nil {
			return err
		}
		f.hash = h
	}
	if files[0].hash == "" && files[1].hash == "" {
		return nil
	}
	start, count := len(p.Changes), p.Maps
	if local && files[0].hash == "" && emptyRawmap(files[1].src) {
		return p.record(files[1].src, files[1].hash, "", "", "Maps")
	}
	for n := 0; ; n++ {
		name := "rawmap"
		if n == 1 {
			name += " (previous)"
		} else if n > 1 {
			name += fmt.Sprintf(" (previous %d)", n)
		}
		conflict, matched, occupied := false, false, false
		for i := range files {
			f := &files[i]
			f.dst = filepath.Join(p.data, "rawmaps", name+f.ext)
			h, err := p.effectiveFileHash(f.dst)
			if err != nil {
				return err
			}
			f.existing = h
			if h != "" {
				switch {
				case f.hash == "":
					occupied = true
				case h == f.hash:
					matched = true
				default:
					conflict = true
				}
			}
		}
		// An extra destination file is harmless only when the other
		// member matches. Never pair an orphan with an unrelated file.
		if !conflict && (!occupied || matched) {
			break
		}
		if !local {
			return nil
		}
	}
	// Stage the original ZIP first so generating an updated companion never
	// takes its name. Journal both destinations before retiring either source.
	for _, f := range files {
		if f.hash == "" || f.existing != "" {
			continue
		}
		cp := p.checkpoint()
		if err := p.stageDocument(f.src, f.dst, "Maps", f.ext == ".zip", pins, true); err != nil {
			p.rollback(cp)
			p.skipItem(filepath.Base(f.src), f.src, err)
		}
		if _, staged := p.hasActiveStaged(f.dst); !staged {
			if err := p.record(f.dst, "", f.hash, f.src, "Maps"); err != nil {
				return err
			}
		}
	}
	if local {
		for _, f := range files {
			if f.hash != "" {
				if err := p.record(f.src, f.hash, "", "", "Maps"); err != nil {
					return err
				}
			}
		}
	}
	if len(p.Changes) > start {
		p.Maps = count + 1
		item := p.describeItem("Rawmap", "rawmap", filepath.Join(home, "rawmap.json"))
		for _, c := range p.Changes[start:] {
			if c.Item != nil && c.Item.VanillaReason != "" {
				item.VanillaReason = c.Item.VanillaReason
			}
		}
		p.markItem(item, start)
	}
	return nil
}
