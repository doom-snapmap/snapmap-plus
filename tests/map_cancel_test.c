/* Exercise cancellation subscribers and the load-thread join at the native boundary. */
#include "../src/fault_shield/load_screen_stop.c"

static int redirected;
static char calls[16];
static size_t used;

static void record(char event)
{
    if (used + 1 < sizeof calls) calls[used++] = event;
    calls[used] = 0;
}

int recovery_redirected_this_frame(void) { return redirected; }
void recovery_map_cancelled(void) { record('R'); }
void shield_emit(const shield_fault *f) { (void)f; }
static void subscriber(int aborting) { record(aborting ? 'A' : 'N'); }
static void join_screen(void *screen) { record(screen == g_load_screen ? 'J' : '?'); }
static void engine_cancel(void *common, uint8_t arg)
{
    record(common == &used && arg == 7 ? 'C' : '?');
}

static int check_cancel(int on_main, int drawing, int redirected_frame, const char *expected)
{
    uint32_t tid = on_main ? GetCurrentThreadId() : 0;
    uint8_t thread[LOAD_SCREEN_RUNNING_BYTE + 1] = {0};
    const uint8_t *thread_ptr = thread;
    thread[LOAD_SCREEN_RUNNING_BYTE] = (uint8_t)drawing;
    g_load_screen = (const uint8_t *)&thread_ptr;
    g_main_tid = &tid;
    used = 0;
    redirected = redirected_frame;
    sh_cancel_map_change_detour(&used, 7);
    if (!strcmp(calls, expected)) return 0;
    printf("main=%d drawing=%d redirect=%d: got %s, expected %s\n",
        on_main, drawing, redirected_frame, calls, expected);
    return 1;
}

int main(void)
{
    int failures = 0;
    g_orig_cancel = engine_cancel;
    g_level_load_completed = join_screen;
    if (!sh_load_screen_stop_add_map_end(subscriber)) return 1;
    failures += check_cancel(1, 0, 0, "NCR");
    failures += check_cancel(1, 0, -1, "NCR");
    failures += check_cancel(1, 0, 1, "ACR");
    failures += check_cancel(1, 1, 0, "AJCR");
    failures += check_cancel(1, 1, 1, "AJCR");
    failures += check_cancel(0, 1, 1, "C");
    return failures != 0;
}
