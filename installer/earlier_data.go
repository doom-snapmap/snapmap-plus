package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

func convertEarlierData(doom, data string) error {
	plan, cleanup, err := preparePlayerMigration(doom, data, "")
	defer cleanup()
	if err != nil {
		return err
	}
	return plan.commit()
}

func convertEarlierJSON(original, side []byte) ([]byte, bool, error) {
	return convertEarlierJSONWithRows(original, side, nil)
}

type migratedDocument struct {
	body    []byte
	changed bool
	vanilla bool
}

func (pins *earlierPins) migrateDocument(original, side []byte, stage string) (migratedDocument, error) {
	out, changed, err := convertEarlierPinnedJSON(original, side, pins)
	if err == nil {
		return migratedDocument{body: out, changed: changed}, nil
	}
	var missing *missingEarlierPins
	var prototype unavailablePrototype
	if !errors.As(err, &missing) && !errors.As(err, &prototype) {
		return migratedDocument{}, err
	}
	if stage == "Maps" && exportStage(original, side) == "Maps" {
		if missing != nil && missing.cause != nil && !errors.Is(missing.cause, os.ErrNotExist) && !errors.Is(missing.cause, errEarlierBlobMismatch) {
			return migratedDocument{}, missing.cause
		}
		if missing != nil && pins != nil {
			recovered, ok, rerr := convertRecoverableMap(original, side, pins)
			if rerr != nil {
				return migratedDocument{}, rerr
			}
			if ok {
				return migratedDocument{body: recovered, changed: true, vanilla: false}, nil
			}
		}
		out, err = projectVanillaMap(original, pins)
		if err != nil {
			return migratedDocument{}, err
		}
		return migratedDocument{body: out, changed: true, vanilla: true}, nil
	}
	if missing != nil {
		if e := pins.preserveAvailable(missing.rows, missing); e != nil {
			return migratedDocument{}, e
		}
	}
	return migratedDocument{}, err
}

func convertEarlierPinnedJSON(original, side []byte, pins *earlierPins) ([]byte, bool, error) {
	if pins == nil || pins.placements == nil || pins.placements.plan == nil || !under(pins.placements.plan.work, pins.output) {
		return convertPinnedDocument(original, side, pins)
	}
	// Stage each document separately so a failed conversion can discard its files.
	stage, err := os.MkdirTemp(pins.placements.plan.work, "document-*")
	if err != nil {
		return nil, false, err
	}
	defer os.RemoveAll(stage)
	output, content := pins.output, pins.content
	pins.output, pins.content = stage, map[string]string{}
	out, changed, err := convertPinnedDocument(original, side, pins)
	staged := pins.content
	pins.output, pins.content = output, content
	if err != nil {
		return nil, false, err
	}
	for name, src := range staged {
		if err := pins.promoteStagedUnit(stage, name, src); err != nil {
			return nil, false, err
		}
	}
	return out, changed, nil
}

func (pins *earlierPins) promoteStagedUnit(stage, name, src string) error {
	rel, err := filepath.Rel(stage, src)
	if err != nil || !filepath.IsLocal(rel) {
		return fmt.Errorf("invalid staged unit %s", name)
	}
	target := filepath.Join(pins.output, rel)
	hash := strings.TrimSuffix(filepath.Base(name), ".json")
	if existing, err := migrationFileHash(target); err != nil {
		return err
	} else if existing == "" {
		if err = os.MkdirAll(filepath.Dir(target), 0755); err != nil {
			return err
		}
		if err = os.Rename(src, target); err != nil {
			if cerr := copyFile(src, target); cerr != nil {
				return err
			}
			_ = os.Remove(src)
		}
	} else if existing != hash {
		return fmt.Errorf("different temporary unit content at %s", name)
	}
	pins.content[name] = target
	return nil
}

const dropRowSentinelKey = "__smp_drop__"

