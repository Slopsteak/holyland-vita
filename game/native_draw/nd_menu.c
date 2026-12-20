/* nd_menu.c: PC-only. The models the menus draw (ui/menu_draw.c's PoolPart_Draw, PoolPart_DrawTinted and PoolSlot_Draw)
   given to the renderer whole (port/include/port/menu_model.h).

   A part's mesh is made when it is first drawn, and kept by what is in it: the game loads a model again each time it is
   chosen, into whichever block is free. A loaded file is relocated once (PoolPartFile_Relocate), which is when what a
   part's address holds is looked at again. */
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "core/game.h"
#include "port/menu_model.h"

#define ND_MENU_MESHES 64
#define ND_MENU_PLACES 64
#define ND_MENU_QUEUED 64 /* (a packet is sent when the one before it was taken: two are ever in use) */

typedef struct {
    PortMenuMesh mesh;
    u64 content;
    u32 used; /* 0: free */
    void *memory;
} NdMenuMesh;

typedef struct {
    const PoolPart *part;
    u32 generation;
    int parent_points, parent_normals;
    u64 content;
} NdMenuPlace;

static NdMenuMesh meshes[ND_MENU_MESHES];
static NdMenuPlace places[ND_MENU_PLACES];
static PortMenuModel queued[ND_MENU_QUEUED];
static u32 queue_at, generation = 1, uses, next_id;

void NativeDraw_MenuPartsLoaded(void) {
    generation++;
}

