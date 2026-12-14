// run-tests: ..\src\backend\script\script_api_reflect.c ..\src\backend\script\script_reflect.c
#include "script_pose_test.c"

static uint8_t stack[0x29e0], game_vt[0x200], mgr_vt[0x140], actor_vt[0x298];
static uint8_t asset[0x60], raw[0x20], alias[40], leaf[0x50], branch[0x50];
static void *slot, *game_table = game_vt, *mgr_table = mgr_vt, *channel_table[1];
static int added, removed, destroyed, fail_play, fade, blend, group, filter, op, root, cur_hz = 1000;
static float goal;
static void *get_game(void) { return &game_table; }
static void *mgr(void *p) { CHECK(p == get_game()); return &mgr_table; }
static int hz(void *p) { CHECK(p == &mgr_table); return cur_hz; }
static void *get_stack(void *p) { CHECK(p == actor); return stack; }
static const void *find_clip(const char *s) { return !strcmp(s, "idle.md6anim") ? asset : NULL; }
static void delta(const void *p, float *xyz, float *rotation)
{
    CHECK(p == asset);
    origin(actor, xyz);
    axis(actor, rotation);
}
static void *init_parms(void *p) { return p; }
static void *init(void *p) { ANIM_PTR(p, 0) = channel_table; return p; }
static void destroy(void *p, unsigned flags)
{
    CHECK(!flags && p != slot);
    ++destroyed;
}
static unsigned char add(void *p, void *m, void *params)
{
    CHECK(!slot && m == &mgr_table && ANIM_PTR(params, 8) == stack);
    group = ANIM_AT(int, params, 0x48);
    filter = ANIM_AT(int, params, 0x4c);
    root = ANIM_AT(int, params, 0x44);
    goal = ANIM_AT(float, params, 0x50);
    slot = p;
    ++added;
    ANIM_AT(int, stack, 0x2990) = 1;
    ANIM_PTR(p, 8) = m;
    ANIM_PTR(p, 0x60) = branch;
    return 1;
}
static void detach(void *p, void *s, unsigned char keep)
{
    CHECK(!keep && slot == p && s == stack);
    ++removed;
    slot = NULL;
    ANIM_AT(int, stack, 0x2990) = 0;
    ANIM_PTR(p, 0x60) = NULL;
}
static void destroy_stack(void)
{
    CHECK(slot);
    if (slot) detach(slot, stack, 0);
}
static unsigned char play(void *p, void *t, const void *a, int time, float rate, int operation, int loop,
                          const void *transition, int ms, void **out, unsigned char flags)
{
    CHECK(p == slot && t == tree && a == asset && !flags);
    if (fail_play) return 0;
    fade = ms;
    op = operation;
    blend = ANIM_AT(int16_t, transition, 0x1e);
    ANIM_PTR(branch, 0x18) = leaf;
    ANIM_AT(float, branch, 0x2c) = goal;
    ANIM_AT(uint8_t, leaf, 8) = 1;
    ANIM_PTR(leaf, 0x10) = asset;
    ANIM_AT(uint8_t, leaf, 0x1d) = (uint8_t)loop;
    ANIM_AT(int, leaf, 0x28) = time;
    ANIM_AT(float, leaf, 0x2c) = -1;
    ANIM_AT(float, leaf, 0x30) = rate;
    ANIM_AT(int32_t, leaf, 0x34) = 3;
    ANIM_AT(uint8_t, leaf, 0x40) = 1;
    ANIM_AT(uint8_t, leaf, 0x41) = 1;
    *out = leaf;
    return 1;
}
static void seek(void *p, int time, int freq, float phase)
{
    CHECK(p == leaf && freq == cur_hz);
    ANIM_AT(int, leaf, 0x28) = time - (int)ceil(phase * (2.0 * freq) / ANIM_AT(float, leaf, 0x30));
}
static void active(void *p, unsigned mask) { CHECK(p == actor && mask == 4); }
static int set_hz(lua_State *L) { cur_hz = (int)luaL_checkinteger(L, 1); return 0; }

