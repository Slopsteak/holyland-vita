/* collision_near.c: only the triangles near enough to be hit (port/collision_near.h).

   What it saves. The game tries every triangle of a mesh against whatever comes near the mesh: a nest of a dozen
   creatures walking about at map 43 tried 3,100 triangles a game frame, of which 45 were within reach. A test costs a
   Cortex-A9 some 200 cycles, and each mesh's points were placed in the world again for each creature.

   What is kept. For a mesh in one place (a model, its mesh and the matrix that places it) a box around each triangle, in
   whole units from the mesh's middle: 16-bit numbers, eight triangles looked at at once. They are worked out the second
   time the mesh is found where it was, so a mesh that moves every frame is tested as before, triangle by triangle; and
   for some NEAR_BUDGET triangles a game frame, so a new map costs no frame much. A new map's meshes make all of
   it void (Collision_RelocateMesh). The arrays are the program's own, and lie in a save state with the game's memory.

   Why the results are the same. A triangle is left out only when its test could not have hit, whatever way the test's
   sums were rounded. Every sum below rounds toward zero, so it is off by less than e = 2^-23 of itself. The tests of
   collision/collision.c all end the same way: `foot`, a point worked out on the triangle's plane, is a hit when its two
   weights (weight_a, weight_c) are not negative and add up to 1 at most. With L the triangle's longest edge (along an
   axis), n its normal's largest component as the cross product of two edges gives it, q how far foot is from the corner
   and M the largest coordinate, the weights' own errors move foot along the two axes they are taken in by at most
       e * (12.3 * q * L * L / n + 8 * L + 2 * q)
   and what foot is off the plane by, along the third axis, comes to at most
       e * (38 * M + 17 * T + 19 * L + 5 * q + (54.3 * q + 26.3 * L) * L * L / n)     (T the ray's length)
   in all. For M and T up to 65536 and q and L up to 32768, which is looked at, that is less than 0.53 + 0.32 * L * L / n.
   So a hit's foot lies in the triangle's box made larger by 1 + L * L / n / 2 (near_room). A sliver has a large
   L * L / n, and so a large box; past NEAR_SLIVER it is always tested. And foot lies where the test puts it:
     - Collision_RayTriangle: on the ray, between its start and its end.
     - Collision_CapsuleTriangle: `radius` or less to the side of centre, at centre's height or `height` above it. Its
       edges' hits are points of the edges (off by 0.00001 of their length) as near as that, and an edge wholly above or
       below the capsule is passed over by a plain comparison.
     - Collision_DropOnTriangle: straight below or above the point. It takes the weights along x and z whatever the
       triangle's slope, so n is the normal's y there (`floor` in near_room); a y below 0.00001 is never a hit.
     - Collision_PointTriangle: it puts foot as far behind the plane as the point is before it (the PS2's sum), so what is
       certain is that the triangle is no further than 2.9 times the reach.
   The creatures' own ray and sphere tests (entity/entity_collision.c) take the signs of cross products instead, which
   rounding can turn for a point far off on an edge's line: no such bound holds, and they see every triangle.

   What a test that misses leaves behind, and is not left here: the result's normal and distance, VU0's vf16, vf17 and
   vf31, the mesh's points at COLLISION_WORLD_POINTS, and the stack (a hit's point has a w that is whatever was on it:
   Collision_RayTriangle's foot[3], on the PS2 too). The normal and the distance are read only after the hit of a test
   that sets them; the registers are loaded before each use; the points are placed by each function that reads them.

   KF4_COLLISION_NEAR=0: every triangle tested, as before. KF4_COLLISION_CHECK=1, a test: each triangle left out is tested
   too, and the program ends at one that is hit; 2: and what is not left behind (above) is filled with rubbish, to see
   that nothing reads it. Both say at the end how many there were, with KF4_COLLISION_NEAR=0 too. */
#include "port/collision_near.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#define NEAR_MESHES 512        /* a power of two; two maps' records and objects with a mesh are some 250 */
#define NEAR_BLOCKS 2560       /* of eight triangles */
#define NEAR_BUDGET 512        /* once so many triangles' boxes are worked out in a game frame, no other mesh is begun */
#define NEAR_SLIVER 4096.0f    /* the largest L * L / n that has a box */
#define NEAR_COORDINATE 49152.0f /* the largest coordinate of a mesh with boxes, */
#define NEAR_REACH 16384       /* and how far from its middle it reaches, and what is tested against it too */
#define NEAR_WORLD_POINTS (EE_SCRATCHPAD_ADDRESS + 0x100) /* EE_WORD(COLLISION_WORLD_POINTS) */

