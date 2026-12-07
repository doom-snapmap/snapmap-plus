package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"maps"
	"slices"
	"strconv"
	"strings"
)

func (o *vanillaOwners) harvestVariables(root earlierObject) {
	raw := root["variables"]
	if raw == nil {
		return
	}
	var variables earlierObject
	if json.Unmarshal(raw, &variables) != nil || variables["string"] == nil {
		return
	}
	var rows []json.RawMessage
	if json.Unmarshal(variables["string"], &rows) != nil {
		return
	}
	carriers := map[string]*earlierCarrier{}
	for _, rawRow := range rows {
		var row earlierVariable
		if json.Unmarshal(rawRow, &row) != nil || row.Info.Type != "snapVarInfo_t" {
			continue
		}
		name := row.Info.Name
		switch {
		case earlierRowName.MatchString(name):
			var modRow earlierObject
			if json.Unmarshal([]byte(row.InitialValue), &modRow) == nil && modRow != nil {
				_ = o.row(modRow)
			}
		case strings.HasPrefix(name, "smpkg."):
			if err := addEarlierCarrier(carriers, name, row.InitialValue); err != nil {
				if fields := earlierCarrierName.FindStringSubmatch(name); fields != nil {
					o.addCarrierFallback(fields[1], fields[4])
				}
			}
		}
	}
	if len(carriers) > 0 {
		_, _ = o.carried(root, carriers, nil)
	}
}

func isVanillaModRowVariable(name, value string) bool {
	if !earlierRowName.MatchString(name) {
		return false
	}
	var row earlierObject
	if json.Unmarshal([]byte(value), &row) != nil || row == nil {
		return false
	}
	return earlierID.MatchString(pinString(row, "id")) || pinString(row, "mod") != ""
}

// Project only a recognized earlier map. The caller decides where to keep the separate copy.
func projectVanillaMap(original []byte, pins *earlierPins) ([]byte, error) {
	raw := bytes.TrimPrefix(original, []byte{0xef, 0xbb, 0xbf})
	view := earlierJSONText(raw)
	var root earlierObject
	if err := json.Unmarshal(view, &root); err != nil {
		return nil, err
	}
	kind := pinString(root, "~type")
	if kind != "" && kind != "idSnapMap" || kind == "" && (root["instances"] == nil || root["entities"] == nil || root["instanceEntities"] == nil || root["version"] == nil) {
		return nil, fmt.Errorf("expected a native SnapMap map")
	}
	if !hasHistoricalEvidence(raw, nil, pins) {
		return nil, fmt.Errorf("no recognized earlier map content")
	}
	owners := vanillaOwners{names: map[string]bool{}, ids: map[string]bool{}}
	if pins != nil {
		owners.doom = pins.doom
		if pins.placements != nil {
			for name := range pins.placements.byName {
				owners.names[name] = true
			}
		}
	}
	owners.harvestVariables(root)
	if member := root["snapmap-plus"]; member != nil {
		var block struct {
			Format int
			Mods   []json.RawMessage
		}
		if json.Unmarshal(member, &block) != nil || (block.Format != 1 && !currentCarrierFormat(block.Format)) {
			return nil, fmt.Errorf("unsupported map mod metadata")
		}
		for _, rawRow := range block.Mods {
			var r earlierObject
			if json.Unmarshal(rawRow, &r) == nil && r != nil {
				_ = owners.row(r)
			}
		}
	}
	g := vanillaLinks{removed: map[int]bool{}, modules: -1}
	changes := map[string][]byte{"snapmap-plus": nil}
	source := func(key string) ([]byte, error) {
		a, b, _, err := earlierMemberSpan(raw, key)
		if err != nil || a == b {
			return nil, err
		}
		return raw[a:b], nil
	}
	vars, err := source("variables")
	if err != nil {
		return nil, err
	}
	if vars != nil {
		v, err := vanillaVariables(vars, raw, &owners, &g)
		if err != nil {
			return nil, err
		}
		changes["variables"] = v
	}
	instances, err := source("instances")
	if err != nil {
		return nil, err
	}
	if instances != nil {
		next, err := g.instances(instances, root, &owners)
		if err != nil {
			return nil, err
		}
		changes["instances"] = next
	}
	entities, err := source("entities")
	if err != nil {
		return nil, err
	}
	if entities != nil {
		seen := map[int]bool{}
		value, err := vanillaArray(entities, func(i int, row []byte) ([]byte, error) { return owners.entityResilient(i, row, &g, seen) })
		if err != nil {
			return nil, err
		}
		changes["entities"] = value
	}
	out, err := vanillaObject(raw, func(k string, v []byte) ([]byte, error) {
		if val, ok := changes[k]; ok {
			return val, nil
		}
		if len(g.removed) != 0 || g.variables != nil || len(g.removedModules) != 0 {
			return g.table(k, v)
		}
		return v, nil
	})
	if err != nil {
		return nil, err
	}
	if bytes.Equal(raw, out) {
		return nil, fmt.Errorf("map has no removable earlier content")
	}
	if len(raw) != len(original) {
		out = append([]byte{0xef, 0xbb, 0xbf}, out...)
	}
	return out, nil
}

