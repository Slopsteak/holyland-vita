/* The triangles that game/collision_near.c leaves out against the game's own tests of all of them, bit for bit: made
   meshes of all shapes (floors, walls, slivers, corners on one spot or in a line), and capsules, drops, rays and points
   aimed at their triangles' edges, where a test's rounding could make a hit of a miss. Each is walked both ways, a capsule
   pushed out of what it hits as the game does; the triangles that are hit, what each hit leaves, and the last test's
   answer have to be the same. */
#include "../game/collision_near.c"

#include <math.h>
#include <stdarg.h>

#include "port/platform.h"

static unsigned char ram[0x40000] __attribute__((aligned(16)));
unsigned char *ee_ram = ram;
unsigned char ee_scratchpad[0x4000] __attribute__((aligned(64)));
EeVu0 ee_vu0;
u32 frame_counter;
/* (the game's constants the tests compare with: src/game/data) */
const f32 D_00446980[1] = {-0.0f}, D_00446984[1] = {-0.0f}, D_00446FB8[1] = {-0.0f}, D_00446FBC[1] = {-0.0f},
          D_00446FC0[1] = {-0.0f}, D_00446FC4[1] = {-0.0f}, D_00446FC8[1] = {-0.0f}, D_00446FCC[1] = {-0.0f};

void Collision_CylinderEdge(void *, void *, f32, void *, f32, f32);
char *Collision_RelocateMesh(char *data, ModelInstance *model, int use_scratchpad);

void port_fatal(const char *file, int line, const char *fmt, ...) {
    va_list args;

    printf("%s:%d: ", file, line);
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    printf("\n");
    exit(1);
}

void *ee_static_ptr_of(EEWord word) {
    return ee_scratchpad + (word - EE_SCRATCHPAD_ADDRESS);
}

EEWord ee_word_of(const void *ptr, const char *file, int line) {
    const unsigned char *p = ptr;

    if (p >= ee_scratchpad && p < ee_scratchpad + sizeof(ee_scratchpad)) {
        return EE_SCRATCHPAD_ADDRESS + (EEWord)(p - ee_scratchpad);
    }
    if (p < ram || p >= ram + sizeof(ram)) {
        port_fatal(file, line, "a pointer without an EE address");
    }
    return (EEWord)(p - ram);
}

static u32 next(void) {
    static u64 x = 88172645463325252ull;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return (u32)(x >> 16);
}

/* -size to size */
static f32 spread(f32 size) {
    return (f32)((s32)next() * (1.0 / 2147483648.0)) * size;
}

/* 0.001 to 1000, as many of each size */
static f32 any_size(void) {
    return (f32)pow(10.0, (s32)(next() % 6001) * 0.001 - 3.0);
}

static ModelInstance model;

