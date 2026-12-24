/* Author files under editor/ are assembled before normal mod name resolution. */
static mpj *mb_editor_object(mpj *parent, const char *key)
{
    mpj *obj = mpj_get(parent, key);
    char *copy;
    if (obj) return obj->type == MPJ_OBJ ? obj : NULL;
    obj = mpj_new(MPJ_OBJ);
    copy = mb_strdup(key);
    if (!obj || !copy || !mpj_obj_append(parent, copy, strlen(key), obj)) {
        free(copy);
        free(obj);
        return NULL;
    }
    return obj;
}

static int mb_editor_join(mpj *target, mpj *source, const char *file, char **cause)
{
    for (int i = 0; i < source->n; i++) {
        const char *key = source->keys[i];
        if (!*key || strlen(key) != source->klens[i])
            return mb_cause(cause, "%s contains an invalid empty or NUL key", file);
        if (mpj_get(target, key)) return mb_cause(cause, "%s defines %s more than once", file, key);
        if (!mpj_obj_append(target, source->keys[i], source->klens[i], source->items[i]))
            return mb_cause(cause, "out of memory");
        source->items[i] = NULL;
        source->keys[i] = NULL;
    }
    return 1;
}

#include "strcatalog.h"

static int mb_blocking_material(const mpj *item, const char *id)
{
    static const char *const fields[] = { "material", "icon", "title", "description", "category" };
    if (!sh_editor_id_valid(id) || item->n != 5) return 0;
    for (int i = 0; i < 5; i++) {
        const mpj *v = mpj_get(item, fields[i]);
        if (!v || v->type != MPJ_STR || strlen(v->text) != v->len) return 0;
        const char *s = v->text;
        if (i == 4) return sh_editor_blocking_category(s) != NULL;
        if (i < 2 && strncmp(s, "materials/", 10)) return 0;
        if (!sh_editor_id_valid(i >= 2 && !_strnicmp(s, "#str_", 5) ? s + 5 : s)) return 0;
    }
    return 1;
}

static int mb_editor_file(mpj *root, const wchar_t *dir, const wchar_t *leaf, int catalog, char **cause)
{
    wchar_t *path = mb_wjoin(dir, leaf);
    char *file = sh_mb_utf8(leaf);
    size_t len = 0;
    char *text = path ? (char *)mb_read_wfile(path, MB_ANY_SIZE, &len) : NULL, *reason = NULL;
    mpj *doc = text ? mb_json_parse(text, len, &reason) : NULL, *target;
    int ok = 0;
    if (!file || !doc || doc->type != MPJ_OBJ) {
        mb_cause(cause, "editor/%s%s must contain a JSON object (%s)", catalog ? "strings/" : "",
                 file ? file : "?", reason ? reason : "missing or invalid file");
        goto done;
    }
    if (catalog || !_wcsicmp(leaf, L"strings.json")) {
        target = mb_editor_object(root, "strings");
        if (!target) goto done;
        ok = mpj_set(target, catalog ? file : "", doc);
        doc = NULL;
    } else {
        mpj *editor = mb_editor_object(root, "editor");
        if (!editor) goto done;
        for (int i = 0; i < doc->n; i++) {
            const char *key = doc->keys[i];
            mpj *entries = doc->items[i];
            if (strcmp(key, "modules") && strcmp(key, "tabs") && strcmp(key, "tiles") && strcmp(key, "sheets") &&
                strcmp(key, "settings") && strcmp(key, "entity_properties") && strcmp(key, "blocking_materials")) {
                mb_cause(cause, "editor/%s: unknown section %s", file, key); goto done;
            }
            if (entries->type != MPJ_OBJ || !(target = mb_editor_object(editor, key))) {
                mb_cause(cause, "editor/%s: %s needs an object of IDs", file, key); goto done;
            }
            for (int j = 0; j < entries->n; j++)
                if (entries->items[j]->type != MPJ_OBJ) {
                    mb_cause(cause, "editor/%s: %s.%s must be an object", file, key, entries->keys[j]); goto done;
                }
            if (!strcmp(key, "blocking_materials")) {
                for (int j = 0; j < entries->n; j++) {
                    if (!mb_blocking_material(entries->items[j], entries->keys[j])) {
                        mb_cause(cause, "editor/%s: blocking_materials.%s needs material and icon paths under materials/, "
                                 "title and description keys, and a valid category.", file, entries->keys[j]);
                        goto done;
                    }
                }
            }
            if (!strcmp(key, "tabs")) {
                for (int j = 0; j < entries->n; j++) {
                    const mpj *tab = entries->items[j], *title = mpj_get(tab, "title");
                    const char *id = entries->keys[j], *value = title && title->type == MPJ_STR ? title->text : NULL;
                    if (!sh_editor_id_valid(!_strnicmp(id, "#str_", 5) ? id + 5 : id) || tab->n != 1 ||
                        !value || strlen(value) != title->len || !sh_editor_id_valid(!_strnicmp(value, "#str_", 5) ? value + 5 : value)) {
                        mb_cause(cause, "editor/%s: tab %s needs a title string key", file, id); goto done;
                    }
                }
            }
            if (!strcmp(key, "sheets") || !strcmp(key, "settings") || !strcmp(key, "entity_properties")) {
                int per_target = !strcmp(key, "sheets") || !strcmp(key, "entity_properties");
                int is_sheets = !strcmp(key, "sheets");
                int is_eprops = !strcmp(key, "entity_properties");
                for (int j = 0; j < (per_target ? entries->n : 1); j++) {
                    mb_buf raw = {0};
                    char why[256] = {0};
                    int valid = mb_json_canon(per_target ? entries->items[j] : entries, &raw, NULL) && !raw.oom &&
                        (is_sheets ? sh_editor_sheets_validate(raw.p, why, sizeof why) :
                         is_eprops ? sh_editor_entity_props_validate(raw.p, why, sizeof why) :
                                     sh_editor_settings_validate(raw.p, why, sizeof why));
                    free(raw.p);
                    if (!valid) { mb_cause(cause, "editor/%s: %s", file, *why ? why : "invalid panel"); goto done; }
                }
            }
            if (!mb_editor_join(target, entries, file, cause)) goto done;
        }
        ok = 1;
    }
done:
    if (!ok && cause && !*cause) mb_cause(cause, "out of memory");
    mpj_free(doc);
    free(reason); free(file); free(path); free(text);
    return ok;
}

