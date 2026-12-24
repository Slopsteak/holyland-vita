/* What the DMA thread and the game's thread are at, for the Vita's sampler (KF4_VITA_STAGES=<from vblank>,
   port/platform/vita.c; docs/port/VITA.md, "Where the DMA thread's time goes"): a byte stored as a part of the work
   starts, which a thread on another core reads 10000 times a second. A timer around the same parts reads the clock
   twice at 0.8 us each, which at some thousands of parts a frame is most of what it measures. Nothing on other hosts. */
#ifndef PORT_STAGE_H
#define PORT_STAGE_H

/* the DMA thread's (the names: vita.c's dma_stage_names, in this order) */
enum {
    ST_IDLE,     /* waiting for work */
    ST_DMAC,     /* walking a chain, other work */
    ST_VIF1,     /* VIF1's codes and unpacking */
    ST_VU1,      /* a VU1 program */
    ST_GIF,      /* the GIF's paths (gs.c), before the renderer */
    ST_NAMING,   /* naming uploads (known_uploads.h) */
    ST_READER,   /* the renderer's packet reader and registers */
    ST_FETCH,    /* a native draw: its record and its matrices */
    ST_MESH,     /* its meshes found or made */
    ST_CULL,     /* the out-of-view tests, and a mesh left out */
    ST_REGS,     /* a run's register writes */
    ST_SETUP,    /* a run's set-up from the registers */
    ST_APPLY,    /* the set-up given to the chip */
    ST_UNIFORMS, /* a draw's uniforms */
    ST_DRAW,     /* the draw call */
    ST_SKINNED,  /* a skinned model's draw, what is not one of the parts above */
    ST_PRIMS,    /* the primitives kept, drawn */
    ST_UPLOADS,  /* uploads, the texture store, copies inside the GS's memory */
    ST_SCENE,    /* a scene begun or ended */
    ST_VSYNC,    /* the GS's vsync: the frame shown */
    ST_RECORD,   /* a native draw's record and meshes fetched (rd_fetch) */
    ST_BIND,     /* a run's texture found */
    ST_BIND_SIG, /* ... by what its blocks hold, after an upload */
    ST_LEAVE,    /* a mesh out of view: its registers written */
    ST_TEXW,     /* TEX0 written: the palette it loads, named */
    ST_PLANES,   /* the view's planes, made or found unchanged */
    ST_SURFACE,  /* the buffer a draw goes into, found */
    ST_BETWEEN,  /* a picture between two frames, drawn from the frame's kept draws (--frame-rate 60) */
    ST_HASH,     /* an upload named by its bytes: hashed */
    ST_STORE,    /* the texture store given uploads, copies and palettes (the GS's memory written) */
    ST_DECODE,   /* a texture not seen before: its texels read out of the uploads */
    ST_KEEP,     /* ... and put into the chip's memory */
    ST_WATER,    /* the reflection's water: its corners worked out (draw_ripple) */
    ST_COUNT
};

/* the game's thread's */
enum {
    GST_WORK,    /* the game's code */
    GST_DMA,     /* waiting for the DMA thread in the port's calls (the game's own loops on a channel count as its work) */
    GST_VBLANK,  /* asleep until a vblank */
    GST_SOUND,   /* the sound chip, when it has the game's clock */
    GST_LISTS,   /* native draws: a part's meshes found (rd_meshes_from_blocks) */
    GST_PARSE,   /* ... and made from a block not seen before */
    GST_COUNT
};

#ifdef __vita__
extern volatile unsigned char port_stage_dma, port_stage_game;
/* The counts on the screen (KF4_VITA_HUD=1; docs/port/VITA.md, "The counts on the screen"): what each thread's time
   went to, in microseconds, which the renderer reads once a second. The clock is read only while they are shown. */
extern int port_hud;
extern volatile uint32_t port_hud_game_idle_us; /* the game's thread: asleep until a vblank, or waiting for the DMA thread */
extern volatile uint32_t port_hud_dma_work_us;  /* the DMA thread: at work */
uint32_t port_hud_us(void);
extern volatile uint32_t port_vita_due_us; /* when the last vblank was due, by port_hud_us (port/platform/kernel.c) */
#define PORT_STAGE(n) ((void)(port_stage_dma = (n)))
#define PORT_STAGE_IN(n)                    \
    unsigned char stage_was_ = port_stage_dma; \
    port_stage_dma = (n)
#define PORT_STAGE_OUT() ((void)(port_stage_dma = stage_was_))
#define PORT_GAME_STAGE_IN(n)                    \
    unsigned char game_stage_was_ = port_stage_game; \
    port_stage_game = (n)
#define PORT_GAME_STAGE_OUT() ((void)(port_stage_game = game_stage_was_))
#else
#define PORT_STAGE(n) ((void)0)
#define PORT_STAGE_IN(n) ((void)0)
#define PORT_STAGE_OUT() ((void)0)
#define PORT_GAME_STAGE_IN(n) ((void)0)
#define PORT_GAME_STAGE_OUT() ((void)0)
#endif

#ifdef __cplusplus
/* the game's thread at `n` until the end of the block */
struct PortGameStage {
#ifdef __vita__
    unsigned char was = port_stage_game;
    explicit PortGameStage(unsigned char n) { port_stage_game = n; }
    ~PortGameStage() { port_stage_game = was; }
#else
    explicit PortGameStage(unsigned char) {}
    ~PortGameStage() {}
#endif
    PortGameStage(const PortGameStage &) = delete;
};
#endif

#endif
