/* menu_model.h: a part of a model the menus draw (ui/menu_draw.c: the Equipment page's figure, the items, the key
   items), given to the Vita's renderer whole: its strips as a mesh kept in the chip's memory, its points and normals
   moved by the chip. The game moves each point itself and sends each strip as a packet, one or two draws a strip: 900
   packets and 1,500 draws for a figure in full armour, 53 ms a vblank.

   The game's side (game/native_draw/nd_menu.c) fills a PortMenuModel and queues its address in the GIF's chain as a
   write to PORT_GS_REG_MENU_MODEL, an address the GS does not have, where the strips' packets would be. */
#ifndef PORT_MENU_MODEL_H
#define PORT_MENU_MODEL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PORT_GS_REG_MENU_MODEL 0x79

typedef struct PortMenuVertex {
    float point[3];
    float point_row;    /* the first of its matrix's rows in the shader: 0 the part's own, 4 its parent's */
    float normal[3];
    float normal_row;   /* 0 or 2 */
    float st[2];
    uint8_t color[4];
} PortMenuVertex;

typedef struct PortMenuStrip {
    uint64_t second_tex0; /* the shine drawn over it, 0: none */
    uint16_t prim, alpha;
    uint32_t first_index, index_count;
} PortMenuStrip;

typedef struct PortMenuMesh {
    uint32_t id; /* never another mesh's */
    uint32_t vertex_count, index_count, strip_count;
    const PortMenuVertex *vertices;
    const uint16_t *indices;
    const PortMenuStrip *strips;
} PortMenuMesh;

typedef struct PortMenuModel {
    const PortMenuMesh *mesh;
    float screen[2][16]; /* to the GS's x, y (pixels), z and w: the part's own matrix, its parent's */
    float world[2][16];
    uint64_t tex0;
    int context;         /* the GS's, 0 or 1 */
    int tinted;          /* in one colour (tint), not the points' */
    uint8_t tint[4];
    float squeeze[2];    /* x times the first plus the second: the widescreen's (port/platform/gs.c) */
} PortMenuModel;

/* whether the renderer draws them */
int port_menu_models(void);

/* The game's side (game/native_draw/nd_menu.c). Where a part is: matrices as the game's, its parent's the same as its own
   when it has none */
typedef struct NdMenuPlaced {
    float screen[16], world[16], parent_screen[16], parent_world[16];
    int parent_points, parent_normals; /* how many of its points and normals go by the parent's */
} NdMenuPlaced;

/* The value to queue as PORT_GS_REG_MENU_MODEL in place of the packets of a part (PoolPart); 0: send those. tint: four
   bytes, or NULL for the points' own colours */
uint64_t NativeDraw_MenuPart(void *part, const NdMenuPlaced *placed, uint64_t tex0, int context, const uint8_t *tint);

/* a part file was loaded: what a part's address holds may be another part */
void NativeDraw_MenuPartsLoaded(void);

#ifdef __cplusplus
}
#endif

#endif
