/* nd_entities.c: PC-only. Native draw (--native-draw entities; docs/port/NATIVE_DRAW.md, P2-3): the
   skinned models of the entities (enemies and NPCs), drawn at the game's level with VU1 program 0x280's
   maths (port/gs/pc/shaders/pcr_nd280.vert) instead of their packets.

   Entities draw through Model_DrawSkinned in two places, both patched in entity/ (entity.patch):
   - Entity_DrawAll calls it directly for an opaque entity;
   - a translucent one (alpha below 128, model flag 0x200, type 0x10) goes to the draw list, whose
     DrawList_Draw calls the model's draw (Entity_PrepareModelDraw: ZBUF, TEST, ALPHA, the textures) and
     then its draw_parts; Entity_TryActivate gives the entity's model a draw_parts of entity/'s that
     calls NativeDraw_Skinned, and Model_DrawSkinned when that declines. The Fire Lord's afterimages are
     copies of its model (FireLord_Think), draw_parts included, so they come here too, as models of their
     own (their identity is the copy's address).
   The draw list keeps its order: each model's draws are queued where its packets would have been.

   The tint (the hit flash's 255, 64, 64, the ailments' pulses, 128 otherwise) and the fades (the model's
   alpha) are VU1 0x65, the colour scale (RdDraw.colour[1]); hidden parts (MODEL_PART_BIT40) and parts
   scaled to nothing are left out as Model_DrawSkinned leaves them. Type 0x47 (the frame copied to 0x3540
   and mapped by screen UVs, Entity_PrepareScreenTexturedDraw) stays the PS2 path's: its caller does not
   come here.

   Nothing here changes what the game does: it reads the game's state, writes the packet chain and the
   scratchpad matrices Model_DrawSkinned writes too (the same values), and with the switch off is never
   called. */
#include "common.h"
#include "model/model.h"
#include "map/map.h"
#include "entity/entity.h"
#include "gfx/gs.h"
#include "math/vu0.h"
#include "libvu0.h"
#include "nd_products.h"
#include "nd_skinned.h"
#include "port/model_maths.h"
#include "port/render.h"

#include <stdlib.h>
#include <string.h>

void Packet_BeginGsRegisters(void);
void Packet_AddGsRegister(int reg, s64 value);
void Packet_EndGsRegisters(void);
void Matrix_Multiply(void *dst, void *matrix, void *src);
u32 *Packet_Alloc(int quadwords);
void Packet_AppendToChain(u32 *start, u32 *end);
void ModelMatrix_BuildDrawMatrices(ModelInstance *, sptr, sptr, void *, void *);
void Model_DrawSkinned(ModelInstance *model);
float Angle_Wrap(float);
float asinf(float);
float atan2f(float, float);

extern f32 identity_matrix[16];
extern f32 world_screen_matrix[16]; /* VU1 0x00: what GsDraw_QueueVu1Matrix sent last */
extern u32 frame_counter;

/* a part's data blocks at most (ModelPart.data_count's 11 bits), as native_draw.c's */
#define ND_MAX_MESHES 2048
/* the meshes of all a model's parts, kept from the check that every block parses to the draws; a model of more blocks
   has its parts' meshes found again part by part (as nd_shadows.c) */
#define ND_MODEL_MESHES 8192

/* (model.c's wrap_angle: an angle brought back into -pi..pi, for angles above -pi) */
static inline f32 wrap_angle(f32 angle) {
    angle += 3.1415927f;
    return angle - (f32)(s32)(angle / 6.2831855f) * 6.2831855f - 3.1415927f;
}

/* Model_DrawSkinned's test for a part it sends */
static int part_drawn(ModelPart *part) {
    if (MODEL_PART_FLAG_WORD(part) & MODEL_PART_BIT40) {
        return 0;
    }
    return !(part->scale[0] == 0.0f && part->scale[1] == 0.0f && part->scale[2] == 0.0f);
}

/* the meshes of a skinned part's data blocks, as Model_DrawSkinned sends them (a DMA REF of each block's
   qwords after its first); 0 if one cannot be drawn natively or the part does not start program 0x280 */
static int skinned_part_meshes(ModelPart *part, RdMesh *meshes) {
    ModelPartData *data = EE_PTR(ModelPartData *, part->data_addr);
    u32 program;

    if (part->data_count > ND_MAX_MESHES) {
        return 0;
    }
    if (!rd_meshes_from_blocks(data, (u32)part->data_count, (u32)EE_WORD(data), RD_VF_FLOAT_SKIN, meshes, &program)) {
        return 0;
    }
    return part->data_count == 0 || program == 0x280;
}