/* A mesh as a map file has it: strips of 1 to 12 triangles in the seven lists, one list after the other. */
static void make_mesh(int number) {
    static const f32 sizes[4] = {100.0f, 600.0f, 4000.0f, 14000.0f};
    CollisionMeshLists *lists = (CollisionMeshLists *)(ram + 0x100);
    CollisionMesh *mesh = (CollisionMesh *)lists;
    CollisionStrip *strip = (CollisionStrip *)(ram + 0x150);
    f32 size = sizes[number % 4];
    f32 points[1000][4];
    s32 count = 0, strips = 0, list, i, j;

    memset(ram, 0, sizeof(ram));
    for (list = 0; list < COLLISION_LISTS; list++) {
        s32 in_list = (s32)(next() % 6);

        lists->strip_lists[list] = (EEWord)((char *)strip - (char *)mesh);
        lists->strip_counts[list] = (u16)in_list;
        for (i = 0; i < in_list; i++, strips++) {
            u32 shape = next() % 8;
            f32 step = size / (f32)(1 + next() % 40);
            f32 at[3] = {spread(size), spread(size * 0.5f), spread(size)};
            f32 along[3] = {spread(step), shape < 3 ? 0.0f : spread(step), spread(step)};
            f32 across[3] = {spread(step), spread(step), spread(step)};
            s32 length = 3 + (s32)(next() % 12);

            if (shape == 1) { /* a level floor */
                across[1] = 0.0f;
            } else if (shape == 2) { /* an upright wall */
                across[0] = across[2] = 0.0f;
            } else if (shape == 3 || shape == 4) { /* slivers */
                f32 thin = any_size() / 1000.0f;

                for (j = 0; j < 3; j++) {
                    across[j] = along[j] * 0.5f + across[j] * thin;
                }
            }
            strip->point_count = (u16)length;
            for (j = 0; j < length; j++) {
                CollisionStripPoint *point = &strip->points[j];
                s32 k;

                for (k = 0; k < 3; k++) {
                    points[count][k] = at[k] + along[k] * (f32)(j / 2) + (j & 1 ? across[k] : 0.0f) +
                                       (shape >= 6 ? spread(step * 0.3f) : 0.0f);
                }
                if (shape == 5 && j > 0 && next() % 4 == 0) { /* corners on one spot */
                    memcpy(points[count], points[count - 1], 12);
                }
                points[count][3] = 1.0f;
                point->position = (EEWord)count++;
                point->material_first = next() % 2 ? 0xFF : (s32)(next() % 8);
                point->material_second = next() % 2 ? 0xFF : (s32)(next() % 8);
                point->material_third = next() % 2 ? 0xFF : (s32)(next() % 8);
            }
            strip = (CollisionStrip *)&strip->points[length];
        }
    }
    if (strips == 0) { /* (one at least, in no list) */
        strip->point_count = 3;
        for (j = 0; j < 3; j++) {
            points[count][0] = spread(size);
            points[count][1] = spread(size);
            points[count][2] = spread(size);
            points[count][3] = 1.0f;
            strip->points[j].position = (EEWord)count++;
        }
        strip = (CollisionStrip *)&strip->points[3];
        strips = 1;
    }
    mesh->strip_count = strips;
    mesh->point_count = (u32)count;
    memcpy(strip, points, (size_t)count * 16);
    Collision_RelocateMesh((char *)mesh, &model, TRUE);
}

/* a turn about y, a scale and a place, as a map's record has them */
static void place_mesh(int number) {
    f32 *m = (f32 *)model.collision_matrix;
    f32 turn = number % 3 == 0 ? (f32)(next() % 4) * 1.5707964f : spread(3.1415927f);
    f32 scale = number % 5 == 0 ? 0.5f + (f32)(next() % 100) * 0.01f : 1.0f;

    memset(m, 0, 64);
    m[0] = (f32)cos(turn) * scale;
    m[2] = -(f32)sin(turn) * scale;
    m[5] = scale;
    m[8] = (f32)sin(turn) * scale;
    m[10] = (f32)cos(turn) * scale;
    m[12] = spread(20000.0f);
    m[13] = spread(3000.0f);
    m[14] = spread(20000.0f);
    m[15] = 1.0f;
}

/* ---- One walk --------------------------------------------------------------------------------- */
typedef struct {
    int kind;
    s32 list;
    f32 from[4];
    f32 direction[4];
    f32 reach;
    f32 height;
} Question;

typedef struct {
    s32 count;
    s32 last;           /* COLLISION_RESULT->hit after it */
    s32 looked;         /* triangles tested */
    f32 at[4];          /* where the capsule ends */
    struct {
        u32 point;
        CollisionResult result;
    } hits[1200];
} Answer;

static void ask(CollisionWalk *walk, Question *q, f32 *at) {
    switch (q->kind) {
    case NEAR_CAPSULE:
        Collision_WalkNearCapsule(walk, at, q->reach, q->height);
        break;
    case NEAR_DROP:
        Collision_WalkNearDrop(walk, at);
        break;
    case NEAR_RAY:
        Collision_WalkNearRay(walk, at, q->direction, q->reach);
        break;
    default:
        Collision_WalkNearPoint(walk, at, q->reach);
        break;
    }
}

