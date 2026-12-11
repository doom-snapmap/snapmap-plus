package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strings"
)

// A prefab whose earlier mod rows cannot all be converted from their original builds is still brought to format 3,
// as a map is. Each row is taken through the same steps: its exact build, another build of the same mod, and then
// what DOOM itself provides. A row whose names are all DOOM's own files (SnapMap's archive or the campaign's, which
// the product serves as stock content without a mod) needs no mod and is left out. A row that names content only
// the absent mod had stays, in the format 3 shape for content that is not on this computer: no units, its names in
// "unavailable". Nothing the prefab places is removed, so the product lists the prefab and says which mod it needs.
type prefabRecovery struct {
	body    []byte
	vanilla bool
	stock   []string // earlier mods left out: DOOM's own files provide every name their rows listed
	missing []string // earlier mods kept as a row without units: their content is not on this computer
	partial bool
}

// DOOM's resource catalogs could not be read, so a prefab's names could not be checked against DOOM's own files.
// It carries the exact conversion's refusal, which says what a later run needs.
type prefabCatalogError struct {
	err   error
	exact error
}

func (e prefabCatalogError) Error() string {
	return fmt.Sprintf("DOOM's resource catalogs could not be read, so its mod content could not be checked: %v", e.err)
}
func (e prefabCatalogError) Unwrap() []error { return []error{e.err, e.exact} }

// The names DOOM's own archives hold, lower case: SnapMap's and the campaign's.
func (p *earlierPins) doomOwnNames() (map[string]bool, error) {
	if p.doomNames != nil {
		return p.doomNames, nil
	}
	doom := p.doom
	if doom == "" {
		var err error
		if doom, err = resolveDoom(""); err != nil {
			return nil, prefabCatalogError{err: err}
		}
	}
	names := map[string]bool{}
	for _, index := range []string{"snap_gameresources.pindex", "gameresources.pindex"} {
		err := visitEarlierResourceFile(filepath.Join(doom, "base", index), func(_, n, _ []byte, row earlierResourceSlice) error {
			if row.size != 0 && row.stored != 0 {
				names[strings.ToLower(string(n))] = true
			}
			return nil
		})
		if err != nil {
			return nil, prefabCatalogError{err: err}
		}
	}
	p.doomNames = names
	return names, nil
}

type prefabRowAnswer struct {
	row earlierObject
}

type prefabRows struct {
	pins    *earlierPins
	added   earlierGlobalNames
	custom  []string // every name under mods/ the document spells
	answers map[string]prefabRowAnswer
	stock   []string
	missing []string
	partial bool
	fatal   error
}

func appendOnce(list []string, s string) []string {
	if s == "" || slices.Contains(list, s) {
		return list
	}
	return append(list, s)
}

// The row from its own build or a retry record, as the exact conversion takes it.
func (r *prefabRows) exact(row earlierObject) earlierObject {
	trial := cloneGlobalNames(&r.added)
	if prior, err := r.pins.restoreRetry(row, &trial); err != nil {
		return nil
	} else if prior != nil {
		r.added = trial
		return prior
	}
	next, err := r.pins.row(row)
	if err != nil || next == nil {
		return nil
	}
	for _, b := range r.pins.candidates[pinString(row, "bundle")] {
		if b.salt != pinString(next, "mod") {
			continue
		}
		for _, f := range b.added.files {
			if trial.add(f) != nil {
				return nil
			}
		}
	}
	r.added = trial
	return next
}