static u64 add_bytes(u64 h, const void *data, size_t size) {
    const u8 *p = data;
    u32 w;

    for (; size >= 4; size -= 4, p += 4) {
        memcpy(&w, p, 4);
        h = (h ^ w) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    return h;
}

/* What a part's drawing depends on but its matrices and first TEX0, as one number; 0: a part the renderer is not given.
   Each strip's own TEX0 gets the CLD the game's drawers write in it */
static u64 content_of(PoolPart *part, int parent_points, int parent_normals, u32 *vertices, u32 *indices) {
    PoolPartMaterial *strip = EE_PTR(PoolPartMaterial *, part->material);
    f32(*points)[4] = EE_PTR(f32(*)[4], part->points);
    u64 h = 0x6D656E75;
    u32 i, k;

    *vertices = *indices = 0;
    if (part->strip_count == 0 || part->material == 0 || part->points == 0) {
        return 0;
    }
    h = add_bytes(h, &parent_points, 4);
    h = add_bytes(h, &parent_normals, 4);
    for (i = 0; i < part->point_count; i++) {
        if (points[i][3] != 1.0f) {
            return 0;
        }
    }
    h = add_bytes(h, points, part->point_count * 16u);
    if (part->normal_count != 0) {
        h = add_bytes(h, EE_PTR(void *, part->normals), part->normal_count * 16u);
    }
    for (i = 0; i < part->strip_count; i++) {
        const u32 n = strip->point_count;

        if ((strip->prim & 7) != 4 || (strip->prim & 0x120)) {
            return 0; /* (a strip of triangles with no fog and ST's coordinates, or the packets) */
        }
        for (k = 0; k < n; k++) {
            const PoolPartPoint *p = &strip->points[k];

            if (p->point >= part->point_count || (strip->second_tex0 != 0 && p->normal >= part->normal_count)) {
                return 0;
            }
            if (!(strip->prim & 8) && memcmp(p->color, strip->points[0].color, 16) != 0) {
                return 0; /* (flat, in more than one colour) */
            }
        }
        h = add_bytes(h, strip, 8);
        h = add_bytes(h, &strip->second_tex0, 8);
        h = add_bytes(h, strip->points, n * sizeof(PoolPartPoint));
        ((PoolPartMaterialBits *)strip)->cld = 4;
        *vertices += n;
        *indices += n > 2 ? (n - 2) * 3 : 0;
        strip = (PoolPartMaterial *)&strip->points[n];
    }
    if (*vertices > 60000 || *indices == 0) {
        return 0;
    }
    return h != 0 ? h : 1;
}

static u8 colour_byte(f32 value) {
    return value <= 0.0f ? 0 : value >= 255.0f ? 255 : (u8)value;
}

static NdMenuMesh *make_mesh(PoolPart *part, u64 content, int parent_points, int parent_normals, u32 vertex_count, u32 index_count) {
    NdMenuMesh *m = &meshes[0];
    PoolPartMaterial *strip = EE_PTR(PoolPartMaterial *, part->material);
    f32(*points)[4] = EE_PTR(f32(*)[4], part->points);
    f32(*normals)[4] = EE_PTR(f32(*)[4], part->normals);
    PortMenuVertex *vertices;
    PortMenuStrip *strips;
    u16 *indices;
    u32 i, k, v = 0, x = 0;

    for (i = 1; i < ND_MENU_MESHES && m->used != 0; i++) {
        if (meshes[i].used < m->used) {
            m = &meshes[i];
        }
    }
    free(m->memory);
    memset(m, 0, sizeof(*m));
    m->memory = malloc(part->strip_count * sizeof(*strips) + vertex_count * sizeof(*vertices) + index_count * sizeof(*indices));
    if (m->memory == NULL) {
        return NULL;
    }
    strips = m->memory;
    vertices = (PortMenuVertex *)(strips + part->strip_count);
    indices = (u16 *)(vertices + vertex_count);
    for (i = 0; i < part->strip_count; i++) {
        const u32 n = strip->point_count;

        strips[i].second_tex0 = strip->second_tex0;
        strips[i].prim = strip->prim & 0x7FF;
        strips[i].alpha = strip->alpha_2;
        strips[i].first_index = x;
        for (k = 0; k < n; k++) {
            const PoolPartPoint *p = &strip->points[k];
            PortMenuVertex *to = &vertices[v + k];
            int c;

            memcpy(to->point, points[p->point], 12);
            to->point_row = p->point < parent_points ? 4.0f : 0.0f;
            memset(to->normal, 0, 12);
            if (p->normal < part->normal_count) {
                memcpy(to->normal, normals[p->normal], 12);
            }
            to->normal_row = p->normal < parent_normals ? 2.0f : 0.0f;
            to->st[0] = p->tex_s;
            to->st[1] = p->tex_t;
            for (c = 0; c < 4; c++) {
                to->color[c] = colour_byte(p->color[c]);
            }
            if (k >= 2) {
                indices[x++] = (u16)(v + k - 2);
                indices[x++] = (u16)(v + k - 1);
                indices[x++] = (u16)(v + k);
            }
        }
        strips[i].index_count = x - strips[i].first_index;
        v += n;
        strip = (PoolPartMaterial *)&strip->points[n];
    }
    m->content = content;
    m->mesh.id = ++next_id;
    m->mesh.vertex_count = vertex_count;
    m->mesh.index_count = index_count;
    m->mesh.strip_count = part->strip_count;
    m->mesh.vertices = vertices;
    m->mesh.indices = indices;
    m->mesh.strips = strips;
    return m;
}

static const PortMenuMesh *mesh_of(PoolPart *part, int parent_points, int parent_normals) {
    NdMenuPlace *place = &places[((uintptr_t)part >> 4) * 0x9E3779B1u >> 26 & (ND_MENU_PLACES - 1)];
    NdMenuMesh *found = NULL;
    u32 vertices = 0, indices = 0;
    int i;

    if (place->part != part || place->generation != generation || place->parent_points != parent_points ||
        place->parent_normals != parent_normals) {
        place->part = part;
        place->generation = generation;
        place->parent_points = parent_points;
        place->parent_normals = parent_normals;
        place->content = content_of(part, parent_points, parent_normals, &vertices, &indices);
    }
    if (place->content == 0) {
        return NULL;
    }
    for (i = 0; i < ND_MENU_MESHES && found == NULL; i++) {
        if (meshes[i].used != 0 && meshes[i].content == place->content) {
            found = &meshes[i];
        }
    }
    if (found == NULL) {
        if (content_of(part, parent_points, parent_normals, &vertices, &indices) != place->content) {
            place->part = NULL;
            return NULL;
        }
        found = make_mesh(part, place->content, parent_points, parent_normals, vertices, indices);
        if (found == NULL) {
            return NULL;
        }
    }
    found->used = ++uses;
    return &found->mesh;
}

uint64_t NativeDraw_MenuPart(void *part, const NdMenuPlaced *placed, uint64_t tex0, int context, const uint8_t *tint) {
    const PortMenuMesh *mesh;
    PortMenuModel *model;

    if (!port_menu_models()) {
        return 0;
    }
    mesh = mesh_of(part, placed->parent_points, placed->parent_normals);
    if (mesh == NULL) {
        return 0;
    }
    model = &queued[queue_at++ % ND_MENU_QUEUED];
    memset(model, 0, sizeof(*model));
    model->mesh = mesh;
    memcpy(model->screen[0], placed->screen, 64);
    memcpy(model->world[0], placed->world, 64);
    memcpy(model->screen[1], placed->parent_screen, 64);
    memcpy(model->world[1], placed->parent_world, 64);
    model->tex0 = tex0;
    model->context = context;
    if (tint != NULL) {
        model->tinted = 1;
        memcpy(model->tint, tint, 4);
    }
    model->squeeze[0] = 1.0f;
    return (u64)(uintptr_t)model;
}
