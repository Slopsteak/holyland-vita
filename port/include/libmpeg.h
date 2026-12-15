/*
 * port/include/libmpeg.h
 *
 * libmpeg for the PC port (port/sdk/libmpeg.c): the movies' video decoded on the PC, behind the
 * calls the movie player makes.
 */
#ifndef SCE_LIBMPEG_LIBMPEG_H
#define SCE_LIBMPEG_LIBMPEG_H

#include <stdint.h>

typedef struct {
    int width, height, frameCount;
    int64_t pts, dts;
    int64_t flags;
    int64_t pts2nd, dts2nd;
    int64_t flags2nd;
    void *sys;
} sceMpeg;

/* what a callback is handed: each record starts with the type (sceMpegCbType) */
typedef struct {
    int type;
} sceMpegCbData;

/* a stream callback's (type 6): one PES packet of the stream, still in the read ring */
typedef struct {
    int type;
    unsigned char *header;
    unsigned char *data;
    unsigned int len;
    int64_t pts, dts;
} sceMpegCbDataStr;

/* the time stamp callback's (type 5): it fills in the times of the picture being decoded */
typedef struct {
    int type;
    int64_t pts, dts;
} sceMpegCbDataTimeStamp;

typedef int (*sceMpegCallback)(sceMpeg *mp, void *cbdata, void *anyData);

void sceMpegInit(void);
int sceMpegCreate(sceMpeg *mp, void *work_area, int size);
int sceMpegDelete(sceMpeg *mp);
void sceMpegReset(sceMpeg *mp);
sceMpegCallback sceMpegAddCallback(sceMpeg *mp, int type, sceMpegCallback func, void *data);
int sceMpegAddStrCallback(sceMpeg *mp, int type, int ch, sceMpegCallback func, void *data);
int sceMpegDemuxPssRing(sceMpeg *mp, void *buf, int size, void *ring, int ring_size);
int sceMpegGetPicture(sceMpeg *mp, void *rgb32, int mbcount);
int sceMpegIsEnd(sceMpeg *mp);
int sceMpegIsRefBuffEmpty(sceMpeg *mp);
void sceMpegSetDecodeMode(sceMpeg *mp, int ni, int np, int nb);

/* The port's movie player uploads row-major RGBA. Other callers default to libmpeg's macroblock order. */
void port_mpeg_set_linear_output(sceMpeg *mp, int linear);

/* The disc movie's 48 kHz stereo PCM, in SPU2 input order. The caller owns the returned buffer. */
uint8_t *port_mpeg_load_pcm(uint32_t lsn, uint32_t file_size, uint32_t *pcm_size);

/* The same, read by a thread of its own as the movie plays: back once the first second of it is there (NULL if the
   file has no such sound). `*have` is the count of its bytes read so far, which that thread moves on (read it as an
   atomic); `played` is the count the sound has taken, which the reading keeps ten seconds in front of. The caller
   owns the buffer, and frees it after port_mpeg_stream_pcm_end, which stops the thread.
   (A PS Vita reads the whole of a movie's file in 7 s: port_mpeg_load_pcm is that long a black screen there.) */
uint8_t *port_mpeg_stream_pcm(uint32_t lsn, uint32_t file_size, uint32_t *pcm_size, const uint32_t **have,
                              const uint32_t *played);
void port_mpeg_stream_pcm_end(void);

/* A replacement movie (port/platform/vita_movie.c on a PS Vita; nothing elsewhere): a mod's movies/<NAME>.mp4 for
   the movie `path` names, decoded by the Vita's video hardware and shown over the screen in place of the game's
   pictures, picture for picture. The game's player runs as it is (its sound, its timing, its end, a skip): it calls
   these from gfx/movie.c. */
void port_movie_replace_open(const char *path);
void port_movie_replace_close(void);
/* the player's vblank handler: the picture `picture` (the slot sceMpegGetPicture was given) is put on the screen */
void port_movie_replace_showing(const void *picture);
/* 1 while a replacement plays (the game's pictures are then not converted to colours: nobody sees them) */
int port_movie_replace_active(void);
/* The number (from 0) of the picture sceMpegGetPicture last put into `rgb32`, or -1 */
int port_mpeg_picture_number(const void *rgb32);

#endif /* SCE_LIBMPEG_LIBMPEG_H */
