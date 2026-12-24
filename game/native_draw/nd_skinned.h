/* nd_skinned.h: PC-only. Native draw's skinned adapter (docs/port/NATIVE_DRAW_TASKS.md, P2-3), shared
   by the adapter files of game/native_draw/ that draw a model through Model_DrawSkinned (program 0x280):
   nd_entities.c defines it (the entities); nd_objects.c calls it for the gold and the map objects whose
   definition bit8 is 1 (the jointed ones, set up by Model_SetUpSkinned). */
#ifndef ND_SKINNED_H
#define ND_SKINNED_H

#include "model/model.h"

/* Model_DrawSkinned(model), natively: the same matrices (into the same scratchpad), the same parts left
   out, a draw per part on program 0x280. kind (RD_KIND_*) and owner (its EE word) make the draws'
   identity, id[1] the part. 1 if drawn; 0 if a part it would send has a block the core cannot draw (or
   the model has no parts), and nothing was queued: the caller draws it the PS2 way. It does not count a
   decline (rd_stats.declined): the caller does. */
int NativeDraw_Skinned(ModelInstance *model, int kind, const void *owner);

/* 1 when no part of the model can be in the view of the camera now in world_screen_matrix, of the world (mode 0:
   Entity_DrawAll(0)) or the mirror image (1: Entity_DrawAll(1), the water's reflection), by the boxes the renderer
   made of its parts (rd_skin_box_get) and the window it drew that camera's draws into (rd_view_window_get); of the
   world's, out of the frame before's camera's view too while there are pictures between (they see between the two).
   The caller then sends nothing for it. 0 when any of that is not known yet, or with KF4_SKIN_SKIP=0 (1: the mirror
   image's alone; 2: not the shadows, nd_shadows.c; 3, the default: all). */
int NativeDraw_SkinnedOutOfView(ModelInstance *model, int mode);

/* That test's parts, for the shadows too (nd_shadows.c). A view: the window's four edges and the eye's plane, in the space
   of a model */
typedef struct {
    f32 n[5][4];
    int last; /* the edge the last box was outside of */
#ifdef KF4_MATRIX_CHECK
    const f32 *ws;
    const void *model_matrix;
    float window[4];
#endif
} NdView;

/* The views a model of this matrix is to be out of, of the camera now in world_screen_matrix (mode as above): how many, 0
   when one is not known yet or KF4_SKIN_SKIP is below least */
int NativeDraw_Views(NdView views[2], const void *model_matrix, int mode, int least);

/* 1 when a box (middle and half size, of points whose w is w) in a part's space is wholly out of each of the views */
int NativeDraw_BoxUnseen(NdView *views, int count, const void *part_matrix, const float box[6], float w);

#endif
