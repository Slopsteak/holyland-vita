/* nd_ahead.c: PC-only. A loaded map's models made ready before they are seen.

   A model's blocks are parsed the first time it is drawn, and put in the chip's memory then. On a Vita that made
   the frames in which much of a map came into view at once 110 to 250 ms long: walking into the next map, or
   turning round in one just entered. Here the maps' records' and plain objects' models are gone through a few at
   a time, in the frames after their map is loaded, and what each of those draws would make is made
   (docs/port/VITA.md, "Models made ready ahead"). Nothing is drawn by it: the draw it queues
   (RD_PROGRAM_PREPARE) only names the meshes, and one that is seen first is made at once, as ever.

   The next map, whose file waits in memory until the player stands where it is seen (map_load.c's step 5), is gone
   through before the game sets it up (NativeDraw_NextMap): its models as the set-up will leave them, and its
   textures, sent and read as its first draws would (docs/port/VITA.md, "The next map made ready").

   It is done at a frame's end, in the time left until the next one begins, up to 10 ms (ahead_budget). What it names is
   made by the DMA thread while that has nothing else to do (port/gs/vita/vita_gs.cpp, ahead_some), and no more is named
   than that thread gets through (WAITING_MOST).

   A part whose blocks are all made has its draw's list put together too (RD_PREPARE_LIST; KF4_VITA_AHEAD_LISTS=0: not).

   The creatures about are made ready too, and the objects with a skinned model (KF4_VITA_AHEAD_SKINNED=0: not those that
   walk).

   KF4_VITA_AHEAD=us: the time a frame for it on the game's thread; 0: none. KF4_VITA_NEXT=0: not the next
   map; KF4_VITA_NEXT_TEXELS=KB: the textures a frame of it (0: its models alone). KF4_AHEAD_LOG=1 says when a map
   is done. */
#include "common.h"
#include "model/model.h"
#include "map/map.h"
#include "collision/collision.h"
#include "map_object/map_object.h"
#include "entity/entity.h"
#include "gfx/gs.h"
#include "gfx/texture.h"
#include "port/platform.h"
#include "port/profile.h"
#include "port/render.h"
#include "port/stage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void Packet_BeginGsRegisters(void);
void Packet_AddGsRegister(int reg, s64 value);
void Packet_EndGsRegisters(void);
void Map_QueuePacket(int *);
void Map_QueueSlotPacket(int, int);
void GsDraw_QueueTexFlush(void);
void TextureTable_QueueEnabled(TextureTableHeader *, s32);
void ModelTexture_ResetSlots(void);
u32 NativeDraw_CurrentCamera(void);

extern MapSlot map_slots[];
extern MapSlotMemory map_slot_memory[2];
extern int current_map_slot;
extern MapObject map_slot_objects[][0x200];
extern MapLoadState map_load_state;
extern char map_object_defs[];

#define AHEAD_MESHES 16          /* a step's blocks: some parts have many hundreds */
#define AHEAD_KEEP_FRAMES 3600   /* how long a model made ready stays, not seen */

static struct {
    const void *file;  /* the map file it goes through; NULL: none loaded */
    u32 tag;
    int model, part;   /* the next one: the records' models, then the objects' */
    int block;         /* and the part's next block, */
    u32 offset;        /* so far into its data */
    int done;
    u32 blocks, qwords, parts_refused, objects_from; /* (KF4_AHEAD_LOG) */
} ahead[2];

/* The model at place `index` of a map's list: NULL for one left out; *end set past the last, *skinned for a skinned one */
static ModelInstance *model_at(int map, int index, int *end, int *skinned) {
    MapSlot *slot = &map_slots[map];
    MapSlotUnk08 *header = (MapSlotUnk08 *)slot->header;
    int records = header->record_count;

    *end = *skinned = 0;
    if (index < records) {
        MapRecordBounds *record = (MapRecordBounds *)slot->records + index;

        /* (one with moving texture places has meshes of its own: nd_water.c) */
        if (record->model_index == 0xFFFF || (record->record_flags & 0x100)) {
            return NULL;
        }
        return EE_PTR(ModelInstance *, record->model);
    }
    index -= records;
    if (index < map_object_counts[map]) {
        MapObject *object = &map_slot_objects[map][index];

        if (object->definition == NULL || object->definition->model_index == 0xFFFF) {
            return NULL; /* (no model) */
        }
        *skinned = (MAP_OBJECT_DEF_WORD(object) & 0x100) != 0;
        return object->model;
    }
    *end = 1;
    return NULL;
}

