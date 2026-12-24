/* The PS Vita's renderer (port/gs/vita/vita_gs.cpp, docs/port/VITA.md): the GS's input drawn by the Vita's own
   graphics chip through GXM. Called by port/platform/gs.c, on the DMA controller's thread alone. */
#ifndef PORT_GS_VITA_VITA_GS_H
#define PORT_GS_VITA_VITA_GS_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VITA_GS_WIDTH 960
#define VITA_GS_HEIGHT 544

/* Opens the screen and compiles the first shaders. 0: no renderer (the reason is in the log) */
int vita_gs_open(void);
/* --stats: the renderer times its parts (it reads the clock for nothing else) */
void vita_gs_timed(int timed);
void vita_gs_close(void);
/* A GIF transfer, as port_gs_gif has it (with the known uploads named: port/gs/shared/known_uploads.h) */
void vita_gs_gif(int path, const void *data, size_t bytes);
/* All the data left of the IMAGE tag the path is in the middle of, `qwords` of it, as the values of the port's register
   0x7A that stand for it (port/gs/shared/known_uploads.h's pcr_known_uploads_name_data), in place of vita_gs_gif with
   that data */
void vita_gs_gif_image_known(int path, const uint64_t *values, size_t count, uint32_t qwords);
/* The game's read of the GS's FIFO after a local to host transfer */
/* PATH1's packet when it is one PACKED tag of `count` A+D registers with EOP and no PRE, whole: the tag's qword and
   the registers' (vita_gs_gif(1, ...) for it, without the walk) */
void vita_gs_registers(const uint64_t *packet, size_t count);
void vita_gs_read_fifo(void *dst, uint32_t qwords);
/* A vblank: privileged is the GS's privileged registers (PMODE at 0, DISPFB1 at 0x70, DISPFB2 at 0x90) */
void vita_gs_vsync(const uint64_t *privileged, uint64_t vblank);
/* (the DMA controller's thread, with no work) the loading screen, while the game's vblanks have stopped */
void vita_gs_idle(void);
/* (the DMA controller's thread, with no work) makes some of what the game named to be made ready; 0: nothing to do, or no
   time for it before the next vblank. vita_gs_ahead_waiting (any thread): about how long all that waits will take, in us */
int vita_gs_ahead_idle(void);
void vita_gs_flow_note(const char *what, int a); /* (any thread) a line of KF4_VITA_FLOW's timeline; what: kept as it is */
unsigned int vita_gs_ahead_waiting(void);
/* A system dialog is up (1) or gone (0): from the next vblank the renderer draws it over the game's last picture, each
   vblank, until it has gone (port/platform/vita_save_dialog.c) */
void vita_gs_dialog(int up);
/* The counts on the screen (KF4_VITA_HUD=1) left out of the frames drawn from here on, or drawn again: for the vblanks
   before a picture of the screen is written (--dump-frames) */
void vita_gs_hud_hide(int hide);
/* The picture on the screen now, VITA_GS_WIDTH x VITA_GS_HEIGHT pixels of R, G, B, A bytes (waits for the chip) */
void vita_gs_read_screen(uint32_t *rgba);
/* The --native-draw kinds it takes (port/include/port/host.h's PORT_ND_*) */
int vita_gs_native_kinds(void);
/* whether the menus' models are drawn whole (port/include/port/menu_model.h) */
int vita_gs_menu_models(void);
/* (any thread) 1 while no frame of the last few shown had any of the reflection's water in sight (port_reflection_unseen) */
int vita_gs_water_unseen(void);
void vita_gs_print_stats(FILE *out);
void vita_gs_print_ahead(void); /* (KF4_VITA_SIZE_LOG, KF4_AHEAD_LOG: at the end of a run) */

#ifdef __cplusplus
}
#endif

#endif
