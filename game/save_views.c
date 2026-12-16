/* save_views.c: PC-only, a tool for choosing the save points' pictures (docs/port/VITA.md, "The save points'
   pictures"). KF4_SAVE_VIEWS=MAP[:N],MAP[:N],...: stops, visited in turn. At each, once the game is in play, the player
   is teleported to the map's start; there the save points in it (map objects of kind 20, the statues) are listed in
   the log, and the player is put a few steps from the N'th of them (0 when N is not given), on the side of the map's
   start, facing it. The HUD fades when idle and the counts on the screen are left off (for this run only). In <data folder>/save_views/, looked for every 15
   frames and taken away when found, a file named:
   - "grab": the picture on the screen (on a Vita) is written there as grab_MAP_K.raw (R, G, B, A bytes, 960 x 544),
     and the player's place and view in grab_MAP_K.txt and the log;
   - "next", "back", "again": to the next stop, the one before, or this one from its start;
   - "turn": this one again, standing a quarter of the way further round the statue;
   - "clear": the enemies near the statue put to death.
   KF4_SAVE_GRAB=1, with no stops: only "grab", wherever the player is. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "collision/collision.h"
#include "entity/entity.h"
#include "map/map.h"
#include "model/model.h"
#include "player/player.h"
#include "ui/message.h"
#include "port/extras.h"
#include "port/hud_fade.h"
#include "port/platform.h"
#include "port/quicksave.h"
#include "port/settings.h"

#include "port/teleport.h"

#ifdef __vita__
#include <psp2/io/stat.h>
void port_screen_grab(const char *path); /* (port/platform/gs.c: on the renderer's thread) */
#endif

extern PlayerState player_state;
extern MapSlot map_slots[];
extern int current_map_slot;
extern MapObject map_slot_objects[][0x200];
extern s32 map_object_counts[2];
extern Entity entity_pool[][0x80];
extern int map_spawn_counts[2];

const char *Quick_WhyNotInPlay(void); /* (game/quicksave.c) */
int Collision_FindFloorBelow(f32 reach, void *point_arg);

#define SAVE_POINT_KIND 20
#define STEPS_AWAY 700.0f /* from the statue: room to see it whole */

#define MAX_STOPS 64
static int stops[MAX_STOPS][2], stop_count = -1, stop; /* the maps and statues to visit, in turn; which now */
static int target = -1, wanted; /* stops[stop]: the map and its statue to stand at */
static int map_now = -1, frames, listed, moved, grabs, sent;
static int quarter;
static float goal[3], start[3], statue[3]; /* where the player was sent, and where he stood before; moved_at: the frame */
static int moved_at; /* "turn": the side stood on, a quarter of the way round the statue each time */

/* 1 when <data folder>/save_views/<name> was there: it is taken away */
static int taken(const char *name) {
    char path[512];
    FILE *f;

    snprintf(path, sizeof(path), "%s/save_views/%s", port_data_dir(), name);
    f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    fclose(f);
    remove(path);
    return 1;
}

static void go_to(int which) {
    stop = which;
    target = stops[stop][0];
    wanted = stops[stop][1];
    sent = listed = moved = 0;
    frames = 0;
    map_now = -1;
    fprintf(stderr, "[save views] stop %d of %d: map %03d, save point %d\n", stop + 1, stop_count, target, wanted);
}

static int start_side(const MapObject *o, float *x, float *z) {
    /* the map's start (MapSlotUnk08's player_start: read by the teleport as place 0), else the player as he is */
    (void)o;
    *x = player_state.position.x;
    *z = player_state.position.z;
    return 1;
}

