/* The PS Vita's side of the host (port/platform/vita.c; docs/port/VITA.md): built there only. */
#ifndef PORT_VITA_H
#define PORT_VITA_H

#include <stddef.h>
#include <stdint.h>

/* the data folder: the disc image (kf4.iso), args.txt, log.txt, settings and saves */
#define PORT_VITA_DATA "ux0:data/holyland"

/* First in main: the options from args.txt, what is printed into log.txt, the clocks */
void port_vita_start(int *argc, char ***argv);

/* Each vblank: the system's timers for a dark screen, the lock and standby start again (they pause the program) */
void port_vita_stay_awake(void);

/* Counted each time a picture is given to the screen (the renderer, a movie's pictures, the error dialog): the
   freeze watch's beat */
extern volatile uint32_t port_vita_flips;

/* Counted at each of the game's pad reads and each scene drawn: a game that reads the pad and draws nothing waits for the
   player (paused), and is no freeze */
extern volatile uint32_t port_vita_pad_reads, port_vita_scenes;
/* the renderer's waits for the screen's buffers and the chip since the game's last vblank (port/platform/kernel.c) */
extern uint32_t port_vita_screen_waited_us;
int port_vita_lets_go(void); /* 0 with KF4_VITA_LATE=1, a test: late for ever, as it was */

/* The CPU's clock now: a plugin (PSVshell) can change it while the program runs */
int port_vita_mhz(void);

/* The memory left, printed */
void port_vita_print_memory(const char *when);

/* A zeroed block of main memory, aligned (a power of two, 4 KB or more), never freed; NULL if there is none */
void *port_vita_alloc(const char *name, size_t size, size_t alignment);

/* The part of the first thread's stack that the EE threads' stacks are cut from (port/platform/fiber.c), which the
   thread itself does not reach; NULL if the stack is smaller than asked for */
unsigned char *port_vita_fiber_stacks(size_t *size);

/* The program's segment `index` in memory; 0 when there is no such segment */
int port_vita_segment(int index, uintptr_t *start, uintptr_t *end);

#endif
