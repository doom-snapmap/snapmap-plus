/* Exercise the model hooks on fake player records, with no game process. */
#define SH_SKIN_PURE
#include "../src/backend/player_skin.c"
#include "attach_tags.h"
#include "player_skin_groups.h"

#define BLUE "mods/skins123/player_skins/blue"
#define GREEN "mods/skins123/player_skins/green"
#define TORSO "mods/skins123/body"
#define HANDS "mods/skins123/blue.md6"
#define GUN "mods/guns1234/rocket.md6"
#define CLIP "md6/mods/guns1234/reload.md6anim"
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); errors++; } } while (0)
static int errors, client, warnings, sent, mods = 1;
static unsigned char players[4][0x46000], body[0x4000], customization[0x200];
static uint32_t ids[] = {0x01000000, 0x01000001, 0x01000002, 0x01000003};
static int local, active = 4, reject, asks, snapshots;
static int stock[8], custom[2], masks;
static int outputs;
void sh_skin_spawn_output(int uid, void *p) { CHECK(uid == 81 && !client && p); outputs++; }
void backend_log(const char *msg) { if (strstr(msg, "unavailable")) warnings++; }
int sh_skin_client(void) { return client; }
int sh_skin_watch_respawn(void) { return 1; }
int sh_script_player_start_tick(void) { return 1; }
int sh_script_hooks_on_game_thread(void) { return 1; }
int sh_script_hooks_open(void) { return 0; }
void sh_script_net_ensure_recv(void) {}
void sh_modserve_skin_register(void) {}
void *sh_modserve_observer_model(void *sync) { return sync; }
void *sh_script_api_local_player(void) { return local < 0 ? NULL : players[local]; }
void *sh_script_net_slot_player(int slot) { return slot >= 0 && slot < active ? players[slot] : NULL; }
int sh_script_net_slot_of(void *p)
{
    for (int i = 0; i < 4; i++) if (p == players[i]) return i;
    return -1;
}
int sh_script_api_kind(void *p) { return sh_script_net_slot_of(p) < 0 ? SH_SCRIPT_KIND_OTHER : SH_SCRIPT_KIND_PLAYER; }
static uint32_t spawn_id(void *p) { return ids[sh_script_net_slot_of(p)]; }
const sh_script_engine *sh_script_api_engine(void)
{
    static const sh_script_engine e = { .spawn_id = spawn_id };
    return &e;
}
int sh_skin_send(int peer, unsigned slot, uint32_t id, const char *key)
{
    CHECK(slot < 4 && (client ? !key : key && id == ids[slot]));
    if (client) asks++;
    if (peer >= 0) { CHECK(peer == 2); snapshots++; }
    sent++;
    return !reject;
}
void *sh_modserve_engine_decl(const char *type, const char *name)
{
    if (!strcmp(type, "entityDef") && !strcmp(name, TORSO)) return &custom[0];
    return !strcmp(type, "md6Def") && !strcmp(name, HANDS) ? &custom[0] : NULL;
}
void *sh_modserve_body_model(const char *model)
{
    return !strcmp(model, "snapmapplus/bare_hands.md6") ? &custom[1] : NULL;
}
void sh_modserve_each_skin(int active, sh_modserve_skin_fn fn, void *ctx)
{
    if (!mods) return;
    if (mods == 2) fn(ctx, "skins123", "green", "Green", HANDS, TORSO, 0, 0);
    if (!active) fn(ctx, "aaaa1234", "red", "Red", NULL, "mods/aaaa1234/body", 0, 0);
    fn(ctx, "skins123", "blue", "Blue \"Armor\"", HANDS, NULL, 0, 2);
    fn(ctx, "skins123", "blue", "Blue \"Armor\"", HANDS, NULL, 0, 2);
}
static int parent(void *ctx, const void *model, const void **p)
{
    (void)ctx;
    *p = strstr(model, "guns1234") ? "player/fp_hands.md6" : NULL;
    return 1;
}
static const char *model_name(void *ctx, const void *model) { (void)ctx; return model; }