static void answer(Question *q, Answer *a, int boxes) {
    CollisionWalk walk;

    near_mode = boxes;
    memset(COLLISION_RESULT, 0, sizeof(CollisionResult));
    a->count = a->looked = 0;
    memcpy(a->at, q->from, 16);
    Collision_WalkMesh(&walk, &model, model.collision_matrix);
    if ((walk.near != NULL) != boxes) {
        printf("the mesh has %s boxes\n", boxes ? "no" : "");
        exit(1);
    }
    Collision_WalkList(&walk, q->list);
    ask(&walk, q, a->at);
    while (Collision_WalkNext(&walk)) {
        a->looked++;
        switch (q->kind) {
        case NEAR_CAPSULE:
            Collision_CapsuleTriangle(walk.corner[0], walk.corner[1], walk.corner[2], a->at, q->reach, q->height);
            break;
        case NEAR_DROP:
            Collision_DropOnTriangle(walk.corner[0], walk.corner[1], walk.corner[2], a->at);
            break;
        case NEAR_RAY:
            Collision_RayTriangle(walk.corner[0], walk.corner[walk.odd ? 2 : 1], walk.corner[walk.odd ? 1 : 2], a->at,
                                  q->direction, q->reach);
            break;
        default:
            Collision_PointTriangle(walk.corner[0], walk.corner[1], walk.corner[2], a->at, q->reach);
            break;
        }
        if (COLLISION_RESULT->hit != 0) {
            CollisionResult *result = &a->hits[a->count].result;

            a->hits[a->count++].point = EE_WORD(walk.point);
            *result = *COLLISION_RESULT;
            result->point[3] = 0.0f; /* (whatever was on the test's stack) */
            if (q->kind == NEAR_CAPSULE) {
                result->distance = 0.0f; /* (an edge's hit leaves the one before) */
            }
            if (q->kind == NEAR_CAPSULE) { /* pushed out, as EntityCollision_MoveOnMesh pushes */
                f32 x = a->at[0] - COLLISION_RESULT->point[0], z = a->at[2] - COLLISION_RESULT->point[2];
                f32 length = sqrtf(x * x + z * z);

                if (length > 0.0f) {
                    a->at[0] = COLLISION_RESULT->point[0] + x / length * q->reach;
                    a->at[2] = COLLISION_RESULT->point[2] + z / length * q->reach;
                }
                ask(&walk, q, a->at);
            }
        }
    }
    a->last = COLLISION_RESULT->hit;
}

/* Something to test, aimed at a triangle: at a corner, along an edge or past its end, or within; and a little off. */
static void make_question(Question *q) {
    const CollisionNearMesh *near = near_find(&model, model.collision_matrix);
    CollisionWalk walk;
    f32 aim[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    f32 off = any_size() * (next() % 4 == 0 ? 0.0f : 0.1f);
    f32 a = spread(1.5f), b = next() % 2 ? 0.0f : spread(1.5f);
    s32 k;

    memset(q, 0, sizeof(*q));
    q->kind = (int)(next() % NEAR_KINDS);
    q->list = (s32)(next() % (COLLISION_LISTS + 1));
    if (q->kind == NEAR_DROP) {
        q->list = next() % 2 ? COLLISION_LIST_FLOORS : next() % 2 ? COLLISION_LIST_HAZARDS : COLLISION_LIST_WATER;
    }
    walk.near = near;
    walk_place(&walk, (s32)(next() % near->count[COLLISION_LIST_ALL]));
    if (near->count[q->list] != 0 && next() % 8 != 0) {
        walk_place(&walk, near->first[q->list] + (s32)(next() % near->count[q->list]));
    }
    for (k = 0; k < 3; k++) {
        aim[k] = walk.corner[1][k] + (walk.corner[0][k] - walk.corner[1][k]) * a + (walk.corner[2][k] - walk.corner[1][k]) * b +
                 spread(off);
    }
    memcpy(q->from, aim, 16);
    switch (q->kind) {
    case NEAR_CAPSULE:
        q->reach = 20.0f + (f32)(next() % 400);
        q->height = (f32)(next() % 800);
        q->from[0] += spread(q->reach * 1.2f);
        q->from[1] += spread(q->height * 1.2f);
        q->from[2] += spread(q->reach * 1.2f);
        break;
    case NEAR_DROP:
        q->from[1] += spread(2000.0f);
        break;
    case NEAR_RAY: {
        f32 way[3] = {spread(1.0f), next() % 3 ? spread(1.0f) : 0.0f, spread(1.0f)};
        f32 length = sqrtf(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]) + 1e-6f;
        f32 before = (f32)(next() % 5000);

        q->reach = before * (1.0f + spread(0.5f));
        for (k = 0; k < 3; k++) {
            q->direction[k] = way[k] / length;
            q->from[k] = aim[k] - q->direction[k] * before;
        }
        if (next() % 4 == 0) { /* the whole way as the direction, as Collision_CastRayAtMap's callers have it */
            for (k = 0; k < 3; k++) {
                q->direction[k] *= q->reach;
            }
            q->reach = 1.0f;
        }
        break;
    }
    default:
        q->reach = (f32)(next() % 400) + 1.0f;
        for (k = 0; k < 3; k++) {
            q->from[k] += spread(q->reach);
        }
        break;
    }
}

