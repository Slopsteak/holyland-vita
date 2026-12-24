/* nd_products.h: PC-only. Native draw's matrices: a model's by each of its parts', for the adapter files of
   game/native_draw/ (native_draw.c defines it). */
#ifndef ND_PRODUCTS_H
#define ND_PRODUCTS_H

#include "model/model.h"

/* the products an adapter asks for at a time */
#define ND_PRODUCTS 32

/* out[i] = Matrix_Multiply(m, parts[i]'s matrix) for count parts, together (port/model_maths.h). out may not be the
   parts'. */
void NativeDraw_PartProducts(f32 (*out)[16], void *m, ModelPart *parts, int count);

/* Model_DrawSkinned's scratchpad has room for this many parts' first matrices before their second (MODEL_TURN_PART_TURNS):
   those of a model of more are written over each other, in the order of its loop */
#define ND_TURN_PARTS 65

/* The same for a loop over a model's parts: the product of part i, worked out with those of the parts after it when i
   comes to the first of them. products: ND_PRODUCTS matrices of the caller's */
static inline const f32 *NativeDraw_PartProduct(f32 (*products)[16], ModelInstance *model, int i) {
    if (i % ND_PRODUCTS == 0) {
        int left = model->part_count - i;

        NativeDraw_PartProducts(products, model->model_matrix, model->parts + i, left < ND_PRODUCTS ? left : ND_PRODUCTS);
    }
    return products[i % ND_PRODUCTS];
}

#endif
