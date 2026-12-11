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
	body          []byte
	changed       bool
	vanilla       bool
	vanillaReason string
	// A prefab recovered without its original builds: the earlier mods it no longer needs, DOOM's own files
	// providing what their rows named, and the ones whose content is not on this computer.
	stockMods   []string
	missingMods []string
}

func vanillaConversionReason(cause error) string {
	var missing *missingEarlierPins
	if errors.As(cause, &missing) {
		return missing.displayReason() + ". Kept the stock content."
	}
	return "Kept the stock content because " + strings.TrimSuffix(cause.Error(), ".") + "."
}

func extractDocumentRows(original, side []byte) []earlierObject {
	var rows []earlierObject
	addFrom := func(raw json.RawMessage) {
		if raw == nil {
			return
		}
		var block earlierObject
		if json.Unmarshal(raw, &block) != nil || block == nil || block["mods"] == nil {
			return
		}
		var list []json.RawMessage
		if json.Unmarshal(block["mods"], &list) != nil {
			return
		}
		for _, item := range list {
			var row earlierObject
			if json.Unmarshal(item, &row) == nil && row != nil {
				rows = append(rows, row)
			}
		}
	}
	var root earlierObject
	if json.Unmarshal(earlierJSONText(bytes.TrimPrefix(original, []byte{0xef, 0xbb, 0xbf})), &root) == nil && root != nil {
		addFrom(root[carrierKey])
		addFrom(root[carrierKeyEarlier])
	}
	if knownPrefabSide(side) {
		var meta earlierObject
		if json.Unmarshal(bytes.TrimPrefix(side, []byte{0xef, 0xbb, 0xbf}), &meta) == nil && meta != nil && meta["mods"] != nil {
			var list []json.RawMessage
			if json.Unmarshal(meta["mods"], &list) == nil {
				for _, item := range list {
					var row earlierObject
					if json.Unmarshal(item, &row) == nil && row != nil {
						rows = append(rows, row)
					}
				}
			}
		}
	}
	return rows
}

func sanitizeUnavailableRow(row earlierObject) (earlierObject, []string) {
	var extra []string
	if names, _, err := rowRoots(row); err == nil {
		for _, s := range names {
			if strings.TrimSpace(s) != "" && !isNonObjectRoot(s) {
				extra = append(extra, s)
			}
		}
	}
	if units, err := rowUnits(row); err == nil {
		for k := range units {
			if strings.TrimSpace(k) != "" && !isNonObjectRoot(k) {
				extra = append(extra, k)
			}
		}
	}
	id := pinString(row, "id")
	mod := pinString(row, "mod")
	salt, _, _ := strings.Cut(mod, "@")
	switch {
	case earlierID.MatchString(id):
		return earlierObject{"id": pinJSON(id), "bundle": pinJSON(strings.Repeat("0", 64))}, extra
	case modSalt.MatchString(salt):
		return earlierObject{"mod": pinJSON(salt)}, extra
	case earlierID.MatchString(salt):
		return earlierObject{"id": pinJSON(salt), "bundle": pinJSON(strings.Repeat("0", 64))}, extra
	default:
		return nil, extra
	}
}