int main(void)
{
    static const char *refs[] = {"missing", "idle.md6anim"};
    host.game = get_game;
    host.clip = find_clip;
    setup();
    sh_script_api_add(SH_SCRIPT_API_GLOBAL, "set_hz", set_hz);
    ANIM_PTR(md6, 0x2a8) = alias;
    ANIM_AT(int, md6, 0x2b0) = 1;
    ANIM_PTR(alias, 0) = "idle";
    ANIM_PTR(alias, 0x10) = refs;
    ANIM_AT(int, alias, 0x18) = 2;
    ANIM_PTR(asset, 0x50) = "test.skel";
    ANIM_PTR(asset, 0x58) = raw;
    ANIM_AT(uint16_t, raw, 0x10) = 60;
    ANIM_AT(uint16_t, raw, 0x12) = 30;
    ANIM_PTR(actor, 0) = actor_vt;
    ANIM_PTR(actor_vt, 0x290) = (void *)get_stack;
    ANIM_PTR(game_vt, 0x1f0) = (void *)mgr;
    ANIM_PTR(mgr_vt, 0x138) = (void *)hz;
    ANIM_PTR(stack, 8) = tree;
    ANIM_PTR(stack, 0x2988) = &slot;
    channel_table[0] = (void *)destroy;
    BIND(AiAnimDelta, delta);
    BIND(AnimChannelParms, init_parms);
    BIND(AnimChannelInit, init);
    BIND(AnimRegister, add);
    BIND(AnimUnregister, detach);
    BIND(AnimChannelPlay, play);
    BIND(SetNormalizedPhase, seek);
    BIND(EntityBecomeActive, active);
    run("api = 1\nlocal e=ent(); local a=e:clip_info('idle')\n"
        "assert(a.frames==60 and a.fps==30 and a.duration==59/30 and not a.looped)\n"
        "assert(a.root_translation.z==30 and a.root_rotation.yaw==90 and not e:clip_info('bogus'))\n"
        "assert(not e:stop_animation() and not e:animation_phase() and not e:set_animation_phase(0))\n"
        "assert(not e:play_animation('bogus') and not pcall(function() e:set_animation_phase(-1) end))\n"
        "for _,o in ipairs({{rate=0},{loop=1},{blend_in=-1},{blend_out=33},{start_phase=1.1},"
        "{joint_group='bogus'},{weight=2},{unknown=1}}) do assert(not pcall(function() e:play_animation('idle',o) end)) end\n"
        "assert(e:play_animation('idle',{loop=true,rate=2,blend_in=0.5,blend_out=0.1,weight=0.75,"
        "start_phase=0.25,joint_group='torso',filter_group='head',blend='BOP_ADD_RIGHT',origin_blend='right'}))\n"
        "assert(e:clip_info('idle.md6anim').looped and e:animation_phase()==0.25)\n"
        "assert(e:set_animation_phase(0.75) and e:animation_phase()==0.75)\n"
        "assert(e:stop_animation())\n");
    CHECK(added == 1 && slot && !removed && fade == -1 && blend == 15);
    CHECK(ANIM_AT(int32_t, leaf, 0x34) == -1 && !ANIM_AT(uint8_t, leaf, 0x40) && !ANIM_AT(uint8_t, leaf, 0x41));
    CHECK(goal == 0.75f && group == 2 && filter == 3 && op == 4 && root == 2);
    CHECK(ANIM_AT(float, branch, 0x34) == 7.5f);
    now += 99; sh_script_api_frame(); CHECK(slot);
    ++now; sh_script_api_frame(); CHECK(!slot && removed == 1 && destroyed == 1);
    run("api = 1\nlocal e=ent(); assert(e:play_animation('idle') and e:play_animation('idle'))\n"
        "assert(e:stop_animation({blend_out=0}) and not e:animation_phase())\n");
    CHECK(added == 3 && removed == added && destroyed == added && fade == 200);
    fail_play = 1;
    run("api = 1\nassert(not ent():play_animation('idle'))\n");
    CHECK(!slot && added == 4 && removed == added && destroyed == added);
    fail_play = 0;
    run("api = 1\nassert(ent():play_animation('idle'))\n");
    CHECK(slot);
    peers = 1;
    sh_script_api_frame(); /* late join invalidates the replicated layer */
    CHECK(!slot && removed == added);
    run("api = 1\nlocal ok,w=ent():play_animation('idle'); assert(not ok and w:find('client slots'))\n");
    CHECK(added == 5);
    sh_script_map_end();
    spawn_id = 17; /* local companion, even with peers */
    run("api = 1\nassert(ent():play_animation('idle',{loop=true}))\n");
    sh_script_api_frame();
    CHECK(slot && added == 6);
    sh_script_map_end();
    CHECK(!slot && removed == added && destroyed == added);
    sh_script_set_realm(SH_API_REALM_CLIENT);
    run("api = 1\nlocal e=ent(); assert(e:clip_info('idle').fps==30)\n"
        "assert(not pcall(function() e:play_animation('idle') end))\n"
        "assert(not pcall(function() e:stop_animation() end))\n"
        "assert(not pcall(function() e:animation_phase() end))\n"
        "assert(not pcall(function() e:set_animation_phase(0.5) end))\n");
    sh_script_map_end();
    sh_script_set_realm(SH_API_REALM_SERVER);
    /* Verify repeating() handles NODE_TAG_FILTER (type 6 with non-pointer tagMask at +0x18) and
     * NODE_BLEND_BRANCH (type 3 with animationList at +0x58) without faulting or missing looped leaves. */
    {
        uint8_t tag_filter[0x20] = {0}, blend_branch[0x70] = {0}, root_branch[0x40] = {0}, bl_leaf[0x30] = {0};
        void *anim_list[1] = { bl_leaf };
        ANIM_AT(uint8_t, tag_filter, 8) = 6;
        ANIM_PTR(tag_filter, 0x10) = (void *)(uintptr_t)0x1234;
        ANIM_AT(uint32_t, tag_filter, 0x18) = 7;
        ANIM_AT(uint8_t, bl_leaf, 8) = 2;
        ANIM_PTR(bl_leaf, 0x10) = asset;
        ANIM_AT(uint8_t, bl_leaf, 0x1d) = 1;
        ANIM_AT(uint8_t, blend_branch, 8) = 3;
        ANIM_PTR(blend_branch, 0x58) = anim_list;
        ANIM_AT(int, blend_branch, 0x60) = 1;
        ANIM_AT(uint8_t, root_branch, 8) = 0;
        ANIM_PTR(root_branch, 0x10) = tag_filter;
        ANIM_PTR(root_branch, 0x18) = blend_branch;
        ANIM_PTR(stack, 0x29d0) = root_branch;
        run("api = 1\nlocal e=ent(); assert(e:clip_info('idle').looped)\n");
        sh_script_map_end();
        ANIM_PTR(stack, 0x29d0) = NULL;
    }
    /* Dynamic timebase shift (e.g. 960 -> 1024 Hz) before leaf enters cached stack+0x29d0
     * must rescale startTime instead of jumping backwards by 960/1024 (0.25 -> 0.234375). */
    cur_hz = 960;
    run("api = 1\nlocal e=ent(); assert(e:play_animation('idle',{loop=true,rate=0.25,start_phase=0.25}))\n"
        "assert(math.abs(e:animation_phase()-0.25)<0.001)\n"
        "set_hz(1024)\n"
        "local p=e:animation_phase(); assert(p and math.abs(p-0.25)<0.001)\n"
        "assert(e:stop_animation({blend_out=0}))\n");
    cur_hz = 1000;
    sh_script_map_end();
    ANIM_PTR(asset, 0x50) = "different.skel";
    run("api = 1\nlocal e=ent(); assert(not e:clip_info('idle') and not e:play_animation('idle'))\n");
    ANIM_PTR(asset, 0x50) = "test.skel";
    on_remove = destroy_stack;
    run("api = 1\nlocal e=ent(); assert(e:play_animation('idle')); remove_actor()\n"
        "assert(not e:clip_info('idle') and not e:play_animation('idle') and not e:stop_animation())\n"
        "assert(not e:animation_phase() and not e:set_animation_phase(0))\n");
    CHECK(!slot);
    sh_script_api_frame();
    CHECK(destroyed == added && removed == added);
    return finish();
}
