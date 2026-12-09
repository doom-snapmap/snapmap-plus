/* The editor's notification (editor_toast.h): one console line and one toast per call, through the interface the
 * caller names or the shared one, and nothing for an empty text. */
#include "../src/backend/editor_toast.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static char console[512], logged[512], toast_title[64], toast_text[256];
static int console_lines, log_lines, toasts;
static sh_iface *toast_self;

void sh_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(console, sizeof console, fmt, ap);
    va_end(ap);
    console_lines++;
}
void backend_log(const char *message) { strncpy_s(logged, sizeof logged, message, _TRUNCATE); log_lines++; }
static void toast(sh_iface *self, const char *title, const char *text)
{
    toast_self = self;
    strncpy_s(toast_title, sizeof toast_title, title, _TRUNCATE);
    strncpy_s(toast_text, sizeof toast_text, text, _TRUNCATE);
    toasts++;
}
static sh_iface_vtbl table;
static sh_iface shared, other;
static sh_iface *shared_now;
sh_iface *sh_ui_get_iface(void) { return shared_now; }

int main(void)
{
    table.toast = toast;
    shared.vtbl = &table;
    other.vtbl = &table;
    shared_now = &shared;

    /* The shared interface: the console line is "<title>: <text>", the toast gets both parts, and the toast slot,
     * not this helper, writes the log. */
    sh_editor_toast(SH_EDITOR_TOAST_TITLE, "This map now uses the version of Doors you have installed.");
    assert(console_lines == 1 && !strcmp(console, "Snapmap+: This map now uses the version of Doors you have installed.\n"));
    assert(toasts == 1 && toast_self == &shared && !strcmp(toast_title, "Snapmap+"));
    assert(!strcmp(toast_text, "This map now uses the version of Doors you have installed."));
    assert(log_lines == 0);

    /* A named interface is used as given; a missing title is the product's. */
    sh_editor_toast_on(&other, NULL, "second");
    assert(console_lines == 2 && !strcmp(console, "Snapmap+: second\n") && toasts == 2 && toast_self == &other);
    sh_editor_toast_on(&other, "SnapStack", "third");
    assert(console_lines == 3 && !strcmp(console, "SnapStack: third\n") && !strcmp(toast_title, "SnapStack"));

    /* An empty text says nothing anywhere. */
    sh_editor_toast("Snapmap+", "");
    sh_editor_toast("Snapmap+", NULL);
    assert(console_lines == 3 && toasts == 3 && log_lines == 0);

    /* Before the interface exists (or without a toast slot) the console line still prints and the log keeps the
     * line the slot would have written. */
    shared_now = NULL;
    sh_editor_toast("Snapmap+", "early");
    assert(console_lines == 4 && toasts == 3 && log_lines == 1 && !strcmp(logged, "TOAST: \"Snapmap+\" / \"early\""));
    table.toast = NULL;
    sh_editor_toast_on(&other, "Snapmap+", "slotless");
    assert(console_lines == 5 && toasts == 3 && log_lines == 2 && !strcmp(logged, "TOAST: \"Snapmap+\" / \"slotless\""));

    puts("editor_toast_test: passed");
    return 0;
}