static int mb_editor_scan(mpj *root, const wchar_t *dir, int catalog, char **cause)
{
    wchar_t *pattern = mb_wjoin(dir, L"*");
    WIN32_FIND_DATAW fd;
    HANDLE h = pattern ? FindFirstFileW(pattern, &fd) : INVALID_HANDLE_VALUE;
    int ok = 1;
    DWORD error;
    free(pattern);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND ? 1 : mb_cause(cause, "cannot list editor files");
    do {
        const wchar_t *leaf = fd.cFileName, *ext;
        if (!wcscmp(leaf, L".") || !wcscmp(leaf, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { ok = mb_cause(cause, "editor files must be real files and folders"); break; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!catalog && !_wcsicmp(leaf, L"strings")) {
                wchar_t *sub = mb_wjoin(dir, leaf);
                ok = sub && mb_editor_scan(root, sub, 1, cause);
                free(sub);
            }
            continue;
        }
        ext = wcsrchr(leaf, L'.');
        if (ext && ext != leaf && !_wcsicmp(ext, L".json"))
            ok = mb_editor_file(root, dir, leaf, catalog, cause);
    } while (ok && FindNextFileW(h, &fd));
    error = GetLastError();
    FindClose(h);
    if (ok && error != ERROR_NO_MORE_FILES) return mb_cause(cause, "could not finish reading editor files");
    return ok;
}

static int mb_editor_conditions(const mpj *root, char **cause)
{
    const mpj *editor = mpj_get(root, "editor"), *targets = mpj_get(editor, "sheets"), *settings = mpj_get(editor, "settings");
    mb_buf controls = {0};
    int ok = 1;
    if (!targets) return 1;
    if (settings && (!mb_json_canon(settings, &controls, cause) || controls.oom)) ok = 0;
    for (int i = 0; ok && i < targets->n; i++) {
        mb_buf pages = {0};
        char why[256] = {0};
        ok = mb_json_canon(targets->items[i], &pages, cause) && !pages.oom &&
             sh_editor_sheets_check_conditions(pages.p, controls.p ? controls.p : "{}", why, sizeof why);
        free(pages.p);
        if (!ok) mb_cause(cause, "editor sheets for %s: %s", targets->keys[i], *why ? why : "invalid settings");
    }
    free(controls.p);
    return ok;
}

static int mb_fold_strings(mpj *root, int files, char **cause)
{
    mpj *strings = mpj_get(root, "strings");
    const char *duplicate = NULL, *where = files ? "editor/strings.json" : "mod.json strings";
    if (!strings || sh_catalog_fold(strings, files, &duplicate)) return 1;
    if (duplicate) return mb_cause(cause, "%s gives %s twice. Keep one spelling of this key.", where, duplicate);
    return mb_cause(cause, "%s needs an object with a name and text for each label.", where);
}

/* A materialized unit already stores the effective editor source beside its compiled decls. */
static int mb_materialized_editor_source(const wchar_t *folder, const mpj *root)
{
    mpj *manifest = mb_read_manifest(folder, mb_identity(mpj_get(root, SH_MB_BLOCK_KEY)));
    const mpj *units = manifest ? mpj_get(manifest, "units_of") : NULL;
    int ok = units && units->type == MPJ_ARR && units->n > 0;
    for (int i = 0; ok && i < units->n; i++) ok = mb_is_hex64(units->items[i]);
    mpj_free(manifest);
    return ok;
}

static int mb_inline_modules(const mpj *root)
{
    const mpj *e = mpj_get(root, "editor");
    return e && e->type == MPJ_OBJ && mpj_get(e, "modules") &&
        e->n == 1 + (mpj_get(e, "tabs") != NULL);
}

/* NULL with no cause means the untouched mod.json is already the effective source. */
static char *mb_editor_base(const wchar_t *folder, const char *source, size_t len, size_t *size, char **cause)
{
    wchar_t *dir = folder ? mb_wjoin(folder, L"editor") : NULL;
    DWORD attr, err;
    mpj *root;
    mb_buf json = {0};
    if (folder && !dir) { mb_cause(cause, "out of memory"); return NULL; }
    attr = dir ? GetFileAttributesW(dir) : INVALID_FILE_ATTRIBUTES;
    err = dir ? GetLastError() : ERROR_FILE_NOT_FOUND;
    if (attr == INVALID_FILE_ATTRIBUTES) {
        free(dir);
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
            mb_cause(cause, "cannot read the editor folder");
            return NULL;
        }
        root = mb_json_parse(source, len, cause);
        if (!root) return NULL;
        if (folder && mpj_get(root, "editor") && !mb_inline_modules(root) && !mb_materialized_editor_source(folder, root)) {
            mb_cause(cause, "move mod.json editor definitions into editor/*.json");
        } else if (mpj_get(root, "strings") || mb_inline_modules(root)) {
            if (mb_fold_strings(root, 0, cause) && mb_json_canon(root, &json, cause) && !json.oom) *size = json.n;
            else { free(json.p); json.p = NULL; }
        }
        mpj_free(root);
        return json.p;
    }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        mb_cause(cause, "editor must be a real folder"); free(dir); return NULL;
    }
    root = mb_json_parse(source, len, cause);
    if (root && root->type == MPJ_OBJ) {
        const mpj *inline_strings = mpj_get(root, "strings");
        if (mpj_get(root, "editor") && mb_materialized_editor_source(folder, root)) {
            if (inline_strings) {
                if (mb_fold_strings(root, 0, cause) && mb_json_canon(root, &json, cause) && !json.oom) *size = json.n;
                else { free(json.p); json.p = NULL; }
            }
            mpj_free(root);
            free(dir);
            return json.p;
        }
        if (inline_strings && inline_strings->type == MPJ_OBJ && inline_strings->n)
            mb_cause(cause, "move mod.json strings into editor/strings.json before using the editor folder");
        else if (mpj_get(root, "editor") && !mb_inline_modules(root)) mb_cause(cause, "move mod.json editor definitions into editor/*.json");
        else if (mb_editor_scan(root, dir, 0, cause) && mb_fold_strings(root, 1, cause) &&
                 mb_editor_conditions(root, cause) && mb_json_canon(root, &json, cause) && !json.oom)
            *size = json.n;
        else { free(json.p); json.p = NULL; }
    }
    free(dir);
    mpj_free(root);
    return json.p;
}

