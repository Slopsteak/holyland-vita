/* A replacement movie on a PS Vita (port/platform/vita_movie.c): what the renderer shows of it */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const void *pixels;     /* RGBA, in the GPU's memory */
    uint32_t width, height; /* the picture's */
    uint32_t pitch;         /* pixels a row */
    uint32_t number;        /* which of the movie's pictures it is */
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
