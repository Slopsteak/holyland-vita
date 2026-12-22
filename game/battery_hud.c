/* battery_hud.c: PC-only. A console's LOW BATTERY: while the system says the battery is low and it is not charging
   (port_battery_low), the words at the HUD's top right, red, in the game's font as the shortcuts' "SELECT" */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "gfx/packet.h"
#include "map/map.h"
#include "port/console.h"
#include "port/host.h"
#include "hud_packet.h"
#include "menu_page.h"

extern char game_options[0x10];
extern MapDrawState map_draw_state;
void Widescreen_Mark(int what);

#define WORDS "LOW BATTERY"
#define SIZE 0.7f
#define QUADWORDS (HUD_QUADWORDS_USE + HUD_QUADWORDS_TEXT(sizeof(WORDS)))

void BatteryHud_Draw(void) {
    HudPacket g;
    HudPlace place;

    if (!port_console() || !port_battery_low() || game_options[9] == 0 || map_draw_state.hud_shown == 0 ||
        !HudPacket_Fits(QUADWORDS)) {
        return;
    }
    HudPacket_QueueFont();
    Widescreen_Mark(PORT_WIDESCREEN_HUD_RIGHT);
    place = (HudPlace){HUD_WIDTH - HUD_MARGIN - hud_text_width(WORDS, SIZE), HUD_MARGIN, 1.0f};
    HudPacket_Begin(&g, QUADWORDS, place);
    HudPacket_UseFont(&g);
    HudPacket_Text(&g, WORDS, 0, 0, SIZE, hud_rgba(0x80, 0x10, 0x10, 0x80));
    HudPacket_End(&g);
    Widescreen_Mark(PORT_WIDESCREEN_3D);
}

/* ---- The status page's "Battery: NN%" ("Charging: NN%" while plugged in): at its bottom right, in the menus' own
   letters (game/menu_page.c), fading with the page ---- */
#define BATTERY_RIGHT 618 /* under the page's right panel (its parts end at 625 and 402), level with the hint under */
#define BATTERY_TOP 404   /* the left one (396 to 428) */

void StatusBattery_Draw(const SpritePacket *parts, u32 count, f32 alpha) {
    char line[32];
    const int percent = port_battery_percent();

    if (!port_console() || percent < 0 || alpha <= 0.0f) {
        return;
    }
    snprintf(line, sizeof(line), "%s %d%%", port_battery_plugged() ? "Charging:" : "Battery:", percent);
    MenuPage_Text(BATTERY_RIGHT - 10 * (int)strlen(line), BATTERY_TOP, MenuPage_Color(0x80, 0x80, 0x80, alpha / 128.0f),
                  line);
}