static void list_and_move(int map) {
    int slot = current_map_slot & 1, i, n = 0;

    for (i = 0; i < map_object_counts[slot]; i++) {
        const MapObject *o = &map_slot_objects[slot][i];
        const float *p;

        if (o->definition == NULL || o->source == NULL || !(o->state_flags & MAP_OBJECT_IN_USE) ||
            o->definition->kind != SAVE_POINT_KIND) {
            continue;
        }
        p = &o->source->position.x;
        {
            /* (the area's name the save list shows: its message, MapObject_UpdateSavePoint) */
            const int area = MAP_OBJECT_WORDS(o)->kind_param_0;
            char name[64];
            size_t k = 0;

            if (area >= 0 && area < 0x1000) {
                const u16 *text = (const u16 *)Message_GetText(area);

                for (; text != NULL && k + 1 < sizeof(name) && *text != 0xFFFF; text++) {
                    if (*text == 0x8000) {
                        name[k++] = ' ';
                    } else if (*text >= 0x0800 && *text <= 0x0800 + 0x5E) {
                        name[k++] = (char)(*text - 0x0800 + 0x20);
                    } else {
                        break;
                    }
                }
            }
            name[k] = '\0';
            fprintf(stderr, "[save views] map %03d: save point %d (object %d) at %.1f %.1f %.1f, turned %.3f, area %d \"%s\"\n",
                    map, n, i, p[0], p[1], p[2], o->source->rotation.y, area, name);
        }
        if (n == wanted && !moved) {
            float sx, sz, dx, dz, d, to[3];

            start_side(o, &sx, &sz);
            dx = sx - p[0];
            dz = sz - p[2];
            d = sqrtf(dx * dx + dz * dz);
            if (d < 1.0f) {
                dx = 0.0f;
                dz = 1.0f;
                d = 1.0f;
            }
            {
                const float c = cosf(quarter * 1.5707963f), sn = sinf(quarter * 1.5707963f), rx = dx * c - dz * sn;

                dz = dx * sn + dz * c;
                dx = rx;
            }
            /* the first of 8 directions round it, from that one, with a floor near the statue's height a few
               steps out (nearer when none is): not the far side of a wall's emptiness */
            {
                static const float distances[] = {STEPS_AWAY, STEPS_AWAY * 0.7f, STEPS_AWAY * 0.45f};
                const float base = atan2f(dx, dz);
                int k, a, found = 0;

                to[0] = p[0];
                to[1] = p[1] - 300.0f;
                to[2] = p[2];
                for (k = 0; k < 3 && !found; k++) {
                    for (a = 0; a < 8 && !found; a++) {
                        f32 point[4] = {p[0] + sinf(base + a * 0.7853982f) * distances[k], p[1] - 600.0f,
                                        p[2] + cosf(base + a * 0.7853982f) * distances[k], 0.0f};

                        if (Collision_FindFloorBelow(1200.0f, point)) {
                            to[0] = point[0];
                            to[1] = COLLISION_RESULT->point[1] - 50.0f;
                            to[2] = point[2];
                            found = 1;
                        }
                    }
                }
                if (!found) {
                    fprintf(stderr, "[save views] no floor found round save point %d: standing on it\n", n);
                }
            }
            moved = 1;
            memcpy(statue, p, sizeof(statue));
            goal[0] = to[0];
            goal[1] = to[1];
            goal[2] = to[2];
            moved_at = frames;
            memcpy(start, &player_state.position.x, sizeof(start));
            port_quick_request_teleport(map, to, atan2f(p[0] - to[0], p[2] - to[2]), "save point", 0);
            fprintf(stderr, "[save views] to save point %d, standing at %.1f %.1f\n", n, to[0], to[2]);
        }
        n++;
    }
    if (n == 0) {
        fprintf(stderr, "[save views] map %03d: no save point\n", map);
    }
    for (i = 0; i < map_spawn_counts[slot]; i++) {
        const Entity *e = &entity_pool[slot][i];

        if (e->params != NULL && e->spawn_info != NULL) {
            fprintf(stderr, "[save views] map %03d: spawn %d: type %d at %.0f %.0f%s\n", map, i, e->params->entity_type,
                    e->spawn_info->spawn_x, e->spawn_info->spawn_z, (e->flags & ENTITY_FLAG_LIVE) ? ", live" : "");
        }
    }
}

static void grab(int map) {
    char path[512], base[512];
    FILE *f;

    if (!taken("grab")) {
        return;
    }
    snprintf(base, sizeof(base), "%s/save_views/grab_%03d_%d", port_data_dir(), map, grabs++);
#ifdef __vita__
    snprintf(path, sizeof(path), "%s.raw", base);
    port_screen_grab(path);
#endif
    snprintf(path, sizeof(path), "%s.txt", base);
    f = fopen(path, "w");
    if (f != NULL) {
        fprintf(f, "map %d\nposition %.3f %.3f %.3f\nrotation %.5f %.5f %.5f\n", map, player_state.position.x,
                player_state.position.y, player_state.position.z, player_state.rotation.x, player_state.rotation.y,
                player_state.rotation.z);
        fclose(f);
    }
    fprintf(stderr, "[save views] grabbed %s: map %03d at %.1f %.1f %.1f, heading %.4f, look %.4f\n", base, map,
            player_state.position.x, player_state.position.y, player_state.position.z, player_state.rotation.y,
            player_state.rotation.x);
}

/* (port/platform/vita_savedata.c, as a save is written) the map whose save point the player is at: of the save points
   of both loaded maps, the nearest (a statue by a map's edge can be the next map's); -1: none within 4000 */
int SaveViews_StatueMap(void) {
    int slot, i, map = -1;
    float best = 4000.0f * 4000.0f;

    for (slot = 0; slot < 2; slot++) {
        if (!map_slots[slot].loaded) {
            continue;
        }
        for (i = 0; i < map_object_counts[slot]; i++) {
            const MapObject *o = &map_slot_objects[slot][i];
            float dx, dz;

            if (o->definition == NULL || o->source == NULL || o->definition->kind != SAVE_POINT_KIND) {
                continue;
            }
            dx = o->source->position.x - player_state.position.x;
            dz = o->source->position.z - player_state.position.z;
            if (dx * dx + dz * dz < best) {
                best = dx * dx + dz * dz;
                map = map_slots[slot].tag;
            }
        }
    }
    return map;
}

