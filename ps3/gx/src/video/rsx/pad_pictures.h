/* The Wii buttons in the game's pictures, drawn anew as those of a PS3 controller (pad_pictures.c). */
#ifndef PAD_PICTURES_H
#define PAD_PICTURES_H
#include "../../common/types.h"
#ifdef __cplusplus
extern "C" {
#endif
/* What a button of the PS3's looks like */
enum { PAD_NONE, PAD_CROSS, PAD_CIRCLE, PAD_SQUARE, PAD_TRIANGLE, PAD_L1, PAD_R1, PAD_L2, PAD_R2, PAD_L3, PAD_R3, PAD_START, PAD_SELECT, PAD_CROSSPAD };
/* What the game's picture shows */
enum { WII_A, WII_B, WII_C, WII_Z, WII_ONE, WII_TWO, WII_PLUS, WII_MINUS, WII_SHAKE, WII_KINDS };
/* Which of the PS3's stands for it, by the player's settings; PAD_NONE: the picture stays as it is (ps3/src/pads.cpp) */
int pad_picture_for(int wii);
extern volatile u32 g_pad_pictures_asked;       /* another number: the settings changed */
/* `raw`: a picture as the game has it, `pixels` the same decoded, four bytes a dot with the lowest one its opacity.
 * 1 when buttons were drawn into it */
int pad_pictures(const u8 *raw, u32 fmt, u32 w, u32 h, u32 *pixels, u32 pitch);
void pad_picture_draw(int pad, int over, u32 w, u32 h, u32 *to, u32 pitch);
u32 pad_picture_mark(const u8 *raw, u32 bytes);
#ifdef __cplusplus
}
#endif
#endif