func convertRecoverableMap(original, side []byte, pins *earlierPins) ([]byte, bool, error) {
	if pins == nil {
		return nil, false, nil
	}
	useStage := pins.placements != nil && pins.placements.plan != nil && under(pins.placements.plan.work, pins.output)
	var stage string
	var origOutput string
	var origContent map[string]string
	if useStage {
		var err error
		stage, err = os.MkdirTemp(pins.placements.plan.work, "document-*")
		if err != nil {
			return nil, false, err
		}
		defer os.RemoveAll(stage)
		origOutput, origContent = pins.output, pins.content
		pins.output, pins.content = stage, map[string]string{}
	} else {
		// Isolate unit files even outside a migrationPlan (e.g. direct migrateDocument calls) so a 0-resolved fallback leaves output clean.
		var err error
		stage, err = os.MkdirTemp("", "snapmap-recover-*")
		if err != nil {
			return nil, false, err
		}
		defer os.RemoveAll(stage)
		origOutput, origContent = pins.output, pins.content
		pins.output, pins.content = stage, map[string]string{}
	}
	restore := func() map[string]string {
		staged := pins.content
		pins.output, pins.content = origOutput, origContent
		return staged
	}

	var added earlierGlobalNames
	var unavailableRows []earlierObject
	var missingRoots []string
	protectedNames := map[string]bool{}
	protectedIDs := map[string]bool{}
	resolvedAny := false
	usedFallback := false

	resolve := func(row earlierObject) (earlierObject, error) {
		res, err := pins.resolveRowRecoverable(row, &added)
		if err != nil {
			var missing *missingEarlierPins
			if errors.As(err, &missing) && (missing.cause == nil || errors.Is(missing.cause, os.ErrNotExist) || errors.Is(missing.cause, errEarlierBlobMismatch)) {
				unavailableRows = append(unavailableRows, row)
				return earlierObject{dropRowSentinelKey: pinJSON(true)}, nil
			}
			return nil, err
		}
		resolvedAny = true
		if res.fallback {
			usedFallback = true
		}
		if res.origID != "" {
			low := strings.ToLower(res.origID)
			protectedIDs[low] = true
			protectedIDs[strings.ReplaceAll(low, "-", "_")] = true
		}
		if res.salt != "" {
			protectedIDs[strings.ToLower(res.salt)] = true
		}
		for _, n := range res.resolvedNames {
			if low := strings.ToLower(strings.TrimSpace(n)); low != "" {
				protectedNames[low] = true
			}
		}
		missingRoots = append(missingRoots, res.missingNames...)
		return res.row, nil
	}
	carried := func(root earlierObject, deliveries map[string]*earlierCarrier, ids map[string]string) ([]json.RawMessage, error) {
		rows, err := pins.pinEarlierDeliveries(root, deliveries, ids, &added)
		if err == nil && len(rows) > 0 {
			resolvedAny = true
		}
		return rows, err
	}

	out, _, err := convertEarlierMapContent(original, side, resolve, carried, nil)
	if err != nil {
		restore()
		return nil, false, err
	}

	// Filter dropped rows out of "snapmap-plus".mods and protect any already-current surviving rows.
	rawBlock, err := earlierMemberValue(out, carrierKey)
	if err != nil {
		restore()
		return nil, false, err
	}
	var surviving int
	if rawBlock != nil {
		var block earlierObject
		if err = json.Unmarshal(rawBlock, &block); err != nil || block == nil {
			restore()
			return nil, false, fmt.Errorf("unreadable Snapmap+ map member")
		}
		if block["mods"] != nil {
			var rows []earlierObject
			if err = json.Unmarshal(block["mods"], &rows); err != nil {
				restore()
				return nil, false, err
			}
			kept := make([]earlierObject, 0, len(rows))
			for _, r := range rows {
				if r[dropRowSentinelKey] != nil {
					continue
				}
				kept = append(kept, r)
				mod := pinString(r, "mod")
				if mod != "" && mod != carrierKey {
					surviving++
					protectedIDs[strings.ToLower(mod)] = true
				}
				if units, e := rowUnits(r); e == nil {
					for k := range units {
						if !isNonObjectRoot(k) {
							protectedNames[strings.ToLower(k)] = true
						}
					}
				}
			}
			if surviving > 0 && len(kept) != len(rows) {
				block["mods"] = pinJSON(kept)
				if err = currentBlockRows(block); err != nil {
					restore()
					return nil, false, err
				}
				out, err = earlierSetMember(out, carrierKey, pinJSON(block))
				if err != nil {
					restore()
					return nil, false, err
				}
			}
		}
	}

	if !resolvedAny && surviving == 0 {
		restore()
		return nil, false, nil
	}
	if surviving == 0 {
		// Every mod row was unavailable; let the caller project a clean vanilla map.
		restore()
		return nil, false, nil
	}

	next, err := added.placedReferences(out)
	if err != nil {
		restore()
		return nil, false, err
	}
	if len(unavailableRows) > 0 || len(missingRoots) > 0 {
		next, err = stripUnavailableFromMap(next, unavailableRows, missingRoots, protectedNames, protectedIDs, pins)
		if err != nil {
			restore()
			return nil, false, err
		}
	}
	if pins.placements != nil {
		next, err = pins.translatePlacements(original, next)
		if err != nil {
			restore()
			return nil, false, err
		}
	}

	staged := restore()
	for name, src := range staged {
		if err := pins.promoteStagedUnit(stage, name, src); err != nil {
			return nil, false, err
		}
	}
	if len(unavailableRows) > 0 || usedFallback {
		pins.partialRecovery = true
	}
	return next, true, nil
}
func convertPinnedDocument(original, side []byte, pins *earlierPins) ([]byte, bool, error) {
	if pins == nil {
		return convertEarlierJSON(original, side)
	}
	var added earlierGlobalNames
	resolve := func(row earlierObject) (earlierObject, error) {
		if prior, err := pins.restoreRetry(row, &added); err != nil || prior != nil {
			return prior, err
		}
		next, err := pins.row(row)
		if err != nil {
			return nil, err
		}
		for _, b := range pins.candidates[pinString(row, "bundle")] {
			if b.salt != pinString(next, "mod") {
				continue
			}
			for _, f := range b.added.files {
				if err := added.add(f); err != nil {
					return nil, err
				}
			}
		}
		return next, nil
	}
	carried := func(root earlierObject, deliveries map[string]*earlierCarrier, ids map[string]string) ([]json.RawMessage, error) {
		return pins.pinEarlierDeliveries(root, deliveries, ids, &added)
	}
	var checked []earlierObject
	check := func(rows []earlierObject) error {
		checked = append(checked, rows...)
		return pins.checkRows(rows)
	}
	out, changed, err := convertEarlierMapContent(original, side, resolve, carried, check)
	var missing *missingEarlierPins
	if errors.As(err, &missing) {
		missing.rows = checked
	}
	if err != nil {
		return nil, false, err
	}
	next, err := added.placedReferences(out)
	if err != nil {
		return nil, false, err
	}
	if pins.placements != nil {
		next, err = pins.translatePlacements(original, next)
	}
	return next, changed || !bytes.Equal(next, original), err
}

