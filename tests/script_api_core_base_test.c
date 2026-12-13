/* Exercise the script base library against a single served package and a fake dictionary. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script/script_runtime.h"

#define SALT "base0001"
static int fail, printed, warned, reads;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fail = 1; } } while (0)

static int files(void *ctx, const char *salt, sh_script_file_fn fn, void *arg)
{
    (void)ctx;
    CHECK(!strcmp(salt, SALT));
    fn(arg, "main.lua");
    return 1;
}
static int source(void *ctx, const char *salt, const char *path, char **out, size_t *len)
{
    CHECK(!strcmp(salt, SALT));
    if (strcmp(path, "main.lua")) return 0;
    *out = _strdup((char *)ctx);
    *len = strlen(*out);
    return 1;
}
static int data(void *ctx, const char *salt, const char *path, char **out, size_t *len)
{
    (void)ctx;
    CHECK(!strcmp(salt, SALT));
    ++reads;
    if (!strcmp(path, "missing")) return 0;
    if (!strcmp(path, "changed")) return -1;
    CHECK(!strcmp(path, "data/test.bin"));
    *out = (char *)malloc(3);
    memcpy(*out, "a\0b", 3);
    *len = 3;
    return 1;
}
static void release(void *ctx, char *p) { (void)ctx; free(p); }
static const char *language(void) { return "english"; }
static char *label(const char *key)
{
    if (!strcmp(key, "#str_world")) return _strdup("World");
    if (!strcmp(key, "#str_" SALT "_local")) return _strdup("Local");
    return NULL;
}
static void console(void *ctx, int level, const char *line)
{
    (void)ctx;
    if (level == SH_SCRIPT_LINE_PRINT && strstr(line, "timers\tcomplete")) printed++;
    if (level == SH_SCRIPT_LINE_WARNING && strstr(line, "Warning: test\twarning")) warned++;
}

int main(void)
{
    static const char script[] =
        "api = 1\n"
        "local t,w = now(),clock(); assert(t>=0 and w>=0 and clock()>=w)\n"
        "assert(tostring(native('fx/test'))=='fx/test' and not pcall(native,'bad name'))\n"
        "assert(select('#',uses('fx/'))==0 and select('#',owns('entities/boss'))==0)\n"
        "local p=platform(); assert(p.renderer=='opengl' and p.build=='13954591' and p.language=='english')\n"
        "local n=0; for k,v in pairs(p) do assert(p[k]==v); n=n+1 end; assert(n==3)\n"
        "assert(not pcall(function() p.language='x' end) and not pcall(rawset,p,'build',0))\n"
        "assert(not pcall(setmetatable,p,{}) and platform().build==p.build)\n"
        "assert(text('#str_world')=='World' and text('#str_local')=='Local' and text('#str_missing')==nil)\n"
        "assert(not pcall(text,'bad') and not pcall(text,'#str_world\\0'))\n"
        "assert(read_data('data/test.bin')=='a\\0b' and read_data('scripts/main.lua'):sub(1,7)=='api = 1')\n"
        "assert(read_data('missing')==nil and not pcall(read_data,'changed'))\n"
        "for _,s in ipairs{'',false,'/path','../file','a/../b','scripts/../x','a/./b','C:/file','C:file',"
        "'x\\\\y','a//b','mods/other/foo','x\\0y','a/','//server/share'} do assert(not pcall(read_data,s)) end\n"
        "assert(not pcall(after,-1,print) and not pcall(every,0,0) and not pcall(run,'bad') and not pcall(wait))\n"
        "local bad=after(0,error); assert(bad:active() and bad:cancel() and not bad:active() and not bad:cancel())\n"
        "assert(not pcall(bad.cancel,{}) and not pcall(bad.active,{}))\n"
        "local hits,done,loop=0,false; loop=every(0,function() hits=hits+1; if hits==2 then assert(loop:cancel()) end end)\n"
        "local once=after(0,function() done=true end)\n"
        "local co=run(function() assert(wait() and wait(0)); assert(now()>t and clock()>=w) end)\n"
        "assert(co:active() and not run(function() end):active())\n"
        "after(0.06,function() assert(done and hits==2 and not loop:active() and not once:cancel() and not co:active())\n"
        "  print('timers','complete'); warn('source location'); assert(pcall(warn,'test','warning')) end)\n";
    sh_script_mod_desc one = { SALT, "Base" };
    sh_script_source src = { (void *)script, files, source, release, data };
    int i;
    sh_script_set_console(console, NULL);
    sh_script_set_platform("opengl", "13954591", language, label);
    CHECK(sh_script_map_start(&one, 1, &src, 1, 0) == 1);
    for (i = 1; i <= 8; ++i) sh_script_tick(i * 0.016, 0.016);
    if (sh_script_status(SALT) != SH_SCRIPT_RUNNING) {
        char *line = sh_script_stop_line_dup(SALT);
        printf("%s\n", line ? line : "script did not run");
        free(line);
        fail = 1;
    }
    CHECK(printed == 1 && warned == 1 && reads == 3);
    sh_script_map_end();
    CHECK(!sh_script_bytes_in_use());
    if (!fail) puts("script_api_core_base_test: ok");
    return fail;
}
