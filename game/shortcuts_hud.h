/* shortcuts_hud.h: PC-only. A console's five shortcuts in play (game/shortcuts_hud.c). */
#ifndef GAME_SHORTCUTS_HUD_H
#define GAME_SHORTCUTS_HUD_H

/* (Hands_DrawCross, after Hud_Draw) the boxes, while the game shows its HUD */
void ShortcutsHud_Draw(void);
/* (game/console_controls.c) shortcut `slot` (0 to 4) was pressed: its box glows */
void ShortcutsHud_Used(int slot);

#endif