u32 NativeDraw_CurrentCamera(void);
int NativeDraw_Vu1Unread(void);

/* the camera the world is drawn by now, with its mirror's mode and projection (native_draw.c's current_camera):
   the renderer cuts the mirror image at its water (port_reflection_clip()), the reflection of an enemy in a pond
   too */
static u32 skinned_camera(void) {
    return NativeDraw_CurrentCamera();
}

/* What Model_DrawSkinned leaves in VU1's memory, without the parts' data (VU1 runs nothing for it): its
   first packet (the light matrices at 0x0C-0x13, the fog at 0x3C, the FOGCOL packet at 0x3D, the point
   lights at 0x40-0x48, the colour bias and scale at 0x64-0x65), then the last part it sends: its two
   matrices at 0x04 and 0x24 and its parent's at 0x08 and 0x28. So whatever runs on VU1 after a model drawn
   natively finds what the PS2 path would have left there (the CPU's near cut, also on program 0x280,
   reads the set-up's inputs from here; native_draw.c's queue_fixed_block is the same for posed models). */
static void queue_vu1_state(ModelInstance *model, int last) {
    f32 (*part_matrices)[16] = MODEL_TURN_PART_MATRICES;
    f32 (*part_turns)[16] = MODEL_TURN_PART_TURNS;
    u32 *packet_start;
    u32 *packet;
    u32 *light_out;
    u32 *light_out_b;
    int i;

    if (NativeDraw_Vu1Unread()) {
        return;
    }
    packet_start = packet = Packet_Alloc(0x20);
    *packet = 0x10000009;
    packet += 7;
    *packet++ = 0x6C08000C;
    memcpy(packet, MODEL_TURN_MATRIX_A, 0x40);
    packet += 0x10;
    memcpy(packet, MODEL_TURN_MATRIX_B, 0x40);
    packet += 0x10;
    *packet = 0x10000002;
    packet += 7;
    *packet++ = 0x6C01003C;
    memcpy(packet, model->fog_block, 16);
    packet += 4;
    *packet = 0x10000003;
    packet += 7;
    *packet++ = 0x6C02003D;
    *(u64 *)packet = 0x1000000000008001ull;
    packet += 2;
    *(u64 *)packet = 0xE;
    packet += 2;
    *(u64 *)packet = ((MapFogBlockValues *)model->fog_block)->unk10;
    packet += 2;
    *packet++ = 0x3D;
    *packet++ = 0;
    *packet = 0x1000000A;
    packet += 7;
    *packet = 0x6C090040;
    packet += 4;
    *packet++ = model->hit_count;
    light_out = packet;
    light_out_b = packet + 0x10;
    for (i = 0; i < model->hit_count; i++) {
        memcpy(light_out, &linked_point_pool[model->hit_handles[i]].position, 16);
        memcpy(light_out_b, &linked_point_pool[model->hit_handles[i]].target, 16);
        light_out_b += 4;
        ((f32 *)light_out)[3] = linked_point_pool[model->hit_handles[i]].progress_scale;
        light_out += 4;
    }
    packet += 0x20;
    *packet++ = 0x10000003;
    memset(packet, 0, 6 * 4);
    packet += 6;
    *packet++ = 0x6C020064;
    memcpy(packet, model->unk160, 16);
    memcpy(packet + 4, &model->colour_red, 16);
    if (last >= 0) {
        ModelPart *part = model->parts + last;
        int parent = MODEL_PART_PARENT_ANY(part);

        packet = Packet_Alloc(0x18);
        *packet = 0x10000005;
        packet += 7;
        *packet++ = 0x6C040004;
        memcpy(packet, part_matrices[last], 0x40);
        packet += 0x10;
        *packet = 0x10000005;
        packet += 7;
        *packet++ = 0x6C040024;
        memcpy(packet, part_turns[last], 0x40);
        packet += 0x10;
        *packet = 0x10000005;
        packet += 7;
        *packet++ = 0x6C040008;
        memcpy(packet, part_matrices[parent], 0x40);
        packet += 0x10;
        *packet = 0x10000005;
        packet += 7;
        *packet++ = 0x6C040028;
        memcpy(packet, part_turns[parent], 0x40);
    }
    packet = Packet_Alloc(1);
    Packet_AppendToChain(packet_start, packet);
}

