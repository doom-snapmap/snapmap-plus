/* Host acceptance model for the two 13954591 renderers. Negative controls
 * exercise each rejection independently of the product transfer code. */
#include <stdio.h>
#include <stdlib.h>
#include "../src/backend/script/weapon_sync.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

typedef struct damage {
    float maximum;
    int standalone;
    int power_weapon, extra_ms;
} damage;
typedef struct projectile { const damage *slots[7]; } projectile;
typedef struct mode { const projectile **clips; int count; } mode;
typedef struct item {
    mode fire[2];
    const projectile *throws[2];
} item;

static int carries(const projectile *p, const damage *d)
{
    if (p) for (int i = 0; i < 7; i++) if (p->slots[i] == d) return 1;
    return 0;
}

static int owns(const item *inventory, int count, const damage *d, int power_elapsed)
{
    if (!d) return 0;
    if (d->standalone) return 1;
    for (int i = 0; i < count; i++) for (int j = 0; j < 2; j++) {
        const mode *m = &inventory[i].fire[j];
        for (int a = 0; a < m->count; a++) if (carries(m->clips[a], d)) return 1;
        if (carries(inventory[i].throws[j], d)) return 1;
    }
    return d->power_weapon && power_elapsed >= 0 && power_elapsed <= d->extra_ms;
}

static int ammo_debt(int loaded, int max_count, float scale, int infinite)
{
    int grace = (int)(max_count * scale);
    return !infinite && loaded <= -(grace > 1 ? grace : 1);
}

static int over_scale(const damage *d, float value) { return value > (d ? d->maximum : 1.0f); }
static int cooling(int now, int end) { return now < end; }

static void shoot(sh_mag_state *client, sh_mag_state *host, int n, int infinite);
static void reload(sh_mag_state *client, sh_mag_state *host, int per_reload, int interrupted);

/* The movement API test drives the actual server callbacks. Repeat the
 * combat checks during flight, including a state change in mid-reload. */
static void airborne_reload(void)
{
    sh_mag_state host = { 0x01000001u, 4, 7, 1, 2, 10 }, guest = host;
    int noclip = 1, altitude = 0, vertical_velocity = 30;
    for (int frame = 0; frame < 120; ++frame) {
        if (frame == 20) shoot(&guest, &host, 2, 0);
        if (frame == 30) reload(&guest, &host, 1, 1);
        if (frame == 40) { noclip = 0; vertical_velocity += 2; }
        if (!noclip) --vertical_velocity;
        altitude += vertical_velocity;
        if (frame == 50) reload(&guest, &host, -1, 0);
        CHECK(altitude > 0 && !ammo_debt(host.clip, 6, 0.1f, 0));
        CHECK(host.clip == guest.clip && host.reserve == guest.reserve);
    }
    CHECK(host.clip == 5 && host.reserve == 4);
}

static void shoot(sh_mag_state *client, sh_mag_state *host, int n, int infinite)
{
    while (n--) {
        if (!infinite) { client->clip--; host->clip--; }
        CHECK(!ammo_debt(host->clip, 30, 0.1f, infinite));
        CHECK(host->clip == client->clip && host->clip >= 0);
    }
}

static void reload(sh_mag_state *client, sh_mag_state *host, int per_reload, int interrupted)
{
    sh_mag_message msg = { SH_MAG_RELOAD, *client, 0, 0 };
    int clip, reserve, predicted, accepted, total = host->clip + host->reserve;
    if (interrupted) return; /* No animation event. */
    CHECK(sh_mag_valid(&msg, 0, 0) && !sh_mag_valid(&msg, 1, 1));
    predicted = sh_mag_rounds(client->clip, client->reserve, 6, per_reload);
    client->clip += predicted;
    client->reserve -= predicted;
    accepted = sh_mag_propose(host, &msg, 6, per_reload);
    CHECK(accepted > 0);
    host->clip += accepted;
    host->reserve -= accepted;
    CHECK(!sh_mag_propose(host, &msg, 6, per_reload)); /* Duplicate, including native completion. */
    CHECK(host->clip + host->reserve == total && host->reserve == client->reserve && host->clip == client->clip);
    msg.kind = SH_MAG_RESULT;
    msg.clip = host->clip;
    msg.reserve = host->reserve;
    CHECK(sh_mag_valid(&msg, 1, 1) && !sh_mag_valid(&msg, 1, 0) && !sh_mag_valid(&msg, 0, 0));
    shoot(client, host, 1, 0);
    CHECK(!sh_mag_reconcile(client, &msg, 6, per_reload, &clip, &reserve));
}