static void cross_mod(void)
{
    const char *extra = "{\"attachmentTags\":[{\"md6Def\":\"mods/guns1234/tags.md6\","
        "\"base\":\"player/fp_hands.md6\",\"props\":[\"" GUN "\"]}],"
        "\"clipEvents\":[{\"md6Def\":\"mods/guns1234/events.md6\",\"base\":\"player/fp_hands.md6\","
        "\"clips\":[\"" CLIP "\"]}]}";
    for (int i = 0; i < 2; i++) {
        sh_md6_registry r = {0};
        CHECK(sh_md6_registry_add(&r, i ? SH_MD6_CLIP_EVENTS : SH_MD6_ATTACHMENT_TAGS,
                                  "guns1234", "Weapons", extra, NULL, NULL) == 1);
        sh_md6_row *row = sh_md6_registry_find(&r, i ? CLIP : GUN);
        CHECK(row && !sh_at_host_matches(row->carrier, HANDS, parent, model_name, NULL));
        CHECK(row && sh_at_host_matches_ex(row->carrier, HANDS, parent, model_name, NULL, sh_skin_is_hands));
        CHECK(row && !sh_at_host_matches_ex(row->carrier, "monster.md6", parent, model_name, NULL, sh_skin_is_hands));
        sh_md6_registry_free(&r);
    }
}

static void select_model(void *p)
{
    CHECK(BYTE_AT(p, 0x45eb5) == 1);
    CHECK(PTR(p, 0xb4c8) == slots[0].normal && PTR(p, 0xb4d0) == slots[0].classic);
}
static void rebuild(void *p) { CHECK(PTR(p, 0xb398) == slots[0].body); }
static void update(void *p) { select_hook(p); rebuild_hook(p); }
static void mask(void *render, void *bits)
{
    CHECK(render == body && bits == customization + 0x140);
    masks++;
}

static unsigned char walk[0x1000], table[0x288], mock_def[0x80], mesh[0xb0], hand_anim[0x1000];
#define VISIBLE(a) (*(uint64_t *)((a) + 0xee8))

static void native_customization(void *p)
{
    CHECK(BYTE_AT(p, 0x45eb5) == 1);
    VISIBLE(body) = VISIBLE(hand_anim) = VISIBLE(walk) = 0;
    *(int *)((uint8_t *)p + 0xb438) = 3;
}

static void test_visibility(void *p)
{
    unsigned char parts[5][0x18] = {0};
    void *list[] = {parts[0], parts[1], parts[2], parts[3], parts[4]};
    const char *names[] = {"body_0", "face_0", "Head", "helmet_0", "armsMesh"};
    for (int i = 0; i < 5; i++) PTR(parts[i], 0x10) = (void *)names[i];
    PTR(mesh, 0x98) = list;
    *(unsigned *)(mesh + 0xa0) = 5;
    PTR(mock_def, 0x60) = mesh;
    PTR(p, 0x17330) = hand_anim;
    PTR(hand_anim, 0xe90) = mock_def;
    slots[0].normal = mock_def;
    slots[0].refresh = 0;
    update_customization = native_customization;
    customization_hook(p);
    CHECK(!BYTE_AT(p, 0x45eb5) && !slots[0].refresh);
    CHECK(!*(int *)(players[0] + 0xb438));
    CHECK(VISIBLE(body) == 17 && VISIBLE(walk) == 31 && VISIBLE(hand_anim) == 31);
    VISIBLE(body) = 0;
    rebuild_hook(p);
    CHECK(VISIBLE(body) == 17 && VISIBLE(walk) == 31);
    PTR(players[1], 0xd180) = body;
    skin_layers(players[1], &slots[0]);
    CHECK(VISIBLE(body) == 31);
    PTR(players[1], 0xd180) = NULL;
    slots[0].mp_hands = 1;
    VISIBLE(hand_anim) = 8;
    skin_layers(p, &slots[0]);
    CHECK(VISIBLE(hand_anim) == 8 && VISIBLE(body) == 17);
    slots[0].mp_hands = 0;
    slots[0].mp_body = 1;
    VISIBLE(body) = 4;
    skin_layers(p, &slots[0]);
    CHECK(VISIBLE(hand_anim) == 31 && VISIBLE(body) == 4);
    slots[0].mp_body = 0;
    *(unsigned *)(mesh + 0xa0) = 64;
    skin_visibility(walk, 0);
    CHECK(VISIBLE(walk) == UINT64_MAX);
    PTR(mesh, 0x98) = NULL;
    PTR(p, 0x17330) = body;
}

static void *world(void *object) { return object; }
static int swap_walk(void *p, void *model, void *web)
{
    CHECK(p == players[0] && web == &stock[5]);
    PTR(p, 0x3db0) = walk;
    PTR(walk, 0xe90) = model;
    return 1;
}
static void clear(void *armor)
{
    CHECK(armor == players[0] + 0xb3a0);
    *(int *)(players[0] + 0xb438) = 0;
}
static void dress(void *armor, void *w, void *model, int index, unsigned char body_on,
                  unsigned char preview, void *hands)
{
    CHECK(armor == players[0]+0xb3a0 && w == *common_slot && model == walk && !index);
    CHECK(body_on && !preview && hands == body);
    *(int *)(players[0] + 0xb438) = 15;
}