func convertEarlierJSONWithRows(original, side []byte, resolve earlierRowResolver) ([]byte, bool, error) {
	return convertEarlierMapContent(original, side, resolve, nil, nil)
}

func convertEarlierMapContent(original, side []byte, resolve earlierRowResolver, carried earlierCarriedResolver, check earlierRowCheck) ([]byte, bool, error) {
	ids := map[string]string{}
	if resolve != nil {
		convert := resolve
		resolve = func(row earlierObject) (earlierObject, error) {
			next, err := convert(row)
			if err != nil {
				return nil, err
			}
			var id, salt string
			_ = json.Unmarshal(row["id"], &id)
			_ = json.Unmarshal(next["mod"], &salt)
			if id != "" && salt != "" && id != salt {
				ids[id] = salt
			}
			return next, nil
		}
	}
	var root earlierObject
	if err := json.Unmarshal(earlierJSONText(bytes.TrimPrefix(original, []byte{0xef, 0xbb, 0xbf})), &root); err != nil || root == nil {
		if side == nil && !bytes.Contains(original, []byte(`"snapmap-plus"`)) && !bytes.Contains(original, []byte(`"snapmapPlus"`)) {
			return original, false, nil
		}
		return nil, false, fmt.Errorf("unreadable player document")
	}
	if err := earlierPrototypeDependency(original, root); err != nil {
		return nil, false, err
	}
	out, err := earlierVariables(original, root, carried, ids, check)
	if err != nil {
		return nil, false, err
	}
	if raw, ok := root["snapmap-plus"]; ok {
		converted, changed, err := earlierMapBlock(raw, resolve, check)
		if err != nil {
			return nil, false, err
		}
		if changed {
			out, err = earlierSetMember(out, "snapmap-plus", converted)
			if err != nil {
				return nil, false, err
			}
		}
	}
	// A prefab carries the map's member. One saved before format 3 has its block under "snapmapPlus", which is
	// always moved into the current "snapmap-plus" format 3 member.
	earlierKey := root[carrierKeyEarlier] != nil && root[carrierKey] == nil
	if knownPrefabSide(side) || earlierKey {
		member := carrierKey
		if earlierKey {
			member = carrierKeyEarlier
		}
		// The map branch above has already brought a current member's rows up to date in out.
		var block earlierObject
		if raw, err := earlierMemberValue(out, member); err != nil {
			return nil, false, err
		} else if raw != nil {
			if err = json.Unmarshal(raw, &block); err != nil || block == nil {
				return nil, false, fmt.Errorf("unreadable prefab block")
			}
		}
		rewrite := false
		if knownPrefabSide(side) {
			var kind string
			_ = json.Unmarshal(root["~type"], &kind)
			if kind != "idSnapEntityPrefab" && kind != "idSnapMap" {
				return nil, false, prefabMetadataConflict("metadata belongs to an unrecognized prefab; retained both files")
			}
			var metadata earlierObject
			if err := json.Unmarshal(bytes.TrimPrefix(side, []byte{0xef, 0xbb, 0xbf}), &metadata); err != nil || metadata == nil {
				return nil, false, fmt.Errorf("unreadable prefab metadata")
			}
			expected, err := earlierPrefabBlock(metadata)
			if err != nil {
				return nil, false, err
			}
			if _, err = earlierRows(expected, resolve, check); err != nil {
				return nil, false, err
			}
			if block == nil {
				block, rewrite = expected, true
			} else {
				// An interrupted update can leave both copies. Retire the sidecar only when they agree.
				if rewrite, err = mergePrefabBlock(block, expected); err != nil {
					return nil, false, err
				}
			}
		}
		if earlierKey {
			if _, err := earlierRows(block, resolve, check); err != nil {
				return nil, false, err
			}
			rewrite = true
		}
		if rewrite {
			block["format"] = pinJSON(carrierFormat)
			prefabParts(block)
			if err := currentBlockRows(block); err != nil {
				return nil, false, err
			}
			var err error
			if out, err = earlierDeleteMember(out, carrierKeyEarlier); err != nil {
				return nil, false, err
			}
			if out, err = earlierSetMember(out, carrierKey, pinJSON(block)); err != nil {
				return nil, false, err
			}
		}
	}
	out = earlierMapNamespaces(out, ids)
	return out, !bytes.Equal(out, original), nil
}
