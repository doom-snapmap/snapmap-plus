/* modunit.h -- the unit: one slice of a mod build, the closure of one root (docs/architecture.md, "Units").
 * A unit carries files by path, size and SHA-256, points to the DOOM and product files it uses, and holds its
 * share of mod.json; the SHA-256 of its canonical manifest (sorted keys, no whitespace) names it, so one unit
 * serves under any namespace. Roots are derived, never declared by the author:
 *   an object   the entityDef, Toybox row or module a map places; the unit is that object's own closure
 *   an asset    a file of the mod an entity's edit names that is no object; the closure from that file
 *   support     what travels with whatever a map places of the mod (docs/authoring.md, "Map rules"): the DOOM
 *               files it holds unchanged (surfaces), its edited copies of DOOM decls that add the mod's own names
 *               (decl_tree.h sh_dt_classify), the enumerated decls naming none of its defs, the md6Defs mod.json
 *               lists for the player, the files mod.json's hud, scenes and companions name that no object's unit
 *               carries, the console settings its campaign content needs, its map setting defaults, and the
 *               strings no text of the mod writes (every string edit, every own string that is no editor label):
 *               the ones a map's own text names
 *   the map     the mod's default map rule, which a mapper turns on per map ("Use in this map"): the DOOM files
 *               it replaces, its edited copies that change DOOM's values only, the entry scripts that own no
 *               object, and its other requirements
 *   a rule      rule/<id>: everything in the mod's rules/<id>/ folder, a named map rule a mapper turns on per map
 * A closure grows through the build's needs, the names a file spells, a script's calls and strings, and
 * whole-asset rules, with no size rule. A script reaches what it names: the asset of each call that takes one
 * (modbundle.h SH_MB_SCRIPT_ASSET), the file of exactly the name any string literal spells, and, for the names it
 * builds while it runs, every file under a prefix it declares with uses("<prefix>"), the prefix being a path in the
 * mod's folder ("effects/boss_"). A sound bank comes with the kept files that post one of its events, and brings
 * nothing else. Every carried file is the build's own bytes and every need resolves inside the unit, so an object's unit
 * does not change when the mod changes something the object does not reach. An entry script belongs to the objects
 * its on.<event> binds, its entity-taking asset calls (spawn, play_effect, enemy.bind) and its owns("<name>") calls
 * name; one that belongs to none is the default map rule's. A map that uses any of a mod composes the mod's support
 * unit beside the units of what it places, and its map and rule units only when the mapper turned them on
 * (modpin.h). Pure file work, any thread. */
#ifndef SNAPMAP_PLUS_MODUNIT_H
#define SNAPMAP_PLUS_MODUNIT_H

#include <stddef.h>
#include <string.h>
#include "modbundle.h"

/* A unit manifest's format: what sh_unit_of writes and the only one the content cache composes. */
#define SH_UNIT_FORMAT        2

/* A root's name, as a map's row keys its unit: an object's is the author name of the file that provides it
 * (entities/tyrant), an asset's is SH_UNIT_ROOT_ASSET and its file's author name (asset/materials/rust), and the
 * map root is SH_UNIT_ROOT_MAP. No author folder is named "asset" or "map", so the three never collide. */
#define SH_UNIT_ROOT_MAP     "map"
#define SH_UNIT_ROOT_ASSET   "asset/"
#define SH_UNIT_ROOT_SUPPORT "support"
#define SH_UNIT_ROOT_RULE    "rule/"

/* 1 when a root's name is a map rule's: "map" (the default rule) or "rule/<id>". */
static __inline int sh_unit_root_is_rule(const char *root)
{
    return root && (!strcmp(root, SH_UNIT_ROOT_MAP) || !strncmp(root, SH_UNIT_ROOT_RULE, sizeof SH_UNIT_ROOT_RULE - 1));
}

/* 1 when a root's name is an object's: something a map places, which stands in when its unit is absent. */
static __inline int sh_unit_root_is_object(const char *root)
{
    return root && !sh_unit_root_is_rule(root) && strcmp(root, SH_UNIT_ROOT_SUPPORT) &&
           strncmp(root, SH_UNIT_ROOT_ASSET, sizeof SH_UNIT_ROOT_ASSET - 1);
}

/* Root kinds, as the manifest's root.kind spells them: "entity", "toybox", "module", "asset", "map", "support",
 * "rule", "stock". */