// What an absent mod's row leaves: nothing when DOOM's own files provide every name it listed, or else a row
// without units that names the mod and what only it had.
func (r *prefabRows) absent(row earlierObject) (earlierObject, error) {
	prefix, _, _ := strings.Cut(pinString(row, "mod"), "@")
	id := pinString(row, "id")
	salt, label := "", ""
	switch {
	case modSalt.MatchString(prefix):
		salt, label, id = prefix, prefix, ""
	case earlierID.MatchString(id):
		salt, label = earlierSalt(id), id
	case earlierID.MatchString(prefix):
		id = prefix
		salt, label = earlierSalt(id), id
	}
	if salt == "" {
		// A row that names no mod has nothing to keep or to say.
		return nil, nil
	}
	if name := strings.TrimSpace(pinString(row, "name")); name != "" {
		label = name
	}
	var listed []string
	if names, _, err := rowRoots(row); err == nil {
		listed = append(listed, names...)
	}
	if units, err := rowUnits(row); err == nil {
		for root := range units {
			listed = append(listed, root)
		}
	}
	if raw := row["unavailable"]; raw != nil {
		var names []string
		if json.Unmarshal(raw, &names) == nil {
			listed = append(listed, names...)
		}
	}
	var only []string
	known := 0
	seen := map[string]bool{}
	for _, name := range listed {
		low := strings.ToLower(strings.TrimSpace(name))
		if low == "" || low == "*" || isNonObjectRoot(low) || seen[low] {
			continue
		}
		seen[low] = true
		known++
		if isModNamespacePath(low) {
			only = append(only, strings.TrimSpace(name))
			continue
		}
		// DOOM has no file under a mod's namespace, so only a plain name needs its catalogs.
		own, err := r.pins.doomOwnNames()
		if err != nil {
			return nil, err
		}
		if !own[low] {
			only = append(only, strings.TrimSpace(name))
		}
	}
	for _, name := range r.custom {
		low := strings.ToLower(strings.TrimSpace(name))
		if seen[low] || !isCustomModObjectName(salt, id, name) {
			continue
		}
		seen[low] = true
		known++
		only = append(only, strings.TrimSpace(name))
	}
	if known > 0 && len(only) == 0 {
		r.stock = appendOnce(r.stock, label)
		return nil, nil
	}
	slices.Sort(only)
	if only == nil {
		only = []string{}
	}
	r.missing = appendOnce(r.missing, label)
	return earlierObject{
		"mod":         pinJSON(salt),
		"name":        pinJSON(label),
		"size":        json.RawMessage("0"),
		"units":       json.RawMessage("{}"),
		"unavailable": pinJSON(only),
	}, nil
}

func (r *prefabRows) resolve(row earlierObject) (earlierObject, error) {
	key := string(pinJSON(row))
	if a, ok := r.answers[key]; ok {
		return a.row, nil
	}
	answer := func(next earlierObject) (earlierObject, error) {
		r.answers[key] = prefabRowAnswer{next}
		return next, nil
	}
	if next := r.exact(row); next != nil {
		return answer(next)
	}
	if res, err := r.pins.resolveRowRecoverable(row, &r.added, r.custom); err == nil {
		if res.dropped || res.row == nil {
			return answer(nil)
		}
		if res.fallback || len(res.missingNames) > 0 {
			r.partial = true
		}
		return answer(res.row)
	}
	next, err := r.absent(row)
	if err != nil {
		if r.fatal == nil {
			r.fatal = err
		}
		return nil, err
	}
	r.partial = true
	return answer(next)
}

