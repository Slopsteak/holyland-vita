/* A replacement movie on a PS Vita (port/platform/vita_movie.c): what the renderer shows of it */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const void *pixels;     /* YUV 4:2:0, the Y plane then the U and V pixels in pairs, in the GPU's memory */
    uint32_t width, height; /* the picture's, without the decoder's padding to whole macroblocks */
    uint32_t pitch, rows;   /* in memory: pixels a row, and rows (padded to 16) */
    float shape;            /* width over height as shown (the MP4's display size: its pixels may not be square) */
    uint32_t number;        /* how many pictures the player has given so far, this one the last */
} PortVitaMovieFrame;

/* 1 while a replacement plays and has a picture to show in place of the game's, with it in *frame */
int port_vita_movie_frame(PortVitaMovieFrame *frame);
/* The renderer drew a picture of it; once that is done (sceGxmFinish) with no movie left, released, which frees the
   pictures' memory of a movie that has ended since. */
void port_vita_movie_drawn(void);
void port_vita_movie_released(void);
int port_vita_movie_in_gpu(void);

#ifdef __cplusplus
}
#endif
