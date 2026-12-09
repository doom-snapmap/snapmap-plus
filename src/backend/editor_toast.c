/* The editor's notification: toast, console line and log (editor_toast.h). */
#include "editor_toast.h"
#include "backend_log.h"
#include "commands.h"
#include "../common/text.h"
#include "ui_bridge.h"
#include <stdlib.h>

void sh_editor_toast_on(sh_iface *iface, const char *title, const char *text)
{
    if (!text || !text[0]) return;
    if (!title || !title[0]) title = SH_EDITOR_TOAST_TITLE;
    sh_printf("%s: %s\n", title, text);
    if (iface && iface->vtbl && iface->vtbl->toast) {
        iface->vtbl->toast(iface, title, text);
    } else {
        /* No interface yet: the line the toast slot would have logged. */
        char *line = sh_textf("TOAST: \"%s\" / \"%s\"", title, text);
        backend_log(line ? line : "TOAST: (out of memory)");
        free(line);
    }
}

void sh_editor_toast(const char *title, const char *text)
{
    sh_editor_toast_on(sh_ui_get_iface(), title, text);
}
