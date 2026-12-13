package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path"
	"path/filepath"
	"regexp"
	"strings"
	"unicode/utf8"
)

type earlierGlobalName struct{ kind, name, file, reference, engine, build string }
type earlierGlobalNames struct {
	files map[string]earlierGlobalName
	names map[string]map[string]earlierGlobalName
	kinds map[string]string
	// Requests the earlier build filled with DOOM's own bytes under another name: the migrated mod carries no file.
	dropped map[string]bool
	// Requests DOOM does not hold and no mod folder serves: the file is kept beside the mod, outside it.
	unused map[string]bool
}

// A folder whose name starts with a dot is not part of a mod (modbundle.c mb_walk_top).
const earlierUnusedFolder = ".unused/"

// An opaque file can keep its bytes only when it embeds none of the original names that need moving.
func (g earlierGlobalNames) opaqueFile(data []byte) error {
	return g.retailOpaqueFile(data)
}

// A retail model stores complete material and skeleton paths that may share a component with an added name.
func (g earlierGlobalNames) retailOpaqueFile(data []byte) error {
	lower := bytes.ToLower(data)
	for name := range g.names {
		needle := []byte(name)
		for start := 0; start < len(lower); {
			at := bytes.Index(lower[start:], needle)
			if at < 0 {
				break
			}
			at += start
			first, end := at, at+len(needle)
			for first > 0 && earlierResourceChar(lower[first-1]) {
				first--
			}
			for end < len(lower) && earlierResourceChar(lower[end]) {
				end++
			}
			token := string(lower[first:end])
			_, _, image := g.at(token, "image")
			if token == name || g.files[token].name != "" || image {
				return fmt.Errorf("cannot translate the added resource name %s inside this file", name)
			}
			start = end
		}
	}
	return nil
}

func earlierResourceChar(c byte) bool {
	return c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || strings.IndexByte("_./$+@~-", c) >= 0
}

func (g *earlierGlobalNames) add(f earlierGlobalName) error {
	if g.files == nil {
		g.files = map[string]earlierGlobalName{}
		g.names = map[string]map[string]earlierGlobalName{}
	}
	if g.names[f.name] == nil {
		g.names[f.name] = map[string]earlierGlobalName{}
	}
	if old, ok := g.names[f.name][f.kind]; ok && old != f {
		return fmt.Errorf("two earlier mods claim the added %s %s", f.kind, f.name)
	}
	g.names[f.name][f.kind] = f
	return nil
}

type earlierProvided struct {
	Request  string
	Provides struct{ Type, Name string }
	Stock    json.RawMessage
}

// DOOM's own request a build row points at, or "" for a file of the mod's own.
func (f earlierProvided) stockSource() string {
	var stock struct{ Source string }
	if len(f.Stock) == 0 || json.Unmarshal(f.Stock, &stock) != nil {
		return ""
	}
	return strings.ToLower(stock.Source)
}

// A render program's files. The build ignores them wherever a mod keeps them: DOOM's own shaders are always served.
func earlierShaderRequest(request string) bool {
	for _, root := range []string{"decls/renderprogs/", "generated/decls/renderprog/", "generated/renderprogs/", "generated/spirv/"} {
		if strings.HasPrefix(request, root) {
			return true
		}
	}
	return false
}

// How a file at one of DOOM's global requests is named, and where a mod of today keeps a file of that kind.
// class tells two requests of one kind apart from requests of different kinds; kind is "" for a file found by
// its path alone (a mesh's collision models, a movie's atlas).
type earlierAddedShape struct{ class, kind, name, file, reference, engine string }