// Strip only the unavailable mod rows and individual removed roots from a partially recovered map,
// keeping the migrated "snapmap-plus" block, variables, and every resolved mod's placements intact.
func stripUnavailableFromMap(doc []byte, unavailableRows []earlierObject, missingRoots []string, protectedNames, protectedIDs map[string]bool, pins *earlierPins) ([]byte, error) {
	if len(unavailableRows) == 0 && len(missingRoots) == 0 {
		return doc, nil
	}
	raw := bytes.TrimPrefix(doc, []byte{0xef, 0xbb, 0xbf})
	view := earlierJSONText(raw)
	var root earlierObject
	if err := json.Unmarshal(view, &root); err != nil {
		return nil, err
	}
	owners := vanillaOwners{
		names:        map[string]bool{},
		ids:          map[string]bool{},
		protected:    protectedNames,
		protectedIDs: protectedIDs,
	}
	if pins != nil {
		owners.doom = pins.doom
	}
	for _, r := range unavailableRows {
		_ = owners.row(r)
		if id := pinString(r, "id"); earlierID.MatchString(id) {
			salt := strings.ToLower(earlierSalt(id))
			if !protectedIDs[salt] {
				owners.ids[salt] = true
			}
		}
	}
	for _, name := range missingRoots {
		low := strings.ToLower(strings.TrimSpace(name))
		if low != "" && !isNonObjectRoot(low) {
			owners.names[low] = true
		}
	}
	g := vanillaLinks{removed: map[int]bool{}, modules: -1}
	changes := map[string][]byte{}
	source := func(key string) ([]byte, error) {
		a, b, _, err := earlierMemberSpan(raw, key)
		if err != nil || a == b {
			return nil, err
		}
		return raw[a:b], nil
	}
	instances, err := source("instances")
	if err != nil {
		return nil, err
	}
	if instances != nil {
		next, err := g.instances(instances, root, &owners)
		if err != nil {
			return nil, err
		}
		if !bytes.Equal(next, instances) {
			changes["instances"] = next
		}
	}
	entities, err := source("entities")
	if err != nil {
		return nil, err
	}
	if entities != nil {
		seen := map[int]bool{}
		value, err := vanillaArray(entities, func(i int, row []byte) ([]byte, error) { return owners.entityResilient(i, row, &g, seen) })
		if err != nil {
			return nil, err
		}
		if !bytes.Equal(value, entities) {
			changes["entities"] = value
		}
	}
	if len(changes) == 0 && len(g.removed) == 0 && len(g.removedModules) == 0 {
		return doc, nil
	}
	out, err := vanillaObject(raw, func(k string, v []byte) ([]byte, error) {
		if val, ok := changes[k]; ok {
			return val, nil
		}
		if len(g.removed) != 0 || len(g.removedModules) != 0 {
			return g.table(k, v)
		}
		return v, nil
	})
	if err != nil {
		return nil, err
	}
	if len(raw) != len(doc) {
		out = append([]byte{0xef, 0xbb, 0xbf}, out...)
	}
	return out, nil
}

