/* Which box a placed editor entity is selected, outlined and grabbed by: engine-free rules.
 *
 * GridEntityBounds (VK 0x14119ff40 / GL 0x14119f170) fills the entity's local box (se+0x2c4) from the first
 * source that yields one with min < max on every axis and a positive volume:
 *   1. the palette row's renderInfo.size (sedef+0x274), any component non-zero: centred in x and y, standing
 *      on z = 0, plus renderInfo.offset (sedef+0x280);
 *   2. else the entity's clipModelInfo.size (read into se+0x2b8), the same shape plus clipModelInfo.offset;
 *   3. else the collision model the row loaded (se+0x328, set when the row has loadCollision and the entity
 *      names a clipModelName);
 *   4. else, for a row with checkRenderModelForBounds (sedef+0xa1), the drawn model's bounds (model+0x48);
 *   5. else (-16,-16,0)..(16,16,16).
 * Sources 1 to 3 are authored: they say where the entity is picked whatever it draws. The engine reaches 4 and
 * 5 only when nothing was authored, and 4 ignores renderModelInfo.scale, the row's modelScale and
 * modelWorldOffset, and every model the render-model manager does not hold.
 *
 * The product replaces the box with the drawn model's in exactly two cases: nothing was authored (the engine
 * was at 4 or 5), or the entity's own declaration names a render model, so the row's box (1) describes a model
 * it no longer draws. An authored entity box (2) always stands: a blocking volume or a trigger is its box,
 * whatever model or material is put on it.
 *
 * apply_engine.c owns the detour and the engine reads; tests/entity_bounds_test.c drives this file. */
#ifndef BACKEND_ENTITY_BOUNDS_H
#define BACKEND_ENTITY_BOUNDS_H