int main(void)
{
    sh_mag_state host = { 0x01000001u, 2, 3, 0, 6, 30 }, client = host;
    sh_mag_message m = { SH_MAG_RELOAD, host, 0, 0 };
    damage splash = { 100.0f }, chain = { 1.0f, 1 }, other = { 1.0f };
    projectile p = {0};
    const projectile *clips[] = { NULL, &p };
    item pack[2] = {0};
    int clip, reserve;

    airborne_reload();
    CHECK(sh_mag_owner(&m, host.player, 2, 2, 0));
    CHECK(!sh_mag_owner(&m, host.player, 1, 2, 0));
    CHECK(!sh_mag_owner(&m, host.player, -1, -1, 0));
    CHECK(!sh_mag_owner(&m, host.player + 0x1000, 2, 2, 0));
    CHECK(!sh_mag_owner(&m, host.player, -1, 2, 1));
    m.before.player = 1;
    CHECK(!sh_mag_valid(&m, 0, 0));
    m.before.player = SH_SCRIPT_SPAWN_ID_NONE;
    CHECK(!sh_mag_valid(&m, 0, 0));
    m.before.player = SH_SCRIPT_SPAWN_ID_WORLD;
    CHECK(!sh_mag_valid(&m, 0, 0));
    m.before = host;
    m.before.weapon = 0;
    CHECK(!sh_mag_valid(&m, 0, 0));
    m.before = host;
    m.before.ammo = 0;
    CHECK(!sh_mag_valid(&m, 0, 0));
    m.before = host;
    m.before.clip = -1;
    CHECK(!sh_mag_valid(&m, 0, 0));
    m.before = host;
    CHECK(!ammo_debt(-2, 30, 0.1f, 0) && ammo_debt(-3, 30, 0.1f, 0));
    CHECK(ammo_debt(-1, 1, 0.0f, 0) && !ammo_debt(-300, 1, 0.0f, 1));
    shoot(&client, &host, 1000, 1);
    shoot(&client, &host, 2, 0);
    reload(&client, &host, -1, 1);
    CHECK(host.clip == 4 && host.reserve == 30);
    reload(&client, &host, -1, 0);
    CHECK(host.clip == 5 && host.reserve == 28);
    for (int i = 0; i < 4; i++) {
        shoot(&client, &host, host.clip, 0);
        reload(&client, &host, 6, 0);
    }
    shoot(&client, &host, 3, 0);
    reload(&client, &host, 1, 0);
    CHECK(host.clip == 2 && host.reserve == 3);
    reload(&client, &host, 6, 0);
    CHECK(host.clip == 4 && !host.reserve);
    CHECK(!sh_mag_rounds(4, 0, 6, 1) && !sh_mag_rounds(4, 2, 6, 0));
    CHECK(sh_mag_rounds(0, 5000000, 5000000, -1) == 5000000);
    m.before = host;
    m.before.reserve = 1;
    CHECK(!sh_mag_propose(&host, &m, 6, -1));
    m.clip = 6;
    CHECK(!sh_mag_valid(&m, 0, 0));
    m.kind = SH_MAG_SET;
    CHECK(sh_mag_owner(&m, host.player, -1, 2, 1));
    CHECK(!sh_mag_owner(&m, host.player, 1, 2, 1));
    CHECK(!sh_mag_owner(&m, host.player, -1, -1, 1));
    CHECK(sh_mag_reconcile(&client, &m, 6, -1, &clip, &reserve) && clip == 6 && !reserve);
    m.before.player++;
    CHECK(!sh_mag_reconcile(&client, &m, 6, -1, &clip, &reserve));
    m.before = host;
    m.before.mode = 2;
    CHECK(!sh_mag_valid(&m, 1, 1));
    /* The previous shell's reply cannot undo the next shell. A correction
     * for the latest event preserves a shot taken while it was in flight. */
    m = (sh_mag_message){ SH_MAG_RESULT, { 0x01000001u, 2, 3, 0, 2, 4 }, 2, 4 };
    client = (sh_mag_state){ 0x01000001u, 2, 3, 0, 4, 2 };
    CHECK(!sh_mag_reconcile(&client, &m, 6, 1, &clip, &reserve));
    client.clip = 2;
    client.reserve = 3;
    CHECK(sh_mag_reconcile(&client, &m, 6, 1, &clip, &reserve));
    CHECK(clip == 1 && reserve == 4);
    CHECK(!sh_mag_reconcile(&client, &m, 1, 1, &clip, &reserve));

    CHECK(!over_scale(&splash, 100.0f) && over_scale(&other, 100.0f));
    CHECK(!owns(pack, 2, &splash, -1) && owns(NULL, 0, &chain, -1));
    for (int slot = 0; slot < 7; slot++) {
        p.slots[slot] = &splash;
        for (int j = 0; j < 2; j++) {
            pack[1].fire[j].clips = clips;
            pack[1].fire[j].count = 2;
            CHECK(owns(pack, 2, &splash, -1)); /* Switched to pack[0]. */
            CHECK(!owns(pack, 1, &splash, -1));
            pack[1].fire[j].count = 0;
            pack[1].throws[j] = &p;
            CHECK(owns(pack, 2, &splash, -1));
            pack[1].throws[j] = NULL;
        }
        p.slots[slot] = NULL;
    }
    other.power_weapon = 1;
    other.extra_ms = 300;
    CHECK(owns(NULL, 0, &other, 300) && !owns(NULL, 0, &other, 301));
    CHECK(cooling(99, 100));
    for (int i = 0; i < 100; i++) CHECK(!cooling(100, 100));
    puts("Magazine transfer, host-only updates, inventory, damage and cooldown controls passed");
    return 0;
}
