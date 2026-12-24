/* An animation event proposes a transfer. Only the host's inventory and
 * reload rule determine how many rounds can move. */
#ifndef SH_WEAPON_SYNC_H
#define SH_WEAPON_SYNC_H

#include <stdint.h>
#include "script_handles.h"

typedef struct sh_mag_state {
    uint32_t player, weapon, ammo;
    int32_t mode, clip, reserve;
} sh_mag_state;

enum { SH_MAG_RELOAD = 1, SH_MAG_RESULT, SH_MAG_SET };

typedef struct sh_mag_message {
    uint32_t kind;
    sh_mag_state before;
    int32_t clip, reserve; /* Host results only. */
} sh_mag_message;

static inline int sh_mag_rounds(int clip, int reserve, int capacity, int per_reload)
{
    int n;
    if (clip < 0 || clip >= capacity || reserve <= 0) return 0;
    n = capacity - clip;
    if (reserve < n) n = reserve;
    if (per_reload >= 0 && per_reload < n) n = per_reload;
    return n;
}

static inline int sh_mag_same_item(const sh_mag_state *a, const sh_mag_state *b)
{
    return a->player == b->player && a->weapon == b->weapon &&
           a->ammo == b->ammo && a->mode == b->mode;
}

static inline int sh_mag_valid(const sh_mag_message *m, int client, int from_host)
{
    if (!m || !sh_script_networked(m->before.player) || m->before.player == SH_SCRIPT_SPAWN_ID_WORLD ||
        !m->before.weapon || !m->before.ammo || m->before.mode < 0 || m->before.mode > 1 ||
        m->before.clip < 0 || m->before.reserve < 0) return 0;
    if (!client)
        return !from_host && m->kind == SH_MAG_RELOAD && !m->clip && !m->reserve;
    return from_host && (m->kind == SH_MAG_RESULT || m->kind == SH_MAG_SET) &&
           m->clip >= 0 && m->reserve >= 0;
}

/* Resolve only a current player slot. A peer index and a spawn generation
 * are distinct identities and both must still match at delivery.
 * The transport authenticates the host peer before client dispatch. */
static inline int sh_mag_owner(const sh_mag_message *m, uint32_t spawn, int peer, int sender, int client)
{
    if (sender < 0 || !sh_mag_valid(m, client, client) || m->before.player != spawn) return 0;
    if (client) return peer == -1;
    return sender == peer;
}

static inline int sh_mag_propose(const sh_mag_state *host, const sh_mag_message *m,
                                 int capacity, int per_reload)
{
    if (!sh_mag_valid(m, 0, 0) || !sh_mag_same_item(host, &m->before) ||
        host->clip != m->before.clip || host->reserve != m->before.reserve) return 0;
    return sh_mag_rounds(host->clip, host->reserve, capacity, per_reload);
}

/* A result can cross a later shot or another shell event in flight. Do
 * not restore spent rounds or overwrite a more recent prediction. */
static inline int sh_mag_reconcile(const sh_mag_state *local, const sh_mag_message *m,
                                   int capacity, int per_reload, int *clip, int *reserve)
{
    int spent = 0;
    if (!sh_mag_valid(m, 1, 1) || !sh_mag_same_item(local, &m->before) ||
        m->clip > capacity || m->before.clip > capacity || local->clip < 0) return 0;
    if (m->kind == SH_MAG_RESULT) {
        int n = sh_mag_rounds(m->before.clip, m->before.reserve, capacity, per_reload);
        if (local->reserve != m->before.reserve - n) return 0;
        spent = m->before.clip + n - local->clip;
        if (spent < 0) return 0;
    } else if (m->kind != SH_MAG_SET) return 0;
    *clip = m->clip > spent ? m->clip - spent : 0;
    *reserve = m->reserve;
    return *clip != local->clip || *reserve != local->reserve;
}

#endif