#ifdef __cplusplus
extern "C" {
#endif

#define SH_EB_NATIVE 0   /* keep the box the engine computed */
#define SH_EB_MODEL  1   /* replace it with the drawn model's bounds */

typedef struct sh_eb_facts {
    int   own_model;         /* the entity's own declaration names a renderModelInfo.model (not "_empty") */
    float row_size[3];       /* sedef+0x274, the row's renderInfo.size */
    float clip_size[3];      /* se+0x2b8, clipModelInfo.size as the engine read it (only when row_size is zero) */
    int   collision_bounds;  /* se+0x328 is set: the row loaded a collision model to take bounds from */
} sh_eb_facts;

/* The engine's test for source 1: any component of the size has a bit set besides the sign. */
int sh_entity_bounds_row_sized(const float size[3]);

/* The engine's test for a usable box, applied to the box a size makes: every extent positive and finite. */
int sh_entity_bounds_size_valid(const float size[3]);

/* SH_EB_NATIVE or SH_EB_MODEL for an entity with these facts. */
int sh_entity_bounds_source(const sh_eb_facts *facts);

/* The model whose bounds stand in, by the precedence the engine draws with (VK 0x1411a2280 / GL 0x1411a14b0):
 * the entity's own model, else the model the row draws when it names one (`drawn`, se+0x1b0, already resolved
 * by the engine from renderModelName or alternateRenderModelPath), else the declaration's model. NULL when
 * there is none or it is "_empty". */
const char *sh_entity_bounds_model(const char *own_model, int row_names_model, const char *drawn,
                                   const char *decl_model);

/* The local box for a model: its raw bounds times renderModelInfo.scale and the row's modelScale, moved by
 * the row's modelWorldOffset, as the editor draws it (VK 0x1412ab690 / GL 0x1412aad70). A zero or non-finite
 * scale component counts as 1. An axis thinner than one unit is widened to one unit about its middle, so a
 * flat card still has a box the pick ray can enter. Returns 0, leaving `out` alone, for bounds that are not
 * finite, are inverted, or have no extent on any axis. */
int sh_entity_bounds_from_model(const float model[6], const float scale[3], const float model_scale[3],
                                const float world_offset[3], float out[6]);

/* The grab frame for an entity whose box is a model's. The engine's helper (VK 0x1412164d0 / GL 0x141215920)
 * clips the view-centre line against the box and takes the middle of the part inside: the point the entity
 * is carried by, and its distance from the view. The held entity keeps its offset from that point while the
 * point stays `distance` along the view (VK 0x14121a280 / GL 0x1412196d0), so a turn of the view sweeps it
 * through an arc of that radius. Every box the engine authors stands on the entity's origin, so the middle of
 * the chord is at the entity. A model's box need not be: a sky card's lies far from its origin, a sky dome's
 * encloses the map and the view, and the middle of either chord is as far away as the mesh.
 *
 * This frame keeps the helper's construction and takes the depth from the entity instead of the box: the
 * point of the view line level with the entity's origin point, the origin raised to the middle of the box's z
 * range, which is the point the engine itself takes a new entity by (VK 0x14119fb40 / GL 0x14119ed70). When
 * that point is not in front of the view the frame is the engine's own origin frame (grab start,
 * VK 0x141218780 / GL 0x141217bd0): the origin point, at its straight distance.
 *
 * `frame` is the helper's 12 floats (point, then the entity's 3x3 axis). Returns SH_EB_GRAB_LEVEL or
 * SH_EB_GRAB_ORIGIN, or 0 with nothing written when an input is not finite. */
#define SH_EB_GRAB_LEVEL  1
#define SH_EB_GRAB_ORIGIN 2
int sh_entity_bounds_grab_frame(const float origin[3], const float axis[9], const float bmin[3],
                                const float bmax[3], const float view[3], const float forward[3],
                                float frame[12], float *distance);

/* Picking an entity whose box is a model's.
 *
 * The object pick (VK 0x1411f60e0 / GL 0x1411f5300) casts the view line from the view to its reach (the hover,
 * VK 0x1411f4280 / GL 0x1411f34a0, passes start + 1024 * direction) against each entity's box in the entity's
 * frame. It skips a box that holds the start on all three axes, and no part of a box farther than the reach
 * can meet the line. Every box the engine authors sits on the entity's origin and is the size of the thing
 * placed, so both limits leave the entity pickable from beside it. A model's box need not: a sky dome's holds
 * the whole map, a sky card's lies thousands of units from where it was placed, and a room-sized piece holds
 * the view of anyone standing in it. From such a view no aim returns the entity, and the engine starts a
 * select or a grab from the hovered entity.
 *
 * So, for the length of one pick, an entity whose model box the pick cannot return from this view is tested by
 * the box the engine gives an entity with no extent of its own (GridEntityBounds source 5), at its origin.
 * From any view that can return the model box, the model box is the only one tested. */

/* The engine's box for an entity with no extent: (-16,-16,0)..(16,16,16). */
void sh_entity_bounds_handle_box(float out[6]);

/* `world` in a module instance's frame (VK 0x1411b3880 / GL 0x1411b2c60): the instance's origin (inst+0xc)
 * and orientation (inst+0x18, eight values: four quarter turns about z and their mirrors,
 * VK 0x141172160; anything else is no turn). Returns 0 for a non-finite input. */
int sh_entity_bounds_instance_local(const float inst_origin[3], int orientation, const float world[3],
                                    float out[3]);

/* 1 when the pick, cast from `start` (in the frame `origin` is held in) with this reach, can return `box` for
 * some aim: the start is outside the box and the box's nearest point is within reach. `axis` is the entity's
 * 3x3, rows the local axes (VK 0x1411a3960 / GL 0x1411a2b90). A non-finite input answers 1, which leaves the
 * engine's own test in charge. */
int sh_entity_bounds_pick_reaches(const float origin[3], const float axis[9], const float box[6],
                                  const float start[3], float reach);

#ifdef __cplusplus
}
#endif
#endif
