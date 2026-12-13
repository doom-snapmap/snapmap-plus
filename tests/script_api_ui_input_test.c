// run-tests: ..\src\backend\script\api\player\script_api_player_camera.c
#define SH_UI_FIXTURE_ONLY
#include "script_api_ui_hud_test.c"
#include "engine_dialog.h"

static int result, released;
static int ask(unsigned id, unsigned buttons, const char *message)
{
    CHECK(id == 0x29 && buttons == 6 && !strcmp(message, "Title\nText"));
    return 54;
}
static int poll(int ticket) { CHECK(ticket == 54); return result; }
static void release(int ticket) { CHECK(ticket == 54); ++released; }
static unsigned char paused(void *g) { return g != NULL; }
static uint8_t binds[0x7f300], down[296];
static const struct { int n; const char *name; void *pad[2]; } names[] = {{7,"ESCAPE"},{0}};
int main(void)
{
    void *vt[84] = {0};
    void **table = vt;
    void *game = &table;
    vt[83] = (void *)paused;
    down[7] = 1;
    UI_FIELD(binds, 7 * 160 - 8, int) = 1;
    UI_FIELD(binds, 7 * 160, const char *) = "_use";
    setup_ui();
    sh_ui_input_test(names, down, binds, &game, ask, poll, release);
    sh_ui_input_register(NULL);
    refused("api=1\nui.key_down('nonsense')", "engine key name");
    refused("api=1\nui.keys_for('action',{set=11})", "set from 0 to 10");
    run("api=1\n"
        "assert(ui.key_name(7)=='ESCAPE' and ui.key_name(296)==nil)\n"
        "assert(ui.key_down('Escape') and ui.key_down(7) and not ui.key_down(8) and ui.key_down(-1)==nil)\n"
        "assert(ui.keys_for('_use')[1]=='ESCAPE' and #ui.keys_for('_use',{set=1})==0)\n"
        "assert(ui.is_paused() and ui.ask('Title','Text',{callback=function(ok) assert(ok); print('answered') end}))\n"
        "assert(not ui.ask('Title','Text'))\n"
        "on.before_input_event('evt',function(e) if e.kind=='key' then assert(e.key=='ESCAPE' and e.down); return false end end)");
    ui_event ev = {1,7,1};
    site_ui_input_event ctx = {0};
    ctx.p1 = &ev;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_INPUT_EVENT, sh_ui_input_push, sh_ui_input_result, &ctx);
    CHECK(ctx.skip && ctx.ret);
    ctx.skip = ctx.ret = 0;
    ev.type = 3;
    sh_script_hook_dispatch(SH_SCRIPT_HOOK_BEFORE_INPUT_EVENT, sh_ui_input_push, sh_ui_input_result, &ctx);
    CHECK(!ctx.skip && !ctx.ret);
    result = SH_ENGINE_DIALOG_ACCEPTED;
    sh_script_tick(5.1, 0.1);
    CHECK(released == 1 && has(log_now(), "answered"));
    result = 0;
    run("api=1\nassert(ui.ask('Title','Text'))");
    int code = finish_ui();
    CHECK(released == 2);
    return code || g_fail;
}