/* Model_DrawSkinned(model), natively: the same matrices (into the same scratchpad), the same parts left
   out, a draw per part on program 0x280 with what the packets would have put in VU1's memory. kind and
   owner make the draws' identity. 1 if drawn; 0 if a part it would send has a block the core cannot draw,
   and nothing was queued: the caller draws it the PS2 way (a model goes one way or the other, whole). */
int NativeDraw_Skinned(ModelInstance *model, int kind, const void *owner) {
    static RdMesh meshes[ND_MODEL_MESHES];
    static RdMesh scratch[ND_MAX_MESHES];
    f32 (*part_matrices)[16] = MODEL_TURN_PART_MATRICES;
    f32 (*part_turns)[16] = MODEL_TURN_PART_TURNS;
    ModelPart *part;
    RdDraw d;
    f32 pitch;
    f32 yaw;
    int last = -1;
    int kept = 1; /* the meshes of every part drawn are in meshes[], one part after another */
    u32 used = 0;
    int i;

    if (model->parts == NULL || model->part_count == 0) {
        return 0; /* (Model_DrawSkinned still queues its first packet: leave it to it) */
    }
    part = model->parts;
    for (i = 0; i < model->part_count; i++, part++) {
        RdMesh *into = kept && used + part->data_count <= ND_MODEL_MESHES ? meshes + used : scratch;

        if (!part_drawn(part)) {
            continue;
        }
        if (into == scratch) {
            kept = 0;
        }
        if (!skinned_part_meshes(part, into)) {
            return 0;
        }
        used += part->data_count;
    }
    /* Model_DrawSkinned's matrices */
    pitch = -asinf(((f32 *)model->light_block)[4]);
    yaw = Angle_Wrap(atan2f(((f32 *)model->light_block)[8], ((f32 *)model->light_block)[0]) + 1.5707964f);
    sceVu0RotMatrixY(MODEL_TURN_SCRATCH, identity_matrix, yaw);
    sceVu0RotMatrixX(MODEL_TURN_SCRATCH, MODEL_TURN_SCRATCH, pitch);
    sceVu0RotMatrixX(MODEL_TURN_SCRATCH, MODEL_TURN_SCRATCH, wrap_angle(model->rotation.x));
    sceVu0RotMatrixY(MODEL_TURN_SCRATCH, MODEL_TURN_SCRATCH, wrap_angle(model->rotation.y));
    sceVu0RotMatrixZ(MODEL_TURN_SCRATCH, MODEL_TURN_SCRATCH, wrap_angle(model->rotation.z));
    ModelMatrix_BuildDrawMatrices(model, model->light_block, model->light_block + 0x40, MODEL_TURN_MATRIX_A, MODEL_TURN_MATRIX_B);
    part = model->parts;
    if (model->part_count <= ND_TURN_PARTS) {
        NativeDraw_PartProducts(part_matrices, model->model_matrix, part, model->part_count);
        NativeDraw_PartProducts(part_turns, MODEL_TURN_SCRATCH, part, model->part_count);
    } else {
        for (i = 0; i < model->part_count; i++, part++) {
            Matrix_Multiply(part_matrices[i], model->model_matrix, part);
            Matrix_Multiply(part_turns[i], MODEL_TURN_SCRATCH, part);
        }
    }

    memset(&d, 0, sizeof(d));
    d.kind = (u32)kind;
    d.id[0] = (u32)EE_WORD(owner);
    d.program = 0x280;
    d.camera = skinned_camera();
    memcpy(d.light_dir, MODEL_TURN_MATRIX_A, sizeof(d.light_dir));
    memcpy(d.light_col, MODEL_TURN_MATRIX_B, sizeof(d.light_col));
    memcpy(d.fog, model->fog_block, sizeof(d.fog));
    d.fogcol = (u64)((MapFogBlockValues *)model->fog_block)->unk10;
    d.point_count = model->hit_count;
    for (i = 0; i < model->hit_count && i < 4; i++) {
        memcpy(d.point_pos[i], &linked_point_pool[model->hit_handles[i]].position, 16);
        d.point_pos[i][3] = linked_point_pool[model->hit_handles[i]].progress_scale;
        memcpy(d.point_col[i], &linked_point_pool[model->hit_handles[i]].target, 16);
    }
    memcpy(d.colour[0], model->unk160, 16);      /* VU1 0x64: the colour bias */
    memcpy(d.colour[1], &model->colour_red, 16); /* VU1 0x65: the scale (the tint, the alpha) */
    part = model->parts;
    used = 0;
    for (i = 0; i < model->part_count; i++, part++) {
        int parent = MODEL_PART_PARENT_ANY(part); /* (0x7F for none: the PS2 path sends that slot anyway) */
        RdMesh *these = kept ? meshes + used : scratch;
        u64 value;

        if (!part_drawn(part)) {
            continue;
        }
        last = i;
        used += part->data_count;
        if (!kept) {
            skinned_part_meshes(part, scratch); /* (found again in the cache) */
        }
        memcpy(d.model, part_matrices[i], sizeof(d.model));
        memcpy(d.parent, part_matrices[parent], sizeof(d.parent));
        memcpy(d.turn[0], part_turns[i], sizeof(d.turn[0]));
        memcpy(d.turn[1], part_turns[parent], sizeof(d.turn[1]));
        d.id[1] = (u32)i;
        value = rd_draw(&d, these, part->data_count);
        if (value != 0) {
            Packet_BeginGsRegisters();
            Packet_AddGsRegister(PORT_GS_REG_NATIVE_DRAW, (s64)value);
            Packet_EndGsRegisters();
        }
    }
    queue_vu1_state(model, last);
    return 1;
}