char *sh_mb_read_editor_source(const char *folder, size_t *len)
{
    wchar_t *dir = folder ? sh_mb_wpath(folder) : NULL, *path = dir ? mb_wjoin(dir, L"mod.json") : NULL;
    size_t n = 0;
    char *source = path ? (char *)mb_read_wfile(path, MB_ANY_SIZE, &n) : NULL, *reason = NULL;
    char *effective = source ? mb_editor_source(dir, source, n, &n, &reason) : NULL;
    if (effective || reason) { free(source); source = effective; }
    free(reason); free(path); free(dir);
    if (len) *len = source ? n : 0;
    return source;
}

#include "modbundle_sidecars.inc"

static int mb_module_sources(mpj *doc,const wchar_t *dir,const char *prefix,int depth,char **cause){
 if(depth>48)return 0;
 wchar_t *pattern=mb_wjoin(dir,L"*");WIN32_FIND_DATAW data;
 HANDLE h=pattern?FindFirstFileW(pattern,&data):INVALID_HANDLE_VALUE;free(pattern);
 if(h==INVALID_HANDLE_VALUE)return GetLastError()==ERROR_FILE_NOT_FOUND;
 int ok=1;
 do{
 if(!wcscmp(data.cFileName,L".")||!wcscmp(data.cFileName,L".."))continue;
 if(data.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT){ok=0;break;}
 char *leaf=sh_mb_utf8(data.cFileName),*key=leaf?sh_textf("%s%s%s",prefix,*prefix?"/":"",leaf):NULL;
 wchar_t *path=mb_wjoin(dir,data.cFileName);
 if(!path||!key)ok=0;
 else if(data.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)ok=mb_module_sources(doc,path,key,depth+1,cause);
 else if(mb_ends(key,".source.json"))ok=mb_recipe_add(doc,dir,path,key,cause);
 else if(mb_ends(key,".decl")){
 size_t n=0;char *body=(char*)mb_read_wfile(path,64u<<20,&n);
 key[strlen(key)-5]=0;
 ok=body&&!_strlwr_s(key,strlen(key)+1)&&sh_module_metadata(doc,key,body,n);free(body);
 }
 free(path);free(leaf);free(key);
 }while(ok&&FindNextFileW(h,&data));
 FindClose(h);return ok;
}
static char *mb_editor_modules(const wchar_t *folder,const char *source,size_t len,size_t *size,char **cause){
 char *base=mb_editor_base(folder,source,len,size,cause);
 if(!folder||(cause&&*cause))return base;
 wchar_t *dir=mb_wjoin(folder,L"map-modules");
 DWORD attr=dir?GetFileAttributesW(dir):INVALID_FILE_ATTRIBUTES;
 if(attr==INVALID_FILE_ATTRIBUTES){free(dir);return base;}
 mpj *doc=mb_json_parse(base?base:source,base?*size:len,cause);
 int ok=doc&&!(attr&FILE_ATTRIBUTE_REPARSE_POINT)&&mb_module_sources(doc,dir,"",0,cause);
 free(dir);free(base);
 const mpj *rows=mpj_get(mpj_get(doc,"editor"),"modules");
 if(rows&&rows->type!=MPJ_OBJ)ok=0;
 for(int i=0;ok&&rows&&i<rows->n;i++){
 const char *key=rows->keys[i];const mpj *item=rows->items[i];
 if(strncmp(key,"map-modules/",12)||strstr(key,"..")||strchr(key,'\\')||strchr(key,':')||
 strlen(key)!=rows->klens[i]||!key[12]||item->type!=MPJ_OBJ){ok=0;break;}
 char *rel=sh_textf("%s.decl",key);wchar_t *full=rel?mb_file_wpath(folder,rel):NULL;
 ok=full&&GetFileAttributesW(full)!=INVALID_FILE_ATTRIBUTES;free(rel);free(full);
 for(int j=0;ok&&j<item->n;j++){
 const char *field=item->keys[j];const mpj *v=item->items[j];
 if(!strcmp(field,"order"))ok=mpj_is_num(v)&&mpj_is_plain_int(v->text,v->len)&&mpj_int(v)>=INT_MIN&&mpj_int(v)<=INT_MAX;
 else ok=(!strcmp(field,"title")||!strcmp(field,"description")||!strcmp(field,"tab")||!strcmp(field,"icon"))&&
 v->type==MPJ_STR&&v->len&&v->len<512&&strlen(v->text)==v->len&&!strstr(v->text,"..")&&!strpbrk(v->text,"\r\n\\");
 }
 }
 mb_buf json={0};
 if(ok&&mb_json_canon(doc,&json,cause)&&!json.oom)*size=json.n;
 else{free(json.p);json.p=NULL;if(cause&&!*cause)mb_cause(cause,"Check the module source, card fields and map-modules paths in the Toybox.");}
 mpj_free(doc);return json.p;
}
