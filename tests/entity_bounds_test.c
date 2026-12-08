/* Placed-entity selection box rules: which entities keep the engine's box and which take the drawn model's.
 * Engine-free; drives src/backend/entity_bounds.c. The row and declaration values are the shipped ones. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "entity_bounds.h"

static int failures;
#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "[FAIL] %s (line %d)\n", msg, __LINE__); failures++; } } while (0)

static int near6(const float *a, float x0, float y0, float z0, float x1, float y1, float z1)
{
    const float w[6] = { x0, y0, z0, x1, y1, z1 };
    int i;
    for (i = 0; i < 6; i++) if (fabsf(a[i] - w[i]) > 0.001f * (1.0f + fabsf(w[i]))) return 0;
    return 1;
}

static sh_eb_facts facts(int own, float rx, float ry, float rz, float cx, float cy, float cz, int collision)
{
    sh_eb_facts f;
    memset(&f, 0, sizeof f);
    f.own_model = own;
    f.row_size[0] = rx; f.row_size[1] = ry; f.row_size[2] = rz;
    f.clip_size[0] = cx; f.clip_size[1] = cy; f.clip_size[2] = cz;
    f.collision_bounds = collision;
    return f;
}

/* The box GridEntityBounds makes from a size and an offset (sources 1 and 2). */
static void authored_box(const float size[3], const float off[3], float out[6])
{
    out[0] = -0.5f * size[0] + off[0]; out[1] = -0.5f * size[1] + off[1]; out[2] = off[2];
    out[3] = 0.5f * size[0] + off[0];  out[4] = 0.5f * size[1] + off[1];  out[5] = size[2] + off[2];
}

