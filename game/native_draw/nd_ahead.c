/* nd_ahead.c: PC-only. A loaded map's models made ready before they are seen.

   A model's blocks are parsed the first time it is drawn, and put in the chip's memory then. On a Vita that made
   the frames in which much of a map came into view at once 110 to 250 ms long: walking into the next map, or
   turning round in one just entered. Here the maps' records' and plain objects' models are gone through a few at
   a time, in the frames after their map is loaded, and what each of those draws would make is made
   (docs/port/VITA.md, "Models made ready ahead"). Nothing is drawn by it: the draw it queues
   (RD_PROGRAM_PREPARE) only names the meshes, and one that is seen first is made at once, as ever.

   KF4_VITA_AHEAD=us: the time a frame for it on the game's thread (1500); 0: none. KF4_AHEAD_LOG=1 says when a map
   is done. */
#include "common.h"
#include "model/model.h"
#include "map/map.h"
#include "collision/collision.h"
#include "map_object/map_object.h"
#include "gfx/gs.h"
#include "port/profile.h"
#include "port/render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void Packet_BeginGsRegisters(void);
void Packet_AddGsRegister(int reg, s64 value);
void Packet_EndGsRegisters(void);

extern MapSlot map_slots[];
extern MapSlotMemory map_slot_memory[2];
extern int current_map_slot;
extern MapObject map_slot_objects[][0x200];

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

/* The model at place `index` of a map's list: NULL for one left out; *end set past the last */
static ModelInstance *model_at(int map, int index, int *end) {
    MapSlot *slot = &map_slots[map];
    MapSlotUnk08 *header = (MapSlotUnk08 *)slot->header;
    int records = header->record_count;

    *end = 0;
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

        if (object->definition == NULL || object->definition->model_index == 0xFFFF || (MAP_OBJECT_DEF_WORD(object) & 0x100)) {
            return NULL; /* (no model, or a skinned one) */
        }
        return object->model;
    }
    *end = 1;
    return NULL;
}

/* Once a frame, after its first camera is known (native_draw.c) */
void NativeDraw_MakeAhead(u32 camera) {
    static RdMesh meshes[AHEAD_MESHES];
    static int budget = -1;
    u64 until = 0;
    int i;

    if (budget < 0) {
        const char *us = getenv("KF4_VITA_AHEAD");

#ifdef __vita__
        budget = us ? atoi(us) : 1500;
#else
        budget = us ? atoi(us) : 0;
#endif
    }
    for (i = 0; i < 2; i++) {
        const void *file = map_slots[i].loaded ? map_slot_memory[i].file_base : NULL;

        if (ahead[i].file != file || ahead[i].tag != (u32)map_slots[i].tag) {
            memset(&ahead[i], 0, sizeof(ahead[i]));
            ahead[i].file = file;
            ahead[i].tag = (u32)map_slots[i].tag;
        }
    }
    if (budget <= 0) {
        return;
    }
    for (i = 0; i < 2; i++) {
        int map = i == 0 ? current_map_slot : !current_map_slot;

        while (ahead[map].file != NULL && !ahead[map].done) {
            int end;
            ModelInstance *model = model_at(map, ahead[map].model, &end);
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
            if (until == 0) {
                until = port_profile_now_ns() + (u64)budget * 1000;
            } else if (port_profile_now_ns() >= until) {
                return;
            }
            part = (ModelPart *)model->parts + ahead[map].part;
            if (ahead[map].block >= part->data_count) {
                ahead[map].part++;
                ahead[map].block = 0;
                ahead[map].offset = 0;
                continue;
            }
            {
                /* (each block by itself, as rd_meshes_from_blocks would look it up: the same key and hash) */
                ModelPartData *data = EE_PTR(ModelPartData *, part->data_addr);
                u32 key = (u32)EE_WORD(data);
                int count = 0, refused = 0;
                RdDraw d;
                u64 value;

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
                memset(&d, 0, sizeof(d));
                d.kind = RD_KIND_MAP_RECORD;
                d.program = RD_PROGRAM_PREPARE;
                d.camera = camera;
                value = rd_draw(&d, meshes, (u32)count);
                if (value != 0) {
                    Packet_BeginGsRegisters();
                    Packet_AddGsRegister(PORT_GS_REG_NATIVE_DRAW, (s64)value);
                    Packet_EndGsRegisters();
                }
            }
        }
    }
}
