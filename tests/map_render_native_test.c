#include "../src/backend/map_render_native.c"
#include "../src/backend/map_settings.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "image_sites.h"
#include "map_carrier.h"

static void prepare_map_settings(const char *json, size_t len)
{
    sh_carrier_view view;
    sh_carrier_view_read(json, len, &view);
    sh_map_settings_prepare_load(view.settings.present ? json + view.settings.from : NULL, view.settings.to - view.settings.from);
}

static int no_metadata_logs,unlocked_logs,stored_logs,off_logs;
void backend_log(const char *s)
{
    if(strstr(s,"no valid map rendering metadata"))no_metadata_logs++;
    if(strstr(s,"unlocked view distance; far clip 200000"))unlocked_logs++;
    if(strstr(s,"Unlock View Distance on for this map"))stored_logs++;
    if(strstr(s,"Unlock View Distance off for this map"))off_logs++;
}
/* editor_zoom.c owns the Blueprint condition; here it is a switch. */
static int blueprint;static float blueprint_far=66000,far_floor=-1;
float sh_editor_zoom_far_plane(float v){return blueprint&&v<blueprint_far?blueprint_far:v;}
void sh_editor_zoom_set_far_floor(float v){far_floor=v;}
uintptr_t glb_resolve(const uint8_t *b,const char *n,glb_status *s)
{(void)b;(void)n;(void)s;return 0;}
/* r_zfar: idCVar with its float value at +0x34; Set(cvar, text, force). */
static unsigned char zfar[0x40];static int zfar_sets;static char zfar_text[16];
static unsigned char set_cvar(void *cvar,const char *text,unsigned char force)
{
    assert(cvar==zfar&&force==1&&strlen(text)<sizeof zfar_text);
    strcpy_s(zfar_text,sizeof zfar_text,text);*(float*)(zfar+0x34)=(float)atof(text);zfar_sets++;return 1;
}
static float zfar_value(void){return *(float*)(zfar+0x34);}
static unsigned char resources[10][16];
static int authored_base;
int sh_modserve_replaces_resource(const char *request)
{
    assert(!strcmp(request,"generated/decls/env/snapmap/base.decl"));
    return authored_base;
}
static void *lookup(void *op){return resources[*(unsigned short*)((unsigned char*)op+2)];}
static void *fake_outside_env;
static void *fake_instance_env(const unsigned char *list, int index)
{
    const unsigned char *records;
    void *env;
    if (!list || index == -1 || index == *(const int *)(list + 8))
        return fake_outside_env;
    records = *(const unsigned char *const *)list;
    env = *(void *const *)(records + (size_t)index * 0x98 + 0x38);
    if (env) return env;
    return *(void *const *)(*(const unsigned char *const *)(records + (size_t)index * 0x98) + 0x78);
}
static float get_float(void *b,void *d,uintptr_t c)
{(void)d;(void)c;return (*(float**)((unsigned char*)b+24))[4];}
#define FOG_OPS 10
#define FOG_VALUES (FOG_OPS*4)
static void fresh_block(float *values){int i;for(i=0;i<FOG_VALUES;i++)values[i]=(float)(i+42);}
static void unchanged(const float *values){int i;for(i=0;i<FOG_VALUES;i++)assert(values[i]==(float)(i+42));}
/* Unlocked: the distance literal (op 1) is 200000 and every other parm keeps the value the engine blended, the fog
 * parms (fogcolor, fogscale, fogend, fogstart, fogstartdistance, fogdensity, fogmaxopacity, heightfogscale) among
 * them. */
static void unlocked_block(const float *values)
{
    int i;
    for(i=0;i<FOG_VALUES;i++)assert(values[i]==(i/4==1?SH_RENDER_MAX_DISTANCE:(float)(i+42)));
}
/* Parse a map whose string variables are an author's and, when value is not NULL, whose member's settings part carries
 * it as "render" (an unreadable array part when broken is set): the open map's settings are then that map's. */
