package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"maps"
	"slices"
	"strings"
)

// The "snapmap-plus" member a map or prefab carries. The product reads and writes format 3 only, whose rows name
// units by root: an object or asset root, supportRoot for what travels with placed objects, mapRoot for the
// whole mod. The installer brings a file of format 1 (releases), of
// format 2 (unreleased builds) or with a prefab's "snapmapPlus" block to format 3; a format 2 member is earlier
// by its format alone, whatever its rows say.
const (
	carrierKey        = "snapmap-plus"
	carrierKeyEarlier = "snapmapPlus" // a prefab's block before format 3, read only
	carrierFormat     = 3
	mapRoot           = "map"
	supportRoot       = "support"
)

func retiredRoot(root string) bool {
	return strings.HasPrefix(strings.ToLower(root), "rule/")
}

func isRuleRoot(root string) bool { return root == mapRoot || retiredRoot(root) }

// Remove obsolete selections before shape conversion. A support unit left
// alone by this operation must never turn into a whole-map selection.
func stripRetiredRoots(row earlierObject) (changed, keep bool) {
	for _, key := range []string{"roots", "names", "unavailable"} {
		if row[key] == nil {
			continue
		}
		roots, err := documentStrings(row[key])
		if err != nil {
			continue
		}
		filtered := slices.DeleteFunc(roots, retiredRoot)
		if len(filtered) != len(roots) {
			changed = true
			row[key] = quoteDocumentStrings(filtered)
			if key == "unavailable" && len(filtered) == 0 {
				delete(row, key)
			}
		}
		for _, s := range filtered {
			keep = keep || s != supportRoot
		}
	}
	for _, key := range []string{"units", "objects"} {
		if row[key] == nil {
			continue
		}
		units, err := readDocumentUnits(row[key])
		if err != nil {
			continue
		}
		before := len(units)
		for root := range units {
			if retiredRoot(root) {
				delete(units, root)
			} else if root != supportRoot {
				keep = true
			}
		}
		if len(units) != before {
			changed = true
			row[key] = quoteDocumentUnits(units)
		}
	}
	return changed, keep || string(row["attached"]) == "true" || row["whole"] != nil
}

func isNonObjectRoot(root string) bool {
	return isRuleRoot(root) || root == supportRoot
}

func currentCarrierFormat(format int) bool { return format == 2 || format == carrierFormat }

// The row members only format 2 wrote. The product reads no row that has one.
var retiredRowMembers = []string{"names", "attached", "objects", "whole"}

// A carrier can contain retired selections even at format 3.
func retiredRows(raw json.RawMessage) bool {
	var rows []earlierObject
	if json.Unmarshal(raw, &rows) != nil {
		return false
	}
	for _, row := range rows {
		if changed, _ := stripRetiredRoots(row); changed {
			return true
		}
		for _, k := range retiredRowMembers {
			if row[k] != nil {
				return true
			}
		}
	}
	return false
}

// What a row asks for: the placed names it lists and whether it uses the map root. A format 3 row lists both in
// "roots"; format 2 listed the names in "names" and said "attached" for the map root.
func rowRoots(row earlierObject) ([]string, bool, error) {
	var listed []string
	var err error
	usesMap := false
	if raw := row["roots"]; raw != nil {
		if listed, err = documentStrings(raw); err != nil {
			return nil, false, fmt.Errorf("invalid saved mod roots")
		}
	} else {
		if raw := row["names"]; raw != nil {
			if listed, err = documentStrings(raw); err != nil {
				return nil, false, fmt.Errorf("invalid earlier object names")
			}
		}
		if raw := row["attached"]; raw != nil && json.Unmarshal(raw, &usesMap) != nil {
			return nil, false, fmt.Errorf("invalid earlier attachment")
		}
	}
	names := []string{}
	for _, s := range listed {
		if s == mapRoot {
			usesMap = true
		} else if !retiredRoot(s) {
			names = append(names, s)
		}
	}
	return names, usesMap, nil
}

// Roots in a pinned row are object keys. Decoding those into a Go map with
// encoding/json would coalesce distinct single-byte names into the same key.
func readDocumentUnits(raw json.RawMessage) (map[string]string, error) {
	fields, err := configMembers(raw)
	if err != nil {
		return nil, err
	}
	units := make(map[string]string, len(fields))
	for _, f := range fields {
		name := documentString(earlierJSONString.Find(raw[f.start:f.value]))
		value := raw[f.value:f.end]
		if value[0] != '"' && string(value) != "null" {
			return nil, fmt.Errorf("expected a unit hash")
		}
		units[name] = documentString(value)
	}
	return units, nil
}

func quoteDocumentUnits(units map[string]string) json.RawMessage {
	out := []byte{'{'}
	for i, key := range slices.Sorted(maps.Keys(units)) {
		if i > 0 {
			out = append(out, ',')
		}
		out = append(out, quoteDocumentString(key)...)
		out = append(out, ':')
		out = append(out, quoteDocumentString(units[key])...)
	}
	return append(out, '}')
}

// A pinned row's unit hashes by root. Format 3 says "units"; format 2 said "objects" for the objects' units and
// "whole" for the whole mod's, which is read as the unit of the map root.
func rowUnits(row earlierObject) (map[string]string, error) {
	units := map[string]string{}
	key := "units"
	if row[key] == nil {
		key = "objects"
	}
	if raw := row[key]; raw != nil {
		trimmed := strings.TrimSpace(string(raw))
		if trimmed != "null" && trimmed != "[]" {
			var err error
			if units, err = readDocumentUnits(raw); err != nil {
				return nil, fmt.Errorf("invalid saved mod units")
			}
		}
	}
	for root := range units {
		if retiredRoot(root) {
			delete(units, root)
		}
	}
	if raw := row["whole"]; raw != nil && row["units"] == nil {
		var h string
		if json.Unmarshal(raw, &h) != nil {
			return nil, fmt.Errorf("invalid saved whole-mod unit")
		}
		// A legacy whole unit next to an object carries its shared support unless attached.
		attached := false
		if ar := row["attached"]; ar != nil {
			_ = json.Unmarshal(ar, &attached)
		}
		target := mapRoot
		if len(units) > 0 && !attached {
			target = supportRoot
		}
		if units[target] == "" {
			units[target] = h
		}
	}
	return units, nil
}