func earlierAddedShapeOf(salt, request string) (earlierAddedShape, bool) {
	if rest, ok := strings.CutPrefix(request, "generated/decls/"); ok && strings.HasSuffix(rest, ".decl") {
		kind, name, ok := strings.Cut(strings.TrimSuffix(rest, ".decl"), "/")
		if !ok || name == "" {
			return earlierAddedShape{}, false
		}
		folder := earlierDecls[kind]
		if folder == "" {
			folder = "decls/" + kind
		}
		return earlierAddedShape{"decl/" + kind, kind, name, folder + "/" + name + ".decl", folder + "/" + name, "mods/" + salt + "/" + name}, true
	}
	for _, row := range earlierAssetTypes {
		rest, ok := strings.CutPrefix(request, row.root)
		if !ok || rest == "" || path.Ext(request) != row.extension {
			continue
		}
		stem := strings.TrimSuffix(rest, row.extension)
		s := earlierAddedShape{class: row.root + "*" + row.extension, file: row.folder + "/" + rest}
		own := "mods/" + salt + "/" + stem
		switch {
		case row.folder == "images":
			s.kind, s.name, s.reference, s.engine = "image", stem, "images/"+stem, own
		case row.extension == ".bmd6model":
			s.kind, s.name, s.reference, s.engine = "basemodel", "md6/"+stem+".md6mesh", "meshes/"+stem+".md6mesh", "md6/"+own+".md6mesh"
		case row.extension == ".bmd6skl":
			s.kind, s.name, s.reference, s.engine = "skeleton", "md6/"+stem+".md6skl", "meshes/"+stem+".md6skl", "md6/"+own+".md6skl"
		case row.folder == "animations":
			s.kind, s.name, s.reference, s.engine = "anim", "md6/"+stem+".md6anim", "animations/"+stem+".md6anim", "md6/"+own+".md6anim"
		case row.root == "cooked/model/":
			s.kind, s.name, s.reference, s.engine = "model", stem, "meshes/"+stem, own
		case row.extension == ".bswf":
			s.kind, s.name, s.reference, s.engine = "swf", "swf/"+stem+".swf", "movies/"+stem+".swf", "swf/"+own+".swf"
		case row.folder == "collision" || row.folder == "movies":
		default:
			// An atlas, a discrete or particle model, a virtual texture and a render program are named by rules
			// this translation does not hold.
			return earlierAddedShape{}, false
		}
		return s, true
	}
	return earlierAddedShape{}, false
}

// One of DOOM's names as a mod of today writes it.
func earlierStockSpelling(name string) string {
	if earlierAuthorPrefix.MatchString(name) {
		return "native:" + name
	}
	return name
}

func (p *earlierPins) globalNames(b *earlierBundle, work string) (earlierGlobalNames, error) {
	var g earlierGlobalNames
	var doc struct {
		Extra earlierObject
		Files json.RawMessage
	}
	if err := json.Unmarshal(b.descriptor, &doc); err != nil {
		return g, err
	}
	if doc.Extra["legacy"] == nil {
		return g, nil
	}
	var files []earlierProvided
	if err := json.Unmarshal(doc.Files, &files); err != nil {
		return g, err
	}
	return p.classifiedNames(b.id, b.hash, work, files)
}

func (p *earlierPins) sourceGlobalNames(id, work string, requests []string) (earlierGlobalNames, error) {
	var files []earlierProvided
	for _, req := range requests {
		req = strings.ToLower(req)
		f := earlierProvided{Request: req}
		switch {
		case strings.HasPrefix(req, "generated/decls/") && strings.HasSuffix(req, ".decl"):
			var ok bool
			f.Provides.Type, f.Provides.Name, ok = strings.Cut(strings.TrimSuffix(strings.TrimPrefix(req, "generated/decls/"), ".decl"), "/")
			if !ok {
				return earlierGlobalNames{}, fmt.Errorf("invalid earlier declaration %s", req)
			}
		case strings.HasPrefix(req, "generated/image/") && strings.HasSuffix(req, ".bimage"):
			f.Provides.Type = "image"
			f.Provides.Name = strings.TrimSuffix(strings.TrimPrefix(req, "generated/image/"), ".bimage")
		case strings.HasPrefix(req, "generated/basemodel/md6/") && strings.HasSuffix(req, ".bmd6model"):
			f.Provides.Type = "baseModel"
			f.Provides.Name = strings.TrimSuffix(strings.TrimPrefix(req, "generated/basemodel/"), ".bmd6model") + ".md6mesh"
		}
		files = append(files, f)
	}
	return p.classifiedNames(id, "", work, files)
}