/* ---- Creatures out of view (port/render/render.cpp, "Skinned parts' boxes") --------------------------------------
   As the renderer's out-of-view test (vita_gs.cpp's view_planes and ViewPlanes::outside) sees them, but before
   anything is sent: each part's box, by its matrix and the model's as NativeDraw_Skinned multiplies them, by
   world_screen_matrix, outside one of the window's four edges or behind the eye. The boxes are a little larger here (2%
   and a unit) and so is the window (2 pixels more), for the arithmetic done in another order than the renderer's: the
   edges are taken into the model's own space once, and from there into a part's one at a time, the edge the last box
   was outside of first. A model wholly out of view is nearly always outside one edge with all its parts: 26 products a
   box, where the part's matrix by the model's by the camera's were 128 before the first edge. */
static void view_edges(NdView *view, const f32 *ws, const void *model_matrix, const float *window) {
    f32 vm[16];
    int i;

    Matrix_Multiply(vm, (void *)ws, (void *)model_matrix);
    for (i = 0; i < 4; i++) {
        f32 x = vm[i * 4], y = vm[i * 4 + 1], q = vm[i * 4 + 3];

        view->n[0][i] = x - (window[0] - 2.0f) * q;
        view->n[1][i] = (window[2] + 2.0f) * q - x;
        view->n[2][i] = y - (window[1] - 2.0f) * q;
        view->n[3][i] = (window[3] + 2.0f) * q - y;
        view->n[4][i] = q;
    }
    view->last = 0;
}

static int box_outside(NdView *view, const f32 (*part)[4], const float box[6], float w) {
    int tries;
    int k = view->last;

    for (tries = 0; tries < 5; tries++) {
        const f32 *n = view->n[k];
        f32 d = (n[0] * part[3][0] + n[1] * part[3][1] + n[2] * part[3][2] + n[3] * part[3][3]) * w;
        int i;

        for (i = 0; i < 3; i++) {
            f32 a = n[0] * part[i][0] + n[1] * part[i][1] + n[2] * part[i][2] + n[3] * part[i][3];

            d += a * box[i] + __builtin_fabsf(a) * (box[3 + i] * 1.02f + 1.0f);
        }
        if (d < 0.0f) {
            view->last = k;
            return 1;
        }
        k = k == 4 ? 0 : k + 1;
    }
    return 0;
}

#ifdef KF4_MATRIX_CHECK
/* the same with the matrices multiplied out for each box, as it was first done */
static int box_outside_long(const f32 *ws, const void *model_matrix, const void *part, const float *window,
                            const float box[6], float w) {
    f32 world[16], vm[16];
    float n[5][4];
    int i;
    int k;

    Matrix_Multiply(world, (void *)model_matrix, (void *)part);
    Matrix_Multiply(vm, (void *)ws, world);
    for (i = 0; i < 4; i++) {
        float x = vm[i * 4], y = vm[i * 4 + 1], q = vm[i * 4 + 3];

        n[0][i] = x - (window[0] - 2.0f) * q;
        n[1][i] = (window[2] + 2.0f) * q - x;
        n[2][i] = y - (window[1] - 2.0f) * q;
        n[3][i] = (window[3] + 2.0f) * q - y;
        n[4][i] = q;
    }
    for (k = 0; k < 5; k++) {
        float d = n[k][0] * box[0] + n[k][1] * box[1] + n[k][2] * box[2] + n[k][3] * w;

        for (i = 0; i < 3; i++) {
            d += (n[k][i] < 0.0f ? -n[k][i] : n[k][i]) * (box[3 + i] * 1.02f + 1.0f);
        }
        if (d < 0.0f) {
            return 1;
        }
    }
    return 0;
}
#endif

