package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"slices"
	"strconv"
	"strings"
)

// These are the intrinsic Grid Room names and dimensions accepted by sh_grid_parse_name.
func vanillaGridRoom(name string) bool {
	rest, found := strings.CutPrefix(name, "maps/modules/smpgrid/v1/")
	if !found {
		return false
	}
	kind, size, ok := strings.Cut(rest, "/")
	values := strings.Split(strings.TrimSuffix(size, ".decl"), "_")
	if !ok || kind != "m" && kind != "c" || len(values) != 3 {
		return false
	}
	low, high := [3]int{864, 272, 432}, [3]int{65342, 62846, 32767}
	if kind == "c" {
		low, high = [3]int{416, 416, 304}, [3]int{65406, 65406, 32767}
	}
	for i, s := range values {
		n, e := strconv.Atoi(s)
		if e != nil || strconv.Itoa(n) != s || n < low[i] || n > high[i] {
			return false
		}
	}
	return true
}

// The last membership group is global. Portal slots are attributed by their door's or frame's module.
func (g *vanillaLinks) instances(raw []byte, root earlierObject, o *vanillaOwners) ([]byte, error) {
	var instances []struct{ ModuleName, EnvironmentName string }
	if err := json.Unmarshal(earlierJSONText(raw), &instances); err != nil || instances == nil {
		return nil, fmt.Errorf("invalid module instances")
	}
	g.modules = len(instances)
	var clearEnv map[int]bool
	for i, m := range instances {
		if !vanillaGridRoom(m.ModuleName) {
			missing, e := o.unavailable("snapmodule", m.ModuleName)
			if e != nil {
				return nil, e
			}
			if missing {
				if g.removedModules == nil {
					g.removedModules = map[int]bool{}
				}
				g.removedModules[i] = true
				continue
			}
		}
		if m.EnvironmentName != "" {
			missing, e := o.unavailable("env", m.EnvironmentName)
			if e != nil {
				return nil, e
			}
			if missing {
				if clearEnv == nil {
					clearEnv = map[int]bool{}
				}
				clearEnv[i] = true
			}
		}
	}
	if len(g.removedModules) == 0 && len(clearEnv) == 0 {
		return raw, nil
	}
	if len(g.removedModules) > 0 && len(g.removedModules) == g.modules {
		return nil, fmt.Errorf("the map has no surviving room")
	}
	if len(g.removedModules) > 0 {
		groups := map[int]int{}
		if rawMembers := root["instanceEntities"]; rawMembers != nil && !bytes.Equal(bytes.TrimSpace(rawMembers), []byte("null")) {
			var members struct{ KeyValues, Values []int }
			if json.Unmarshal(rawMembers, &members) != nil {
				return nil, fmt.Errorf("cannot establish native room membership")
			}
			if len(members.KeyValues) > 0 || len(members.Values) > 0 {
				if len(members.KeyValues) != g.modules+2 || members.KeyValues[0] != 0 || members.KeyValues[g.modules+1] != len(members.Values) || !slices.IsSorted(members.KeyValues) {
					return nil, fmt.Errorf("cannot establish native room membership")
				}
				for i := 0; i <= g.modules; i++ {
					for _, id := range members.Values[members.KeyValues[i]:members.KeyValues[i+1]] {
						if id < 0 {
							continue
						}
						if prev, ok := groups[id]; ok {
							if g.removedModules[i] {
								groups[id] = i
								g.removed[id] = true
							} else if g.removedModules[prev] {
								g.removed[id] = true
							}
							continue
						}
						groups[id] = i
						if g.removedModules[i] {
							g.removed[id] = true
						}
					}
				}
			}
		}
		if rawPortals := root["doorsAndCaps"]; rawPortals != nil && !bytes.Equal(bytes.TrimSpace(rawPortals), []byte("null")) {
			var portals struct{ PortalDoors, PortalFrames []int }
			if json.Unmarshal(rawPortals, &portals) == nil {
				n := max(len(portals.PortalDoors), len(portals.PortalFrames))
				for i := 0; i < n; i++ {
					group, exists := -1, false
					if i < len(portals.PortalDoors) {
						if grp, ok := groups[portals.PortalDoors[i]]; ok && grp < g.modules {
							group, exists = grp, true
						}
					}
					if !exists && i < len(portals.PortalFrames) {
						if grp, ok := groups[portals.PortalFrames[i]]; ok && grp < g.modules {
							group, exists = grp, true
						}
					}
					if exists && g.removedModules[group] {
						if g.removedPortals == nil {
							g.removedPortals = map[int]bool{}
						}
						g.removedPortals[i] = true
					}
				}
			}
		}
	}
	return vanillaArray(raw, func(i int, v []byte) ([]byte, error) {
		if g.removedModules[i] {
			return nil, nil
		}
		if clearEnv[i] {
			return vanillaObject(v, func(k string, val []byte) ([]byte, error) {
				if strings.EqualFold(k, "environmentName") {
					return nil, nil
				}
				return val, nil
			})
		}
		return v, nil
	})
}