#define SH_UNIT_ENTITY  1
#define SH_UNIT_TOYBOX  2
#define SH_UNIT_MODULE  3
#define SH_UNIT_ASSET   4
#define SH_UNIT_MAP     5
#define SH_UNIT_SUPPORT 6
#define SH_UNIT_RULE    7
#define SH_UNIT_STOCK   8
/* The Workshop's release of a whole mod: root {"kind":"release","name":<salt>} (the Workshop mod id is the salt) */
#define SH_UNIT_RELEASE 9

/* 1 when DOOM or the product holds `request` (lower case), with its SHA-256 and its archive ("gameresources",
 * "snap_gameresources", "loose" or "product") in `source`; 0 when neither does; -1 when the game's files cannot be read. */
typedef int (*sh_unit_game_fn)(void *context, const char *request, char sha256[SH_MB_HASH_HEX + 1], char *source,
                               size_t cap);

typedef struct sh_unit_env {
    sh_unit_game_fn game;        /* required */
    void *game_context;
} sh_unit_env;

typedef struct sh_unit {
    int kind;                    /* SH_UNIT_* */
    int absent_root;             /* failed lookup: the built mod has no file providing the selected name */
    int empty;                   /* a support, map or rule unit that gives a map nothing: no file, pointer or share */
    char *root;                  /* the root's name (above) */
    char hash[SH_MB_HASH_HEX + 1];   /* SHA-256 of the manifest: the unit's identity */
    char *manifest;              /* the canonical bytes, NUL-terminated */
    size_t manifest_len;
    size_t files, pointers;      /* carried files; game and product pointers */
    unsigned long long bytes;    /* carried bytes */
    unsigned char *keep;         /* per file of the bundle the unit was made from: 1 carried or pointed to */
    long *from;                  /* per kept file: the file whose edge brought it in, -1 for a seed (why a file is in) */
    char spelled[SH_MB_ID_MAX + 1];
} sh_unit;

/* The unit of `name` in `b`, whose files are in `folder`. `name` is a root's name, or a name a map spells: a
 * placed name gives its object's unit, a name of another file of the mod that file's asset unit. 1 with *out
 * filled (sh_unit_free), or 0 with the reason in *why (malloc'd): no file of the mod has the name (absent_root),
 * a file changed since the build, a proof failed, unreadable game files, or out of memory. The map unit always
 * exists; `empty` says it carries nothing. */
int  sh_unit_of(const sh_mb_bundle *b, const char *folder, const char *name, const sh_unit_env *env, sh_unit *out,
                char **why);
/* Compute `out[0..count-1]` for `roots[0..count-1]` over one shared graph of `b` in `folder`. Each `out[i]` matches
 * sh_unit_of(b, folder, roots[i], env, &out[i], why); a root absent from `b` sets out[i].absent_root = 1 without
 * failing the batch. Returns 1 on success (including count == 0), or 0 with *why on error (any partial out[] freed). */
int  sh_unit_of_many(const sh_mb_bundle *b, const char *folder, const char *const *roots, size_t count,
                     const sh_unit_env *env, sh_unit *out, char **why);
void sh_unit_free(sh_unit *u);

/* The release unit of the built mod `b` in `folder`, as the Workshop publishes it: every file of the build (each
 * checked against the build), every pointer, and the whole mod.json but the block Snapmap+ writes (its name,
 * description, an optional "renamed" {"<old root>": "<new root>"} map); root {"kind":"release","name":<salt>}.
 * The same mod gives the same unit from the author's folder and from a release folder materialized from it. 1 with
 * *out (sh_unit_free); 0 with *why (malloc'd). */
int  sh_unit_release(const sh_mb_bundle *b, const char *folder, const sh_unit_env *env, sh_unit *out, char **why);

/* The stock unit of a name a map spells (docs/authoring.md, "Stock content"): no file, every DOOM file the name reaches
 * that SnapMap does not offer as a pointer (sh_mb_stock_closure, at its own path below native/), and the campaign
 * settings; root {"kind":"stock","name":<name>}. 1 with *out (sh_unit_free); `empty` (no pointer) when SnapMap offers
 * the name, so the map needs no unit for it. 0 with *why (malloc'd) when the installed game cannot be read. */
int  sh_unit_stock(const char *name, sh_unit *out, char **why);
/* 1 with the exact pinned stock unit regenerated from the installed archives (including the earlier recipe). */
int  sh_unit_stock_for_pin(const char *name, const char *pin, sh_unit *out, char **why);

