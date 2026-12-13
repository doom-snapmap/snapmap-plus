/* One Entity State edit as a single transaction: the class/inherit pair, the declaration body and the display
 * name reach the entity together, and the editor redraws it once, from the finished state.
 *
 * The order is the engine's own dependency order. The pair is written first because the body is rebuilt against
 * it. Content the new inherit names is activated before the rebuild, which parses the body under that parent.
 * The entity is bound to the editor row of its new inherit before anything draws it: the editor draws an entity
 * from its row and its definition together, and a row whose flags expect a model the definition no longer has
 * is a fault in the engine's visual update. An inherit no row can serve is refused with the old pair restored,
 * since a map entity whose inherit has no row cannot be built for Play or loaded again. */
#ifndef SH_ENTITY_STATE_H
#define SH_ENTITY_STATE_H

#include <stddef.h>
#include <string.h>
#include "edit_pair.h"

#define SH_ENTITY_STATE_NAME_CAP 256

typedef struct sh_entity_state_ops {
    /* The live pair, copied out. 0 when the entity cannot be read. */
    int (*read_pair)(void *ctx, int id, char *cls, char *inh, size_t cap);
    /* 1 when the entity may take the pair (NULL keeps a field); a refusal tells the player itself. */
    int (*pair_ok)(void *ctx, int id, const char *cls, const char *inh);
    /* Writes the pair (NULL keeps a field): SH_EDIT_PAIR_APPLIED, _REFUSED with nothing changed, or _PARTIAL. */
    int (*write_pair)(void *ctx, int id, const char *cls, const char *inh);
    /* Activates the content the open map names now. Runs with the pair written and the old body in place. */
    /* A new parent may become unavailable during activation. NULL inherit only restores the old scope. */
    int (*activate)(void *ctx, int id, const char *cls, const char *inh);
    /* The editor row an entity of this pair binds to, made if it can be; NULL when there is none. */
    const void *(*row_for)(void *ctx, int id, const char *cls, const char *inh);
    /* Tells the player an inherit was refused because no row serves it. */
    void (*no_row)(void *ctx, int id, const char *inh);
    /* The entity's effective body, owned (release); NULL when it cannot be read. */
    char *(*current_text)(void *ctx, int id);
    /* The entity's own body under new_inh from the effective `text`; old_inh is the inherit it leaves, or NULL
     * when the inherit stays. Owned (release); NULL keeps `text`. */
    char *(*own_text)(void *ctx, int id, const char *text, const char *old_inh, const char *new_inh);
    void (*release)(void *ctx, char *text);
    /* Rebuilds the definition. REFUSED means it never began, PARTIAL means its state is uncertain. */
    int (*rebuild)(void *ctx, int id, const char *own);
    void (*bind_row)(void *ctx, int id, const void *row);
    void (*set_displayname)(void *ctx, int id, const char *name);
    /* One undo step, activation of what the new body names, and the navigation rewrite. */
    void (*commit)(void *ctx, int id);
    /* The one redraw of the entity from its finished state. */
    void (*refresh)(void *ctx, int id);
} sh_entity_state_ops;

/* What one edit decided about the pair: the pair the entity leaves, the pair it ends with, and its new row. */
typedef struct sh_entity_state_tx {
    char old_cls[SH_ENTITY_STATE_NAME_CAP], old_inh[SH_ENTITY_STATE_NAME_CAP];
    char cls[SH_ENTITY_STATE_NAME_CAP], inh[SH_ENTITY_STATE_NAME_CAP];
    int cls_changed, inh_changed;
    const void *row;
} sh_entity_state_tx;

static __inline const char *sh_entity_state_given(const char *s) { return s && s[0] ? s : NULL; }

/* Restore the old pair and the scope it names. A rollback that fails leaves a partial edit. */
static __inline int sh_entity_state_abort(const sh_entity_state_ops *ops, void *ctx, int id,
                                         const sh_entity_state_tx *tx)
{
    if (!tx->cls_changed && !tx->inh_changed) return SH_EDIT_PAIR_REFUSED;
    int back = ops->write_pair(ctx, id, tx->cls_changed ? tx->old_cls : NULL,
                              tx->inh_changed ? tx->old_inh : NULL);
    if (tx->inh_changed) ops->activate(ctx, id, NULL, NULL);
    return back == SH_EDIT_PAIR_APPLIED ? SH_EDIT_PAIR_REFUSED : SH_EDIT_PAIR_PARTIAL;
}

/* The first half of an edit, for a caller that rebuilds the body itself: validates and writes the pair,
 * activates the new inherit's content and finds its row. Returns SH_EDIT_PAIR_APPLIED with `tx` filled (also
 * when the pair is unchanged), SH_EDIT_PAIR_REFUSED with the entity untouched, or SH_EDIT_PAIR_PARTIAL. */