#define AHEAD_MOST 10000    /* us of a frame's end for it, at most */
#define AHEAD_LEAST 300     /* ... and with none left */
#define AHEAD_KEPT 2500     /* us of the frame left alone */
#define AHEAD_HURRY 1500    /* in place of AHEAD_LEAST, once the next map has waited NEXT_LATE_FRAMES */
#define NEXT_LATE_FRAMES 150
#define WAITING_MOST 14000  /* us of work named and still to be made by the DMA thread: no more is named */

extern int rd_making_ahead; /* (port/render/render.cpp, KF4_ENTER_LOG: what is made here is not counted) */
unsigned int vita_gs_ahead_waiting(void);
void vita_gs_flow_note(const char *what, int a);

static int next_hurries(void);

static u32 frame_due; /* when the frame's first vblank was due (port_vita_due_us) */
static u64 until;     /* the frame's time for it ends (port_profile_now_ns) */

static u32 waiting(void) {
#ifdef __vita__
    return vita_gs_ahead_waiting();
#else
    return 0;
#endif
}

/* The time this frame has for it, in us */
static int ahead_budget(void) {
    static int budget = -1;

    if (budget < 0) {
        const char *us = getenv("KF4_VITA_AHEAD");

#ifdef __vita__
        budget = us ? atoi(us) : 1 << 30;
#else
        budget = us ? atoi(us) : 0;
#endif
    }
#ifdef __vita__
    if (budget == 1 << 30) {
        const int left = 33366 - (int)(port_hud_us() - frame_due) - AHEAD_KEPT, least = next_hurries() ? AHEAD_HURRY : AHEAD_LEAST;

        return left < least ? least : left > AHEAD_MOST ? AHEAD_MOST : left;
    }
#endif
    return budget;
}

/* Whether this frame's part of it is done */
static int ahead_over(void) {
    return waiting() >= WAITING_MOST || port_profile_now_ns() >= until;
}

static void queue_prepare(u32 camera, const RdMesh *meshes, int count, u32 what);

/* The meshes named to the renderer, which makes them. what: RD_PREPARE_*. None: the frame has all its draws */
static void queue_prepare(u32 camera, const RdMesh *meshes, int count, u32 what) {
    RdDraw d;
    u64 value;

    memset(&d, 0, sizeof(d));
    d.kind = RD_KIND_MAP_RECORD;
    d.id[1] = what;
    d.id[2] = count != 0 ? 0 : RD_PREPARE_WHOLE;
    d.program = RD_PROGRAM_PREPARE;
    d.camera = camera;
    value = rd_draw(&d, meshes, (u32)count);
    if (value != 0) {
        Packet_BeginGsRegisters();
        Packet_AddGsRegister(PORT_GS_REG_NATIVE_DRAW, (s64)value);
        Packet_EndGsRegisters();
    }
}

/* A part's meshes as they are made, a few at a time, for its list once they all are */
#define LIST_MESHES 2048 /* (ModelPart.data_count is 11 bits) */
typedef struct {
    RdMesh meshes[LIST_MESHES];
    int count;
} PartMeshes;

static void part_add(PartMeshes *all, int block, const RdMesh *meshes, int count) {
    if (block == 0) {
        all->count = 0;
    }
    if (all->count == block && block + count <= LIST_MESHES) { /* (else some were left out: no list) */
        memcpy(all->meshes + block, meshes, (size_t)count * sizeof(*meshes));
        all->count += count;
    }
}

static void part_list(u32 camera, PartMeshes *all, int count) {
    static int on = -1;

    if (on < 0) {
        const char *set = getenv("KF4_VITA_AHEAD_LISTS");

        on = set == NULL || atoi(set) != 0;
    }
    if (on && count > 1 && all->count == count) {
        queue_prepare(camera, all->meshes, count, RD_PREPARE_LIST);
    }
    all->count = 0;
}