// Format 3 lists local selections in roots and pinned content in units.
func currentRowShape(row earlierObject) (earlierObject, error) {
	if changed, keep := stripRetiredRoots(row); changed && !keep {
		return nil, nil
	}
	names, usesMap, err := rowRoots(row)
	if err != nil {
		return nil, err
	}
	if string(row["local"]) == "true" {
		// Some sidecars mix local names and an old pinned-unit table.
		// Keep the roots, but no earlier member may reach the runtime.
		if row["roots"] == nil && row["names"] == nil && row["objects"] != nil {
			if units, err := rowUnits(row); err == nil {
				for _, root := range slices.Sorted(maps.Keys(units)) {
					if root != supportRoot && root != mapRoot {
						names = append(names, root)
					}
				}
			}
		}
		if row["roots"] == nil && (row["names"] != nil || row["attached"] != nil || len(names) != 0) {
			roots := []string{}
			if usesMap {
				roots = append(roots, mapRoot)
			}
			row["roots"] = quoteDocumentStrings(append(roots, names...))
		}
		for _, key := range retiredRowMembers {
			delete(row, key)
		}
		return row, nil
	}
	if row["objects"] != nil || row["whole"] != nil {
		units, err := rowUnits(row)
		if err != nil {
			return nil, err
		}
		row["units"] = quoteDocumentUnits(units)
		delete(row, "objects")
		delete(row, "whole")
	}
	var missing []string
	if raw := row["unavailable"]; raw != nil {
		if missing, err = documentStrings(raw); err != nil {
			return nil, fmt.Errorf("invalid saved unavailable roots")
		}
		renamed := false
		for i, s := range missing {
			if s == "*" {
				missing[i], renamed = mapRoot, true
			}
		}
		if renamed {
			row["unavailable"] = quoteDocumentStrings(missing)
		}
	}
	if row["names"] != nil || row["attached"] != nil || row["roots"] != nil {
		units, err := rowUnits(row)
		if err != nil {
			return nil, err
		}
		places := false
		for root := range units {
			places = places || !isNonObjectRoot(root)
		}
		for _, s := range missing {
			places = places || !isNonObjectRoot(s)
		}
		delete(row, "names")
		delete(row, "attached")
		delete(row, "roots")
		var outRoots []string
		if usesMap && units[mapRoot] == "" && places {
			outRoots = append(outRoots, mapRoot)
		}
		if len(outRoots) > 0 {
			row["roots"] = quoteDocumentStrings(outRoots)
		}
	}
	return row, nil
}

// The members of a row in the order the product writes them; any other member follows, sorted.
var rowMemberOrder = []string{"mod", "name", "size", "local", "units", "unavailable", "roots", "modules", "choices", "labels"}

func orderedRowJSON(row earlierObject) json.RawMessage {
	var b bytes.Buffer
	b.WriteByte('{')
	write := func(k string) {
		if b.Len() > 1 {
			b.WriteByte(',')
		}
		b.Write(pinJSON(k))
		b.WriteByte(':')
		b.Write(pinJSON(row[k]))
	}
	known := map[string]bool{}
	for _, k := range rowMemberOrder {
		known[k] = true
		if _, ok := row[k]; ok {
			write(k)
		}
	}
	for _, k := range slices.Sorted(maps.Keys(row)) {
		if !known[k] {
			write(k)
		}
	}
	b.WriteByte('}')
	return b.Bytes()
}

// Put every row of a block in the format 3 shape, its members in the product's order.
func currentBlockRowsMode(block earlierObject, recoverable bool) error {
	raw := block["mods"]
	if raw == nil {
		return nil
	}
	var rows []json.RawMessage
	if err := json.Unmarshal(raw, &rows); err != nil {
		if recoverable {
			delete(block, "mods")
			return nil
		}
		return err
	}
	out := make([]json.RawMessage, 0, len(rows))
	for _, r := range rows {
		var row earlierObject
		if json.Unmarshal(r, &row) != nil || row == nil {
			if recoverable {
				continue
			}
			out = append(out, r)
			continue
		}
		if row[dropRowSentinelKey] != nil {
			out = append(out, r)
			continue
		}
		next, err := currentRowShape(row)
		if err != nil {
			if recoverable {
				continue
			}
			return err
		}
		if next == nil {
			continue
		}
		out = append(out, orderedRowJSON(next))
	}
	block["mods"] = pinJSON(out)
	return nil
}

// A file is a prefab when the engine typed it one, when it has the earlier prefab key, or when its member holds a
// "description" part: every prefab block has one, even empty, and a map's member never does. A module prefab is
// typed idSnapMap, so the type alone does not tell it from a map.
func isPrefabRoot(root earlierObject) bool {
	if pinString(root, "~type") == "idSnapEntityPrefab" || root[carrierKeyEarlier] != nil {
		return true
	}
	var block earlierObject
	return json.Unmarshal(root[carrierKey], &block) == nil && block["description"] != nil
}

// A prefab member written has its description and tags, empty when it had none.
func prefabParts(block earlierObject) {
	if block["description"] == nil {
		block["description"] = json.RawMessage(`""`)
	}
	if block["tags"] == nil {
		block["tags"] = json.RawMessage("[]")
	}
}
