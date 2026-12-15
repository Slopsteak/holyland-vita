/* The PS Vita's own sound library, NGS (port/audio/vita_ngs.c) */
#ifndef PORT_AUDIO_VITA_NGS_H
#define PORT_AUDIO_VITA_NGS_H

/* KF4_VITA_NGS_TEST=<in.wav>,<out prefix>: the clip through NGS's reverb with each of its settings, the reverb alone
   written to <out prefix>_<setting>.wav; then the program ends. 0 when it ran. */
int port_vita_ngs_test(const char *spec);

#endif
