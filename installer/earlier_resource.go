package main

import (
	"bytes"
	"compress/flate"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"maps"
	"os"
	"path/filepath"
	"slices"
	"strings"
)

// The early resource bridge matched (type, logical name, provider path) in gameresources.pindex.
type earlierResource struct {
	kind, name, request string
	implicit            bool
}

func (r earlierResource) valid() bool {
	for _, word := range []string{r.kind, r.name, r.request} {
		if !pinRelative(word) || strings.IndexFunc(word, func(c rune) bool { return c < '!' || c > '~' }) >= 0 {
			return false
		}
	}
	return !strings.Contains(r.kind, "/")
}

type earlierResourceRoot struct {
	doom, work string
	verified   map[string]bool
	namesOnly  bool
}
type earlierResourceSlice struct {
	offset       uint64
	size, stored uint32
	archive      byte
	implicit     bool
	prefix       string
}

func earlierIndexWord(b *bytes.Buffer) ([]byte, bool) {
	s := b.Next(4)
	if len(s) != 4 {
		return nil, false
	}
	n := binary.LittleEndian.Uint32(s)
	if n > 4096 || uint64(n) > uint64(b.Len()) {
		return nil, false
	}
	return b.Next(int(n)), true
}

func visitEarlierResourceFile(file string, visit func(kind, name, provider []byte, row earlierResourceSlice) error) error {
	if !plainPath(file) {
		return fmt.Errorf("linked installed-game resource index %s", file)
	}
	f, err := os.Open(file)
	if err != nil {
		return err
	}
	defer f.Close()
	data, err := io.ReadAll(f)
	if err != nil {
		return err
	}
	return walkEarlierResourceIndex(data, visit)
}

// Prefab rows give only names. Maps also know the requested type, and the same
// name can have different types in the two catalogs. Cache only a complete read.
func (p *earlierPins) doomOwnNames() (map[string][]string, error) {
	if p.doomNames != nil {
		return p.doomNames, nil
	}
	doom := p.doom
	if doom == "" {
		var err error
		if doom, err = resolveDoom(""); err != nil {
			return nil, err
		}
	}
	names := map[string][]string{}
	for _, index := range []string{"snap_gameresources.pindex", "gameresources.pindex"} {
		err := visitEarlierResourceFile(filepath.Join(doom, "base", index), func(k, n, _ []byte, row earlierResourceSlice) error {
			if row.size != 0 && row.stored != 0 {
				name, kind := strings.ToLower(string(n)), strings.ToLower(string(k))
				if !slices.Contains(names[name], kind) {
					names[name] = append(names[name], kind)
				}
			}
			return nil
		})
		if err != nil {
			return nil, err
		}
	}
	p.doomNames = names
	return names, nil
}

func walkEarlierResourceIndex(index []byte, visit func(kind, name, provider []byte, row earlierResourceSlice) error) error {
	bad := errors.New("unreadable installed-game resource index")
	if len(index) < 36 || !bytes.Equal(index[:4], []byte{5, 'S', 'E', 'R'}) || int64(binary.BigEndian.Uint32(index[4:])) != int64(len(index)-32) {
		return bad
	}
	rows := binary.BigEndian.Uint32(index[32:])
	if rows > 1000000 || uint64(rows)*37 > uint64(len(index)-36) {
		return bad
	}
	b := bytes.NewBuffer(index[36:])
	for range rows {
		if len(b.Next(4)) != 4 {
			return bad
		}
		kind, typeOK := earlierIndexWord(b)
		name, nameOK := earlierIndexWord(b)
		alias, aliasOK := earlierIndexWord(b)
		fixed := b.Next(21)
		if !typeOK || !nameOK || !aliasOK || len(fixed) != 21 {
			return bad
		}
		implicit := len(alias) == 0
		if implicit {
			alias = name
		}
		row := earlierResourceSlice{
			offset:   binary.BigEndian.Uint64(fixed),
			size:     binary.BigEndian.Uint32(fixed[8:]),
			stored:   binary.BigEndian.Uint32(fixed[12:]),
			archive:  fixed[20],
			implicit: implicit,
		}
		if err := visit(kind, name, alias, row); err != nil {
			return err
		}
	}
	if b.Len() != 0 {
		return bad
	}
	return nil
}

func earlierResourceRows(index []byte, wanted map[string]earlierResource) (map[string][]earlierResourceSlice, error) {
	found := map[string][]earlierResourceSlice{}
	if err := earlierResourceRowsFrom(index, "gameresources", wanted, found); err != nil {
		return nil, err
	}
	return found, nil
}

func earlierResourceRowsFrom(index []byte, prefix string, wanted map[string]earlierResource, found map[string][]earlierResourceSlice) error {
	return walkEarlierResourceIndex(index, func(kind, name, alias []byte, row earlierResourceSlice) error {
		r, ok := wanted[string(alias)]
		if !ok || string(name) != r.name || string(kind) != r.kind {
			return nil
		}
		row.prefix = prefix
		old := found[r.request]
		if len(old) > 0 {
			if row.archive == 1 && old[0].archive == 0 {
				found[r.request] = []earlierResourceSlice{row}
				return nil
			}
			if row.archive == 0 && old[0].archive == 1 {
				return nil
			}
			if len(old) >= 16 || row.size != old[0].size || row.stored != old[0].stored || row.archive != old[0].archive {
				ui.Warn("Conflicting installed-game rows for %s; keeping earlier row.", r.request)
				return nil
			}
		}
		found[r.request] = append(old, row)
		return nil
	})
}