static void parse_map(const char *value,int broken)
{
    char json[1024];
    _snprintf_s(json,sizeof json,_TRUNCATE,
        "{\"variables\":{\"allocCount\":[0,0,0,0,1],\"string\":["
        "{\"info\":{\"name\":\"author\",\"~type\":\"snapVarInfo_t\"},\"initialValue\":\"x\",\"~type\":\"snapVarString_t\"}"
        "],\"~type\":\"idSnapVariables\"}%s%s%s}",
        value?(broken?",\"snapmap-plus\":{\"format\":3,\"settings\":[\"":",\"snapmap-plus\":{\"format\":3,\"settings\":{\"render\":\""):"",
        value?value:"",value?(broken?"\"]}":"\"}}"):"");
    prepare_map_settings(json,strlen(json));
    sh_map_settings_loaded(1);
}
static int synthetic_main(void)
{
    static unsigned char editor[0x23620];
    unsigned char saved[0x770]={0},edit[0x800]={0},view[0xd50]={0},ops[FOG_OPS*8]={0};
    unsigned char *block=view+0x8a8, target[16]={0};
    const char *names[FOG_OPS]={"unrelated","maxviewdistance","fogcolor","fogscale","fogend","fogstart",
        "fogdensity","fogmaxopacity","heightfogscale","fogstartdistance"};
    float values[FOG_VALUES];sh_map_render settings;int game=1,i;
    sh_map_render_default(&settings);
    /* Before install nothing is written to r_zfar, but selection works. */
    parse_map("4;0",0);
    sh_map_render_loaded(saved);assert(g_ready&&g_runtime.unlocked&&zfar_sets==0&&far_floor==SH_RENDER_MAX_DISTANCE);
    {
        sh_map_render retained;
        retained.unlocked=0;sh_map_render_select(&retained);
        assert(g_ready&&!g_runtime.unlocked&&far_floor==0);
        retained.unlocked=3;sh_map_render_select(&retained);assert(!g_ready);
    }
    g_game_type=&game;g_float=get_float;g_decl=lookup;g_set=set_cvar;g_zfar=zfar;
    *(float*)(zfar+0x34)=8192;
    sh_map_render_loaded(saved);
    /* Selecting an unlocked map sets r_zfar once, for frames in which no
     * environment resolves; an r_zfar already at the maximum is left alone. */
    assert(zfar_sets==1&&!strcmp(zfar_text,"200000")&&zfar_value()==SH_RENDER_MAX_DISTANCE);
    sh_map_render_loaded(saved);assert(zfar_sets==1);
    *(void**)block=ops;*(int*)(block+8)=FOG_OPS;*(void**)(block+24)=values;*(int*)(block+32)=FOG_OPS;
    for(i=0;i<FOG_OPS;i++){
        *(const char**)(resources[i]+8)=names[i];
        *(unsigned short*)(ops+i*8)=15360;*(unsigned short*)(ops+i*8+2)=(unsigned short)i;
    }
    /* An unlocked map uses the maximum and leaves the environment's fog as the engine blended it, whatever the
     * environment's own distance was (snapmap/base's 60000, the Play default 8192). */
    fresh_block(values);values[4]=60000;
    assert(render_clip(block,NULL,0)==SH_RENDER_MAX_DISTANCE);unlocked_block(values);
    fresh_block(values);values[4]=8192;
    assert(render_clip(block,NULL,0)==SH_RENDER_MAX_DISTANCE);unlocked_block(values);
    /* A forced Default target in the open Object view. The same numbers in a
     * different decl, an explicit override, Blueprint and Play keep native fog. */
    g_editor=editor; editor[9]=1; *(int*)(editor+0x23618)=2;
    *(int*)(editor+0x170+0x268)=2;
    *(void**)(view+0x858)=target; *(void**)(view+0xcf0)=target; view[0xd04]=1;
    *(const char**)(target+8)="snapmap/base";
    fresh_block(values);render_clip(block,NULL,0);
    for(i=0;i<FOG_VALUES;i++)
        assert(values[i]==(i/4==1?SH_RENDER_MAX_DISTANCE:i/4==3?0.0f:(float)(i+42)));
    *(const char**)(target+8)="fixture/inherits_base";
    fresh_block(values);render_clip(block,NULL,0);unlocked_block(values);
    *(const char**)(target+8)="snapmap/base";
    editor[9]=0;fresh_block(values);render_clip(block,NULL,0);unlocked_block(values);editor[9]=1;
    *(int*)(editor+0x170+0x268)=0;
    fresh_block(values);render_clip(block,NULL,0);unlocked_block(values);
    *(int*)(editor+0x170+0x268)=2;
    editor[0x170+0xcc]=8;*(void**)(editor+0x170+0x278)=target;
    fresh_block(values);render_clip(block,NULL,0);unlocked_block(values);
    *(void**)(editor+0x170+0x278)=NULL;
    authored_base=1;fresh_block(values);render_clip(block,NULL,0);unlocked_block(values);authored_base=0;
    *(void**)(view+0xd10)=ops+3*8;*(int*)(view+0xd18)=1;
    fresh_block(values);render_clip(block,NULL,0);unlocked_block(values);
    *(int*)(view+0xd18)=0;
    {
        float previous[FOG_VALUES]={0};
        previous[4]=0.125f; /* get_float test double reads lane four. */
        *(float**)(view+0x878+24)=previous;
        *(int*)(view+0x8e0)=2500;*(float*)(view+0x868)=2;*(float*)(view+0x86c)=1;
        fresh_block(values);render_clip(block,NULL,0);assert(values[12]==0.0625f);
        *(int*)(view+0x8e0)=1000;
        render_clip(block,NULL,0);assert(values[12]==0.0f);
    }
    sh_map_render_select(NULL);
    fresh_block(values);render_clip(block,NULL,0);unchanged(values);
    sh_map_render_loaded(saved);
    g_editor=NULL;
    /* Outside SnapMap nothing changes, fog included. */
    fresh_block(values);game=0;assert(render_clip(block,NULL,0)==46);game=1;unchanged(values);
    /* A fresh map (no variable) is off: the blend's own value and fog. */
    parse_map(NULL,0);fresh_block(values);
    sh_map_render_build(edit);assert(g_ready&&!g_runtime.unlocked&&far_floor==0);
    assert(render_clip(block,NULL,0)==46);unchanged(values);
    /* Off leaves whatever the blend produced: module layers, Set Environment
     * nodes and campaign environments stay in control, with their fog. */
    zfar_sets=0;*(float*)(zfar+0x34)=8192;
    parse_map("2;0;200000;80;500;1500;.1;.2;.3",0);
    sh_map_render_loaded(saved);assert(g_ready&&!g_runtime.unlocked);
    render_clip(block,NULL,0);unchanged(values);
    parse_map("4;8192",0);
    sh_map_render_loaded(saved);values[4]=15000;assert(render_clip(block,NULL,0)==15000);values[4]=46;
    unchanged(values);assert(zfar_sets==0&&zfar_value()==8192);
    /* The current unlock selects the maximum distance. */
    parse_map("4;0",0);
    unlocked_logs=0;sh_map_render_loaded(saved);assert(unlocked_logs==1&&zfar_sets==1);
    fresh_block(values);values[4]=15000;
    assert(render_clip(block,NULL,0)==SH_RENDER_MAX_DISTANCE);unlocked_block(values);
    /* An environment already beyond the maximum is brought to it; nothing else changes. */
    fresh_block(values);values[4]=256000;
    assert(render_clip(block,NULL,0)==SH_RENDER_MAX_DISTANCE);unlocked_block(values);
    parse_map("4;60000",0);sh_map_render_loaded(saved);
    fresh_block(values);values[4]=100000;assert(render_clip(block,NULL,0)==100000);
    parse_map("4;0",0);sh_map_render_loaded(saved);
    /* The returned distance is authoritative even without a literal slot. */
    *(unsigned short*)(ops+8)=15361;fresh_block(values);
    assert(render_clip(block,NULL,0)==SH_RENDER_MAX_DISTANCE&&values[4]==46);
    *(unsigned short*)(ops+8)=15360;
    /* After an engine exception nothing is changed any more, fog included. */
    fresh_block(values);g_faulted=1;assert(render_clip(block,NULL,0)==46);g_faulted=0;unchanged(values);
    /* The clear before a load and an unselected map return the native read. */
    sh_map_render_loaded(NULL);assert(!g_ready);assert(render_clip(block,NULL,0)==46);unchanged(values);
    /* In Blueprint frames the editor and the blend agree on the larger far
     * plane, and an unlocked map's maximum wins over it. */
    parse_map(NULL,0);sh_map_render_build(edit);blueprint=1;assert(render_clip(block,NULL,0)==66000);
    parse_map("4;0",0);sh_map_render_loaded(saved);assert(render_clip(block,NULL,0)==SH_RENDER_MAX_DISTANCE);
    blueprint=0;
    /* A settings part that does not read, or a value that does not, reads as off. */
    parse_map("4;0",1);sh_map_render_loaded(saved);assert(g_ready&&!g_runtime.unlocked&&far_floor==0);
    fresh_block(values);assert(render_clip(block,NULL,0)==46);
    parse_map("malformed",0);sh_map_render_loaded(saved);assert(g_ready&&!g_runtime.unlocked);
    /* The clear before every load is silent. */
    no_metadata_logs=0;sh_map_render_loaded(NULL);assert(!g_ready&&no_metadata_logs==0);
    /* An incomplete parameter block is not written, but the maximum is still returned. */
    parse_map("4;0",0);sh_map_render_loaded(saved);
    *(int*)(block+32)=FOG_OPS-1;fresh_block(values);
    assert(render_clip(block,NULL,0)==SH_RENDER_MAX_DISTANCE&&values[4]==46);unchanged(values);
    *(int*)(block+32)=FOG_OPS;
    /* Apply writes the open map's setting, never the engine's variable list,
     * and Play publishes it from the build copy. */
    parse_map(NULL,0);
    assert(sh_map_render_read(edit,&settings)&&!settings.unlocked);
    sh_map_render_from_toggle(1,&settings);stored_logs=0;
    assert(sh_map_render_write(edit,&settings)&&stored_logs==1);
    {static const unsigned char zero[0x800];assert(!memcmp(edit,zero,sizeof edit));}
    {sh_map_settings cur;sh_map_settings_current(&cur);assert(cur.render.unlocked==1);}
    assert(sh_map_render_read(saved,&settings)&&settings.unlocked);
    sh_map_render_build(edit);assert(g_ready&&g_runtime.unlocked);
    sh_map_render_default(&settings);off_logs=0;
    assert(sh_map_render_write(edit,&settings)&&off_logs==1);
    sh_map_render_build(edit);assert(g_ready&&!g_runtime.unlocked);
    assert(!sh_map_render_read(NULL,&settings));
    settings.unlocked=2;assert(!sh_map_render_write(edit,&settings));
    /* Default module instances ("snapmap/base") fall back to module.environment (+0x78) in both
     * Editor GetInstanceEnvironment and Play SnapMapEditToSnapBuild, while stock modules without
     * +0x78, authored Atmosphere overrides, and mods replacing snapmap/base keep their own env. */
    {
        unsigned char build_map[0x800]={0},records[3*0x98]={0};
        unsigned char mod_custom[0x88]={0},mod_stock[0x88]={0};
        unsigned char env_base[16]={0},env_mod[16]={0},env_hell[16]={0},env_out[16]={0};
        *(const char**)(env_base+8)="snapmap/base";
        *(const char**)(env_mod+8)="mods/rjuu2psi/nacht";
        *(const char**)(env_hell+8)="snapmap/hell";
        *(const char**)(env_out+8)="snapmap/outside";
        *(void**)(mod_custom+0x78)=env_mod;
        *(void**)(mod_stock+0x78)=NULL;
        /* Instance 0: custom module with Default Atmosphere -> resolves to env_mod. */
        *(void**)(records+0*0x98)=mod_custom;
        *(void**)(records+0*0x98+0x38)=env_base;
        /* Instance 1: custom module with explicit authored Atmosphere -> keeps env_hell. */
        *(void**)(records+1*0x98)=mod_custom;
        *(void**)(records+1*0x98+0x38)=env_hell;
        /* Instance 2: stock module with Default Atmosphere -> keeps env_base. */
        *(void**)(records+2*0x98)=mod_stock;
        *(void**)(records+2*0x98+0x38)=env_base;
        *(void**)(build_map+0x750)=records;
        *(int*)(build_map+0x758)=3;

        g_instance_env=fake_instance_env;
        fake_outside_env=env_out;
        assert(editor_instance_env(build_map+0x750,0)==env_mod);
        assert(editor_instance_env(build_map+0x750,1)==env_hell);
        assert(editor_instance_env(build_map+0x750,2)==env_base);
        assert(editor_instance_env(build_map+0x750,-1)==env_out);
        assert(editor_instance_env(build_map+0x750,3)==env_out);

        /* If a mod replaces snapmap/base.decl itself, Default stays snapmap/base. */
        authored_base=1;
        assert(editor_instance_env(build_map+0x750,0)==env_base);
        sh_map_render_build(build_map);
        assert(*(void**)(records+0*0x98+0x38)==env_base);
        authored_base=0;

        /* Normal Play build clears +0x38 only on Default instances whose module defines +0x78. */
        sh_map_render_build(build_map);
        assert(*(void**)(records+0*0x98+0x38)==NULL);
        assert(*(void**)(records+1*0x98+0x38)==env_hell);
        assert(*(void**)(records+2*0x98+0x38)==env_base);
    }
    puts("map_render_native_test: passed");return 0;
}

