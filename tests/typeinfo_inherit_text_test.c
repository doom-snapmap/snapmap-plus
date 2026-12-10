/* Effective entityDef edit text and reparenting through native and source-backed lookups. */
#include "../src/backend/typeinfo.c"
#include <assert.h>

/* Other typeinfo entry points use the console, reflection and clipboard. */
uintptr_t sig_addr_by_name(const sig_result *r, size_t n, const char *name) { abort(); }
uintptr_t glb_resolve(const uint8_t *base, const char *name, glb_status *status) { abort(); }
char *sh_modserve_resource_names(const void *list) { abort(); }
void sh_iface_text_free(void *p) { abort(); }
const char *cmd_argv(idCmdArgs *args, int n) { abort(); }
void sh_printf(const char *fmt, ...) { abort(); }
int sh_clipboard_set(const char *text) { abort(); }
void backend_log(const char *message) { fprintf(stderr, "%s\n", message); }

#define BASE_EDIT "edit = { mass = 40; movement = { speed = 12; } }"
#define STOCK_EDIT "edit = { factionName = \"boss\"; movement = { aasName = \"aas_monster256\"; } }"
#define MOD_EDIT "edit = { factionName = \"baron\"; movement = { aasName = \"aas_monster128\"; } }"
#define EMPTY_EDIT "edit = {}"

enum { BASE, STOCK, MOD, UNKNOWN, COUNT };
static struct definition {
    const char *name, *prepared, *source;
    unsigned char record[0x168];
} definitions[COUNT] = {
    { "ai/base", BASE_EDIT, "{ class = \"idAI2\"; " BASE_EDIT " }" },
    { "ai/retail", STOCK_EDIT, "{ inherit = \"ai/base\"; expandInheritance = false; " STOCK_EDIT " }" },
    { "mods/fixture/boss", MOD_EDIT, "{ inherit = \"ai/retail\"; expandInheritance = false; " MOD_EDIT " }" },
    { "snapmaps/unknown", EMPTY_EDIT, "{ class = \"idEntity\"; " EMPTY_EDIT " }" }
};
static int archive_reads, mod_reads;

static struct definition *find_definition(const char *name)
{
    for (int i = 0; i < COUNT; ++i)
        if (!_stricmp(name, definitions[i].name)) return &definitions[i];
    return NULL;
}

static void *native_find(void *ctx, const char *name)
{
    struct definition *d = find_definition(name);
    assert(ctx == definitions);
    return d ? d->record : NULL;
}

int sh_imgpreview_read_payload(int kind, const char *name, size_t limit, unsigned char **bytes, size_t *len)
{
    struct definition *d = find_definition(name);
    ++archive_reads;
    assert(kind == SH_ASSET_ENTITYDEF && _strnicmp(name, "mods/", 5));
    if (!d) return 0;
    *len = strlen(d->source);
    assert(*len <= limit);
    *bytes = (unsigned char *)_strdup(d->source);
    assert(*bytes);
    return 1;
}

sh_dt *sh_modserve_inherit_decl(const char *name)
{
    ++mod_reads;
    assert(!strcmp(name, definitions[MOD].name));
    const char *source = definitions[MOD].source;
    return sh_dt_parse(source, strlen(source), NULL, 0);
}

static void seed_native(void)
{
    for (int i = 0; i < COUNT; ++i) {
        struct definition *d = &definitions[i];
        *(const char **)(d->record + 0x08) = d->name;
        *(const char **)(d->record + SH_ENTITYDEF_EDIT_TEXT) = d->prepared;
    }
    definitions[BASE].record[SH_ENTITYDEF_EXPANDED] = 1;
    *(const char **)(definitions[BASE].record + SH_ENTITYDEF_PARENT_NAME) = "already/expanded";
    *(const char **)(definitions[STOCK].record + SH_ENTITYDEF_PARENT_NAME) = definitions[BASE].name;
    *(void **)(definitions[MOD].record + SH_ENTITYDEF_PARENT) = definitions[STOCK].record;
    g_decl_find = native_find;
    g_resource_mgr_ctx = definitions;
}

static void check_rebase(const char *previous, const char *next, const char *want)
{
    const char *body = "edit = { mass = 40; factionName = \"boss\"; movement = { speed = 12; "
                       "aasName = \"aas_monster256\"; } spawnPosition = { x = 8; } }";
    char out[1024];
    size_t n = 0;
    assert(sh_decl_text_rebase((const unsigned char *)body, strlen(body),
                               (const unsigned char *)previous, strlen(previous),
                               (const unsigned char *)next, strlen(next), out, sizeof out, &n));
    assert(n == strlen(want) && !strcmp(out, want));
}

static void check_chain(void)
{
    char *text[COUNT];
    for (int i = 0; i < COUNT; ++i) {
        size_t length = 0;
        text[i] = sh_typeinfo_inherit_text(definitions[i].name, &length);
        assert(text[i] && length == strlen(text[i]));
    }
    assert(strstr(text[MOD], "mass = 40;") && strstr(text[MOD], "speed = 12;"));
    assert(strstr(text[MOD], "factionName = \"baron\";") && strstr(text[MOD], "aasName = \"aas_monster128\";"));
    assert(!strstr(text[MOD], "\"boss\"") && !strstr(text[MOD], "\"aas_monster256\""));
    check_rebase(text[STOCK], text[MOD], "edit = {\n\tspawnPosition = {\n\t\tx = 8;\n\t}\n}");
    check_rebase(text[UNKNOWN], text[MOD], "edit = {\n\tfactionName = \"boss\";\n\tmovement = {\n"
                 "\t\taasName = \"aas_monster256\";\n\t}\n\tspawnPosition = {\n\t\tx = 8;\n\t}\n}");
    for (int i = 0; i < COUNT; ++i) free(text[i]);
}

int main(void)
{
    size_t length = 1;
    check_chain();
    assert(archive_reads && mod_reads);
    archive_reads = mod_reads = 0;
    seed_native();
    check_chain();
    assert(!archive_reads && !mod_reads);

    /* Only the unparsed private leaf falls back to its source. Its parents stay native. */
    definitions[MOD].record[0x2c] = 2;
    check_chain();
    assert(!archive_reads && mod_reads == 1);

    /* A broken chain cannot supply a partial parent for a destructive delta. */
    *(const char **)(definitions[STOCK].record + SH_ENTITYDEF_PARENT_NAME) = "MODS/FIXTURE/BOSS";
    assert(!sh_typeinfo_inherit_text(definitions[MOD].name, &length) && !length);
    *(const char **)(definitions[STOCK].record + SH_ENTITYDEF_PARENT_NAME) = "missing/parent";
    length = 1;
    assert(!sh_typeinfo_inherit_text(definitions[MOD].name, &length) && !length);
    puts("typeinfo_inherit_text_test: OK");
    return 0;
}
