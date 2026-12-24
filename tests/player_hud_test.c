/* Exercise the real catalog, relay, spawn and wire inbox with four offline players. */
#include "player_hud.h"
#include "player_hud_tile.h"
#include "player_skin.h"
#include "modserve.h"
#include "script/script_api_common.h"
#include "script/api/net/script_api_net.h"
#include <stdio.h>

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n",__LINE__,#x); failures++; } } while (0)
#define THEME "mods/visual01/player_huds/visor"
#define CROSS "mods/visual01/crosshairs/ring"
static int failures, client, pulses, sends, asks, snapshots, local;
static uint32_t ids[] = {0x01000000,0x01000001,0x01000002,0x01000003};
static int reject, late_host;
static sh_net_hud_fn receiver;
void sh_script_net_set_hud_receiver(sh_net_hud_fn fn) { receiver = fn; }
int sh_skin_client(void) { return client; }
int sh_skin_watch_respawn(void) { return 1; }
int sh_script_player_start_tick(void) { return 1; }
void sh_script_net_ensure_recv(void) {}
void sh_modserve_skin_register(void) {}
void sh_script_hud_reset(void) {}
void backend_log(const char *msg) { printf("%s\n",msg); failures++; }
sh_custom_font *sh_font_load(const mpj *row, const char *salt) { (void)row; (void)salt; return NULL; }
void sh_font_release(sh_custom_font *f) { CHECK(!f); }
void *sh_script_api_local_player(void) { return ids+local; }
void *sh_script_net_slot_player(int i) { return late_host && !i ? NULL : ids+i; }
int sh_script_net_slot_of(void *p)
{
    for (int i = 0; i < 4; i++) if (p == ids+i) return i;
    return -1;
}
int sh_script_api_kind(void *p) { return sh_script_net_slot_of(p)<0 ? SH_SCRIPT_KIND_OTHER : SH_SCRIPT_KIND_PLAYER; }
static uint32_t spawn_id(void *p) { return *(uint32_t *)p; }
const sh_script_engine *sh_script_api_engine(void)
{
    static const sh_script_engine e = { .spawn_id = spawn_id };
    return &e;
}
int sh_player_hud_send(int peer, unsigned slot, uint32_t id, const sh_hud_keys *keys)
{
    CHECK(slot<4 && (client ? !keys : keys && id==ids[slot]));
    if (client) asks++;
    else if (peer<0) sends++;
    else { CHECK(peer==2); snapshots++; }
    return !reject;
}
void sh_player_hud_output(int uid, void *p)
{
    CHECK(uid==74 && sh_script_net_slot_of(p)>=0);
    pulses++;
}
void sh_modserve_each_hud(int active, sh_modserve_hud_fn fn, void *ctx)
{
    (void)active;
    mpj *root = hud_extra("{\"player_huds\":[{\"id\":\"visor\",\"name\":\"Visor\"}],"
                          "\"crosshairs\":[{\"id\":\"ring\",\"name\":\"Ring\",\"material\":\"mods/visual01/ring\",\"size\":36}]}");
    fn(ctx,"visual01",HUD_THEME,hud_row(root,HUD_THEME,"visor"));
    fn(ctx,"visual01",HUD_CROSS,hud_row(root,HUD_CROSS,"ring"));
    mpj_free(root);
}

static void expect(int slot, const char *theme, const char *cross, const char *font)
{
    local = slot;
    const sh_player_hud_config *cfg = sh_player_hud_local();
    CHECK(!strcmp(cfg->keys.value[HUD_THEME],theme));
    CHECK(!strcmp(cfg->keys.value[HUD_CROSS],cross));
    CHECK(!strcmp(cfg->keys.value[HUD_FONT],font));
    if (!strcmp(cross,CROSS)) CHECK(cfg->size==36 && !strcmp(cfg->material,"mods/visual01/ring"));
}

