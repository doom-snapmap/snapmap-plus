/* The editor's notification: DOOM's own top-right toast in the SnapMap editor, with the same line in the in-game
 * console. It is for something worth saying that needs no answer; a notice the author must read before going on is
 * the blocking one (modpublished.h sh_modpublished_notice). Nothing is shown in the Snapmap+ window. */
#ifndef SH_EDITOR_TOAST_H
#define SH_EDITOR_TOAST_H

#include "snapmap_plus_iface.h"

/* The title every product-wide toast carries. */
#define SH_EDITOR_TOAST_TITLE "Snapmap+"

/* Print "<title>: <text>" to the console and show the toast through `iface` (its toast slot writes the backend log's
 * TOAST line, whether or not an editor is open to show it). An empty text says nothing. Main thread. */
void sh_editor_toast_on(sh_iface *iface, const char *title, const char *text);

/* The same through the shared interface (ui_bridge.h). */
void sh_editor_toast(const char *title, const char *text);

#endif