static void test_walk(void *p)
{
    void *vt = table, *manager = &vt;
    PTR(table, 0x280) = world;
    common_slot = &manager;
    clear_attachments = clear;
    customize = dress;
    set_model = swap_walk;
    static unsigned char retired[0xf10];
    PTR(retired, 0xe90) = &stock[0];
    PTR(p, 0x3db0) = retired;
    PTR(p, 0x44490) = retired;
    PTR(p, 0x44498) = retired;
    PTR(p, 0x44c48) = &stock[5];
    PTR(walk, 0xe90) = &stock[0];
    PTR(body, 0xe90) = mock_def;
    PTR(body, 0x6d0) = slots[0].body;
    BYTE_AT(p, 0xb512) = BYTE_AT(p, 0xb513) = 0;
    *(int *)(players[0] + 0xb438) = 15;
    locomotion(p, &slots[0]);
    CHECK(PTR(walk, 0xe90) == mock_def && !*(int *)(players[0] + 0xb438));
    CHECK(PTR(p, 0x44490) == walk && PTR(p, 0x44498) == walk);
    PTR(p, 0x44490) = body;
    follow_wound_animator(p, retired);
    CHECK(PTR(p, 0x44490) == body && PTR(p, 0x44498) == walk);
    test_visibility(p);
    CHECK(sh_skin_input(3, p, NULL));
    PTR(body, 0x6d0) = slots[0].body;
    BYTE_AT(p, 0xb512) = BYTE_AT(p, 0xb513) = 0;
    locomotion(p, &slots[0]);
    CHECK(PTR(walk, 0xe90) == &stock[0] && *(int *)(players[0] + 0xb438) == 15);
    common_slot = NULL;
}

/* Only PlayerUpdateModels on the local machine reaches UpdateWeapon's
 * presentation path. Never run that hook for the other actor here. */
static unsigned char aligned[0x4000], observer[0x1000], remote_hands[0x1000];
static void *other;
static int rebuilt, changed;

static void remote_rebuild(void *p)
{
    CHECK(p == other && BYTE_AT(p, 0x45eb5) == 1);
    CHECK(!PTR(p, 0xb4c8) && !PTR(p, 0xb4d0));
    if (BYTE_AT(p, 0xb511) && !slots[1-local].mp_body) {
        CHECK(PTR(p, 0xb390) == PTR(p, 0xb398) && PTR(p, 0xb388) == PTR(p, 0xb398));
        PTR(aligned, 0x6d0) = PTR(p, 0xb390);
    } else PTR(aligned, 0x6d0) = PTR(p, 0xb398);
    PTR(aligned, 0xe90) = mock_def;
    rebuilt++;
}

static int remote_swap(void *p, void *model, void *web)
{
    CHECK(p == other && web == &stock[5]);
    CHECK(model == mock_def || model == &stock[0]);
    PTR(observer, 0xe90) = model;
    changed++;
    return 1;
}