int main(void)
{
    sh_player_hud_install();
    const char *map = "{\"entities\":[{\"uniqueId\":74,\"entityDef\":{\"inherit\":\"custom/player_hud\","
        "\"state\":{\"edit\":{\"sh_props\":{\"sh_player_hud\":\"" THEME "\",\"sh_player_crosshair\":\"" CROSS "\","
        "\"sh_player_font\":\"tt_supermolot_bold\",\"sh_apply_on_spawn\":true}}}}}]}";
    char *json = sh_player_hud_schemas(_strdup("{\"other\":{}}"));
    mpj *schema = mpj_parse(json,strlen(json));
    const mpj *props = mpj_get(mpj_get(schema,SH_HUD_TILE),"properties");
    CHECK(props && props->n==4 && mpj_get(schema,"other"));
    if (props && props->n==4) {
        CHECK(mpj_get(props->items[0],"options")->n == 4);
        CHECK(mpj_get(props->items[1],"options")->n == 7);
        CHECK(mpj_get(props->items[2],"options")->n == 11);
        CHECK(!mpj_get(props->items[3],"defaultValue")->b);
    }
    mpj_free(schema); free(json);
    CHECK(sh_player_hud_pin(SH_HUD_TILE "/apply")==1 && sh_player_hud_pin(SH_HUD_TILE "/all")==2);
    CHECK(sh_player_hud_pin(SH_HUD_TILE "/reset")==3 && !sh_player_hud_pin("wrong"));
    CHECK(sh_player_hud_play(map,strlen(map)));
    sh_player_hud_frame(); sh_player_hud_frame();
    CHECK(pulses==4 && sends==4);
    const char *keys[] = {"minimal","dot","missing"};
    CHECK(sh_player_hud_input(1,ids+1,keys));
    expect(1,"minimal","dot","default");
    expect(2,THEME,CROSS,"tt_supermolot_bold");
    CHECK(sh_player_hud_input(3,ids+1,NULL));
    expect(1,"default","default","default");
    CHECK(sh_player_hud_input(1,NULL,keys));
    for (int i=0;i<4;i++) expect(i,"minimal","dot","default");
    CHECK(sh_player_hud_input(3,&local,NULL));
    for (int i=0;i<4;i++) expect(i,"default","default","default");
    CHECK(sh_player_hud_input(2,ids,keys));
    expect(3,"minimal","dot","default");
    expect(0,"minimal","dot","default");
    int steady = sends;
    CHECK(sh_player_hud_input(2,ids,keys) && sends == steady);
    sh_player_hud_spawn(ids+1);
    sh_player_hud_frame();
    expect(1,THEME,CROSS,"tt_supermolot_bold");
    CHECK(pulses==5);
    receiver(2,0,0,NULL);
    sh_player_hud_frame();
    CHECK(snapshots==4);
    reject = 1;
    CHECK(sh_player_hud_input(1,ids+1,keys));
    int before = sends;
    reject = 0;
    sh_player_hud_frame(); sh_player_hud_frame();
    CHECK(sends == before + 1);
    /* Match start precedes host materialization. A later single-player
     * reset wins over the all-player default on the first frame. */
    const char *late = "{\"entities\":[{\"entityDef\":{\"inherit\":\"custom/player_hud\"}}]}";
    CHECK(sh_player_hud_play(late,strlen(late)));
    late_host=1;
    CHECK(sh_player_hud_input(2,NULL,keys));
    CHECK(sh_player_hud_input(3,ids+1,NULL));
    late_host=0;
    sh_player_hud_frame();
    expect(0,"minimal","dot","default");
    expect(1,"default","default","default");
    expect(2,"minimal","dot","default");
    local=1;
    client=1;
    CHECK(sh_player_hud_play(map,strlen(map)));
    reject=1;
    sh_player_hud_frame();
    CHECK(asks==1 && pulses==5 && !sh_player_hud_input(1,ids,keys));
    reject=0;
    sh_player_hud_frame(); sh_player_hud_frame();
    CHECK(asks==2);
    sh_hud_keys wire = {{{THEME}, {CROSS}, {"tt_supermolot_bold"}}};
    receiver(2,0,0,&wire); /* other player's choice */
    receiver(2,1,0x4001,&wire);
    sh_player_hud_frame();
    expect(1,"default","default","default");
    ids[1]=0x4001; /* a local-only id cannot match a wire id */
    sh_player_hud_frame();
    expect(1,"default","default","default");
    ids[1]=0x01004001;
    sh_player_hud_frame();
    expect(1,THEME,CROSS,"tt_supermolot_bold");
    expect(0,"default","default","default");
    ids[1]=0x01008001;
    local=1;
    receiver(2,1,0x4001,&wire);
    sh_player_hud_frame();
    expect(1,"default","default","default");
    sh_player_hud_map_end();
    receiver(2,1,77,&wire);
    CHECK(!sh_player_hud_running());
    expect(1,"default","default","default");
    CHECK(!sh_player_hud_play("{}",2));
    sh_player_hud_map_end();
    if (!failures) puts("Player HUD state and catalogs passed");
    return failures != 0;
}