/* The files of `b` a map is served when it places `roots` (`count` names, each as sh_unit_of takes one, a rule's
 * "map" or "rule/<id>" when the map turned it on): per file of the bundle, 1 when the unit of one of the roots, or
 * the mod's support unit, carries it or points to it. It is the
 * union of those units' files, found without making a unit: no manifest, no proof, no question to the game, and
 * no file read that an earlier walk of the build has read. A name the mod does not have adds nothing. 1 with
 * *keep (malloc'd, b->file_count bytes); 0 with *why (malloc'd) when a file the closure reads does not read or is
 * no longer the build's. */
int  sh_unit_view(const sh_mb_bundle *b, const char *folder, const char *const *roots, size_t count,
                  unsigned char **keep, char **why);

/* Why each file of a build travels: for the Mods tab's "why is this file here". A root is an object a map can place
 * (a module, a Toybox row, an entityDef the mod adds) or the map root, taken in that order; a file's reason is the
 * first root whose unit keeps it and the files of the build from that root's own file down to the one that names
 * it. A file no unit keeps has no root: a published map does not carry it. */
typedef struct sh_unit_reason {
    char *root;                  /* the first root that keeps the file (its name, modunit.h roots); NULL when none */
    size_t *via, via_count;      /* files of the bundle, the root's first: each names the next, the last names this */
    unsigned roots;              /* how many roots' units keep the file */
} sh_unit_reason;
/* 1 with *out (b->file_count reasons; sh_unit_reasons_free); 0 with *why (malloc'd). No unit is made and no file
 * checked against the build. */
int  sh_unit_reasons(const sh_mb_bundle *b, const char *folder, sh_unit_reason **out, char **why);
void sh_unit_reasons_free(sh_unit_reason *r, size_t count);

/* Closures are walked over a graph of the build: what each file's bytes say to a closure (its refs, kept beside
 * the build in <folder>\.build\refs.cache and read from a file once per content) and, per file, what a visit
 * reaches. The graph of a build stays in memory for the units and views that follow. sh_unit_warm makes it whole
 * for `b` after a build (it reads the files whose refs the cache lacks, and takes from the build that each file
 * is unchanged); sh_unit_forget drops every graph in memory. Neither changes what a unit or a view is. */
void sh_unit_warm(const sh_mb_bundle *b, const char *folder);

/* The map rules a mapper turns on per map (docs/authoring.md, "Map rules"): the default rule ("map") when the mod
 * has content of that scope, then each rules/<id>/ folder ("rule/<id>") with its rule.json's name and description.
 * The default rule's name is "" and its description says what it changes (SH_UNIT_MAP_RULE_TEXT). 1 with *out
 * (sh_unit_rules_free); 0 with *why (malloc'd). */
typedef struct sh_unit_rule {
    char *root;                  /* "map" or "rule/<id>" */
    char *name;                  /* the rule's name, "" when it has none */
    char *description;           /* its description, "" when it has none */
} sh_unit_rule;
#define SH_UNIT_MAP_RULE_TEXT "Changes for the whole map: %s."
/* The build's sentence for an entry script that belongs to no object: it is the default map rule's. */
#define SH_UNIT_SCRIPT_RULE_TEXT "%s runs only when a mapper turns on a rule; to make it travel with an object, write owns(\"<object>\") in it."
int  sh_unit_rules(const sh_mb_bundle *b, const char *folder, sh_unit_rule **out, size_t *count, char **why);
void sh_unit_rules_free(sh_unit_rule *r, size_t count);
/* Visit the author path of each entry script outside rules/ that belongs to no object. Returns how many, -1 when the
 * build's files could not be traced. */
int  sh_unit_unowned_scripts(const sh_mb_bundle *b, const char *folder, void (*fn)(void *context, const char *path),
                             void *context);
/* What the editor withdraws of a build while a map is open (modserve.h, "rule view"): per file, 1 when only map rules
 * the map does not turn on carry it: a rule's unit keeps it and neither the support unit, the unit of any object the
 * mod offers, nor a rule among `on` ("map", "rule/<id>", `count` of them) does. 1 with *off (malloc'd); 0 with *why. */
int  sh_unit_rules_off(const sh_mb_bundle *b, const char *folder, const char *const *on, size_t count,
                       unsigned char **off, char **why);