func (s earlierResourceSlice) packed(base string) ([]byte, error) {
	if s.archive > 1 || s.offset > 1<<63-1 {
		return nil, errors.New("invalid installed-game resource extent")
	}
	if s.stored == 0 && s.size == 0 && s.offset == 0 {
		return []byte{}, nil
	}
	if s.stored == 0 || s.size == 0 {
		return nil, errors.New("invalid empty installed-game resource")
	}
	prefix := s.prefix
	if prefix == "" {
		prefix = "gameresources"
	}
	file := prefix + ".resources"
	if s.archive == 1 {
		file = prefix + ".patch"
	}
	f, err := os.Open(filepath.Join(base, file))
	if err != nil {
		return nil, err
	}
	defer f.Close()
	buf := make([]byte, s.stored)
	_, err = f.ReadAt(buf, int64(s.offset))
	return buf, err
}

func (r *earlierResourceRoot) read(wanted map[string]earlierResource, files map[string]string) error {
	doom := r.doom
	if doom == "" {
		var err error
		if doom, err = resolveDoom(""); err != nil {
			return fmt.Errorf("locate the game to recover earlier package resources: %w", err)
		}
	}
	base := filepath.Join(doom, "base")
	found := map[string][]earlierResourceSlice{}
	loaded := false
	var firstErr error
	for _, prefix := range []string{"gameresources", "snap_gameresources"} {
		name := filepath.Join(base, prefix+".pindex")
		data, err := os.ReadFile(name)
		if errors.Is(err, os.ErrNotExist) {
			if firstErr == nil {
				firstErr = err
			}
			continue
		}
		if err != nil {
			if firstErr == nil {
				firstErr = err
			}
			ui.Warn("Could not read installed-game index %s: %v.", name, err)
			continue
		}
		if err = earlierResourceRowsFrom(data, prefix, wanted, found); err != nil {
			ui.Warn("Could not parse installed-game index %s: %v.", name, err)
			if firstErr == nil {
				firstErr = err
			}
			continue
		}
		loaded = true
	}
	if !loaded {
		if firstErr != nil {
			return firstErr
		}
		return os.ErrNotExist
	}
	for _, key := range slices.Sorted(maps.Keys(found)) {
		rows := found[key]
		row := rows[0]
		if row.size != 0 || row.stored != 0 {
			continue
		}
		item := wanted[key]
		declKey := "generated/decls/md6def/" + item.name + ".decl"
		decl, declared := wanted[declKey]
		if _, physical := files[strings.ToLower(key)]; physical {
			continue
		}
		// A .md6 collision model is constructed from its same-name md6Def on both renderers.
		if item.kind != "cm" || !item.implicit || !strings.HasSuffix(item.name, ".md6") || item.name != key ||
			!declared || !strings.EqualFold(decl.kind, "md6Def") || decl.name != item.name ||
			len(found[declKey]) == 0 || found[declKey][0].size == 0 {
			ui.Warn("Skipped empty installed-game resource %s with no supported payload.", key)
			delete(wanted, key)
			continue
		}
		validCM := true
		for _, entry := range rows {
			if !entry.implicit || entry.offset != 0 || entry.archive > 1 {
				ui.Warn("Skipped invalid derived collision model %s.", key)
				validCM = false
				break
			}
		}
		if !validCM {
			delete(wanted, key)
			continue
		}
		delete(wanted, key)
	}
	dir, err := os.MkdirTemp(r.work, "retail-")
	if err != nil {
		return err
	}
	for _, key := range slices.Sorted(maps.Keys(wanted)) {
		rows := found[key]
		if len(rows) == 0 {
			ui.Warn("Skipped unresolvable %s resource %q for %s (not found in installed game).", wanted[key].kind, wanted[key].name, key)
			continue
		}
		first := rows[0]
		stored, err := first.packed(base)
		if err != nil {
			ui.Warn("Skipped installed-game resource %s: %v.", key, err)
			continue
		}
		mismatch := false
		for _, dup := range rows[1:] {
			if dup.offset == first.offset && dup.prefix == first.prefix {
				continue
			}
			other, err := dup.packed(base)
			if err != nil {
				ui.Warn("Could not verify duplicate row for %s: %v.", key, err)
				continue
			}
			if !bytes.Equal(stored, other) {
				ui.Warn("Conflicting installed-game bytes for %s; skipping resource.", key)
				mismatch = true
				break
			}
		}
		if mismatch {
			continue
		}
		if first.stored != first.size {
			// Retail Z_SYNC_FLUSH slices end at an empty non-final block. Supply only the final empty block.
			sync := bytes.HasSuffix(stored, []byte{0, 0, 255, 255})
			if sync {
				stored = append(stored, 1, 0, 0, 255, 255)
			}
			input := bytes.NewReader(stored)
			reader := flate.NewReader(input)
			stored, err = io.ReadAll(io.LimitReader(reader, int64(first.size)+1))
			reader.Close()
			if err != nil || uint64(len(stored)) != uint64(first.size) || (input.Len() != 0 && !(sync && input.Len() == 5)) {
				ui.Warn("Could not decode installed-game resource %s; skipping.", key)
				continue
			}
		}
		// The earlier bridge served a physical authored override before the matching retail row.
		if files[strings.ToLower(key)] != "" {
			continue
		}
		path := filepath.Join(dir, fmt.Sprintf("%x", sha256.Sum256(stored)))
		if err = os.WriteFile(path, stored, 0600); err != nil {
			return err
		}
		files[strings.ToLower(key)] = path
		if r.verified == nil {
			r.verified = map[string]bool{}
		}
		r.verified[path] = true
	}
	return nil
}