// Always mark all smpbind.* and smpref.* prototype variables for removal, and tolerantly harvest
// any intact binding records into owners.byAlias without ever failing recovery.
func vanillaPrototype(vars []earlierVariable, _ []byte, owners *vanillaOwners) (map[string]bool, error) {
	active := map[string]bool{}
	type bindSet struct {
		chunks  []string
		count   int
		damaged bool
	}
	sets := map[string]*bindSet{}
	for _, v := range vars {
		if v.Info.Type != "snapVarInfo_t" {
			continue
		}
		if m := prototypeReference.FindStringSubmatch(v.Info.Name); m != nil {
			active[v.Info.Name] = true
			var r struct {
				ID string
			}
			if json.Unmarshal(prototypeBody(v.InitialValue, m[1]), &r) == nil && earlierID.MatchString(r.ID) {
				owners.addID(r.ID)
			}
			continue
		}
		if strings.HasPrefix(v.Info.Name, "smpref.") {
			active[v.Info.Name] = true
			continue
		}
		if m := prototypeBinding.FindStringSubmatch(v.Info.Name); m != nil {
			active[v.Info.Name] = true
			i, ei := strconv.Atoi(m[1])
			n, en := strconv.Atoi(m[2])
			hash := m[3]
			if ei != nil || en != nil || n <= 0 || n > len(vars) || i < 0 || i >= n {
				continue
			}
			s := sets[hash]
			if s == nil {
				s = &bindSet{chunks: make([]string, n)}
				sets[hash] = s
			}
			if len(s.chunks) != n || s.chunks[i] != "" {
				s.damaged = true
				continue
			}
			s.chunks[i] = v.InitialValue
			s.count++
			continue
		}
		if strings.HasPrefix(v.Info.Name, "smpbind.") {
			active[v.Info.Name] = true
		}
	}
	for _, hash := range slices.Sorted(maps.Keys(sets)) {
		s := sets[hash]
		if s.damaged || s.count != len(s.chunks) || len(s.chunks) == 0 {
			continue
		}
		body := prototypeBody(strings.Join(s.chunks, ""), hash)
		if len(body) >= 8 && string(body[:7]) == "SMPBIND" && body[7] <= 2 {
			owners.bindings(body)
		}
	}
	return active, nil
}

func vanillaVariables(raw, original []byte, owners *vanillaOwners, g *vanillaLinks) ([]byte, error) {
	var variables earlierObject
	if err := json.Unmarshal(earlierJSONText(raw), &variables); err != nil {
		return nil, err
	}
	if variables["string"] == nil {
		return raw, nil
	}
	var values []json.RawMessage
	if err := json.Unmarshal(variables["string"], &values); err != nil {
		return nil, err
	}
	vars := make([]earlierVariable, len(values))
	for i, v := range values {
		_ = json.Unmarshal(v, &vars[i])
	}
	proto, err := vanillaPrototype(vars, original, owners)
	if err != nil {
		return nil, err
	}
	count := 0
	next := make([]int, len(vars))
	for i, v := range vars {
		drop := v.Info.Type == "snapVarInfo_t" && (historicalVariable(v.Info.Name, v.InitialValue) || isVanillaModRowVariable(v.Info.Name, v.InitialValue) || earlierStampName.MatchString(v.Info.Name) && v.InitialValue == "" || proto[v.Info.Name])
		if drop {
			next[i] = -1
		} else {
			next[i] = count
			count++
		}
	}
	if count == len(vars) {
		return raw, nil
	}
	g.variables = next
	return vanillaObject(raw, func(k string, v []byte) ([]byte, error) {
		switch k {
		case "string":
			return vanillaArray(v, func(i int, item []byte) ([]byte, error) {
				if next[i] < 0 {
					return nil, nil
				}
				return item, nil
			})
		case "allocCount":
			counts, err := vanillaInts(v)
			if err != nil {
				return v, nil
			}
			for len(counts) <= 4 {
				counts = append(counts, 0)
			}
			counts[4] = count
			return pinJSON(counts), nil
		}
		return v, nil
	})
}
