/* Myu's Ring, King's Field - The Ancient City+'s (docs/port/PLUS.md): the one item of the game no one can come by, 354, a
   ring whose name was left in Japanese and which does nothing, finished: a name, a description, a slow rise of MP, and a
   model that can lie in the world, made from the menus' one and added to the Treasury's map. Everything is made from the
   disc's own files. In New Game Plus the Treasury's chest holds it, where the King's Map was (game/plus.c). */
#ifndef PORT_PLUS_RING_H
#define PORT_PLUS_RING_H

#ifdef __cplusplus
extern "C" {
#endif

/* The disc's files changed, as a mod's are: after the disc opens and its fixes, before the mods */
void port_plus_ring_apply(void);

/* The title screen's logo from title_logo1.tm2 and title_logo2.tm2 in a folder, when both are there
   (tools/make_vita_livearea.py --logo makes them; the Vita's package has them in title/) */
void port_plus_logo_apply(const char *folder);

#ifdef __cplusplus
}
#endif

#endif