static void test_peers(const char *map)
{
    active = 2;
    mods = 2;
    rebuild_body = remote_rebuild;
    set_model = remote_swap;
    for (local = client = 0; local < 2; local++, client++) {
        int remote = 1 - local;
        void *mine = players[local];
        other = players[remote];
        memset(other, 0, sizeof players[0]);
        PTR(mine, 0xb4b0) = &stock[2];
        PTR(mine, 0xb4c0) = &stock[3];
        BYTE_AT(other, 0xb511) = 1;
        PTR(other, 0xb390) = &stock[3];
        PTR(other, 0xb388) = &stock[6];
        PTR(other, 0xb398) = &stock[7];
        PTR(other, 0xd180) = aligned;
        PTR(aligned, 0x6d0) = &stock[6];
        PTR(aligned, 0x3db0) = aligned;
        PTR(other, 0x3db0) = observer;
        PTR(observer, 0xe90) = &stock[0];
        PTR(other, 0x44c48) = &stock[5];
        PTR(other, 0x17330) = remote_hands;
        PTR(remote_hands, 0xe90) = mock_def;
        VISIBLE(remote_hands) = 4;
        BYTE_AT(other, 0xb512) = 1;
        BYTE_AT(aligned, 0x6f0) = 4;
        CHECK(sh_skin_play(map, strlen(map)) && sh_skin_running());
        sent = asks = snapshots = changed = rebuilt = outputs = 0;
        reject = 1;
        if (client) {
            CHECK(!sh_skin_input(2, NULL, BLUE) && !sh_skin_apply(other, BLUE, NULL));
            sh_skin_receive(2, remote, ids[remote] & SH_NET_ID_MASK, GREEN);
            sh_skin_receive(2, local, ids[local] & SH_NET_ID_MASK, "bare_hands");
            int prev = local;
            local = -1;
            sh_skin_frame();
            CHECK(!asks && !rebuilt && !changed && !slots[prev].normal);
            local = prev;
        } else {
            sh_skin_frame();
            CHECK(!strcmp(sh_skin_current(other), "bare_hands"));
            CHECK(!sh_skin_apply(players[2], BLUE, NULL));
            CHECK(sh_skin_apply(other, GREEN, NULL));
        }
        sh_skin_frame();
        CHECK(!rebuilt && !changed && !strcmp(sh_skin_current(mine), "bare_hands"));
        CHECK(!strcmp(sh_skin_current(other), GREEN) && !slots[remote].normal);
        CHECK(slots[local].normal == &stock[2] && !slots[remote].classic);
        reject = 0;
        BYTE_AT(aligned, 0x6f0) = 0;
        int before = sent;
        sh_skin_frame(); sh_skin_frame();
        CHECK(sent == before + (client ? 1 : 2));
        CHECK(rebuilt == 1 && changed == 1 && !slots[remote].refresh);
        CHECK(PTR(observer, 0xe90) == mock_def && PTR(aligned, 0x6d0) == &custom[0]);
        CHECK(PTR(other, 0xb398) == &stock[7]);
        CHECK(PTR(other, 0xb390) == &stock[3] && PTR(other, 0xb388) == &stock[6]);
        unsigned char reaction[64], enabled = 0;
        void *layer = reaction + 0x38;
        PTR(other, 0x17338 + 0x2988) = &layer;
        PTR(other, 0x17338 + 0x29a0) = &enabled;
        *(int *)((char *)other + 0x17338 + 0x2990) = 1;
        CHECK(!reaction_enabled(other, reaction));
        enabled = 2;
        CHECK(reaction_enabled(other, reaction));
        CHECK(BYTE_AT(other, 0xb512) && VISIBLE(remote_hands) == 4);
        CHECK(!BYTE_AT(other, 0x45eb5) && !PTR(other, 0xb4c8));
        if (client) {
            CHECK(asks == 2 && !outputs);
            sh_skin_receive(2, remote, ids[remote] & SH_NET_ID_MASK, "default");
            sh_skin_frame();
            CHECK(!strcmp(sh_skin_current(other), "default") && PTR(observer, 0xe90) == &stock[0]);
            uint32_t id = ids[remote] & SH_NET_ID_MASK;
            sh_skin_receive(2, remote, id, BLUE);
            ids[remote] = id;
            sh_skin_frame();
            CHECK(!strcmp(sh_skin_current(other), "default"));
            ids[remote] = SH_NET_ID_NETWORKED | (id + 0x4000);
            sh_skin_frame();
            CHECK(!strcmp(sh_skin_current(other), "default"));
            sh_skin_receive(2, remote, id + 0x4000, BLUE);
            sh_skin_frame();
            CHECK(!strcmp(sh_skin_current(other), BLUE) && PTR(observer, 0xe90) == mock_def);
        } else {
            sh_skin_receive(2, 0, 0, NULL);
            sh_skin_frame();
            CHECK(snapshots == 2);
            sh_skin_spawn(other);
            sh_skin_frame(); sh_skin_frame();
            CHECK(outputs == 1 && !strcmp(sh_skin_current(other), "bare_hands"));
        }
        sh_skin_map_end();
        CHECK(!sh_skin_running() && !requests && !dirty);
    }
}

