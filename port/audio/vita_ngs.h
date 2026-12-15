/* The PS Vita's own sound library, NGS (port/audio/vita_ngs.c) */
#ifndef PORT_AUDIO_VITA_NGS_H
#define PORT_AUDIO_VITA_NGS_H

/* KF4_VITA_NGS_TEST=<in.wav>,<out prefix>: the clip through NGS's reverb with each of its settings, the reverb alone
   written to <out prefix>_<setting>.wav; then the program ends. 0 when it ran. */
int port_vita_ngs_test(const char *spec);

/* In the game (port/audio/output.c): the SPU2's reverbs made by NGS, the reverb's output a buffer of `frames` late.
   0 when it is on; KF4_VITA_NGS_REVERB=0 leaves the SPU2's own reverb. */
int port_vita_ngs_reverb_start(int frames);
/* sceSdSetEffectAttr's mode for a core (port/audio/sd.c) */
void port_vita_ngs_reverb_mode(int core, int mode);
/* a buffer made: the reverb of the one before added to it, and its own reverb's input taken (from the SPU2's frame
   `first_frame`) */
#include <stdint.h>
void port_vita_ngs_reverb_buffer(int16_t *out, uint64_t first_frame);

#endif