/* the boxes of eight triangles */
typedef struct {
    s16 lowest_x[8];
    s16 highest_x[8];
    s16 lowest_z[8];
    s16 highest_z[8];
    s16 lowest_y[8];
    s16 highest_y[8];
} NearBlock;

struct CollisionNearMesh {
    ModelInstance *model;           /* NULL: a free entry */
    CollisionMesh *mesh;
    u32 matrix[16] __attribute__((aligned(16)));
    f32 middle[4];                  /* whole numbers; the boxes are from here */
    s16 lowest[4];                  /* the box around all of its triangles' */
    s16 highest[4];
    u32 since;                      /* the game frame it was first seen here in */
    u16 looked;                     /* near_build has been through it */
    u16 usable;                     /* its boxes are there */
    s32 block;                      /* its first in near_blocks (and 8 times this in near_points); -1: none yet */
    u16 first[COLLISION_LISTS + 1]; /* each strip list's triangles, and all */
    u16 count[COLLISION_LISTS + 1];
};

extern u32 frame_counter;
u32 Collision_IsBarrierFloor(u32, u32, int);

static CollisionNearMesh near_meshes[NEAR_MESHES];
static s32 near_mesh_count;
static NearBlock near_blocks[NEAR_BLOCKS] __attribute__((aligned(32)));
static u16 near_points[NEAR_BLOCKS * 8]; /* a triangle's first strip point, in 16 bytes from the mesh's strips; 0x8000: odd */
static s32 near_blocks_used;
static u32 near_budget_frame;
static s32 near_budget;

/* ---- The check (KF4_COLLISION_CHECK) ------------------------------------------------------------ */
enum { NEAR_CAPSULE, NEAR_DROP, NEAR_RAY, NEAR_POINT, NEAR_KINDS };

static int near_mode = -1; /* 0: every triangle; 1: the near ones */
static int near_check;
static struct {
    int kind;
    const f32 *from;
    const f32 *direction;
    f32 reach;
    f32 height;
} near_asked;
static unsigned long long near_seen[NEAR_KINDS], near_came[NEAR_KINDS], near_walks[2], near_tests, near_placed;

void Collision_CapsuleTriangle(f32 *, f32 *, f32 *, f32 *, f32, f32);
void Collision_DropOnTriangle(void *, void *, void *, void *);

static void near_say(void) {
    static const char *const names[NEAR_KINDS] = {"capsules", "drops", "rays", "points"};
    int i;

    fprintf(stderr, "[collision] meshes walked: %llu by their boxes, %llu triangle by triangle\n", near_walks[1],
            near_walks[0]);
    fprintf(stderr, "[collision] %llu triangles came to be tested, %llu points were placed\n", near_tests, near_placed);
    for (i = 0; near_mode && i < NEAR_KINDS; i++) {
        fprintf(stderr, "[collision] %s: %llu triangles, %llu near, %llu left out and tested here: none is hit\n", names[i],
                near_seen[i], near_came[i], near_seen[i] - near_came[i]);
    }
}

static void near_settings(void) {
    const char *word = getenv("KF4_COLLISION_NEAR");

    near_mode = word == NULL || atoi(word) != 0;
    word = getenv("KF4_COLLISION_CHECK");
    near_check = word != NULL ? atoi(word) : 0;
    if (near_check) {
        atexit(near_say);
    }
}

/* ---- The boxes ---------------------------------------------------------------------------------- */
void Collision_ForgetNear(void) {
    if (near_mesh_count == 0) {
        return; /* (a map's meshes come one after the other) */
    }
    memset(near_meshes, 0, sizeof(near_meshes));
    near_mesh_count = 0;
    near_blocks_used = 0;
}

static f32 larger(f32 a, f32 b) {
    return a > b ? a : b;
}

static f32 largest3(const f32 *v) {
    return larger(larger(__builtin_fabsf(v[0]), __builtin_fabsf(v[1])), __builtin_fabsf(v[2]));
}