/* (port/gs/vita, the performance recording: each vblank) the map the player is in, and x, z and heading in xzh */
int SaveViews_Where(float *xzh) {
    xzh[0] = player_state.position.x;
    xzh[1] = player_state.position.z;
    xzh[2] = player_state.rotation.y;
    return map_slots[current_map_slot & 1].tag;
}

/* "clear": the enemies within 4000 of the statue put to death (a boss in front of it: the Widda Queen) */
static void clear_near(void) {
    int slot = current_map_slot & 1, i;

    for (i = 0; i < map_spawn_counts[slot]; i++) {
        Entity *e = &entity_pool[slot][i];
        float dx, dz;

        if (e->model == NULL || e->params == NULL || !(e->flags & ENTITY_FLAG_LIVE) || e->hit_points == 0) {
            continue;
        }
        dx = e->model->position[0] - statue[0];
        dz = e->model->position[2] - statue[2];
        if (dx * dx + dz * dz > 4000.0f * 4000.0f) {
            continue;
        }
        fprintf(stderr, "[save views] clear: entity %d (type %d, %d HP) at %.0f %.0f\n", i, e->params->entity_type,
                e->hit_points, e->model->position[0], e->model->position[2]);
        e->hit_points = 0;
    }
}

/* (FrameInterp_BeginFrame: each frame of the play's loop) */
void SaveViews_Update(void) {
    int map;

    if (stop_count < 0) {
        /* KF4_SAVE_VIEWS=MAP[:N],MAP[:N],... */
        const char *s = getenv("KF4_SAVE_VIEWS");

        stop_count = 0;
        while (s != NULL && *s && stop_count < MAX_STOPS) {
            char *end;

            stops[stop_count][0] = (int)strtol(s, &end, 10);
            stops[stop_count][1] = *end == ':' ? (int)strtol(end + 1, &end, 10) : 0;
            stop_count++;
            s = *end == ',' ? end + 1 : end;
            if (*s && *s != ',' && (*s < '0' || *s > '9')) {
                break;
            }
        }
        if (stop_count > 0) {
#ifdef __vita__
            char path[512];

            snprintf(path, sizeof(path), "%s/save_views", port_data_dir());
            sceIoMkdir(path, 0777);
#endif
            port_hud_fade_for_run(PORT_HUD_FADE_HIDE); /* (not the player's setting: it stayed on after the pictures) */
            port_extra_set(PORT_EXTRA_PERFORMANCE, 0); /* (the counts: for this run only) */
            go_to(0);
        }
    }
    if (stop_count == 0) {
        /* KF4_SAVE_GRAB=1 alone: only "grab", wherever the player plays (a picture of a fault, say) */
        static int grab_only = -1;

        if (grab_only < 0) {
            grab_only = getenv("KF4_SAVE_GRAB") != NULL;
#ifdef __vita__
            if (grab_only) {
                char path[512];

                snprintf(path, sizeof(path), "%s/save_views", port_data_dir());
                sceIoMkdir(path, 0777);
            }
#endif
        }
        if (grab_only && Quick_WhyNotInPlay() == NULL && ++frames % 15 == 0) {
            grab(map_slots[current_map_slot & 1].tag);
        }
        return;
    }
    if (Quick_WhyNotInPlay() != NULL) {
        return;
    }
    map = map_slots[current_map_slot & 1].tag;
    if (frames % 15 == 0) {
        grab(map);
        /* (the next stop, the one before, or this one again from its start) */
        if (taken("next")) {
            quarter = 0;
            go_to((stop + 1) % stop_count);
        } else if (taken("back")) {
            quarter = 0;
            go_to((stop + stop_count - 1) % stop_count);
        } else if (taken("again")) {
            go_to(stop);
        } else if (taken("clear")) {
            clear_near();
        } else if (taken("turn")) {
            quarter = (quarter + 1) % 4;
            go_to(stop);
        }
    }
    frames++;
    if (map != target || !sent) {
        if (!sent && frames > 30) {
            sent = 1;
            frames = 0;
            if (!port_teleport_request(target, 0)) {
                fprintf(stderr, "[save views] no map %d\n", target);
            }
        }
        return;
    }
    if (map != map_now) {
        map_now = map;
        frames = 1;
    }
    if (frames == 30 && !listed) {
        listed = 1;
        list_and_move(map);
    }
    if (moved == 1 && frames > moved_at + 30 && frames % 10 == 0) {
        /* a map's script can put the player back where it starts him after the teleport's load (map 99's opening
           scene, behind its door): for 30 s, while he is there, he is put at the statue as he stands */
        const float dx = player_state.position.x - start[0], dz = player_state.position.z - start[2];

        if (frames > moved_at + 900) {
            moved = 2;
        } else if (dx * dx + dz * dz < 150.0f * 150.0f) {
            player_state.position.x = goal[0];
            player_state.position.y = goal[1];
            player_state.position.z = goal[2];
            port_quick_moved(&player_state.position.x);
            fprintf(stderr, "[save views] the player was back at %.1f %.1f: put at %.1f %.1f\n", dx + start[0],
                    dz + start[2], goal[0], goal[2]);
        }
    }
}