/* ---- The next map, its file in memory and not set up ------------------------------------------- */

#define NEXT_MODELS 1024
#define NEXT_TEXTURES 512
#define NEXT_BLOCK 0x8000   /* the largest block taken */
#define NEXT_AGAIN 1800     /* frames after which it is gone through again: what is not asked for is let go */

enum { NEXT_RECORDS, NEXT_LATE, NEXT_OBJECTS, NEXT_DONE };
enum { USED = 1, USED_LATE = 2, USED_BLENDED = 4 };

static struct {
    const char *file;              /* the map file it goes through; NULL: none waits */
    s32 size;
    int phase;                     /* NEXT_* */
    int model;                     /* the next one of the phase, */
    const char *at;                /* its file (NULL: the phase's first is to be found), */
    int part, block;               /* its part, that part's block */
    u32 offset;                    /* and so far into the part's data */
    int palette_block, palette_part; /* the block that loads the model's palette: -1 none, -2 not looked for */
    u32 palette_offset;
    RdMesh palette_mesh;
    int refused;
    int wait;                      /* frames until it is gone through again */
    int sent;                      /* the file's textures have been sent: the frame in flight may read them */
    int sent_now;                  /* ... in this frame */
    int asked;                     /* the slot whose map is not loaded, and 1: this frame would have drawn it */
    u32 blocks, qwords, textures, kilobytes, frames; /* (KF4_AHEAD_LOG) */
    int texture_count;
    u64 texture_seen[NEXT_TEXTURES];
    u8 used[NEXT_MODELS];          /* USED_* of each record model */
} next;

static PartMeshes next_part;

/* Whether the next map has waited long for what is made ready of it: the threads had little time left */
static int next_hurries(void) {
    return map_load_state.step == 5 && next.file != NULL && next.phase != NEXT_DONE && next.frames > NEXT_LATE_FRAMES;
}

/* (map_load.c) Whether the DMA may still read the waiting file: asked once, when another takes its place */
int NativeDraw_NextMapInUse(void) {
    int sent = next.sent;

    next.file = NULL;
    next.sent = 0;
    return sent;
}

/* (map_load.c) The file area cleared for another file: it can be at the same place and as large as the one before, and
   what was made of a file entered long ago may have been let go */
void NativeDraw_NextMapForget(void) {
    next.file = NULL;
}

static const char *next_records(const MapSlotUnk08 *header) {
    return (const char *)header + 0x17C0;
}

/* Which lists each record model's records are drawn in, and whether the set-up blends it (Map_BuildModels) */
static void next_begin(const MapSlotUnk08 *header) {
    const MapRecordBounds *record = (const MapRecordBounds *)next_records(header);
    int i;

    memset(&next, 0, sizeof(next));
    next.file = (const char *)header;
    next.size = header->file_size;
    for (i = 0; i < header->record_count; i++, record++) {
        if (record->model_index < NEXT_MODELS) {
            next.used[record->model_index] |= (record->record_flags & 1 ? USED_LATE : USED) | (record->record_flags & 0x202 ? USED_BLENDED : 0);
        }
    }
}

/* Whether a map object is drawn with plain object model `index` (Map_BuildModels: one that none is drawn with is
   not stepped over) */
static int next_object_used(const MapSlotUnk08 *header, int index) {
    const MapObjectUnk08 *info = (const MapObjectUnk08 *)(next_records(header) + header->record_count * 0x80 + header->flag_block_count * 0x40 + 0x200);
    int i;

    for (i = 0; i < header->object_count; i++, info++) {
        MapObject probe;

        memset(&probe, 0, sizeof(probe));
        probe.definition = (MapObjectUnk04 *)&map_object_defs[info->def_index * 0x80];
        if (info->model_index == index && probe.definition->model_index != 0xFFFF && !(MAP_OBJECT_DEF_WORD(&probe) & 0x100)) {
            return 1;
        }
    }
    return 0;
}

static void next_model(void) {
    next.model++;
    next.part = 0;
    next.block = 0;
    next.offset = 0;
    next.palette_block = -2;
    next.palette_mesh = 0;
    next.refused = 0;
}

static void next_phase(int phase) {
    next.phase = phase;
    next.model = -1;
    next.at = NULL;
    next_model();
}