func (p *earlierPins) classifyRequests(work string, requests []string) (map[string]bool, error) {
	if err := p.ready(); err != nil {
		return nil, err
	}
	seen := make(map[string]bool, len(requests))
	unique := make([]string, 0, len(requests))
	for _, r := range requests {
		if !seen[r] {
			seen[r] = true
			unique = append(unique, r)
		}
	}
	if len(unique) == 0 {
		return map[string]bool{}, nil
	}
	if err := os.WriteFile(filepath.Join(work, "requests.txt"), []byte(strings.Join(unique, "\n")+"\n"), 0600); err != nil {
		return nil, err
	}
	out, err := p.run(work, "classify=1")
	if err != nil {
		return nil, fmt.Errorf("cannot establish which resources the installed game owns")
	}
	found := map[string]bool{}
	for i, line := range strings.Split(strings.TrimRight(out, "\r\n"), "\n") {
		v, name, ok := strings.Cut(strings.TrimSuffix(line, "\r"), "\t")
		if !ok || i >= len(unique) || name != unique[i] || (v != "0" && v != "1") {
			return nil, fmt.Errorf("unreadable stock ownership result")
		}
		found[name] = v == "1"
	}
	if len(found) != len(unique) {
		return nil, fmt.Errorf("incomplete installed resource ownership check")
	}
	return found, nil
}

var errUntranslatableEarlierAsset = errors.New("the added asset cannot be translated")

func (p *earlierPins) classifiedNames(id, build, work string, files []earlierProvided) (earlierGlobalNames, error) {
	var g earlierGlobalNames
	requests := []string{}
	for _, f := range files {
		if strings.ContainsAny(f.Request, "\t\r\n") {
			return g, fmt.Errorf("invalid earlier request")
		}
		author, err := earlierAuthorPath(id, f.Request)
		if err != nil {
			return g, err
		}
		if strings.HasPrefix(author, "native/") {
			requests = append(requests, strings.ToLower(f.Request))
		}
	}
	if len(requests) == 0 {
		return g, nil
	}
	found, err := p.classifyRequests(work, requests)
	if err != nil {
		return g, err
	}
	salt := earlierSalt(id)
	for _, f := range files {
		request := strings.ToLower(f.Request)
		known, checked := found[request]
		if !checked || known || earlierShaderRequest(request) {
			continue
		}
		kind, name := strings.ToLower(f.Provides.Type), strings.ToLower(f.Provides.Name)
		recorded := f.Provides.Type != ""
		if recorded && (!earlierKey.MatchString(kind) || !pinRelative(name) || strings.HasPrefix(name, "mods/") || strings.Contains(name, "/mods/")) {
			return g, fmt.Errorf("unowned earlier addition %s", f.Request)
		}
		shape, shaped := earlierAddedShapeOf(salt, request)
		if source := f.stockSource(); source != "" {
			// The earlier build found DOOM's own bytes here: DOOM's file under another name. The migrated mod names
			// DOOM's file and carries nothing.
			if g.dropped == nil {
				g.dropped = map[string]bool{}
			}
			g.dropped[request] = true
			stock, ok := earlierAddedShapeOf(salt, source)
			if !shaped || !ok || shape.kind == "" || stock.class != shape.class {
				continue
			}
			alias := earlierGlobalName{shape.kind, shape.name, "", earlierStockSpelling(stock.name), stock.name, build}
			if err := g.add(alias); err != nil {
				return g, err
			}
			g.files[request] = alias
			continue
		}
		if shaped && strings.HasPrefix(shape.class, "decl/") && (shape.kind == "sound" || shape.kind == "renderprog") {
			ui.Warn("Keeping added global %s %s under native/%s.", shape.kind, shape.name, request)
			continue
		}
		if !shaped {
			if g.unused == nil {
				g.unused = map[string]bool{}
			}
			g.unused[request] = true
			continue
		}
		// A build record names what it found; the request alone names it the same way.
		if recorded && kind == shape.kind && name != shape.name && (kind == "image" || kind == "basemodel" || strings.HasPrefix(shape.class, "decl/")) {
			return g, fmt.Errorf("the request and typed provider disagree for %s", f.Request)
		}
		if recorded && strings.HasPrefix(shape.class, "decl/") && kind != shape.kind {
			return g, fmt.Errorf("the request and typed provider disagree for %s", f.Request)
		}
		add := earlierGlobalName{shape.kind, shape.name, shape.file, shape.reference, shape.engine, build}
		if shape.kind != "" {
			if err := g.add(add); err != nil {
				return g, err
			}
		} else if g.files == nil {
			g.files = map[string]earlierGlobalName{}
			g.names = map[string]map[string]earlierGlobalName{}
		}
		g.files[request] = add
	}
	if len(g.names) > 0 {
		g.kinds = map[string]string{}
		for _, f := range files {
			// Borrowed stock text predates these additions. It can contain unrelated names with the same spelling.
			request := strings.ToLower(f.Request)
			if f.Stock == nil || g.files[request].kind == "basemodel" {
				g.kinds[request] = strings.ToLower(f.Provides.Type)
			}
		}
	}
	return g, nil
}

