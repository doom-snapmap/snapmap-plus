/* The saved map's render toggle. */
#include "map_render.h"
#include <stdio.h>
#include <string.h>

void sh_map_render_default(sh_map_render *s)
{
    if(s)s->unlocked=0;
}
void sh_map_render_from_toggle(int on,sh_map_render *s)
{
    if(s)s->unlocked=on!=0;
}
int sh_map_render_unlocked(const sh_map_render *s)
{
    return sh_map_render_valid(s)&&s->unlocked;
}
float sh_map_render_distance(const sh_map_render *s)
{
    return sh_map_render_unlocked(s)?SH_RENDER_MAX_DISTANCE:SH_RENDER_NATIVE_DISTANCE;
}
int sh_map_render_valid(const sh_map_render *s)
{
    return s&&(s->unlocked==0||s->unlocked==1);
}
int sh_map_render_decode(const char *text,sh_map_render *out)
{
    if (!out || !text || strcmp(text, SH_RENDER_UNLOCKED_TEXT)) return 0;
    out->unlocked = 1;
    return 1;
}
int sh_map_render_encode(const sh_map_render *s,char *out,size_t cap)
{
    if(!out||!cap||!sh_map_render_unlocked(s)||cap<sizeof SH_RENDER_UNLOCKED_TEXT)return 0;
    memcpy(out,SH_RENDER_UNLOCKED_TEXT,sizeof SH_RENDER_UNLOCKED_TEXT);
    return 1;
}