static __inline int sh_entity_state_begin(const sh_entity_state_ops *ops, void *ctx, int id, const char *cls,
                                 const char *inh, sh_entity_state_tx *tx)
{
    const char *c = sh_entity_state_given(cls), *h = sh_entity_state_given(inh);
    memset(tx, 0, sizeof *tx);
    if (!ops->read_pair(ctx, id, tx->old_cls, tx->old_inh, SH_ENTITY_STATE_NAME_CAP)) return SH_EDIT_PAIR_REFUSED;
    if ((c && strlen(c) >= SH_ENTITY_STATE_NAME_CAP) || (h && strlen(h) >= SH_ENTITY_STATE_NAME_CAP))
        return SH_EDIT_PAIR_REFUSED;
    tx->cls_changed = c && strcmp(c, tx->old_cls) != 0;
    tx->inh_changed = h && strcmp(h, tx->old_inh) != 0;
    strcpy_s(tx->cls, sizeof tx->cls, tx->cls_changed ? c : tx->old_cls);
    strcpy_s(tx->inh, sizeof tx->inh, tx->inh_changed ? h : tx->old_inh);
    if (!tx->cls_changed && !tx->inh_changed) return SH_EDIT_PAIR_APPLIED;
    if (!ops->pair_ok(ctx, id, tx->cls_changed ? c : NULL, tx->inh_changed ? h : NULL)) return SH_EDIT_PAIR_REFUSED;
    {
        int wrote = ops->write_pair(ctx, id, tx->cls_changed ? c : NULL, tx->inh_changed ? h : NULL);
        if (wrote != SH_EDIT_PAIR_APPLIED) return wrote;
    }
    if (tx->inh_changed && !ops->activate(ctx, id, tx->cls, tx->inh))
        return sh_entity_state_abort(ops, ctx, id, tx);
    tx->row = ops->row_for(ctx, id, tx->cls, tx->inh);
    if (tx->inh_changed && !tx->row) {
        int result = sh_entity_state_abort(ops, ctx, id, tx);
        ops->no_row(ctx, id, tx->inh);
        return result;
    }
    return SH_EDIT_PAIR_APPLIED;
}

/* After the body is rebuilt: puts the chosen pair back if the rebuilt text replaced it, and binds the entity
 * to its new row. Returns SH_EDIT_PAIR_APPLIED or SH_EDIT_PAIR_PARTIAL. */
static __inline int sh_entity_state_settle(const sh_entity_state_ops *ops, void *ctx, int id, const sh_entity_state_tx *tx)
{
    char now_cls[SH_ENTITY_STATE_NAME_CAP], now_inh[SH_ENTITY_STATE_NAME_CAP];
    int result = SH_EDIT_PAIR_APPLIED;
    now_cls[0] = now_inh[0] = '\0';
    /* The engine's reparse takes the pair from the rebuilt text, so a body that spells its own class or
     * inherit could replace the pair this edit chose. */
    if (ops->read_pair(ctx, id, now_cls, now_inh, SH_ENTITY_STATE_NAME_CAP)) {
        const char *fix_cls = tx->cls[0] && strcmp(now_cls, tx->cls) != 0 ? tx->cls : NULL;
        const char *fix_inh = tx->inh[0] && strcmp(now_inh, tx->inh) != 0 ? tx->inh : NULL;
        if ((fix_cls || fix_inh) && ops->write_pair(ctx, id, fix_cls, fix_inh) != SH_EDIT_PAIR_APPLIED)
            result = SH_EDIT_PAIR_PARTIAL;
    } else {
        result = SH_EDIT_PAIR_PARTIAL;
    }
    if (result == SH_EDIT_PAIR_APPLIED && tx->inh_changed && tx->row) ops->bind_row(ctx, id, tx->row);
    return result;
}

/* Applies one edit. An empty or NULL class or inherit keeps the live one; a NULL body keeps the entity's
 * effective body and a NULL display name keeps the name. Returns SH_EDIT_PAIR_APPLIED, SH_EDIT_PAIR_REFUSED
 * with the entity untouched, or SH_EDIT_PAIR_PARTIAL when a fault left the edit incomplete. */
static __inline int sh_entity_state_apply(const sh_entity_state_ops *ops, void *ctx, int id, const char *cls,
                                 const char *inh, const char *text, const char *displayname)
{
    sh_entity_state_tx tx;
    int result;
    if (!ops || (!sh_entity_state_given(cls) && !sh_entity_state_given(inh) && !text && !displayname))
        return SH_EDIT_PAIR_REFUSED;
    result = sh_entity_state_begin(ops, ctx, id, cls, inh, &tx);
    if (result != SH_EDIT_PAIR_APPLIED) return result;
    if (!text && !displayname && !tx.cls_changed && !tx.inh_changed) return SH_EDIT_PAIR_APPLIED;

    if (text || tx.cls_changed || tx.inh_changed) {
        char *held = NULL, *own;
        const char *body;
        if (!tx.inh_changed && !_strnicmp(tx.inh, "mods/", 5) && !ops->activate(ctx, id, tx.cls, tx.inh))
            return sh_entity_state_abort(ops, ctx, id, &tx);
        body = text ? text : (held = ops->current_text(ctx, id));
        if (!body) return sh_entity_state_abort(ops, ctx, id, &tx);
        own = ops->own_text(ctx, id, body, tx.inh_changed ? tx.old_inh : NULL, tx.inh);
        result = ops->rebuild(ctx, id, own ? own : body);
        if (own) ops->release(ctx, own);
        if (held) ops->release(ctx, held);
        if (result == SH_EDIT_PAIR_REFUSED) return sh_entity_state_abort(ops, ctx, id, &tx);
        if (result != SH_EDIT_PAIR_APPLIED) return SH_EDIT_PAIR_PARTIAL;
        if (sh_entity_state_settle(ops, ctx, id, &tx) != SH_EDIT_PAIR_APPLIED) return SH_EDIT_PAIR_PARTIAL;
    }
    if (displayname) ops->set_displayname(ctx, id, displayname);
    ops->commit(ctx, id);
    ops->refresh(ctx, id);
    return result;
}

#endif
