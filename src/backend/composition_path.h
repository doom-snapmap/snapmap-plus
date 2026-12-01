/* A row's composition in the content cache (modcache.h), under cache\content\served\:
 *   <chash>\               an empty folder: the row has a composition
 *   <chash>.json           the sidecar, replaced whole: what is here of the row ("complete", "units", "absent"),
 *                          "generation" with "virtual": true naming the view in force, and "rules", the builder's
 *                          rules number (SH_MB_RULES) the view's build manifest was written under
 *   <chash>.v-<generation> the view: the composition's mod.json and build manifest, and where its files are
 * A composition holds no file of its own. Each file the build manifest lists is the blob of its SHA-256
 * (cache\content\files\<2 hex>\<sha256>): a unit's file as it was downloaded, or copied there from the local mod
 * it was found in, so a composition never changes when its author's folder does. A view is written once and never
 * changed; a new composition of the row gets a new generation.
 *
 * The view's text: a first line "snapmap-plus view 1", then records, each on its own line:
 *   M <length>   then that many bytes: mod.json            B <length>   then that many bytes: the build manifest
 *   T <sha256>   a file no unit carries (a stand-in's text), kept in the blob store for this composition
 * A view with no M and B is a row with nothing here: it serves nothing.
 *
 * Earlier caches held a folder of files per composition: <chash>.g-<generation>\, or, older still, <chash>\ itself
 * (a sidecar without "virtual"). The index still reads one; the cache turns it into a view when its row is next
 * prepared, and at a sweep. */
#ifndef SNAPMAP_PLUS_COMPOSITION_PATH_H
#define SNAPMAP_PLUS_COMPOSITION_PATH_H

#include "modbundle.h"
#include "mp_json.h"
#include "../common/text.h"
#include <stdlib.h>
#include <string.h>

static __inline mpj *sh_composition_side(const char *base)
{
    char *path = sh_textf("%s.json", base);
    size_t n = 0;
    unsigned char *data = path ? sh_mb_read_file(path, 1u << 24, &n) : NULL;
    mpj *side = data ? mpj_parse((char *)data, n) : NULL;
    free(data);
    free(path);
    return side;
}

static __inline char *sh_composition_dir(const char *base, const mpj *side)
{
    const mpj *g = side ? mpj_get(side, "generation") : NULL;
    if (!g) return sh_text(base);
    if (g->type != MPJ_STR || strlen(g->text) != 32 || strspn(g->text, "0123456789abcdef") != 32) return NULL;
    return sh_textf("%s.g-%s", base, g->text);
}

/* 1 when the sidecar names a view. */
static __inline int sh_composition_virtual(const mpj *side)
{
    const mpj *v = side ? mpj_get(side, "virtual") : NULL;
    return v && v->type == MPJ_BOOL && v->b;
}

/* 1 when the sidecar's composition can be served by this version: a view whose build manifest was written under
 * this version's builder rules. A view of other rules names files as that version did (a sound decl, for one), so
 * its row has nothing here until the cache composes it again from its units, at the row's next load. An earlier
 * cache's folder is read as it is and judged once the cache has made it a view. */
static __inline int sh_composition_current(const mpj *side)
{
    const mpj *r = side ? mpj_get(side, "rules") : NULL;
    if (!sh_composition_virtual(side)) return side != NULL;
    return r && mpj_is_num(r) && mpj_int(r) == SH_MB_RULES;
}

/* The view's file for a virtual sidecar (malloc'd), or NULL. */
static __inline char *sh_composition_view_path(const char *base, const mpj *side)
{
    const mpj *g = side ? mpj_get(side, "generation") : NULL;
    if (!sh_composition_virtual(side) || !g || g->type != MPJ_STR || strlen(g->text) != 32 ||
        strspn(g->text, "0123456789abcdef") != 32)
        return NULL;
    return sh_textf("%s.v-%s", base, g->text);
}

typedef struct sh_composition_view {
    char *data;                      /* the file's text; the pointers below are into it */
    const char *mod, *build;         /* NULL: the row has nothing here */
    size_t mod_len, build_len;
    char **texts;                    /* SHA-256s of the files no unit carries */
    size_t ntexts;
} sh_composition_view;

static __inline void sh_composition_view_free(sh_composition_view *v)
{
    free(v->data);
    free(v->texts);
    memset(v, 0, sizeof *v);
}

/* Read a view. 1 with *v filled (sh_composition_view_free), 0 when the file is not there or is not a view. */
static __inline int sh_composition_view_read(const char *path, sh_composition_view *v)
{
    static const char head[] = "snapmap-plus view 1\n";
    size_t len = 0, ct = 0;
    char *p, *end;
    memset(v, 0, sizeof *v);
    if (!path || !(v->data = (char *)sh_mb_read_file(path, 1u << 30, &len))) return 0;
    if (len < sizeof head - 1 || memcmp(v->data, head, sizeof head - 1)) goto bad;
    end = v->data + len;
    for (p = v->data + sizeof head - 1; p < end;) {
        char tag = p[0], *nl;
        if (p + 2 > end || p[1] != ' ') goto bad;
        p += 2;
        if (tag == 'M' || tag == 'B') {
            char *q = p;
            unsigned long long n = strtoull(p, &q, 10);
            if (q == p || q >= end || *q != '\n' || n >= (unsigned long long)(end - q - 1) || q[1 + n] != '\n') goto bad;
            q[1 + n] = 0;
            if (tag == 'M') { v->mod = q + 1; v->mod_len = (size_t)n; }
            else { v->build = q + 1; v->build_len = (size_t)n; }
            p = q + 2 + n;
            continue;
        }
        if (!(nl = (char *)memchr(p, '\n', (size_t)(end - p)))) goto bad;
        *nl = 0;
        if (tag == 'T') {
            if (v->ntexts == ct) {
                size_t cap = ct ? ct * 2 : 16;
                char **g = (char **)realloc(v->texts, cap * sizeof *g);
                if (!g) goto bad;
                v->texts = g;
                ct = cap;
            }
            if (strlen(p) != 64 || strspn(p, "0123456789abcdef") != 64) goto bad;
            v->texts[v->ntexts++] = p;
        } else goto bad;
        p = nl + 1;
    }
    if (!v->mod != !v->build) goto bad;
    return 1;
bad:
    sh_composition_view_free(v);
    return 0;
}

/* The file that serves a view's file of hash `sha` (malloc'd): its blob in the content cache whose served folder
 * holds the composition `base`. */
static __inline char *sh_composition_view_file(const char *base, const char *sha)
{
    const char *cut = base ? strrchr(base, '\\') : NULL;
    size_t n;
    /* <content>\served\<chash> */
    for (n = cut ? (size_t)(cut - base) : 0; n && base[n - 1] != '\\'; n--) {}
    if (!n || !sha || strlen(sha) != 64) return NULL;
    return sh_textf("%.*sfiles\\%.2s\\%s", (int)n, base, sha, sha);
}
#endif
