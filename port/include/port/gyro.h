/* Gyro aiming (PS Vita): while a bow is drawn or a crossbow loaded, Attack held, the console's own turning turns the view
   too, as the camera's stick does: the stick and Attack are under one thumb. It stops as Attack is let go. The game's side
   is Hands_GyroAim (game/hands.c), from Player_Move where the mouse's turn is added. On by default (settings.json
   "controls": "gyro_aim"; the title's Settings, Gyro Aiming). Nothing on a machine with no gyro, or under a pad script. */
#ifndef PORT_GYRO_H
#define PORT_GYRO_H

#ifdef __cplusplus
extern "C" {
#endif

int port_gyro_aim_setting(void);
void port_gyro_aim_set(int on);

/* Once a game frame, aiming or not (on): while on, the console's turn since the frame before as the game's yaw (turning
   right) and pitch (looking down: the console's top tipped back), in radians, 1 when there is one; while not, none, and the frame before forgotten, so
   an aim's first frame turns nothing */
int port_gyro_turn(int on, float *yaw, float *pitch);

#ifdef __cplusplus
}
#endif

#endif