/* The decode the DLL's bind runs (sh_map_render_install calls the same sh_map_render_decode_read) on each real
 * executable: RenderClipRead, EditorModuleEnvCallA, and EditorModuleEnvCallB are E8 calls inside the image. */
static void check_image(const char *path)
{
    const sh_build_identity *identity;
    uint8_t *base = image_open(path, &identity);
    sig_result *results;
    size_t n, cap = sig_db_count();
    const uint8_t *read, *env_a, *env_b;
    if (!base) return;
    results = (sig_result *)calloc(cap, sizeof *results);
    if (!results) { g_image_fail = 1; free(base); return; }
    n = sig_resolve_all(base, results, cap);
    read = image_site(base, results, n, "RenderClipRead", identity->vulkan);
    env_a = image_site(base, results, n, "EditorModuleEnvCallA", identity->vulkan);
    env_b = image_site(base, results, n, "EditorModuleEnvCallB", identity->vulkan);
    if (read) {
        uint32_t size = ((IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew))->OptionalHeader.SizeOfImage;
        unsigned char bytes[5];
        uintptr_t callee = 0;
        int ok = sh_map_render_decode_read((uintptr_t)read, bytes, &callee);
        printf("  RenderClipRead rva 0x%x: call %s (callee rva 0x%x)\n", (unsigned)(read - base),
               ok ? "decoded" : "NOT decoded", ok ? (unsigned)(callee - (uintptr_t)base) : 0u);
        IMG_CHECK(ok);
        IMG_CHECK(!ok || (callee > (uintptr_t)base && callee < (uintptr_t)base + size));
    }
    if (env_a && env_b) {
        uint32_t size = ((IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew))->OptionalHeader.SizeOfImage;
        unsigned char bytes_a[5], bytes_b[5];
        uintptr_t callee_a = 0, callee_b = 0;
        int ok_a = sh_map_render_decode_read((uintptr_t)env_a, bytes_a, &callee_a);
        int ok_b = sh_map_render_decode_read((uintptr_t)env_b, bytes_b, &callee_b);
        printf("  EditorModuleEnvCallA/B rva 0x%x / 0x%x: callee rva 0x%x / 0x%x\n",
               (unsigned)(env_a - base), (unsigned)(env_b - base),
               ok_a ? (unsigned)(callee_a - (uintptr_t)base) : 0u,
               ok_b ? (unsigned)(callee_b - (uintptr_t)base) : 0u);
        IMG_CHECK(ok_a && ok_b && callee_a == callee_b);
        IMG_CHECK(!ok_a || (callee_a > (uintptr_t)base && callee_a < (uintptr_t)base + size));
    }
    free(results);
    (void)sh_host_test_bind_image(NULL, NULL);
    free(base);
}

IMAGE_TEST_MAIN("map_render_native_test", check_image, synthetic_main)
