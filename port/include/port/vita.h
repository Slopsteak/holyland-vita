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
/* How late the game was by its clock at its last vblank, in microseconds; 0: on time (port/platform/kernel.c) */
extern int port_vita_late_us;
/* The memory card (port/platform/vita_card.c): it can take seconds to take a write, so what the game writes while it is
   played is written by a thread of its own.
   port_vita_card_start: the thread, and what is printed to stderr into `log` by it.
   port_vita_write_later: the file replaced by `data` (malloc'd; freed here) when the card gets to it, and 1; 0 when it
   cannot be, and data is still the caller's. One asked for again before it was written is written once.
   port_vita_card_finish: waits until all is written, at most `ms` (before the program ends, or a file is read back): 1;
   0 when the card did not take it in time. */
void port_vita_card_start(const char *log);
int port_vita_write_later(const char *path, void *data, size_t size);
int port_vita_card_finish(unsigned ms);

/* A turn of a loop that waits for another thread: one in `turns` (about half a millisecond of them) sleeps a moment, so
   that a thread of a lower priority, which the Vita gives no core while a higher one is busy on it, has its turn */
void port_vita_spun(unsigned turns);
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
