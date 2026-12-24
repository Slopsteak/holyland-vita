/* Finer sign pictures (port/platform/signs.c): the game shows a sign, gravestone or inscription as a picture,
   msg/mNNNN.tm2 (512 x 256, ui/splash.c). A mod can give a finer one beside it, signs/mNNNN.png, the same picture
   2, 3 or 4 times as wide and as tall (1024 x 512 to 2048 x 1024, 8-bit RGB or RGBA, any PNG colour type but
   interlaced); the scene renderer draws it in place of the game's, which the GS and the other renderers still draw.

   The picture the game loaded is known to the renderer by its texels: the game tells the port which picture it
   loaded (port_sign_loaded) and the port keeps a fingerprint of its indices; the renderer, decoding a 512 x 256
   palette texture, asks for a finer one by the same fingerprint (port_sign_finer). */
#ifndef PORT_SIGNS_H
#define PORT_SIGNS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* (game code, ui/splash.c) picture `id` was read: the file as the disc or a mod has it */
void port_sign_loaded(int id, const void *file, size_t size);

/* The fingerprint of a 512 x 256 picture's indices, one byte a texel, rows top down (the renderer's decoded texture,
   or the file's unpacked) */
uint64_t port_sign_fingerprint(const uint8_t *indices, size_t count);

/* (renderer) the finer picture of the sign with that fingerprint: 1 with *rgba (scale*512 x scale*256 colours, rows
   top down, the GS's alpha: 0x80 opaque; kept until the program ends) and *scale, 0 none */
int port_sign_finer(uint64_t fingerprint, const uint32_t **rgba, uint32_t *scale);

/* The controller's buttons' sheet finer: the game's 128 x 64 picture of them (menu/menu.tmx's block 12; cells 23
   texels across: the cross, circle, square, triangle and the d-pad's Right on the first row, its Down, L1, L2, R1 and
   R2 on the second) as a mod's buttons/sheet.png has it, 2 to 8 times as wide and as tall, the same buttons in the
   same places, but for the PS Vita's: L2's cell is Select's, R2's Start's; and the menus' hints (block 1, 512 x 512:
   the face buttons beside their words, the controller, the memory card), a mod's buttons/hints.png, as fine, used on
   the English discs only (its words are in it). Only the PS Vita's renderer draws them.
   (renderer) a texture's finer picture: texels its indices (128 x 64 or 512 x 512) (unit 1) or its colours (unit 4, as the shortcuts' HUD
   sends it: port_buttons_sheet_sent), rows top down; 1 with *rgba (the GS's alpha; kept until the program ends) and
   *scale, 0 when it is not the sheet or no mod has one */
int port_buttons_finer(const void *texels, uint32_t unit, uint32_t width, uint32_t height, const uint32_t **rgba,
                       uint32_t *scale);
/* Whether a mod may have one for a texture of that size: 0 when it is known that none has (nothing to look for then) */
int port_buttons_any(uint32_t width, uint32_t height);
/* The same for a texture whose indices' FNV-1a (port_buttons_finer's) the caller knows by other means */
int port_buttons_finer_known(uint64_t fingerprint, uint32_t width, uint32_t height, const uint32_t **rgba, uint32_t *scale);
/* (game/shortcuts_hud.c) the sheet's colours as it sends them (128 x 64, the GS's alpha) */
void port_buttons_sheet_sent(const uint32_t *rgba);
/* (a Vita's start, once the mods are known) reads a mod's pictures ahead, on the third core: the hints' took the first
   menu opened 0.6 s */
void port_buttons_start(void);
/* 1 when the sheet drawn is a mod's, whose L2 cell is the Select button (game/shortcuts_hud.c draws it for Select) */
int port_buttons_has_select(void);

/* An 8-bit, not interlaced PNG of exactly that size as colours (r in the low byte, the GS's alpha), rows top down; the
   caller frees it. NULL: none there, or not such a one (said) */
uint32_t *port_png_read(const char *path, uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif

#endif
