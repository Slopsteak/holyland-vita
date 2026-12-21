/* plus.h: King's Field - The Ancient City+, the PS2 patch's play (docs/port/PLUS.md): the cleared game's save, New Game Plus
   and Sorrow Mode, on the game's side (game/plus.c). Patched into the game's files, so it includes none of theirs.

   What a game is lies where the patch has it, in the options (game_options), which every save holds: a save of the
   patch's, brought in from a PS2 memory card, goes on as what it was, and one of ours would there. */
#ifndef PORT_PLUS_H
#define PORT_PLUS_H

#ifdef __cplusplus
extern "C" {
#endif

/* game_options' bytes (in a save: the data's from 0x10). 11 and 12, the patch's "modern controls off" and "widescreen
   off", are kept and not used: the Vita's own settings say those */
#define PLUS_DATA_OPTIONS 0x10
#define PLUS_OPTION_SORROW 13
#define PLUS_OPTION_CLEARED 14
#define PLUS_OPTION_NEW_GAME_PLUS 15

/* a save's record (port/save_files.h): seven words the game leaves 0, of a cleared game: the mark, then the experience,
   level, hp, mp, power and magic a New Game Plus begins with */
#define PLUS_RECORD_CLEAR 0x2C
#define PLUS_CLEAR_MARK 0x2B464B31u /* "1KF+" */
#define PLUS_CLEAR_WORDS 7

/* ---- The title's choices ---- */
int Plus_HasClear(void);         /* a save of a cleared game is there */
void Plus_ForgetClear(void);     /* the saves may have changed: looked for again */
void Plus_Choose(int plus);      /* NEW GAME or NEW GAME PLUS, then its mode */
int Plus_Chosen(void);
void Plus_ChooseSorrow(int sorrow);

/* ---- A game's start and end ---- */
void Plus_ResetSystems(int arg); /* in place of GameLoop_ResetSystems */
void Plus_Ending(void);          /* in place of Movie_PlayEnding: then the cleared game's save */
int Plus_SavingClear(void);      /* save_image is that save: not to be written anew */
void Plus_FillRecord(void *record);
int Plus_ChestItem(int item, short *held); /* the item a map object puts out; `held`: what it is said to hold */

/* ---- Sorrow Mode: the world mirrored, the enemies quicker and stronger ---- */
int Plus_Sorrow(void);
void Plus_Frame(void);           /* once a game frame: what else goes by the mode */
void Plus_FlipPicture(void);     /* what is drawn so far, left for right */
void Plus_MirrorArm(void);       /* after Player_UpdateArmModels, Player_UpdateWeaponAim */
void Plus_MirrorAim(void);
void Plus_MirrorOver(int on);    /* 1 before the effects drawn over the flipped world (DrawList layer 3), 0 after */
int Plus_Pan(int pan);           /* 0 to 126, the middle 63; above: not a place */
int Plus_EnemyDamage(int damage);
int Plus_SwapButtons(int buttons, int left, int right);
int Plus_StickAcross(int x);     /* a stick's byte, 0x80 the middle */
void Plus_TurnSign(int id, void *file); /* msg/mNNNN.tm2 as read: an arrow on it points the other way */

#ifdef __cplusplus
}
#endif

#endif