int main(void)
{
    static const unsigned char rig[] = "init { } jointGroups { damageGroup \"Hips\" { hips } } events { }";
    int length;
    const char *groups = sh_skin_groups(rig, sizeof rig - 1, &length);
    CHECK(length == (int)strlen("jointGroups { damageGroup \"Hips\" { hips } }"));
    CHECK(!memcmp(groups, "jointGroups { damageGroup \"Hips\" { hips } }", length));
    CHECK(!strcmp(sh_skin_groups(rig, sizeof rig - 14, &length), "jointGroups { }"));
    static const char map[] = "{\"entities\":[{\"uniqueId\":81,\"entityDef\":{\"inherit\":\"custom/player_skin\","
        "\"state\":{\"edit\":{\"sh_props\":{\"sh_player_skin\":\"bare_hands\",\"sh_apply_on_spawn\":true}}}}}]}";
    sh_skin_list list = {0};
    sh_skin_list_read(&list, 0);
    CHECK(list.count == 5 && sh_skin_find(&list, BLUE, NULL) == 3);
    CHECK(sh_skin_find(&list, "blue", "skins123") == 3 && sh_skin_find(&list, "player_skins/blue", "skins123") == 3);
    CHECK(sh_skin_find(&list, "blue", "aaaa1234") < 0 && sh_skin_find(&list, "unknown", NULL) < 0);
    sh_skin_list_free(&list);
    char *schema = sh_skin_schemas(sh_text("{\"other\":[]}"));
    mpj *root = mpj_parse_decoded(schema, strlen(schema), 32);
    CHECK(mpj_get(root, "other") && mpj_get(root, SH_SKIN_TILE) && strstr(schema, BLUE));
    free(schema); mpj_free(root);
    CHECK(sh_skin_pin(SH_SKIN_TILE "/apply") == 1 && sh_skin_pin(SH_SKIN_TILE "/all") == 2);
    CHECK(sh_skin_pin(SH_SKIN_TILE "/reset") == 3 && !sh_skin_pin("snapmaps/action/logic/fire"));
    ready = 1; select_hands = select_model; rebuild_body = rebuild; update_models = update; apply_mask = mask;
    int offsets[] = {0xb4a8, 0xb4b8, 0xb4b0, 0xb4c0, 0xb4c8, 0xb4d0, 0xb388, 0xb398};
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 8; k++) PTR(players[i], offsets[k]) = &stock[k];
    void *p = players[0];
    PTR(p, 0x17330) = body; PTR(p, 0xd180) = body; PTR(body, 0x3db0) = body;
    PTR(p, 0xb3a0) = customization;
    CHECK(sh_skin_play(map, sizeof map - 1) && available.count == 4);
    update_hook(p);
    CHECK(!outputs && slots[0].spawn_output && !strcmp(sh_skin_current(p), "bare_hands") && slots[0].normal == &stock[2] && slots[0].body == &custom[1]);
    slots[0].refresh = 0;
    update_hook(p);
    update_hook(p);
    CHECK(outputs == 1);
    CHECK(!BYTE_AT(p, 0x45eb5) && PTR(p, 0xb4c8) == &stock[4] && PTR(p, 0xb398) == &stock[7]);
    CHECK(sh_skin_input(1, p, BLUE) && sent == 2);
    CHECK(slots[0].normal == custom && slots[0].body == &stock[7] && BYTE_AT(p, 0xb512) && BYTE_AT(p, 0xb513));
    CHECK(!strcmp(sh_skin_current(players[1]), "default") && !sh_skin_apply(p, "unknown", NULL));
    CHECK(!strcmp(sh_skin_current(p), BLUE) && !sh_skin_apply(NULL, "default", NULL));
    cross_mod();
    for (int pin = 1; pin <= 3; pin += 2) {
        CHECK(!sh_skin_input(pin, NULL, "praetor"));
        CHECK(!sh_skin_input(pin, body, "praetor"));
        CHECK(sent == 2 && !strcmp(sh_skin_current(p), BLUE));
        CHECK(!strcmp(sh_skin_current(players[1]), "default"));
    }
    CHECK(sh_skin_input(2, NULL, "praetor") && sent == 6);
    for (int i = 0; i < 4; i++) CHECK(!strcmp(sh_skin_current(players[i]), "praetor"));
    CHECK(sh_skin_input(3, p, NULL) && !strcmp(sh_skin_current(players[3]), "praetor"));
    update_hook(p);
    CHECK(masks == 2 && !strcmp(sh_skin_current(p), "default"));
    CHECK(sh_skin_input(2, body, "missing") && warnings == 4 && !strcmp(sh_skin_current(players[3]), "default"));
    ids[0] += 0x4000;
    update_hook(p);
    CHECK(!strcmp(sh_skin_current(p), "bare_hands"));
    client = 1;
    CHECK(!sh_skin_apply(p, "default", NULL));
    sh_skin_receive(0, 0, (ids[0] & SH_NET_ID_MASK)-1, BLUE);
    update_hook(p);
    CHECK(!strcmp(sh_skin_current(p), "bare_hands"));
    sh_skin_receive(0, 0, ids[0] & SH_NET_ID_MASK, BLUE);
    update_hook(p);
    CHECK(!strcmp(sh_skin_current(p), BLUE));
    sh_skin_map_end();
    CHECK(!sh_skin_current(p) && !sh_skin_is_hands(HANDS) && !dirty && !requests);
    mods = client = 0;
    CHECK(sh_skin_play(map, sizeof map - 1) && available.count == 3);
    CHECK(sh_skin_input(1, p, "praetor") && slots[0].normal == &stock[4]);
    test_walk(p);
    sh_skin_map_end();
    test_peers(map);
    return errors != 0;
}
