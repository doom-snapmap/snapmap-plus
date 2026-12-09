#include "../src/backend/map_render.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static int reads_on(const char *text)
{
    sh_map_render s;s.unlocked=7;
    assert(sh_map_render_decode(text,&s)&&sh_map_render_valid(&s));
    return sh_map_render_unlocked(&s);
}
static int refused(const char *text)
{
    sh_map_render s;s.unlocked=7;
    return !sh_map_render_decode(text,&s)&&s.unlocked==7;
}
int main(void)
{
    sh_map_render a;char text[193];
    /* Off is native: no override, no text (the variable's absence). */
    sh_map_render_default(&a);assert(!a.unlocked&&sh_map_render_valid(&a)&&!sh_map_render_unlocked(&a));
    assert(sh_map_render_distance(&a)==SH_RENDER_NATIVE_DISTANCE);
    assert(!sh_map_render_encode(&a,text,sizeof text));
    /* On is the maximum far clip and is stored as version 4 with 0. */
    sh_map_render_from_toggle(1,&a);assert(a.unlocked==1&&sh_map_render_unlocked(&a));
    assert(sh_map_render_distance(&a)==SH_RENDER_MAX_DISTANCE&&SH_RENDER_MAX_DISTANCE==200000.0f);
    assert(sh_map_render_encode(&a,text,sizeof text)&&!strcmp(text,"4;0")&&!strcmp(text,SH_RENDER_UNLOCKED_TEXT));
    assert(!sh_map_render_encode(&a,text,3)&&sh_map_render_encode(&a,text,4));
    assert(reads_on(text));
    sh_map_render_from_toggle(5,&a);assert(a.unlocked==1);
    sh_map_render_from_toggle(0,&a);assert(a.unlocked==0);
    /* Anything that is neither 0 nor 1 is not a setting. */
    a.unlocked=2;assert(!sh_map_render_valid(&a)&&!sh_map_render_unlocked(&a));
    assert(sh_map_render_distance(&a)==SH_RENDER_NATIVE_DISTANCE&&!sh_map_render_encode(&a,text,sizeof text));
    assert(!sh_map_render_valid(NULL)&&!sh_map_render_unlocked(NULL)&&sh_map_render_distance(NULL)==8192);
    assert(refused("4;8192") && refused("4;-0") && refused("4;60000"));
    assert(refused("1;60000;70;1500;6500;.35;.4;.45"));
    assert(refused("2;1;60000;70;1500;6500;.35;.4;.45"));
    assert(refused("3;16000;60;500;1500;.1;.2;.3"));
    assert(refused("") && refused("4;0junk") && refused("4;0 "));
    assert(!sh_map_render_decode(NULL,&a) && !sh_map_render_decode("4;0",NULL));
    /* The far clip is the one parm an unlocked map overwrites; it is the engine's lowercase name and no fog parm. */
    assert(!strcmp(SH_RENDER_DISTANCE_PARM,"maxviewdistance")&&!strstr(SH_RENDER_DISTANCE_PARM,"fog"));
    puts("map_render_test: passed");return 0;
}