/* The mesh of a block of the file, as the set-up will leave the block: its words are written into a copy, since the
   set-up itself looks at what it finds in the file (Model_SetUpPosed: whether a block is blended) */
static RdMesh next_mesh(const char *block, int loads_palette, int flags) {
    static u64 copy[NEXT_BLOCK / 8];
    ModelPartData *data = (ModelPartData *)copy;
    u32 bytes = (*(const u16 *)block + 1u) * 16;

    if (bytes > sizeof(copy)) {
        return 0;
    }
    memcpy(copy, block, bytes);
    if (loads_palette) {
        ((ModelPartDataBits30 *)&data->tex0)->unk61 = 2;
    }
    if (next.phase != NEXT_OBJECTS) {
        data->gif_tag_high |= (flags & USED_BLENDED ? 0x60 : 0x20) << 15;
        if (flags & USED_BLENDED) {
            data->blend = 0x48;
        }
    }
    return rd_mesh_from_block((const char *)copy + 0x10, bytes / 16 - 1, (u32)EE_WORD(block), RD_GEN_HASH, RD_VF_PACKED16);
}

/* A texture's texels in KB if none of the blocks so far had it, else 0 */
static int next_texture(const char *block) {
    u64 tex0 = ((const ModelPartData *)block)->tex0 & ~((u64)7 << 34 | (u64)7 << 61);
    u32 psm = (u32)(tex0 >> 20) & 0x3F, texels = 1u << (((u32)(tex0 >> 26) & 15) + ((u32)(tex0 >> 30) & 15));
    int i;

    tex0 ^= (u64)next.phase << 61; /* (each phase has its textures in the same memory) */
    if (next.phase == NEXT_OBJECTS) {
        tex0 ^= (u64)next.model << 34; /* (and each object its own) */
    }
    for (i = next.texture_count - 1; i >= 0; i--) {
        if (next.texture_seen[i] == tex0) {
            return 0;
        }
    }
    if (next.texture_count < NEXT_TEXTURES) {
        next.texture_seen[next.texture_count++] = tex0;
    }
    next.textures++;
    if (psm == 0x00 || psm == 0x01 || psm == 0x02 || psm == 0x0A) {
        texels *= 4;
    }
    next.kilobytes += (texels + 1023) / 1024;
    return (int)((texels + 1023) / 1024);
}

/* The phase's textures, sent as the map's draws send them (Map_DrawRecords, Map_DrawLateRecords; an object's own:
   ModelTexture_SendForModel) */
static void next_send_textures(const MapSlotUnk08 *header, const PosedModelFile *model) {
    if (next.phase == NEXT_OBJECTS) {
        TextureTable_QueueEnabled((TextureTableHeader *)((const char *)model + model->size), 0);
    } else {
        const u32 *packet = (const u32 *)((const char *)header + header->packet_table_offset);
        const int sends = next.phase == NEXT_RECORDS ? 1 << 0 | 1 << 1 | 1 << 5 : 1 << 2 | 1 << 5;
        int i;

        for (i = 0; i < 6; i++) {
            if (sends >> i & 1) {
                Map_QueuePacket((int *)packet);
            }
            packet += (*packet + 1) * 4;
        }
    }
    GsDraw_QueueTexFlush();
    next.sent = next.sent_now = 1;
}

