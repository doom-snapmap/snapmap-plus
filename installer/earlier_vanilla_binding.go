package main

import (
	"bytes"
	"encoding/binary"
	"strings"
)

type vanillaBinding struct{ family, original, alias string }

type vanillaBindingReader struct {
	*bytes.Buffer
	bad bool
}

func (r *vanillaBindingReader) number() int {
	b := r.Next(4)
	if len(b) != 4 {
		r.bad = true
		return 0
	}
	return int(binary.LittleEndian.Uint32(b))
}

func (r *vanillaBindingReader) word() string {
	n := r.number()
	if r.bad || n < 0 || n > r.Len() {
		r.bad = true
		return ""
	}
	s := r.Next(n)
	if bytes.IndexByte(s, 0) >= 0 {
		r.bad = true
	}
	return string(s)
}

func (r *vanillaBindingReader) contextIDs(total int) {
	n := r.number()
	if r.bad || n <= 0 || n > r.Len()/4 {
		r.bad = true
		return
	}
	for range n {
		id := r.number()
		if r.bad || id < 0 || id >= total {
			r.bad = true
			return
		}
	}
}

func isVanillaAlias(name string) bool {
	hash, ok := strings.CutPrefix(name, "smp/")
	return ok && pinHash(hash)
}

// Decode SMPBIND records tolerantly into an index-independent alias map, skipping malformed records.
func (o *vanillaOwners) bindings(body []byte) {
	if len(body) < 8 || string(body[:7]) != "SMPBIND" || body[7] > 2 {
		return
	}
	r := vanillaBindingReader{bytes.NewBuffer(body[8:]), false}
	contexts := r.number()
	if r.bad || contexts < 0 || contexts > r.Len()/44 {
		return
	}
	for range contexts {
		mode, n := r.number(), r.number()
		if r.bad || (mode != 1 && mode != 2) || n <= 0 || n > r.Len()/32 {
			return
		}
		r.Next(n * 32)
		_ = r.word()
		if r.bad {
			return
		}
	}
	n := r.number()
	if r.bad || n < 0 || n > r.Len()/23 {
		return
	}
	for range n {
		b := vanillaBinding{r.word(), r.word(), r.word()}
		r.contextIDs(contexts)
		if r.bad {
			return
		}
		if !pinRelative(b.family) || !pinRelative(b.original) || !pinRelative(b.alias) {
			continue
		}
		if o.byAlias == nil {
			o.byAlias = map[string]vanillaBinding{}
		}
		o.byAlias[strings.ToLower(b.alias)] = b
		o.names[strings.ToLower(b.original)] = true
	}
}

// Resolve an smp/<64hex> alias via o.byAlias when its original declaration is stock-available.
func (o *vanillaOwners) resolveAlias(alias, expectedFamily string) (string, bool, error) {
	b, ok := o.byAlias[strings.ToLower(alias)]
	if !ok {
		return "", false, nil
	}
	if expectedFamily != "" && !strings.EqualFold(b.family, expectedFamily) {
		return "", false, nil
	}
	missing, err := o.unavailable(b.family, b.original)
	if err != nil {
		return "", false, err
	}
	if missing {
		return "", false, nil
	}
	return b.original, true, nil
}