static int same_place(const f32 *a, const f32 *b) {
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

/* How much larger than the triangle its box has to be (above); -1: no box holds, it is always tested. floor: things are
   dropped on it. */
static f32 near_room(f32 *a, f32 *b, f32 *c, int floor) {
    f32 edge_a[4], edge_b[4], edge_c[4], normal[4];
    f32 longest, level, steep, across;

    Collision_TriangleEdges(a, b, c, edge_a, edge_c, normal);
    edge_b[0] = a[0] - c[0];
    edge_b[1] = a[1] - c[1];
    edge_b[2] = a[2] - c[2];
    longest = larger(larger(largest3(edge_a), largest3(edge_b)), largest3(edge_c));
    longest *= longest;
    across = larger(__builtin_fabsf(normal[0]), __builtin_fabsf(normal[2]));
    level = __builtin_fabsf(normal[1]);
    steep = larger(across, level);
    if (steep == 0.0f) {
        /* no face, and so no face's hits, only its edges'; three corners in a line may have one by other sums */
        return same_place(a, b) || same_place(b, c) || same_place(c, a) ? 1.0f : -1.0f;
    }
    if (steep < 1e-9f || longest > steep * NEAR_SLIVER) {
        return -1.0f;
    }
    if (across != 0.0f && across < steep * 1e-12f) {
        return -1.0f; /* (the capsule's way across it, scaled to 1, could come out as anything) */
    }
    if (floor && level >= 0.000009f) {
        if (longest > level * NEAR_SLIVER) {
            return -1.0f;
        }
        steep = level; /* (never the larger) */
    }
    return 1.0f + longest / steep * 0.5f;
}

/* Works out a mesh's boxes: 1; 0: it cannot have any; -1: there is no room for them left. */
static int near_build(CollisionNearMesh *near) {
    static f32 world[COLLISION_NEAR_MOST][4] __attribute__((aligned(16)));
    CollisionMesh *mesh = near->mesh;
    CollisionMeshLists *lists = (CollisionMeshLists *)mesh;
    char *strips = EE_PTR(char *, mesh->strips);
    CollisionStrip *strip = (CollisionStrip *)strips;
    f32 lowest[3] = {NEAR_COORDINATE, NEAR_COORDINATE, NEAR_COORDINATE};
    f32 highest[3] = {-NEAR_COORDINATE, -NEAR_COORDINATE, -NEAR_COORDINATE};
    s32 left[COLLISION_LISTS] = {0};
    s32 triangles = 0;
    f32 acc[4];
    s32 i, j, k, list;

    if (mesh->point_count < 3 || mesh->point_count > COLLISION_NEAR_MOST || mesh->strip_count <= 0) {
        return 0;
    }
    Vu_FTransformRows(world[0], acc, (const f32 *)near->matrix, EE_PTR(const f32 *, mesh->points), (int)mesh->point_count);
    for (i = 0; i < (s32)mesh->point_count; i++) {
        for (k = 0; k < 3; k++) {
            if (!(__builtin_fabsf(world[i][k]) <= NEAR_COORDINATE)) {
                return 0;
            }
            lowest[k] = world[i][k] < lowest[k] ? world[i][k] : lowest[k];
            highest[k] = world[i][k] > highest[k] ? world[i][k] : highest[k];
        }
    }
    for (k = 0; k < 3; k++) {
        near->middle[k] = (f32)(s32)((lowest[k] + highest[k]) * 0.5f);
        if (highest[k] - lowest[k] > 2 * NEAR_REACH - 4) {
            return 0;
        }
        near->lowest[k] = 32767;
        near->highest[k] = -32768;
    }
    near->middle[3] = 0.0f;
    near->lowest[3] = -32768;
    near->highest[3] = 32767;
    memset(near->first, 0, sizeof(near->first));
    memset(near->count, 0, sizeof(near->count));

    for (i = 0; i < mesh->strip_count; i++) {
        CollisionStripPoint *point = strip->points;
        int floor = 0;

        if (strip->point_count < 3 || triangles + strip->point_count - 2 > COLLISION_NEAR_MOST ||
            (char *)&point[strip->point_count] - strips > 0x7FFF * 16) {
            return 0;
        }
        if (near->block * 8 + triangles + strip->point_count - 2 > NEAR_BLOCKS * 8) {
            return -1;
        }
        /* the lists it is in: a list is so many strips from its first */
        for (list = 0; list < COLLISION_LISTS; list++) {
            if (lists->strip_counts[list] != 0 && EE_PTR(CollisionStrip *, lists->strip_lists[list]) == strip) {
                near->first[list] = (u16)triangles;
                left[list] = lists->strip_counts[list];
            }
            if (left[list] > 0) {
                left[list]--;
                near->count[list] += strip->point_count - 2;
                floor |= list == COLLISION_LIST_FLOORS || list == COLLISION_LIST_HAZARDS || list == COLLISION_LIST_WATER ||
                         (list == COLLISION_LIST_BARRIERS &&
                          Collision_IsBarrierFloor(point->material_first, point->material_second, point->material_third) != 0);
            }
        }
        for (j = 0; j < strip->point_count - 2; j++, point++, triangles++) {
            NearBlock *block = &near_blocks[near->block + triangles / 8];
            s16 *box[6] = {block->lowest_x,  block->lowest_y,  block->lowest_z,
                           block->highest_x, block->highest_y, block->highest_z};
            f32 *corner[3];
            f32 room;

            for (k = 0; k < 3; k++) {
                u32 number = (u32)(point[k].position - NEAR_WORLD_POINTS) / 16;

                if (number >= mesh->point_count) {
                    return 0;
                }
                corner[k] = world[number];
            }
            room = near_room(corner[0], corner[1], corner[2], floor);
            for (k = 0; k < 3; k++) {
                s16 low = -32768, high = 32767;

                if (room >= 0.0f) {
                    f32 least = corner[0][k] < corner[1][k] ? corner[0][k] : corner[1][k];
                    f32 most = larger(corner[0][k], corner[1][k]);

                    least = corner[2][k] < least ? corner[2][k] : least;
                    most = larger(most, corner[2][k]);
                    /* (the cast drops the fraction, and the float's own rounding is far less: 2 outwards holds both) */
                    low = (s16)((s32)(least - room - near->middle[k]) - 2);
                    high = (s16)((s32)(most + room - near->middle[k]) + 2);
                }
                box[k][triangles % 8] = low;
                box[3 + k][triangles % 8] = high;
                near->lowest[k] = low < near->lowest[k] ? low : near->lowest[k];
                near->highest[k] = high > near->highest[k] ? high : near->highest[k];
            }
            near_points[near->block * 8 + triangles] = (u16)(((char *)point - strips) / 16 | (j & 1) << 15);
        }
        strip = (CollisionStrip *)&point[2];
    }
    for (list = 0; list < COLLISION_LISTS; list++) {
        if (left[list] != 0 || (lists->strip_counts[list] != 0 && near->count[list] == 0)) {
            return 0; /* a list that is not a run of the mesh's strips */
        }
    }
    near->count[COLLISION_LIST_ALL] = (u16)triangles;
    return 1;
}

static int same_matrix(const u32 *a, const u32 *b) {
#ifdef __ARM_NEON
    uint32x4_t differ = veorq_u32(vld1q_u32(a), vld1q_u32(b));
    uint32x2_t half;

    differ = vorrq_u32(differ, veorq_u32(vld1q_u32(a + 4), vld1q_u32(b + 4)));
    differ = vorrq_u32(differ, veorq_u32(vld1q_u32(a + 8), vld1q_u32(b + 8)));
    differ = vorrq_u32(differ, veorq_u32(vld1q_u32(a + 12), vld1q_u32(b + 12)));
    half = vorr_u32(vget_low_u32(differ), vget_high_u32(differ));
    return vget_lane_u32(vpmax_u32(half, half), 0) == 0;
#else
    return memcmp(a, b, 64) == 0;
#endif
}

/* The model's mesh with its boxes, or NULL: it moves, has only just stopped, or can have none. */
static const CollisionNearMesh *near_find(ModelInstance *model, const void *matrix) {
    CollisionMesh *mesh = (CollisionMesh *)model->strips;
    u32 home = ((u32)((size_t)model >> 4) * 2654435761u) >> 23; /* (9 bits: NEAR_MESHES) */
    u32 at = home;
    CollisionNearMesh *near = &near_meshes[at];
    int new_place, built;

    while (near->model != model) {
        if (near->model == NULL) {
            if (near_mesh_count >= NEAR_MESHES * 3 / 4) {
                Collision_ForgetNear();
                near = &near_meshes[home];
            }
            near_mesh_count++;
            near->model = model;
            near->mesh = NULL;
            break;
        }
        at = (at + 1) % NEAR_MESHES;
        near = &near_meshes[at];
    }
    if (near->mesh != mesh || !same_matrix(near->matrix, matrix)) {
        if (near->mesh != mesh) {
            near->mesh = mesh;
            near->block = -1;
        }
        memcpy(near->matrix, matrix, 64);
        near->since = frame_counter;
        near->looked = near->usable = 0;
        return NULL;
    }
    if (near->usable) {
        return near;
    }
    if (near->looked || near->since == frame_counter) {
        return NULL;
    }
    if (near_budget_frame != frame_counter) {
        near_budget_frame = frame_counter;
        near_budget = NEAR_BUDGET;
    }
    if (near_budget <= 0) {
        return NULL;
    }
    new_place = near->block < 0;
    if (new_place) {
        near->block = near_blocks_used;
    }
    built = near_build(near);
    near_budget -= COLLISION_NEAR_MOST / 8 + (built > 0 ? near->count[COLLISION_LIST_ALL] : 0);
    if (built < 0) {
        Collision_ForgetNear(); /* begun again, with what is still in use */
        return NULL;
    }
    near->looked = 1;
    near->usable = (u16)built;
    if (!built) {
        if (new_place) {
            near->block = -1;
        }
        return NULL;
    }
    if (new_place) {
        near_blocks_used += (near->count[COLLISION_LIST_ALL] + 7) / 8;
    }
    return near;
}

/* ---- The walk ----------------------------------------------------------------------------------- */
void Collision_WalkMesh(CollisionWalk *walk, ModelInstance *model, void *matrix) {
    CollisionMesh *mesh = (CollisionMesh *)model->strips;

    if (near_mode < 0) {
        near_settings();
    }
    walk->mesh = (CollisionMeshLists *)mesh;
    walk->near = near_mode ? near_find(model, matrix) : NULL;
    memcpy(ee_vu0.vf[1], matrix, 64);
    if (walk->near == NULL) {
        f32 acc[4];

        Vu_FTransformRows(&COLLISION_WORLD_POINTS->x, acc, ee_vu0.vf[1], EE_PTR(f32 *, mesh->points), (int)mesh->point_count);
    }
    if (near_check) {
        near_walks[walk->near != NULL]++;
        near_placed += walk->near != NULL ? 0 : mesh->point_count;
        if (near_check > 1 && walk->near != NULL) {
            memset(COLLISION_WORLD_POINTS, 0x7E, mesh->point_count * 16);
        }
    }
}

/* so many of the boxes' triangles, and until they are asked about, all of them near */
static void walk_range(CollisionWalk *walk, s32 first, s32 count) {
    walk->at = first;
    walk->end = first + count;
    walk->came = first - 1;
    walk->every = TRUE;
}

void Collision_WalkList(CollisionWalk *walk, s32 list) {
    if (list == COLLISION_LIST_ALL) {
        walk->strips_left = ((CollisionMesh *)walk->mesh)->strip_count;
        walk->strip = EE_PTR(CollisionStrip *, ((CollisionMesh *)walk->mesh)->strips);
    } else {
        walk->strips_left = walk->mesh->strip_counts[list];
        walk->strip = EE_PTR(CollisionStrip *, walk->mesh->strip_lists[list]);
    }
    walk->triangles_left = 0;
    walk->alone = FALSE;
    if (walk->near != NULL) {
        walk->strip_first = walk->near->first[list];
        walk_range(walk, walk->strip_first, walk->near->count[list]);
    }
}

/* the walk's next strip: its triangles to come, all of them near */
static void walk_strip(CollisionWalk *walk) {
    CollisionStrip *strip = walk->strip;

    walk->strips_left--;
    walk->triangles_left = strip->point_count - 2;
    walk->point = strip->points - 1; /* (the next triangle's is one on) */
    walk->odd = 1;
    walk->strip = (CollisionStrip *)&strip->points[strip->point_count];
}

CollisionStripPoint *Collision_WalkStrip(CollisionWalk *walk) {
    CollisionStripPoint *points;

    if (walk->strips_left == 0) {
        return NULL;
    }
    points = walk->strip->points;
    walk_strip(walk);
    walk->alone = TRUE;
    if (walk->near != NULL) {
        walk_range(walk, walk->strip_first, walk->triangles_left);
        walk->strip_first += walk->triangles_left;
    }
    return points;
}

/* One triangle by its boxes' number: its strip point, and its corners in the world. */
static void walk_place(CollisionWalk *walk, s32 triangle) {
    const CollisionNearMesh *near = walk->near;
    CollisionMesh *mesh = near->mesh;
    const char *local = EE_PTR(const char *, mesh->points);
    u32 place = near_points[near->block * 8 + triangle];
    f32 acc[4];
    int i;

    walk->point = (CollisionStripPoint *)(EE_PTR(char *, mesh->strips) + (place & 0x7FFF) * 16);
    walk->odd = (s32)(place >> 15);
    for (i = 0; i < 3; i++) {
        walk->corner[i] = walk->corners[i];
        Vu_FTransform(walk->corners[i], acc, (const f32 *)near->matrix,
                      (const f32 *)(local + (u32)(walk->point[i].position - NEAR_WORLD_POINTS)));
    }
}

/* KF4_COLLISION_CHECK=2: rubbish for what the tests of the triangles left out would have written (above), and for the
   stack their calls would have used */
static __attribute__((noinline)) void near_spoil(void) {
    volatile u32 stack[256];
    int i;

    for (i = 0; i < 256; i++) {
        stack[i] = 0x7E7E7E7E;
    }
    memset(&COLLISION_RESULT->distance, 0x7E, 4);
    memset(COLLISION_RESULT->normal, 0x7E, 16);
    memset(ee_vu0.vf[16], 0x7E, 32);
    memset(ee_vu0.vf[31], 0x7E, 16);
}

s32 Collision_WalkNext(CollisionWalk *walk) {
    if (walk->near == NULL) {
        int i;

        if (walk->triangles_left == 0) {
            if (walk->alone || walk->strips_left == 0) {
                return FALSE;
            }
            walk_strip(walk);
        }
        walk->triangles_left--;
        walk->point++;
        walk->odd ^= 1;
        for (i = 0; i < 3; i++) {
            walk->corner[i] = EE_PTR(f32 *, walk->point[i].position);
        }
        near_tests += near_check != 0;
        return TRUE;
    }
    while (walk->at < walk->end) {
        if (!walk->every) {
            /* four triangles at a time; the first of the word's bytes that is not 0 */
            s32 byte = walk->at - walk->near_from;
            u32 word = walk->near_bytes[byte / 4] >> byte % 4 * 8;

            if (word == 0) {
                walk->at += 4 - byte % 4;
                continue;
            }
            walk->at += __builtin_ctz(word) / 8;
            if (walk->at >= walk->end) {
                break;
            }
        }
        if (near_check > 1 && walk->at != walk->came + 1) {
            near_spoil();
        }
        walk->came = walk->at++;
        walk_place(walk, walk->came);
        if (near_check) {
            near_tests++;
            near_placed += 3;
        }
        return TRUE;
    }
    if (walk->came != walk->end - 1) {
        COLLISION_RESULT->hit = 0; /* what the last triangle's test begins with */
        if (near_check > 1) {
            near_spoil();
        }
    }
    walk->at = walk->end;
    walk->came = walk->end - 1;
    return FALSE;
}

/* KF4_COLLISION_CHECK: the triangles left out from `first` on, tested. */
static void near_verify(CollisionWalk *walk, s32 first) {
    CollisionResult result = *COLLISION_RESULT;
    s32 odd = walk->odd;
    CollisionStripPoint *point = walk->point;
    __typeof__(ee_vu0) registers = ee_vu0;
    f32 corners[3][4] __attribute__((aligned(16)));
    f32 *from = (f32 *)near_asked.from;
    s32 i;

    memcpy(corners, walk->corners, sizeof(corners));
    for (i = first; i < walk->end; i++) {
        s32 byte = i - walk->near_from;
        int near = walk->every || (walk->at != walk->end && (walk->near_bytes[byte / 4] >> byte % 4 * 8 & 0xFF) != 0);

        near_seen[near_asked.kind]++;
        near_came[near_asked.kind] += near;
        if (near) {
            continue;
        }
        walk_place(walk, i);
        switch (near_asked.kind) {
        case NEAR_CAPSULE:
            Collision_CapsuleTriangle(walk->corner[0], walk->corner[1], walk->corner[2], from, near_asked.reach, near_asked.height);
            break;
        case NEAR_DROP:
            Collision_DropOnTriangle(walk->corner[0], walk->corner[1], walk->corner[2], from);
            break;
        case NEAR_RAY:
            /* (either way round: Collision_CastRayAtMap turns every other one) */
            Collision_RayTriangle(walk->corner[0], walk->corner[2], walk->corner[1], from, (f32 *)near_asked.direction, near_asked.reach);
            if (COLLISION_RESULT->hit == 0) {
                Collision_RayTriangle(walk->corner[0], walk->corner[1], walk->corner[2], from, (f32 *)near_asked.direction, near_asked.reach);
            }
            break;
        case NEAR_POINT:
            Collision_PointTriangle(walk->corner[0], walk->corner[1], walk->corner[2], from, near_asked.reach);
            break;
        }
        if (COLLISION_RESULT->hit != 0) {
            PORT_FATAL("triangle %d of a collision mesh was left out and is hit (kind %d, from %f %f %f)", (int)i,
                       near_asked.kind, from[0], from[1], from[2]);
        }
    }
    memcpy(walk->corners, corners, sizeof(corners));
    walk->odd = odd;
    walk->point = point;
    ee_vu0 = registers;
    *COLLISION_RESULT = result;
}

/* Marks the triangles to come whose boxes the box lowest..highest (x, y, z) touches. any_height: its y do not count. */
static void walk_look(CollisionWalk *walk, const f32 *lowest, const f32 *highest, int any_height) {
    const CollisionNearMesh *near = walk->near;
    const NearBlock *block = &near_blocks[near->block + walk->at / 8];
    s32 blocks = (walk->end + 7) / 8 - walk->at / 8;
    u8 *bytes = (u8 *)walk->near_bytes;
    s32 i;

    walk->near_from = walk->at & ~7;
    walk->every = FALSE;
    if (walk->at >= walk->end) {
        return;
    }
    /* The box in whole units from the mesh's middle, 2 outwards: more than what the casts drop and the floats round. What
       is not within NEAR_REACH of the middle (nor a number at all) is not vouched for. */
#ifdef __ARM_NEON
    {
        float32x4_t middle = vld1q_f32(near->middle);
        float32x4_t least = vsubq_f32(vld1q_f32(lowest), middle);
        float32x4_t most = vsubq_f32(vld1q_f32(highest), middle);
        uint32x4_t numbers = vandq_u32(vceqq_f32(least, least), vceqq_f32(most, most));
        int16x4_t low = vqmovn_s32(vsubq_s32(vcvtq_s32_f32(least), vdupq_n_s32(2)));
        int16x4_t high = vqmovn_s32(vaddq_s32(vcvtq_s32_f32(most), vdupq_n_s32(2)));
        uint16x4_t beyond = vorr_u16(vorr_u16(vclt_s16(low, vdup_n_s16(-NEAR_REACH)), vcgt_s16(high, vdup_n_s16(NEAR_REACH))),
                                     vmvn_u16(vmovn_u32(numbers)));
        uint16x4_t apart;
        uint32x2_t both;
        int16x8_t low_x, low_y, low_z, high_x, high_y, high_z;

        if (any_height) {
            low = vset_lane_s16(-32768, low, 1);
            high = vset_lane_s16(32767, high, 1);
        }
        apart = vorr_u16(vcgt_s16(low, vld1_s16(near->highest)), vclt_s16(high, vld1_s16(near->lowest)));
        both = vreinterpret_u32_u16(vpmax_u16(beyond, apart)); /* (one look for the two questions) */
        if (vget_lane_u32(both, 0) != 0) {
            walk->every = TRUE;
            return;
        }
        if (vget_lane_u32(both, 1) != 0) {
            walk->at = walk->end;
            return;
        }
        low_x = vdupq_lane_s16(low, 0);
        low_y = vdupq_lane_s16(low, 1);
        low_z = vdupq_lane_s16(low, 2);
        high_x = vdupq_lane_s16(high, 0);
        high_y = vdupq_lane_s16(high, 1);
        high_z = vdupq_lane_s16(high, 2);
        for (i = 0; i < blocks; i++, block++, bytes += 8) {
            uint16x8_t touch;

            __builtin_prefetch(block + 2);
            touch = vandq_u16(vcleq_s16(vld1q_s16(block->lowest_x), high_x), vcgeq_s16(vld1q_s16(block->highest_x), low_x));
            touch = vandq_u16(touch, vcleq_s16(vld1q_s16(block->lowest_z), high_z));
            touch = vandq_u16(touch, vcgeq_s16(vld1q_s16(block->highest_z), low_z));
            if (!any_height) {
                touch = vandq_u16(touch, vcleq_s16(vld1q_s16(block->lowest_y), high_y));
                touch = vandq_u16(touch, vcgeq_s16(vld1q_s16(block->highest_y), low_y));
            }
            vst1_u8(bytes, vmovn_u16(touch));
        }
    }
#else
    {
        s32 low[3], high[3];
        int k;

        for (k = 0; k < 3; k++) {
            f32 least = lowest[k] - near->middle[k], most = highest[k] - near->middle[k];

            if (!(least > -(NEAR_REACH - 2) && most < NEAR_REACH - 2)) {
                walk->every = TRUE;
                return;
            }
            low[k] = (s32)least - 2;
            high[k] = (s32)most + 2;
        }
        if (any_height) {
            low[1] = -32768;
            high[1] = 32767;
        }
        for (i = 0; i < blocks; i++, block++) {
            for (k = 0; k < 8; k++) {
                *bytes++ = block->lowest_x[k] <= high[0] && block->highest_x[k] >= low[0] && block->lowest_z[k] <= high[2] &&
                           block->highest_z[k] >= low[2] && block->lowest_y[k] <= high[1] && block->highest_y[k] >= low[1];
            }
        }
    }
#endif
}

/* a walk's question, kept for the check */
static void walk_ask(CollisionWalk *walk, int kind, const f32 *lowest, const f32 *highest, const f32 *from,
                     const f32 *direction, f32 reach, f32 height) {
    s32 first = walk->at;

    walk_look(walk, lowest, highest, kind == NEAR_DROP);
    if (near_check) {
        near_asked.kind = kind;
        near_asked.from = from;
        near_asked.direction = direction;
        near_asked.reach = reach;
        near_asked.height = height;
        near_verify(walk, first);
    }
}

void Collision_WalkNearCapsule(CollisionWalk *walk, const f32 *centre, f32 radius, f32 height) {
    f32 lowest[4], highest[4];

    if (walk->near == NULL) {
        return;
    }
    if (!(radius >= 0.0f && height >= 0.0f)) {
        walk->every = TRUE;
        return;
    }
    lowest[0] = centre[0] - radius;
    lowest[1] = centre[1] - height;
    lowest[2] = centre[2] - radius;
    highest[0] = centre[0] + radius;
    highest[1] = centre[1];
    highest[2] = centre[2] + radius;
    lowest[3] = highest[3] = 0.0f;
    walk_ask(walk, NEAR_CAPSULE, lowest, highest, centre, NULL, radius, height);
}

void Collision_WalkNearDrop(CollisionWalk *walk, const f32 *point) {
    f32 at[4];

    if (walk->near == NULL) {
        return;
    }
    at[0] = point[0];
    at[1] = walk->near->middle[1]; /* (no height is too far) */
    at[2] = point[2];
    at[3] = 0.0f;
    walk_ask(walk, NEAR_DROP, at, at, point, NULL, 0.0f, 0.0f);
}

void Collision_WalkNearRay(CollisionWalk *walk, const f32 *origin, const f32 *direction, f32 reach) {
    f32 lowest[4], highest[4];
    int i;

    if (walk->near == NULL) {
        return;
    }
    if (!(reach >= 0.0f)) {
        walk->every = TRUE;
        return;
    }
    for (i = 0; i < 3; i++) {
        f32 end = origin[i] + direction[i] * reach;

        lowest[i] = origin[i] < end ? origin[i] : end;
        highest[i] = origin[i] < end ? end : origin[i];
    }
    lowest[3] = highest[3] = 0.0f;
    walk_ask(walk, NEAR_RAY, lowest, highest, origin, direction, reach, 0.0f);
}

void Collision_WalkNearPoint(CollisionWalk *walk, const f32 *point, f32 reach) {
    f32 lowest[4], highest[4];
    f32 room = reach * 3.0f + 1.0f;
    int i;

    if (walk->near == NULL) {
        return;
    }
    if (!(reach >= 0.0f)) {
        walk->every = TRUE;
        return;
    }
    for (i = 0; i < 3; i++) {
        lowest[i] = point[i] - room;
        highest[i] = point[i] + room;
    }
    lowest[3] = highest[3] = 0.0f;
    walk_ask(walk, NEAR_POINT, lowest, highest, point, NULL, reach, 0.0f);
}
