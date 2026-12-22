/* The merged sound BSP has its own area numbers. A sound door slot,
 * an environment group and a render area are three different indices. */
#include <windows.h>
#include <math.h>
#include "../../script_api_common.h"
#include "script_api_audio.h"
#ifndef SH_SCRIPT_PURE
#include "../../../entity.h"
#endif

typedef struct sound_list {
    const unsigned char *data;
    int count, capacity;
} sound_list;

static int valid(sound_list a)
{
    return a.count>=0 && a.count<=a.capacity && (!a.count || a.data);
}

static int walk(const unsigned char *b, const float *p, int *group)
{
    sound_list planes=*(const sound_list *)b, nodes=*(const sound_list *)(b+0x90);
    sound_list areas=*(const sound_list *)(b+0x78);
    *group=-1;
    if (!valid(planes) || !valid(nodes) || !valid(areas) || !nodes.count) return -1;
    if (nodes.count==1) return 0;
    int node=1;
    for (int n=0;node>0;n++) {
        if (node>=nodes.count || n>=nodes.count || n>INT16_MAX) return -1;
        const unsigned char *row=nodes.data+8u*node;
        uint32_t i=*(const uint32_t *)row;
        if (i>=(uint32_t)planes.count) return -1;
        const float *plane=(const float *)planes.data+(size_t)i*4;
        float d=plane[0]*p[0]+plane[1]*p[1]+plane[2]*p[2]+plane[3];
        if (!isfinite(d)) return -1;
        node=*(const int16_t *)(row+(d>=0 ? 4 : 6));
    }
    int area=-node;
    if (!area) return 0;
    if (area>=areas.count) return -1;
    const uint16_t *record=(const uint16_t *)areas.data+area*4;
    if (record[2]==0 && record[3]<*(const int *)(b+0xa8)) *group=record[3];
    return area;
}

#ifdef SH_SCRIPT_PURE
static const unsigned char *fixture;
void sh_audio_world_fixture(const void *w) { fixture=w; }
static const unsigned char *active_world(void) { return fixture; }
#else
static const unsigned char *active_world(void)
{
    const unsigned char *game=sh_entity_gamemgr();
    return game ? *(const unsigned char *const *)(game+0x285bf8) : NULL;
}
#endif

static int l_sound_area(lua_State *L)
{
    float p[3];
    int area=-1,group=-1;
    sh_script_api_check_vec(L,1,"sound_area","a position",p);
    __try {
        const unsigned char *w=active_world();
        if (w) {
            area=walk(w+8,p,&group);
            if (active_world()!=w) area=-1;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { area=-1; }
    if (area<0) { lua_pushnil(L); return 1; }
    lua_pushinteger(L,area);
    if (group>=0) lua_pushinteger(L,group); else lua_pushnil(L);
    return 2;
}

#include "script_api_audio_world.gen.h"
void sh_audio_world_register(void)
{
    sh_script_api_add_rows(k_api_audio_world,K_API_AUDIO_WORLD_COUNT);
}