/* The next map's part of a frame */
static void next_map(int map) {
    static int on = -1, texels;
    const MapSlotUnk08 *header = (const MapSlotUnk08 *)map_slot_memory[map].file_base;
    int left, sent_for = -1;

    if (on < 0) {
        const char *kb = getenv("KF4_VITA_NEXT_TEXELS"), *off = getenv("KF4_VITA_NEXT");

        on = !(off && atoi(off) == 0);
        texels = kb ? atoi(kb) : 256;
    }
    if (!on || map == current_map_slot || map_load_state.step != 5 || header == NULL || header->file_size <= 0) {
        return;
    }
    if (next.file != (const char *)header || next.size != header->file_size) {
        next_begin(header);
        next_phase(NEXT_RECORDS);
    }
    if (next.phase == NEXT_DONE) {
        if (--next.wait <= 0) {
            next.texture_count = 0;
            next_phase(NEXT_RECORDS);
        }
        return;
    }
    next.frames++;
    left = texels;
    while (next.phase != NEXT_DONE) {
        RdMesh meshes[AHEAD_MESHES + 1];
        const int objects = next.phase == NEXT_OBJECTS;
        const int models = objects ? header->plain_object_model_count : header->record_model_count;
        const PosedModelFile *file;
        const PosedModelFilePart *part;
        int flags, wanted, count = 0, full = 0;

        if (next.model >= models) {
            if (next.phase == NEXT_OBJECTS) {
                next.phase = NEXT_DONE;
                next.wait = NEXT_AGAIN;
                if (getenv("KF4_AHEAD_LOG")) {
                    fprintf(stderr, "[ahead] the next map (%d): %u blocks, %u KB, %u textures of %u KB, in %u frames\n",
                            map_load_state.request ? (int)map_load_state.request->map : -1, next.blocks, next.qwords / 64, next.textures, next.kilobytes, next.frames);
                }
                next.blocks = next.qwords = next.textures = next.kilobytes = next.frames = 0;
                return;
            }
            next_phase(next.phase + 1);
            sent_for = -1;
            continue;
        }
        if (next.at == NULL) {
            next.at = (const char *)header + (objects ? header->object_model_offset : header->record_models_offset);
        }
        file = (const PosedModelFile *)next.at;
        flags = objects || next.model >= NEXT_MODELS ? 0 : next.used[next.model];
        wanted = objects ? next_object_used(header, next.model) : (flags & (next.phase == NEXT_LATE ? USED_LATE : USED)) != 0;
        if (!wanted || next.refused || next.part >= file->part_count) {
            if (!objects) {
                next.at += file->size;
            } else if (wanted) {
                next.at += file->size;
                next.at += *(const int *)next.at;
            }
            next_model();
            continue;
        }
        if (ahead_over()) {
            return;
        }
        if (next.palette_block == -2) { /* (Model_SetUpPosed: the first block with a palette loads it) */
            int i, j;

            next.palette_block = -1;
            for (i = 0; i < file->part_count && next.palette_block < 0; i++) {
                u32 offset = 0;

                for (j = 0; j < file->parts[i].data_count; j++) {
                    const char *block = next.at + file->parts[i].data_offset + offset;

                    if (((const ModelPartDataBits30 *)&((const ModelPartData *)block)->tex0)->clut_base != 0) {
                        next.palette_block = j;
                        next.palette_part = i;
                        next.palette_offset = offset;
                        next.palette_mesh = next_mesh(block, 1, flags);
                        break;
                    }
                    offset += (*(const u16 *)block + 1u) * 16;
                }
            }
        }
        part = &file->parts[next.part];
        if (next.palette_mesh != 0 && !(next.part == next.palette_part && next.block <= next.palette_block)) {
            meshes[count++] = next.palette_mesh;
        }
        {
            const int first = count, from = next.block;
            u32 textured = 0;

            while (count - first < AHEAD_MESHES && next.block < part->data_count) {
                const char *block = next.at + part->data_offset + next.offset;
                const u32 qwords = *(const u16 *)block;
                const int kilobytes = texels != 0 ? next_texture(block) : 0;

                meshes[count] = next_mesh(block, next.part == next.palette_part && next.block == next.palette_block, flags);
                if (meshes[count] == 0) {
                    next.refused = 1;
                    break;
                }
                textured |= (u32)(kilobytes != 0) << count;
                count++;
                next.blocks++;
                next.qwords += qwords;
                next.block++;
                next.offset += (qwords + 1) * 16;
                left -= kilobytes;
                if (texels != 0 && left <= 0) {
                    full = 1;
                    break;
                }
            }
            if (count != first) {
                if (!rd_meshes_keep(meshes, (u32)count, NEXT_AGAIN * 2)) {
                    next.phase = NEXT_DONE; /* (enough is held: the rest when it is seen) */
                    next.wait = NEXT_AGAIN;
                    return;
                }
                if (textured != 0 && sent_for != (objects ? next.model : -2)) {
                    sent_for = objects ? next.model : -2;
                    next_send_textures(header, file);
                }
                queue_prepare(NativeDraw_CurrentCamera(), meshes, count, textured != 0 ? RD_PREPARE_TEXTURES | (textured | 1) << 8 : 0);
                part_add(&next_part, from, meshes + first, count - first);
            }
        }
        if (next.block >= part->data_count) {
            if (!next.refused) {
                part_list(NativeDraw_CurrentCamera(), &next_part, part->data_count);
            }
            next.part++;
            next.block = 0;
            next.offset = 0;
        }
        if (full) {
            return;
        }
    }
}