int NativeDraw_BoxUnseen(NdView *views, int count, const void *part_matrix, const float box[6], float w) {
    int i;

    for (i = 0; i < count; i++) {
        int out = box_outside(&views[i], part_matrix, box, w);

#ifdef KF4_MATRIX_CHECK
        int as_was = box_outside_long(views[i].ws, views[i].model_matrix, part_matrix, views[i].window, box, w);

        port_matrix_check(out ? "a box out of view" : "a box in view", &out, &as_was, sizeof(out));
#endif
        if (!out) {
            return 0;
        }
    }
    return 1;
}

/* pictures between the game's frames are drawn (in a check build KF4_ND_BOXES=2 says so too: a run with nothing drawn has
   none) */
static int pictures_between(void) {
#ifdef KF4_MATRIX_CHECK
    if (getenv("KF4_ND_BOXES") && atoi(getenv("KF4_ND_BOXES")) == 2) {
        return 1;
    }
#endif
    return port_frame_interp();
}

int NativeDraw_Views(NdView views[2], const void *model_matrix, int mode, int least) {
    static int on = -1;
    static f32 before[16], now[16];
    static u32 now_frame = 0xFFFFFFFFu;
    static int have_before = 0;
    float window[4];
    int count = 1;

    if (on < 0) {
        on = getenv("KF4_SKIN_SKIP") ? atoi(getenv("KF4_SKIN_SKIP")) : 3;
    }
    if (on < least || (mode != 0 && mode != 1) || !rd_view_window_get((u32)mode, window)) {
        return 0;
    }
    if (mode == 0) {
        /* the world's camera: this frame's, and the one before's (frame_counter counts the game's frames) */
        if (frame_counter != now_frame) {
            have_before = now_frame != 0xFFFFFFFFu && frame_counter == now_frame + 1;
            memcpy(before, now, sizeof(before));
            memcpy(now, world_screen_matrix, sizeof(now));
            now_frame = frame_counter;
        }
        if (pictures_between()) {
            if (!have_before) {
                return 0;
            }
            view_edges(&views[1], before, model_matrix, window);
            count = 2;
        }
    }
    view_edges(&views[0], world_screen_matrix, model_matrix, window);
#ifdef KF4_MATRIX_CHECK
    views[0].ws = world_screen_matrix;
    views[1].ws = before;
    views[0].model_matrix = views[1].model_matrix = model_matrix;
    memcpy(views[0].window, window, sizeof(window));
    memcpy(views[1].window, window, sizeof(window));
#endif
    return count;
}

int NativeDraw_SkinnedOutOfView(ModelInstance *model, int mode) {
    static RdMesh meshes[ND_MAX_MESHES];
    static u8 seen[64]; /* by the model: the part last found in view, looked at first (one is enough) */
    NdView views[2];
    float box[2][6];
    float w;
    u32 place = (u32)EE_WORD(model) * 2654435761u >> 26;
    int drawn = 0;
    int count;
    int i;
    int n;

    if (model->parts == NULL || model->part_count == 0) {
        return 0;
    }
    count = NativeDraw_Views(views, model->model_matrix, mode, mode == 1 ? 1 : 2);
    if (count == 0) {
        return 0;
    }
    i = seen[place] < model->part_count ? seen[place] : 0;
    for (n = 0; n < model->part_count; n++, i = i + 1 < model->part_count ? i + 1 : 0) {
        ModelPart *part = &model->parts[i];
        int parent = MODEL_PART_PARENT_ANY(part);
        u32 sets;
        int set;

        if (!part_drawn(part) || part->data_count == 0) {
            continue; /* (a part with no blocks draws nothing) */
        }
        if (!skinned_part_meshes(part, meshes)) {
            return 0;
        }
        sets = rd_skin_box_get(meshes, (u32)part->data_count, box, &w);
        if (sets == 0 || ((sets & 2) && (parent < 0 || parent >= model->part_count))) {
            return 0;
        }
        for (set = 0; set < 2; set++) {
            if ((sets & (1u << set)) &&
                !NativeDraw_BoxUnseen(views, count, set ? model->parts[parent].matrix : part->matrix, box[set], w)) {
                seen[place] = (u8)i;
                return 0;
            }
        }
        drawn++;
    }
    return drawn != 0;
}