/* An upright cylinder against a wall's edge that has no length seen from above, as a gate's that has swung up on its side
   (map 105): the PS2's 0 / 0 is past the edge's end, a miss. And a cylinder on the edge itself: out by its front. */
static void test_edges(void) {
    f32 a[4] = {5514.48535f, -152.5f, -11007.4805f, 1.0f}, b[4] = {5514.48535f, -170.0f, -11007.4805f, 1.0f};
    f32 c[4] = {5683.12256f, -152.5f, -11007.4805f, 1.0f}, at[4] = {5805.03223f, 75.0f, -11250.0f, 1.0f};
    f32 on[4] = {5600.0f, 0.0f, -11007.4805f, 1.0f};

    Collision_CylinderEdge(a, b, 100.0f, at, 230.0f, 100.0f);
    if (COLLISION_RESULT->hit != 0) {
        PORT_FATAL("an edge without length is hit");
    }
    Collision_CylinderEdge(a, c, 100.0f, on, 230.0f, 100.0f);
    if (COLLISION_RESULT->hit == 0 || COLLISION_RESULT->normal[0] != 0.0f || COLLISION_RESULT->normal[2] != 1.0f) {
        PORT_FATAL("on an edge: hit %d, out by %f %f", (int)COLLISION_RESULT->hit, COLLISION_RESULT->normal[0], COLLISION_RESULT->normal[2]);
    }
}

int main(int argc, char **argv) {
    static Answer all, near;
    static const char *const names[NEAR_KINDS] = {"capsules", "drops", "rays", "points"};
    unsigned long long asked[NEAR_KINDS] = {0}, tested[NEAR_KINDS] = {0}, kept[NEAR_KINDS] = {0}, hits[NEAR_KINDS] = {0};
    int meshes = argc > 1 ? atoi(argv[1]) : 400;
    int with_boxes = 0, bad = 0, i, j;

    port_host_float_end(PORT_MXCSR_EE); /* (the game's) */
    near_mode = 1;
    test_edges();
    for (i = 0; i < meshes; i++) {
        make_mesh(i);
        place_mesh(i);
        frame_counter++;
        near_find(&model, model.collision_matrix); /* seen, and then its boxes worked out */
        frame_counter++;
        if (near_find(&model, model.collision_matrix) == NULL) {
            continue; /* (too large) */
        }
        with_boxes++;
        for (j = 0; j < 500; j++) {
            Question q;
            s32 k;

            make_question(&q);
            answer(&q, &all, 0);
            answer(&q, &near, 1);
            asked[q.kind]++;
            tested[q.kind] += (unsigned long long)all.looked;
            kept[q.kind] += (unsigned long long)near.looked;
            hits[q.kind] += (unsigned long long)all.count;
            k = all.count == near.count && all.last == near.last && memcmp(all.at, near.at, 16) == 0;
            if (!k || memcmp(all.hits, near.hits, (size_t)all.count * sizeof(all.hits[0])) != 0) {
                if (bad++ < 10) {
                    printf("mesh %d, question %d (%s, list %d): %d hits of all, %d of the near ones; the last %d and %d\n", i, j,
                           names[q.kind], (int)q.list, (int)all.count, (int)near.count, (int)all.last, (int)near.last);
                }
            }
        }
    }
    for (i = 0; i < NEAR_KINDS; i++) {
        printf("%s: %llu, %llu triangles, %llu of them near, %llu hits\n", names[i], asked[i], tested[i], kept[i], hits[i]);
        if (hits[i] == 0) {
            printf("no hits: nothing was tried\n");
            bad++;
        }
    }
    printf("%d meshes of %d with boxes; %d differ\n", with_boxes, meshes, bad);
    return bad != 0 || with_boxes < meshes / 2;
}