static void test_stock_rows_keep_their_box(void)
{
    sh_eb_facts f;

    /* doors/door_base: renderInfo.size 32x48x48 at offset z 96, the hexagon. The door's own model stands on
     * the floor; taking its bounds put the pick 96 units under the gizmo. */
    f = facts(0, 32, 48, 48, 0, 0, 0, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a Door Node keeps the row's hexagon box");
    {
        const float size[3] = { 32, 48, 48 }, off[3] = { 0, 0, 96 };
        float box[6];
        authored_box(size, off, box);
        CHECK(near6(box, -16, -24, 96, 16, 24, 144), "the hexagon box stands at z 96..144");
    }

    /* Markers, logic nodes and stock props: every one has a row size (player/start 32x32x96,
     * info/ai_path_point 32x48x48, the action and listener nodes 6x24x24, light/user_point 160 cubed). */
    f = facts(0, 32, 32, 96, 0, 0, 0, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a player start keeps its row box");
    f = facts(0, 32, 48, 48, 0, 0, 0, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "an AI path point marker keeps its row box");
    f = facts(0, 6, 24, 24, 0, 0, 0, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a logic node keeps its row box");
    f = facts(0, 160, 160, 160, 0, 0, 0, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a light marker keeps its row box");
    f = facts(0, 44.5426f, 44.5426f, 54.0973f, 0, 0, 0, 1);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a stock barrel keeps its row box");
    f = facts(0, 0, 0, 16, 0, 0, 0, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "one non-zero row component is a row size");

    /* doors/industrial_cap: no size, a collision model. */
    f = facts(0, 0, 0, 0, 0, 0, 0, 1);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a door cap keeps its collision-model box");
}

static void test_volumes_keep_their_box(void)
{
    sh_eb_facts f;

    /* snapmaps/volume/blocking: no row size, clipModelInfo.size 16x128x64, model box_trigger.lwo. */
    f = facts(0, 0, 0, 0, 16, 128, 64, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a stock blocking volume keeps its clip box");

    /* The same volume with the hotspot model the stock inspector writes, and with a custom .lwo. The entity
     * names its own model and is still its clip box. */
    f = facts(1, 0, 0, 0, 112, 112, 512, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a blocking volume with a .hotspot model keeps its clip box");
    f = facts(1, 0, 0, 0, 64, 256, 128, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a blocking volume with a .lwo model keeps its clip box");
    {
        /* What the model rule would have made of it: a unit cube centred on its origin times the scale the
         * volume carries (its own size) is centred in z, half the height below the box the volume blocks. */
        const float cube[6] = { -0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f }, size[3] = { 112, 112, 512 };
        const float zero[3] = { 0, 0, 0 };
        float model[6], native[6];
        CHECK(sh_entity_bounds_from_model(cube, size, NULL, NULL, model), "the cube scales");
        authored_box(size, zero, native);
        CHECK(near6(native, -56, -56, 0, 56, 56, 512), "the clip box stands on its origin");
        CHECK(fabsf(model[2] - native[2]) > 200.0f, "the model box would sit 256 units low");
    }

    /* Triggers, spawn inhibitors, a placed particle emitter (clipModelInfo.size 32x32x32). */
    f = facts(0, 0, 0, 0, 64, 64, 64, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a trigger keeps its clip box");
    f = facts(0, 0, 0, 0, 32, 32, 32, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_NATIVE, "a placed particle emitter keeps its clip box");

    /* A clip size the engine would reject is not a box. */
    f = facts(1, 0, 0, 0, 16, 0, 64, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_MODEL, "a flat clip size is no box");
    f = facts(1, 0, 0, 0, 16, -8, 64, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_MODEL, "a negative clip size is no box");
    f = facts(1, 0, 0, 0, NAN, 8, 64, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_MODEL, "a NaN clip size is no box");

    /* A row size wins before the engine reads the clip size at all: the field is stale then. */
    f = facts(1, 44, 44, 54, 16, 128, 64, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_MODEL, "a stale clip size under a row size does not hold the box");
}

static void test_models_take_their_bounds(void)
{
    sh_eb_facts f;

    /* A model placed from Assets rides snapmaps/props/new/barrel01: the row's box is the barrel's. */
    f = facts(1, 44.5426f, 44.5426f, 54.0973f, 0, 0, 0, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_MODEL, "a placed model replaces the carrier's box");
    f = facts(1, 44.5426f, 44.5426f, 54.0973f, 0, 0, 0, 1);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_MODEL, "a placed model with collision replaces the carrier's box");

    /* An entityDef placed directly: a row with no size, no clip size and no collision model. */
    f = facts(0, 0, 0, 0, 0, 0, 0, 0);
    CHECK(sh_entity_bounds_source(&f) == SH_EB_MODEL, "a directly placed prop or actor takes its mesh box");

    CHECK(sh_entity_bounds_source(NULL) == SH_EB_NATIVE, "no facts keep the engine's box");
}

static void test_model_choice(void)
{
    const char *m;
    m = sh_entity_bounds_model("models/a.lwo", 1, "models/row.lwo", "models/decl.lwo");
    CHECK(m && !strcmp(m, "models/a.lwo"), "the entity's own model comes first");
    m = sh_entity_bounds_model("", 1, "models/row.lwo", "models/decl.lwo");
    CHECK(m && !strcmp(m, "models/row.lwo"), "then the model the row draws");
    m = sh_entity_bounds_model("", 0, "models/row.lwo", "models/decl.lwo");
    CHECK(m && !strcmp(m, "models/decl.lwo"), "then the declaration's model");
    /* A directly placed actor whose render model is hidden draws its first attachment through the row. */
    m = sh_entity_bounds_model(NULL, 1, "md6/attachment.md6", "md6/hidden_body.md6");
    CHECK(m && !strcmp(m, "md6/attachment.md6"), "the row's drawn model, not the hidden one");
    CHECK(!sh_entity_bounds_model("", 0, "particles/smoke.prt", ""), "no model: the engine's box stands");
    CHECK(!sh_entity_bounds_model("_empty", 0, "", "_EMPTY"), "_empty is no model");
    CHECK(!sh_entity_bounds_model("", 1, "_empty", "models/decl.lwo"), "a row drawing _empty has no model box");
    CHECK(!sh_entity_bounds_model(NULL, 1, NULL, NULL), "no names at all");
}

static void test_model_boxes(void)
{
    const float one[3] = { 1, 1, 1 };
    float out[6] = { 9, 9, 9, 9, 9, 9 };

    {
        /* An ordinary prop: raw bounds, tight. */
        const float crate[6] = { -27.2f, -27.2f, 0, 27.2f, 27.2f, 53.6f };
        CHECK(sh_entity_bounds_from_model(crate, one, one, NULL, out), "a prop has a box");
        CHECK(near6(out, -27.2f, -27.2f, 0, 27.2f, 27.2f, 53.6f), "a prop's box is its mesh");
    }
    {
        /* renderModelInfo.scale, the row's modelScale and modelWorldOffset, as the editor draws it. */
        const float m[6] = { -10, -20, 0, 10, 20, 40 }, sc[3] = { 2, 1, 0.5f }, ms[3] = { 1, 3, 1 };
        const float off[3] = { 0, 0, 8 };
        CHECK(sh_entity_bounds_from_model(m, sc, ms, off, out), "a scaled model has a box");
        CHECK(near6(out, -20, -60, 8, 20, 60, 28), "scale, modelScale and modelWorldOffset apply");
    }
    {
        /* A zero scale is the engine's unset scale; a negative one mirrors. */
        const float m[6] = { -10, -20, 0, 30, 20, 40 }, sc[3] = { 0, -1, 1 };
        CHECK(sh_entity_bounds_from_model(m, sc, NULL, NULL, out), "unset and mirrored scales have a box");
        CHECK(near6(out, -10, -20, 0, 30, 20, 40), "an unset scale is 1, a mirrored axis keeps min below max");
    }
    {
        /* A sky card: a flat quad far from its origin. The box stays where the mesh is, off the origin, and
         * the flat axis gets one unit so the pick ray can enter it. */
        const float card[6] = { 30000, -8000, 2000, 30000, 8000, 9000 };
        CHECK(sh_entity_bounds_from_model(card, one, one, NULL, out), "a flat card has a box");
        CHECK(near6(out, 29999.5f, -8000, 2000, 30000.5f, 8000, 9000), "the card's box is on the card");
    }
    {
        /* A sky dome: the box encloses the whole map. */
        const float dome[6] = { -65160.9f, -25787.3f, -25245.4f, 65164.6f, 25779.4f, 25244.6f };
        CHECK(sh_entity_bounds_from_model(dome, one, one, NULL, out), "a dome has a box");
        CHECK(near6(out, -65160.9f, -25787.3f, -25245.4f, 65164.6f, 25779.4f, 25244.6f), "the dome's box is its mesh");
    }
    {
        const float bad1[6] = { 0, 0, 0, 0, 0, 0 }, bad2[6] = { 1, 0, 0, -1, 1, 1 };
        const float bad3[6] = { 0, 0, 0, INFINITY, 1, 1 }, bad4[6] = { NAN, 0, 0, 1, 1, 1 };
        const float keep[6] = { 9, 9, 9, 9, 9, 9 };
        memcpy(out, keep, sizeof out);
        CHECK(!sh_entity_bounds_from_model(bad1, one, one, NULL, out), "a point is no box");
        CHECK(!sh_entity_bounds_from_model(bad2, one, one, NULL, out), "inverted bounds are no box");
        CHECK(!sh_entity_bounds_from_model(bad3, one, one, NULL, out), "infinite bounds are no box");
        CHECK(!sh_entity_bounds_from_model(bad4, one, one, NULL, out), "NaN bounds are no box");
        CHECK(!sh_entity_bounds_from_model(NULL, one, one, NULL, out), "no bounds are no box");
        CHECK(!memcmp(out, keep, sizeof out), "a refused model leaves the box alone");
    }
}

static void test_size_tests(void)
{
    const float zero[3] = { 0, 0, 0 }, negzero[3] = { -0.0f, 0, -0.0f }, tiny[3] = { 0, 1e-30f, 0 };
    const float ok[3] = { 16, 128, 64 }, flat[3] = { 16, 128, 0 }, inf[3] = { INFINITY, 1, 1 };
    CHECK(!sh_entity_bounds_row_sized(zero), "a zero size is no row size");
    CHECK(!sh_entity_bounds_row_sized(negzero), "the sign bit alone is no row size");
    CHECK(sh_entity_bounds_row_sized(tiny), "any other bit is a row size");
    CHECK(sh_entity_bounds_size_valid(ok), "a positive size makes a box");
    CHECK(!sh_entity_bounds_size_valid(flat), "a flat size makes none");
    CHECK(!sh_entity_bounds_size_valid(zero), "a zero size makes none");
    CHECK(!sh_entity_bounds_size_valid(inf), "an infinite size makes none");
}

static int near3(const float *v, float x, float y, float z)
{
    return fabsf(v[0] - x) < 0.01f && fabsf(v[1] - y) < 0.01f && fabsf(v[2] - z) < 0.01f;
}

static void test_grab_frame(void)
{
    const float identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    /* Yawed 90 degrees: local x is world y, local y is world -x. */
    const float yaw90[9] = { 0, 1, 0, -1, 0, 0, 0, 0, 1 };
    const float east[3] = { 1, 0, 0 };
    float frame[12], distance = -1.0f;

    {
        /* A prop looked at square on: the point is on the view line, level with the origin point (the origin
         * raised by the middle of the box's z range), and the distance is that depth. */
        const float origin[3] = { 100, 200, 300 }, bmin[3] = { -10, -40, 0 }, bmax[3] = { 10, 40, 64 };
        const float view[3] = { 0, 215, 320 };
        CHECK(sh_entity_bounds_grab_frame(origin, yaw90, bmin, bmax, view, east, frame, &distance) ==
              SH_EB_GRAB_LEVEL, "an entity in front is held level with its origin");
        CHECK(near3(frame, 100, 215, 320), "the point stays on the view line at the origin's depth");
        CHECK(fabsf(distance - 100.0f) < 0.01f, "the distance is the origin's depth along the view");
        CHECK(!memcmp(frame + 3, yaw90, sizeof yaw90), "the frame carries the entity's axis");
    }
    {
        /* A sky card: origin at the room's centre, mesh 30000 units east. The view stands 500 units south of
         * the origin and looks east at the card. The engine's chord would put the point on the card, 30000
         * units out; this one is level with the origin, where the view line passes it. */
        const float origin[3] = { 0, 0, 0 }, bmin[3] = { 29999.5f, -8000, 2000 }, bmax[3] = { 30000.5f, 8000, 9000 };
        const float view[3] = { -300, -500, 5400 };
        CHECK(sh_entity_bounds_grab_frame(origin, identity, bmin, bmax, view, east, frame, &distance) ==
              SH_EB_GRAB_LEVEL, "a card in front is held level with its origin");
        CHECK(near3(frame, 0, -500, 5400), "the card's point is beside its origin, not on the card");
        CHECK(fabsf(distance - 300.0f) < 0.01f, "the card's distance is its origin's depth");
    }
    {
        /* A sky dome around the view, its origin behind: the engine's origin frame, the origin point at its
         * straight distance. */
        const float origin[3] = { 0, 0, 0 }, bmin[3] = { -65000, -25000, -25000 }, bmax[3] = { 65000, 25000, 26000 };
        const float view[3] = { 400, 300, 500 };
        CHECK(sh_entity_bounds_grab_frame(origin, identity, bmin, bmax, view, east, frame, &distance) ==
              SH_EB_GRAB_ORIGIN, "an origin behind the view is taken by the origin frame");
        CHECK(near3(frame, 0, 0, 500), "the origin frame's point is the origin raised to the box's middle");
        CHECK(fabsf(distance - 500.0f) < 0.01f, "the origin frame's distance is the straight line");
        CHECK(!memcmp(frame + 3, identity, sizeof identity), "the origin frame carries the entity's axis");
    }
    {
        /* The same dome with its origin ahead is held level with it like anything else. */
        const float origin[3] = { 0, 0, 0 }, bmin[3] = { -65000, -25000, -25000 }, bmax[3] = { 65000, 25000, 26000 };
        const float view[3] = { -400, 300, 500 };
        CHECK(sh_entity_bounds_grab_frame(origin, identity, bmin, bmax, view, east, frame, &distance) ==
              SH_EB_GRAB_LEVEL, "a dome with its origin ahead is held level with it");
        CHECK(near3(frame, 0, 300, 500) && fabsf(distance - 400.0f) < 0.01f, "the dome's point and depth");
    }
    {
        const float origin[3] = { 100, 200, 300 }, bmin[3] = { -10, -40, 0 }, bmax[3] = { 10, 40, 64 };
        const float view[3] = { NAN, 0, 0 }, good[3] = { 0, 0, 0 }, bad[3] = { INFINITY, 0, 0 };
        const float keep[12] = { 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7 };
        memcpy(frame, keep, sizeof frame);
        distance = 5.0f;
        CHECK(!sh_entity_bounds_grab_frame(origin, identity, bmin, bmax, view, east, frame, &distance),
              "no frame from a NaN view");
        CHECK(!sh_entity_bounds_grab_frame(origin, identity, bmin, bmax, good, bad, frame, &distance),
              "no frame from an infinite direction");
        CHECK(!sh_entity_bounds_grab_frame(origin, identity, bmin, NULL, good, east, frame, &distance),
              "no frame without a box");
        CHECK(!memcmp(frame, keep, sizeof frame) && distance == 5.0f, "a refused frame leaves the outputs alone");
    }
}

static void test_pick_reach(void)
{
    const float identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    /* Turned a quarter about z: the entity's x axis lies along the frame's +y. */
    const float turned[9] = { 0, 1, 0, -1, 0, 0, 0, 0, 1 };
    const float origin[3] = { 100, 200, 0 };
    const float dome[6] = { -23542, -23542, -23542, 23542, 23542, 23542 };
    const float card[6] = { -13282, 6000, -10903, 13682, 6001, 10743 };
    const float prop[6] = { -18, -18, 0, 18, 18, 52 };
    const float beside[3] = { 400, 200, 60 }, far_off[3] = { 5000, 200, 60 }, bad[3] = { NAN, 0, 0 };
    float handle[6], in_prop[3] = { 100, 200, 10 }, edge[3] = { 118, 200, 10 };

    sh_entity_bounds_handle_box(handle);
    CHECK(near6(handle, -16, -16, 0, 16, 16, 16), "the handle is the engine's box for an entity with no extent");

    /* A prop from beside it: its mesh box is the box picked. */
    CHECK(sh_entity_bounds_pick_reaches(origin, identity, prop, beside, 1024.0f), "a prop beside the view is reached");
    CHECK(!sh_entity_bounds_pick_reaches(origin, identity, prop, far_off, 1024.0f), "a prop beyond the reach is not");
    CHECK(!sh_entity_bounds_pick_reaches(origin, identity, prop, in_prop, 1024.0f), "a box holding the start is not");
    CHECK(!sh_entity_bounds_pick_reaches(origin, identity, prop, edge, 1024.0f),
          "a start on the box's face is held, as the engine's inclusive test has it");
    /* A sky dome holds every view in the map; its handle is reached from beside its origin. */
    CHECK(!sh_entity_bounds_pick_reaches(origin, identity, dome, beside, 1024.0f), "a dome holds the view");
    CHECK(sh_entity_bounds_pick_reaches(origin, identity, handle, beside, 1024.0f), "its handle is reached");
    /* A sky card 6000 units north of its origin: out of reach from the room, in reach from under it. */
    CHECK(!sh_entity_bounds_pick_reaches(origin, identity, card, beside, 1024.0f), "a far card is out of reach");
    {
        const float under[3] = { 100, 5400, 0 };
        CHECK(sh_entity_bounds_pick_reaches(origin, identity, card, under, 1024.0f), "the card is reached from near it");
        CHECK(!sh_entity_bounds_pick_reaches(origin, identity, handle, under, 1024.0f), "and its handle is not, from there");
    }
    /* The reach is a sphere about the start, measured to the box's nearest point. */
    {
        const float box[6] = { 1000, -1, -1, 1001, 1, 1 }, zero[3] = { 0, 0, 0 };
        CHECK(sh_entity_bounds_pick_reaches(zero, identity, box, zero, 1000.0f), "the nearest face exactly at the reach");
        CHECK(!sh_entity_bounds_pick_reaches(zero, identity, box, zero, 999.0f), "one unit short");
        /* The same box on a turned entity lies along the frame's +y. */
        {
            const float north[3] = { 0, 990, 0 }, east[3] = { 990, 0, 0 };
            CHECK(sh_entity_bounds_pick_reaches(zero, turned, box, north, 20.0f), "the box follows the entity's axis");
            CHECK(!sh_entity_bounds_pick_reaches(zero, turned, box, east, 20.0f), "and is not where it would lie unturned");
        }
    }
    /* Inputs that are not finite leave the engine's own test in charge. */
    CHECK(sh_entity_bounds_pick_reaches(origin, identity, dome, bad, 1024.0f), "a non-finite start answers reachable");
    CHECK(sh_entity_bounds_pick_reaches(origin, identity, dome, beside, NAN), "a non-finite reach answers reachable");
}

static void test_instance_frame(void)
{
    /* The eight orientations of a module instance (VK 0x141172160): rows of its axis, so that
     * world = origin + local.x * row0 + local.y * row1. */
    static const float row0[8][2] = { {1,0}, {0,1}, {-1,0}, {0,-1}, {-1,0}, {0,1}, {1,0}, {0,-1} };
    static const float row1[8][2] = { {0,1}, {-1,0}, {0,-1}, {1,0}, {0,1}, {1,0}, {0,-1}, {-1,0} };
    const float origin[3] = { 6400, 8320, 64 }, local[3] = { 300, -120, 48 };
    float world[3], back[3];
    int q;
    for (q = 0; q < 8; q++) {
        world[0] = origin[0] + local[0] * row0[q][0] + local[1] * row1[q][0];
        world[1] = origin[1] + local[0] * row0[q][1] + local[1] * row1[q][1];
        world[2] = origin[2] + local[2];
        CHECK(sh_entity_bounds_instance_local(origin, q, world, back), "an instance frame is computed");
        CHECK(fabsf(back[0] - local[0]) < 0.001f && fabsf(back[1] - local[1]) < 0.001f &&
              fabsf(back[2] - local[2]) < 0.001f, "world to instance inverts instance to world");
    }
    /* Orientation 3, as measured in the editor: local (x, y) lies at world (y, -x). */
    world[0] = origin[0] + local[1]; world[1] = origin[1] - local[0]; world[2] = origin[2] + local[2];
    CHECK(sh_entity_bounds_instance_local(origin, 3, world, back) && fabsf(back[0] - local[0]) < 0.001f &&
          fabsf(back[1] - local[1]) < 0.001f, "orientation 3 matches the live editor");
    /* A value outside the eight is no turn, as in the engine's switch. */
    world[0] = origin[0] + local[0]; world[1] = origin[1] + local[1];
    CHECK(sh_entity_bounds_instance_local(origin, 9, world, back) && fabsf(back[0] - local[0]) < 0.001f &&
          fabsf(back[1] - local[1]) < 0.001f, "an unknown orientation is no turn");
    world[0] = NAN;
    CHECK(!sh_entity_bounds_instance_local(origin, 0, world, back), "a non-finite point is refused");
}

int main(void)
{
    test_stock_rows_keep_their_box();
    test_volumes_keep_their_box();
    test_models_take_their_bounds();
    test_model_choice();
    test_model_boxes();
    test_size_tests();
    test_grab_frame();
    test_pick_reach();
    test_instance_frame();
    if (failures) { fprintf(stderr, "entity_bounds_test: %d failure(s)\n", failures); return 1; }
    printf("entity_bounds_test: all checks passed\n");
    return 0;
}
