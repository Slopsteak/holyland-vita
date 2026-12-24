/* collision_near.h: a collision mesh's triangles one after the other, without those too far off to be hit
   (game/collision_near.c, which says how that is known).

   The game tests every triangle of a mesh's strip list against each creature, ray or point that comes near the mesh.
   Its loops ask here for the next triangle instead:

       CollisionWalk walk;

       Collision_WalkMesh(&walk, model, model->collision_matrix);       (in place of Collision_TransformMeshPoints)
       Collision_WalkList(&walk, COLLISION_LIST_WALLS);
       Collision_WalkNearCapsule(&walk, centre, radius, height);        (what the triangles will be tested against)
       while (Collision_WalkNext(&walk)) {
           Collision_CapsuleTriangle(walk.corner[0], walk.corner[1], walk.corner[2], centre, radius, height);
           ...                                                          (walk.point: its strip point, the material)
       }

   Every triangle that the named test could hit comes, in the strips' order, and with it some that it misses. When
   centre moves within the loop, Collision_WalkNearCapsule is called again: it holds for the triangles still to come.

   After the loop COLLISION_RESULT->hit is what the test of the last triangle would have left. Its normal, its distance
   and the points at COLLISION_WORLD_POINTS are not, where the triangles left out would have written them: nothing reads
   them after a miss (game/collision_near.c). */
#ifndef PORT_COLLISION_NEAR_H
#define PORT_COLLISION_NEAR_H

#include "collision/collision.h"

/* CollisionMeshLists.strip_lists by name */
enum {
    COLLISION_LIST_WALLS,
    COLLISION_LIST_FLOORS,
    COLLISION_LIST_SECOND_WALLS,
    COLLISION_LIST_BARRIERS,
    COLLISION_LIST_HAZARDS,
    COLLISION_LIST_WATER,
    COLLISION_LISTS = 7,
    COLLISION_LIST_ALL = COLLISION_LISTS /* every strip of the mesh (CollisionMesh.strips) */
};

/* the most triangles of a mesh whose boxes are kept (the game's largest has 660) */
#define COLLISION_NEAR_MOST 1024

typedef struct CollisionNearMesh CollisionNearMesh;

typedef struct {
    CollisionStripPoint *point; /* the triangle's first strip point */
    f32 *corner[3];             /* its corners in the world */
    s32 odd;                    /* 1 for a strip's second triangle, its fourth ... */

    /* (game/collision_near.c's own) */
    const CollisionNearMesh *near; /* the mesh's boxes, or NULL: every triangle comes */
    CollisionMeshLists *mesh;
    CollisionStrip *strip;      /* the next strip of the list */
    s32 strips_left;
    s32 triangles_left;         /* of the strip at hand (without boxes) */
    s32 alone;                  /* Collision_WalkStrip: the strip at hand is all */
    s32 strip_first;            /* boxes: the next strip's first triangle */
    s32 at;                     /* boxes: the next triangle to look at, the one after the last, and the last that came */
    s32 end;
    s32 came;
    s32 every;                  /* boxes: all of the triangles to come are to be tested */
    s32 near_from;              /* boxes: the triangle of near_bytes' first byte */
    f32 corners[3][4] __attribute__((aligned(16)));
    u32 near_bytes[COLLISION_NEAR_MOST / 4 + 4]; /* boxes: a byte for each triangle, 0: not near */
} CollisionWalk;

/* Starts on a model's collision mesh, placed in the world by `matrix` (its collision_matrix, or its model_matrix). Leaves
   the matrix in VU0's vf1 to vf4, as Collision_TransformMeshPoints does. */
void Collision_WalkMesh(CollisionWalk *walk, ModelInstance *model, void *matrix);

/* Turns to one of the mesh's strip lists. Until a Collision_WalkNear... call, every triangle of it comes. */
void Collision_WalkList(CollisionWalk *walk, s32 list);

/* Turns to the next strip of the list, and to it alone; returns its first point, NULL after the last. */
CollisionStripPoint *Collision_WalkStrip(CollisionWalk *walk);

/* From here on only the triangles that ... could hit: */
void Collision_WalkNearCapsule(CollisionWalk *walk, const f32 *centre, f32 radius, f32 height); /* Collision_CapsuleTriangle */
void Collision_WalkNearDrop(CollisionWalk *walk, const f32 *point);       /* Collision_DropOnTriangle, ...Within (the lists of floors) */
void Collision_WalkNearRay(CollisionWalk *walk, const f32 *origin, const f32 *direction, f32 reach); /* Collision_RayTriangle */
void Collision_WalkNearPoint(CollisionWalk *walk, const f32 *point, f32 reach); /* Collision_PointTriangle */

/* The next triangle into walk->point and walk->corner; FALSE when there is none left. */
s32 Collision_WalkNext(CollisionWalk *walk);

/* A map's meshes were loaded: nothing kept holds any more. */
void Collision_ForgetNear(void);

#endif