func (g earlierGlobalNames) at(name, kind string) (earlierGlobalName, string, bool) {
	if utf8.ValidString(name) {
		name = strings.ToLower(name)
	} else {
		name = asciiLower(name)
	}
	n := strings.TrimPrefix(name, "native:")
	suffix := ""
	if kind == "image" {
		switch path.Ext(n) {
		case ".tga", ".png", ".dds", ".jpg", ".jpeg", ".bimage":
			suffix = path.Ext(n)
			n = strings.TrimSuffix(n, suffix)
		}
	}
	if kind == "model" && isEarlierModelExt(path.Ext(n)) {
		suffix = path.Ext(n)
		n = strings.TrimSuffix(n, suffix)
	}
	f, ok := g.names[n][kind]
	if !ok {
		for _, concrete := range earlierDeclFamilies[kind] {
			if candidate, found := g.names[n][concrete]; found {
				if ok {
					return earlierGlobalName{}, "", false
				}
				f, ok = candidate, true
			}
		}
	}
	return f, suffix, ok
}

func (g earlierGlobalNames) singleMatch(name string) (earlierGlobalName, string, bool) {
	n := strings.TrimPrefix(strings.ToLower(name), "native:")
	if kinds := g.names[n]; len(kinds) == 1 {
		for _, f := range kinds {
			return f, "", true
		}
	}
	switch ext := path.Ext(n); ext {
	case ".tga", ".png", ".dds", ".jpg", ".jpeg", ".bimage":
		base := strings.TrimSuffix(n, ext)
		if kinds := g.names[base]; len(kinds) == 1 {
			if f, ok := kinds["image"]; ok {
				return f, ext, true
			}
		}
	case ".lwo", ".ase", ".obj", ".bmodel":
		// Only a model is written with a model's extension.
		if f, ok := g.names[strings.TrimSuffix(n, ext)]["model"]; ok {
			return f, ext, true
		}
	}
	return earlierGlobalName{}, "", false
}