/* The next map's part of a frame, after what the frame draws. The textures of the map the player is in are sent again
   after the next one's, as its late list sends them: some of its objects and records have no texture of their own and take
   what is there (map 6's, 17's and 23's), and what the game took as sent is not there any more. */
static void next_map_made(void) {
    const int asked = next.asked;

    next.asked = next.sent_now = 0;
    if (asked == 0) {
        return;
    }
    next_map(asked - 1);
    if (next.sent_now) {
        static const u8 order[4] = {0, 1, 2, 5};
        int i;

        for (i = 0; i < 4 && map_slots[current_map_slot].loaded; i++) {
            Map_QueueSlotPacket(current_map_slot, order[i]);
        }
        GsDraw_QueueTexFlush();
        ModelTexture_ResetSlots();
    }
}

/* (map.c) Where the next map's draws would be, while it is not loaded */
void NativeDraw_NextMap(int map, int late) {
    (void)late;
    next.asked = map + 1;
}

/* ---- Skinned models: the creatures and people about, and the objects with one (doors, levers, chests) ----------------
   A part's blocks are one draw's, whose meshes the renderer puts together the first time it is drawn (skin_list_of): so a
   part is made whole. *part: the first still to do. 0: the frame's time is spent. */
#define SKIN_MESHES 256

static int parts_ahead(u32 camera, ModelInstance *model, RdVertexFormat format, u32 its_program, int *part_at) {
    static RdMesh meshes[SKIN_MESHES];

    if (model == NULL || model->parts == NULL) {
        return 1;
    }
    for (; *part_at < model->part_count; (*part_at)++) {
        ModelPart *part = (ModelPart *)model->parts + *part_at;
        ModelPartData *data;
        u32 program;

        if (part->data_count == 0 || part->data_count > SKIN_MESHES || (MODEL_PART_FLAG_WORD(part) & MODEL_PART_BIT40)) {
            continue;
        }
        if (ahead_over()) {
            return 0;
        }
        data = EE_PTR(ModelPartData *, part->data_addr);
        if (!rd_meshes_from_blocks(data, (u32)part->data_count, (u32)EE_WORD(data), format, meshes, &program) || program != its_program) {
            continue; /* (the part is drawn the PS2's way) */
        }
        if (!rd_meshes_keep(meshes, (u32)part->data_count, AHEAD_KEEP_FRAMES)) {
            break; /* (enough is held: the rest when it is seen) */
        }
        queue_prepare(camera, meshes, part->data_count, 0);
    }
    return 1;
}

/* The kinds of creature about: all of one kind share its file's blocks, so one of each is gone through */
#define CREATURE_KINDS 8
extern ModelInstance entity_models[ENTITY_POOL_SLOT_COUNT]; /* each kind's shadow (entity/entity_pools.c) */
static struct {
    const void *blocks; /* the first of its file's */
    u32 kind;
    u32 seen;           /* the last frame one was about */
    int part, done;     /* 1: its own model, 2: its shadow too */
} creature[CREATURE_KINDS];