func (pins *earlierPins) recoverPrefab(original, side []byte) (prefabRecovery, error) {
	var root earlierObject
	if err := json.Unmarshal(earlierJSONText(bytes.TrimPrefix(original, []byte{0xef, 0xbb, 0xbf})), &root); err != nil || root == nil {
		return prefabRecovery{}, fmt.Errorf("unreadable player document")
	}
	kind := pinString(root, "~type")

	// Unit files of one document are staged apart, so a refused conversion leaves none behind.
	var stage string
	var err error
	if pins.placements != nil && pins.placements.plan != nil && under(pins.placements.plan.work, pins.output) {
		stage, err = os.MkdirTemp(pins.placements.plan.work, "document-*")
	} else {
		stage, err = os.MkdirTemp("", "snapmap-recover-*")
	}
	if err != nil {
		return prefabRecovery{}, err
	}
	defer os.RemoveAll(stage)
	output, content := pins.output, pins.content
	pins.output, pins.content = stage, map[string]string{}
	restore := func() map[string]string {
		staged := pins.content
		pins.output, pins.content = output, content
		return staged
	}

	rows := &prefabRows{pins: pins, custom: collectMapCustomNames(original), answers: map[string]prefabRowAnswer{}}
	carried := func(root earlierObject, deliveries map[string]*earlierCarrier, ids map[string]string) ([]json.RawMessage, error) {
		res, err := pins.pinEarlierDeliveriesRecoverable(root, deliveries, ids, &rows.added, rows.custom)
		if err != nil {
			return nil, err
		}
		out := res.rows
		for _, lost := range res.droppedRows {
			if len(res.droppedRoots) > 0 {
				lost["unavailable"] = pinJSON(res.droppedRoots)
			}
			next, err := rows.absent(lost)
			if err != nil {
				return nil, err
			}
			rows.partial = true
			if next != nil {
				out = append(out, pinJSON(next))
			}
		}
		return out, nil
	}
	out, _, err := convertEarlierMapContentMode(original, side, rows.resolve, carried, nil, true)
	if rows.fatal != nil {
		err = rows.fatal
	}
	if err != nil {
		restore()
		return prefabRecovery{}, err
	}

	// The block is written whole: format 3, its description and tags, and no row in an earlier shape.
	var block earlierObject
	for _, member := range []string{carrierKey, carrierKeyEarlier} {
		raw, err := earlierMemberValue(out, member)
		if err != nil {
			restore()
			return prefabRecovery{}, err
		}
		if raw == nil {
			continue
		}
		if json.Unmarshal(raw, &block) != nil || block == nil {
			restore()
			return prefabRecovery{}, fmt.Errorf("unreadable prefab block")
		}
		break
	}
	if block == nil {
		block = earlierObject{}
	}
	if _, err = earlierRowsMode(block, rows.resolve, nil, true); rows.fatal != nil || err != nil {
		restore()
		if rows.fatal != nil {
			err = rows.fatal
		}
		return prefabRecovery{}, err
	}
	block["format"] = pinJSON(carrierFormat)
	prefabParts(block)
	if err = currentBlockRowsMode(block, true); err != nil {
		restore()
		return prefabRecovery{}, err
	}
	if block["mods"] == nil {
		block["mods"] = json.RawMessage("[]")
	}
	if historicalRows(block["mods"]) || retiredRows(block["mods"]) {
		restore()
		return prefabRecovery{}, fmt.Errorf("an earlier mod row could not be converted")
	}
	if out, err = earlierDeleteMember(out, carrierKeyEarlier); err == nil {
		out, err = earlierSetMember(out, carrierKey, pinJSON(block))
	}
	if err != nil {
		restore()
		return prefabRecovery{}, err
	}

	// A module prefab bound to a prototype's external package has names only that package resolved. Its stock
	// content is kept the way a map's is, and the block it had is written back.
	if _, _, bound := collectPrototypeOwnership(original); bound {
		restore()
		if kind != "idSnapMap" {
			return prefabRecovery{}, fmt.Errorf("unrecognized earlier mod record")
		}
		plain, err := projectVanillaMap(original, pins)
		if err != nil {
			return prefabRecovery{}, err
		}
		block["mods"] = json.RawMessage("[]")
		if plain, err = earlierDeleteMember(plain, carrierKeyEarlier); err == nil {
			plain, err = earlierSetMember(plain, carrierKey, pinJSON(block))
		}
		if err != nil {
			return prefabRecovery{}, err
		}
		pins.partialRecovery = true
		return prefabRecovery{body: plain, vanilla: true, partial: true}, nil
	}

	next, err := rows.added.placedReferences(out)
	if err == nil && pins.placements != nil {
		next, _, err = pins.translatePlacementsMode(original, next, true)
	}
	if err != nil {
		restore()
		return prefabRecovery{}, err
	}
	staged := restore()
	for name, src := range staged {
		if err := pins.promoteStagedUnit(stage, name, src); err != nil {
			return prefabRecovery{}, err
		}
	}
	if rows.partial {
		pins.partialRecovery = true
	}
	return prefabRecovery{body: next, stock: rows.stock, missing: rows.missing, partial: rows.partial}, nil
}

// The recovery of a prefab the exact conversion refused. A catalog that cannot be read is the reason reported;
// any other refusal leaves the exact conversion's own.
func (pins *earlierPins) migratePrefab(original, side []byte, exact error) (migratedDocument, error) {
	rec, err := pins.recoverPrefab(original, side)
	if err != nil {
		var catalog prefabCatalogError
		if errors.As(err, &catalog) {
			catalog.exact = exact
			return migratedDocument{}, catalog
		}
		return migratedDocument{}, exact
	}
	doc := migratedDocument{body: rec.body, changed: true, vanilla: rec.vanilla, stockMods: rec.stock, missingMods: rec.missing}
	if rec.vanilla {
		doc.vanillaReason = vanillaConversionReason(exact)
	}
	return doc, nil
}