// Part of a declaration whose game type establishes the name's owner.
func earlierReferenceKind(owner, key, container string) string {
	switch strings.ToLower(key) {
	case "movementgraph":
		if owner == "aibehavior" {
			return "aimovementgraph"
		}
	case "aifsmmanagerdecllayersconfig":
		if owner == "aibehavior" {
			return "fsmLayerName"
		}
	case "layer":
		if owner == "aifsmmanager" {
			return "fsmLayerName"
		}
	case "inherit":
		return owner
	case "entitydef", "entitystatic", "entitypinata", "capdecl", "doordecl", "triggerdef", "spawnentity", "spawnentitydef", "entitytospawn", "summonentitydef":
		return "entitydef"
	case "encountertospawn":
		return "snapaiencounter"
	case "previewimage", "material", "decalmaterial", "materialname", "icon", "iconmaterial", "overlaymaterial", "crosshairmaterial", "beammaterial", "beam_material":
		return "material"
	case "skin", "skindecl":
		return "skin"
	case "rendermodelname":
		return "md6def"
	case "model":
		if strings.EqualFold(container, "renderModelInfo") {
			return "model"
		}
	case "rendermodeltouse":
		return "model"
	case "useablecomponentdecl", "usecomponentdecl":
		return "propusecomponent"
	case "inventoryitemdecl", "inventorydecl":
		return "inventory"
	case "inspector":
		if owner == "snapeditorentitydef" {
			return "snappropertyinspector"
		}
	case "weapondecl", "weapon":
		return "weapon"
	case "damagedecl", "damage", "splashdamagedecl":
		return "damage"
	case "projectiledef", "projectiledecl", "projectile":
		return "projectile"
	case "soundshader", "sound", "soundevent", "startsound", "stopsound", "loopsound":
		return "sound"
	case "particledecl", "particle", "prt":
		return "particle"
	case "ribbondecl", "ribbon":
		return "ribbon2"
	case "impacteffect", "impacteffectdecl":
		return "impacteffect"
	case "behaviordecl", "aibehavior":
		return "aibehavior"
	case "fsmdecl", "fsm", "fsmmanager", "aifsmmanager":
		return "aifsmmanager"
	case "skeleton", "skeletondecl":
		return "skeleton"
	case "collisionmodel", "cm":
		return "cm"
	case "stageprogram", "ambientprogram", "renderprog", "program":
		return "renderprog"
	case "mesh":
		if owner == "md6def" {
			return "basemodel"
		}
	case "animwebdecl", "animweb", "animwebs":
		return "animweb"
	case "fxdecl", "fx", "effectdecl":
		return "fx"
	case "albedomap", "emissivemap", "smoothnessmap", "normalmap", "maskmap", "specularmask", "heightmap", "detailmap", "glowmap", "glowmask", "flowmap", "noisemap", "ramptex", "cubemap", "lightfalloffimage", "layerblendmask", "eternalparticleemissivemap":
		return "image"
	case "transmap", "diffusemap", "bumpmap", "specularmap":
		if owner == "material" {
			return "image"
		}
	case "item":
		switch strings.ToLower(container) {
		case "validencounters":
			return "snapaiencounter"
		case "buildgamerefentitydefs":
			return "entitydef"
		}
	}
	if owner == "animweb" && strings.EqualFold(container, "modelInfos") {
		return "md6def"
	}
	return ""
}

var earlierDeclWord = regexp.MustCompile(`//[^\r\n]*|(?s:/\*.*?\*/)|"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'|[A-Za-z0-9_:$./+@~-]+|[\[\]{}=;]`)

func (g earlierGlobalNames) decl(text, owner string) (string, error) {
	if len(g.names) == 0 {
		return text, nil
	}
	stack := []string{""}
	last, field := "", ""
	indexed := false
	var out strings.Builder
	copied := 0
	for _, span := range earlierDeclWord.FindAllStringIndex(text, -1) {
		token := text[span[0]:span[1]]
		if strings.HasPrefix(token, "//") || strings.HasPrefix(token, "/*") {
			continue
		}
		switch token {
		case "[":
			indexed = true
			continue
		case "]":
			indexed = false
			continue
		case "=":
			field = last
			continue
		case "{":
			if field != "" {
				last = field
			}
			stack = append(stack, last)
			last, field = "", ""
			continue
		case "}":
			if len(stack) > 1 {
				stack = stack[:len(stack)-1]
			}
			last, field = "", ""
			continue
		case ";":
			last, field = "", ""
			continue
		}
		if indexed {
			continue
		}
		value := token
		quoted := strings.HasPrefix(token, "\"") || strings.HasPrefix(token, "'")
		if quoted {
			value = token[1 : len(token)-1]
		}
		key := field
		if key == "" {
			key = last
		}
		kind := earlierReferenceKind(owner, key, stack[len(stack)-1])
		if f, suffix, ok := g.at(value, kind); ok {
			start, end := span[0], span[1]
			if quoted {
				start++
				end--
			}
			out.WriteString(text[copied:start])
			out.WriteString(f.reference + suffix)
			copied = end
		} else if kind == "" && (quoted || field != "") {
			switch strings.ToLower(key) {
			case "displayname", "name", "label", "description", "text":
			default:
				if f, suffix, ok := g.singleMatch(value); ok {
					start, end := span[0], span[1]
					if quoted {
						start++
						end--
					}
					out.WriteString(text[copied:start])
					out.WriteString(f.reference + suffix)
					copied = end
				} else if g.names[strings.TrimPrefix(strings.ToLower(value), "native:")] != nil {
					return "", fmt.Errorf("cannot establish the type of %s in %s", value, owner)
				}
			}
		}
		last, field = value, ""
	}
	if copied == 0 {
		return text, nil
	}
	out.WriteString(text[copied:])
	return out.String(), nil
}