/* 1 when `root` is one of `on` (`count` roots). */
int  sh_unit_rules_on_has(const char *const *on, size_t count, const char *root);
/* After a build (modlibrary.h sh_ms_set_build_listener): sh_unit_warm, then the build's Map Rules report said once
 * (what travels with what a map places, what a mapper turns on, each script that belongs to no object). */
void sh_unit_built(const sh_mb_bundle *b, const char *folder);
void sh_unit_forget(void);

/* Write the unit's manifest at <content root>\units\<hash>.json (a file already there with those bytes is kept).
 * The content root is the profile's cache/content folder (SPEC-distribution 2.11). 1 on success; 0 with *why. */
int  sh_unit_store(const sh_unit *u, const char *content_root, char **why);

/* The kept files' bytes for a composition: the local path of the unit file at `path` (the mod's own path), malloc'd,
 * or NULL when it is not here. */
typedef char *(*sh_unit_source_fn)(void *context, const char *path);

/* A composition: a mod folder made at `dest` (it must not exist) from the given unit manifests under namespace
 * `salt` and name `name`, each file checked against its SHA-256 as copied. 1 with the build in *out
 * (sh_mb_free); 0 with *why and `dest` removed. */
int  sh_unit_compose(const char *const *manifests, const size_t *lens, size_t count, sh_unit_source_fn source,
                     void *source_context, const char *salt, const char *name, const sh_mb_resolver *resolver,
                     const char *dest, sh_mb_bundle *out, char **why);

/* A file of no unit that a composition carries (a stand-in for an absent object), at the mod's own path;
 * written only where no unit puts a file. */
typedef struct sh_unit_extra { const char *path; const char *text; size_t len; } sh_unit_extra;

/* sh_unit_compose with `extras` and, when `link` is 1, each unit file hard-linked from its source where the volume
 * allows (a copy otherwise); every file is checked against its SHA-256 either way. */
int  sh_unit_compose_ex(const char *const *manifests, const size_t *lens, size_t count, sh_unit_source_fn source,
                        void *source_context, const sh_unit_extra *extras, size_t extra_count, int link,
                        const char *salt, const char *name, const sh_mb_resolver *resolver, const char *dest,
                        sh_mb_bundle *out, char **why);

/* A release folder at `dest` (it must not exist) from the release unit `manifest`: each file hard-linked from
 * `source` (a checked copy where the volume refuses), then marked read-only; DOOM's bytes where the author's folder
 * held them; mod.json as the release's share with the block {"format":2,"salt":<the release's salt>}; built as an
 * author's folder (sh_mb_build) and saved (.build\). 1 with *out (sh_mb_free); 0 with *why and `dest` removed. */
int  sh_unit_materialize_release(const char *manifest, size_t len, sh_unit_source_fn source, void *source_context,
                                 const sh_mb_resolver *resolver, const char *dest, sh_mb_bundle *out, char **why);

/* The author name of the object a map places as `name` in the built mod `b` (an entityDef, a Toybox row or a module:
 * entities/crate, decls/snapeditorentitydef/crate_row, map-modules/rooms/hall), as the Workshop names a release's roots;
 * malloc'd, NULL when the mod has no such object. No file is read. */
char *sh_unit_object_root(const sh_mb_bundle *b, const char *name);

/* The aliases a release folder serves for an author's renames (mod.json "renamed" {"<old root>": "<new root>"}):
 * for each old entities/ or map-modules/ root whose new root the release carries and whose old one it does not, a decl
 * at the old author path inheriting the new object, so a map that placed the old name loads the new object. 1 with
 * *out (sh_unit_aliases_free; NULL and 0 when none), 0 out of memory or not a manifest. */
int  sh_unit_rename_aliases(const char *manifest, size_t len, sh_unit_extra **out, size_t *count);
void sh_unit_aliases_free(sh_unit_extra *a, size_t n);

/* 1 when `type` (a decl type, any case) is one the game finds by enumeration, never by a name a file spells (the
 * conductor numbers the AI scores and encounters). */
int  sh_unit_enumerated_type(const char *type);

/* The name key of the n bytes at s under mods/<ns>/: lower case, '\' as '/', cut at '$', every character but
 * [a-z0-9/._] as '_', the last segment's extensions cut, written under mods/<salt>/ (salt NULL: ns). malloc'd, or
 * NULL when no name under mods/<ns>/ starts there. */
char *sh_unit_key(const char *s, size_t n, const char *ns, const char *salt);

#endif /* SNAPMAP_PLUS_MODUNIT_H */