static int creatures_ahead(u32 camera) {
    static int on = -1;
    static u32 frame;
    Entity *entity;

    if (on < 0) {
        const char *set = getenv("KF4_VITA_AHEAD_SKINNED");

        on = set == NULL || atoi(set) != 0;
    }
    if (!on) {
        return 1;
    }
    frame++;
    for (entity = active_entities_head; entity != NULL; entity = entity->next) {
        ModelInstance *model = ENTITY_MODEL(entity);
        const void *blocks = NULL;
        u32 kind = entity->params != NULL ? *(const u16 *)entity->params : 0xFFFF; /* (its model file's number) */
        int i, at = 0;

        if (model == NULL || model->parts == NULL) {
            continue;
        }
        for (i = 0; i < model->part_count && blocks == NULL; i++) {
            if (model->parts[i].data_count != 0) {
                blocks = EE_PTR(const void *, model->parts[i].data_addr);
            }
        }
        if (blocks == NULL) {
            continue;
        }
        for (i = 0; i < CREATURE_KINDS && (creature[i].blocks != blocks || creature[i].kind != kind); i++) {
            if (frame - creature[i].seen > frame - creature[at].seen) {
                at = i;
            }
        }
        if (i < CREATURE_KINDS) {
            at = i;
        }
        if (i == CREATURE_KINDS || frame - creature[at].seen > 1) { /* (new, or none was about for a time) */
            creature[at].blocks = blocks;
            creature[at].kind = kind;
            creature[at].part = creature[at].done = 0;
        }
        creature[at].seen = frame;
        if (creature[at].done < 2) {
            if (creature[at].done == 0) {
                if (!parts_ahead(camera, model, RD_VF_FLOAT_SKIN, 0x280, &creature[at].part)) {
                    return 0;
                }
                creature[at].part = 0;
                creature[at].done = 1;
            }
            /* (its kind's shadow: Entity_DrawPoolModels) */
            if ((entity->flags & (1 << 17)) && !parts_ahead(camera, &entity_models[entity->pool_slot_index], RD_VF_SILHOUETTE, 0x5A0, &creature[at].part)) {
                return 0;
            }
            creature[at].done = 2;
            if (getenv("KF4_AHEAD_LOG")) {
                fprintf(stderr, "[ahead] creature %u: ready at frame %u, %d parts, blocks at %#x\n", kind, frame, model->part_count, (u32)EE_WORD(blocks));
            }
        }
    }
    return 1;
}

static void make_ahead(u32 camera) {
    static RdMesh meshes[AHEAD_MESHES];
    static PartMeshes parts[2];
    int i;

    for (i = 0; i < 2; i++) {
        const void *file = map_slots[i].loaded ? map_slot_memory[i].file_base : NULL;

        if (ahead[i].file != file || ahead[i].tag != (u32)map_slots[i].tag) {
            memset(&ahead[i], 0, sizeof(ahead[i]));
            ahead[i].file = file;
            ahead[i].tag = (u32)map_slots[i].tag;
        }
    }
    if (!creatures_ahead(camera)) {
        return;
    }
    for (i = 0; i < 2; i++) {
        int map = i == 0 ? current_map_slot : !current_map_slot;

        while (ahead[map].file != NULL && !ahead[map].done) {
            int end, skinned;
            ModelInstance *model = model_at(map, ahead[map].model, &end, &skinned);
            ModelPart *part;

            if (end) {
                ahead[map].done = 1;
                if (getenv("KF4_AHEAD_LOG")) {
                    fprintf(stderr, "[ahead] map %u: %u blocks, %u KB (%u KB of them records'), %u parts refused\n", ahead[map].tag,
                            ahead[map].blocks, ahead[map].qwords / 64, ahead[map].objects_from / 64, ahead[map].parts_refused);
                }
                break;
            }
            if (model == NULL || model->parts == NULL || ahead[map].part >= model->part_count) {
                ahead[map].model++;
                ahead[map].part = 0;
                ahead[map].block = 0;
                ahead[map].offset = 0;
                continue;
            }
            if (skinned) {
                if (!parts_ahead(camera, model, RD_VF_FLOAT_SKIN, 0x280, &ahead[map].part)) {
                    return;
                }
                ahead[map].part = model->part_count;
                continue;
            }
            if (ahead_over()) {
                return;
            }
            part = (ModelPart *)model->parts + ahead[map].part;
            if (ahead[map].block >= part->data_count) {
                part_list(camera, &parts[map], part->data_count);
                ahead[map].part++;
                ahead[map].block = 0;
                ahead[map].offset = 0;
                continue;
            }
            {
                /* (each block by itself, as rd_meshes_from_blocks would look it up: the same key and hash) */
                ModelPartData *data = EE_PTR(ModelPartData *, part->data_addr);
                u32 key = (u32)EE_WORD(data);
                int count = 0, refused = 0, from = ahead[map].block;

                while (count < AHEAD_MESHES && ahead[map].block < part->data_count) {
                    const char *at = (const char *)data + ahead[map].offset;
                    u32 qwords = *(const u32 *)at & 0xFFFF;

                    meshes[count] = rd_mesh_from_block(at + 0x10, qwords, key + ahead[map].offset, RD_GEN_HASH, RD_VF_PACKED16);
                    if (meshes[count] == 0) {
                        refused = 1;
                        ahead[map].parts_refused++;
                        break;
                    }
                    count++;
                    ahead[map].blocks++;
                    ahead[map].qwords += qwords;
                    if (ahead[map].model < ((MapSlotUnk08 *)map_slots[map].header)->record_count) {
                        ahead[map].objects_from = ahead[map].qwords;
                    }
                    ahead[map].block++;
                    ahead[map].offset += (qwords + 1) * 16;
                }
                if (refused) {
                    ahead[map].block = part->data_count; /* (the part is drawn the PS2's way) */
                }
                if (count == 0) {
                    continue;
                }
                if (!rd_meshes_keep(meshes, (u32)count, AHEAD_KEEP_FRAMES)) {
                    ahead[map].done = 1; /* (enough is held: the rest when it is seen) */
                    break;
                }
                queue_prepare(camera, meshes, count, 0);
                part_add(&parts[map], from, meshes, count);
            }
        }
    }
}