func (pins *earlierPins) migrateDocument(original, side []byte, stage string) (migratedDocument, error) {
	out, changed, err := convertEarlierPinnedJSON(original, side, pins)
	if err == nil {
		return migratedDocument{body: out, changed: changed}, nil
	}
	if stage == "Maps" && exportStage(original, side) == "Maps" {
		if pins != nil {
			if recovered, ok, rerr := convertRecoverableMap(original, side, pins); rerr == nil && ok {
				return migratedDocument{body: recovered, changed: true, vanilla: false}, nil
			}
		}
		if vout, verr := projectVanillaMap(original, pins); verr == nil {
			return migratedDocument{body: vout, changed: true, vanilla: true, vanillaReason: vanillaConversionReason(err)}, nil
		}
		return migratedDocument{}, err
	}
	// A prefab the recovery also refuses is reported with the recovery's reason; what its available rows
	// need stays preserved for a later run, as before.
	report := err
	if stage == "Prefabs" && pins != nil {
		recovered, rerr := pins.migratePrefab(original, side, err)
		if rerr == nil {
			return recovered, nil
		}
		report = rerr
	}
	var missing *missingEarlierPins
	if errors.As(err, &missing) {
		if pins != nil {
			rows := missing.rows
			if len(rows) == 0 {
				rows = extractDocumentRows(original, side)
			}
			if e := pins.preserveAvailable(rows, missing); e != nil {
				return migratedDocument{}, e
			}
		}
	} else if pins != nil {
		if rows := extractDocumentRows(original, side); len(rows) > 0 {
			_ = pins.preserveAvailable(rows, &missingEarlierPins{})
		}
	}
	return migratedDocument{}, report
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

	protoRows, protoRoots, hasProto := collectPrototypeOwnership(original)
	mapCustom := collectMapCustomNames(original)
	var added earlierGlobalNames
	var unavailableRows []earlierObject
	var missingRoots []string
	protectedNames := map[string]bool{}
	protectedIDs := map[string]bool{}
	usedFallback := false
	hadModLoss := false

	resolve := func(row earlierObject) (earlierObject, error) {
		res, err := pins.resolveRowRecoverable(row, &added, mapCustom)
		if err != nil {
			hadModLoss = true
			if san, extra := sanitizeUnavailableRow(row); san != nil || len(extra) > 0 {
				if san != nil {
					unavailableRows = append(unavailableRows, san)
				}
				missingRoots = append(missingRoots, extra...)
			}
			return earlierObject{dropRowSentinelKey: pinJSON(true)}, nil
		}
		if res.dropped {
			return earlierObject{dropRowSentinelKey: pinJSON(true)}, nil
		}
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
		res, err := pins.pinEarlierDeliveriesRecoverable(root, deliveries, ids, &added, mapCustom)
		if err != nil {
			return nil, err
		}
		if res.hadDrop {
			hadModLoss = true
		}
		unavailableRows = append(unavailableRows, res.droppedRows...)
		missingRoots = append(missingRoots, res.droppedRoots...)
		for _, id := range res.resolvedIDs {
			low := strings.ToLower(id)
			if low != "" {
				protectedIDs[low] = true
				protectedIDs[strings.ReplaceAll(low, "-", "_")] = true
			}
		}
		for _, n := range res.resolvedNames {
			if low := strings.ToLower(strings.TrimSpace(n)); low != "" {
				protectedNames[low] = true
			}
		}
		return res.rows, nil
	}

	out, _, err := convertEarlierMapContentMode(original, side, resolve, carried, nil, true)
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
			if len(kept) != len(rows) {
				block["mods"] = pinJSON(kept)
				if len(kept) == 0 && !carrierBlockNonEmpty(block) && block["description"] == nil {
					out, err = earlierDeleteMember(out, carrierKey)
				} else {
					if err = currentBlockRowsMode(block, true); err != nil {
						restore()
						return nil, false, err
					}
					out, err = earlierSetMember(out, carrierKey, pinJSON(block))
				}
				if err != nil {
					restore()
					return nil, false, err
				}
			}
		}
	}

	unavailableRows = append(unavailableRows, protoRows...)
	missingRoots = append(missingRoots, protoRoots...)

	hasPlacements := pins.placements != nil && (len(pins.placements.byName) > 0 || pins.placements.preview != nil)
	if surviving == 0 && !hasPlacements && (hadModLoss || hasProto) {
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
		var addedOwners int
		next, addedOwners, err = pins.translatePlacementsMode(original, next, true)
		if err != nil {
			restore()
			return nil, false, err
		}
		if addedOwners > 0 {
			surviving += addedOwners
		}
	}

	if surviving == 0 {
		if hadModLoss || hasProto || bytes.Equal(next, original) {
			// Every mod row was unavailable or nothing changed; let the caller project a clean vanilla map.
			restore()
			return nil, false, nil
		}
	}

	staged := restore()
	for name, src := range staged {
		if err := pins.promoteStagedUnit(stage, name, src); err != nil {
			return nil, false, err
		}
	}
	if hadModLoss || usedFallback || hasProto || len(unavailableRows) > 0 || len(missingRoots) > 0 {
		pins.partialRecovery = true
	}
	return next, true, nil
}
func convertPinnedDocument(original, side []byte, pins *earlierPins) ([]byte, bool, error) {
	if pins == nil {
		return convertEarlierJSON(original, side)
	}
	isMap := exportStage(original, side) == "Maps"
	var mapCustom []string
	if isMap {
		mapCustom = collectMapCustomNames(original)
	}
	var added earlierGlobalNames
	resolve := func(row earlierObject) (earlierObject, error) {
		origID, _, salted := strings.Cut(pinString(row, "mod"), "@")
		if !salted {
			origID = pinString(row, "id")
		}
		names, usesMap, _ := rowRoots(row)
		if isMap {
			if retryStage, stageErr := pins.beginContentStage("retry-*"); stageErr == nil {
				trialAdded := cloneGlobalNames(&added)
				prior, err := pins.restoreRetry(row, &trialAdded)
				if err != nil {
					retryStage.discard()
					return nil, err
				}
				if prior != nil {
					if pins.isSpuriousPre10MapRow(pinString(prior, "mod"), origID, usesMap, names, nil, mapCustom, prior) {
						retryStage.discard()
						return nil, nil
					}
					if err := retryStage.promote(); err != nil {
						return nil, err
					}
					added = trialAdded
					return prior, nil
				}
				retryStage.discard()
			}
			next, dropped, err := pins.rowForMap(row, mapCustom)
			if err != nil || dropped {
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
		return pins.pinEarlierDeliveries(root, deliveries, ids, &added, mapCustom)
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
	return convertEarlierMapContentMode(original, side, resolve, carried, check, false)
}

func convertEarlierMapContentMode(original, side []byte, resolve earlierRowResolver, carried earlierCarriedResolver, check earlierRowCheck, recoverable bool) ([]byte, bool, error) {
	ids := map[string]string{}
	if resolve != nil {
		convert := resolve
		resolve = func(row earlierObject) (earlierObject, error) {
			next, err := convert(row)
			if err != nil || next == nil {
				return next, err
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
	if !recoverable {
		if err := earlierPrototypeDependency(original, root); err != nil {
			return nil, false, err
		}
	}
	out, err := earlierVariablesMode(original, root, carried, ids, check, recoverable)
	if err != nil {
		return nil, false, err
	}
	if raw, ok := root["snapmap-plus"]; ok {
		converted, changed, err := earlierMapBlockMode(raw, resolve, check, recoverable)
		if err != nil {
			return nil, false, err
		}
		if changed {
			if converted == nil {
				out, err = earlierDeleteMember(out, "snapmap-plus")
			} else {
				out, err = earlierSetMember(out, "snapmap-plus", converted)
			}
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
			if block == nil {
				if _, err = earlierRows(expected, resolve, check); err != nil {
					return nil, false, err
				}
				block, rewrite = expected, true
			} else {
				hadMods := block["mods"] != nil
				if rewrite, err = mergePrefabBlock(block, expected); err != nil {
					return nil, false, err
				}
				if !hadMods && block["mods"] != nil && !earlierKey {
					if _, err = earlierRows(block, resolve, check); err != nil {
						return nil, false, err
					}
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