/* (game_loop.c) Play's frame begins: its vblank is the last that was due */
void NativeDraw_FrameBegins(void) {
#ifdef __vita__
    frame_due = port_vita_due_us;
    vita_gs_flow_note("    the game's frame begins", 0);
#endif
}

/* (game_loop.c) Play's frame has all its draws: the renderer is told, and what is not in sight yet is made ready */
void NativeDraw_FrameWhole(void) {
    u32 camera;
    int budget;
#ifdef __vita__
    u32 from;
#endif

    if (!port_native_draw(PORT_ND_ALL)) { /* (no frame of the renderer's is begun then: nothing would ever clear it) */
        next.asked = 0;
        return;
    }
    camera = NativeDraw_CurrentCamera();
    budget = ahead_budget();

#ifdef __vita__
    vita_gs_flow_note("    the game's frame has its draws; time for more, us", budget);
    queue_prepare(camera, NULL, 0, 0);
#endif
    if (budget <= 0) {
        next.asked = 0;
        return;
    }
    until = port_profile_now_ns() + (u64)budget * 1000;
    rd_making_ahead = 1;
#ifdef __vita__
    from = port_hud_us();
#endif
    make_ahead(camera);
    next_map_made();
    rd_making_ahead = 0;
#ifdef __vita__
    /* (time the frame had left, which this gives up as soon as the frame needs it: not the game's work to whoever asks
       whether there is room for the pictures between, vita_gs.cpp's between_room. Beside a passage, the map behind it
       being made ready for seconds, there was none) */
    if (port_hud) {
        port_hud_game_idle_us += port_hud_us() - from;
    }
    vita_gs_flow_note("    ... and what is made ahead is named", (int)waiting());
#endif
}

/* KF4_ENTER_LOG=1: what each step of a map's set-up took (map_load.c calls this after each; NULL: they begin) */
void MapLoad_StepTime(const char *what) {
    static int on = -1;
    static uint64_t from;
    uint64_t now;

    if (on < 0) {
        const char *set = getenv("KF4_ENTER_LOG");

        on = set != NULL && atoi(set) != 0;
    }
    if (!on) {
        return;
    }
    now = port_ticks();
    if (what != NULL) {
        fprintf(stderr, "[enter] %7.2f ms %s\n", (double)(now - from) * 1000.0 / port_ticks_per_second(), what);
    } else {
        fprintf(stderr, "[enter] map %d; made ready: %s, %u blocks and %u KB of textures in %u frames; %d us left of this frame, %u us still to be made\n",
                map_slots[current_map_slot == 0].tag, next.phase == NEXT_DONE ? "all" : "not all", next.blocks, next.kilobytes,
                next.frames, ahead_budget(), waiting());
    }
    from = port_ticks();
}
