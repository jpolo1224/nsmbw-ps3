/* Where the game's pictures show buttons: marks of a few bytes of each, and places; nothing of the pictures.
 * Which button, how, x, y, width, height */
static const PadPlace k_places[] = {
    {WII_A, 0, 69, 3, 28, 28},
    {WII_PLUS, 0, 168, 3, 28, 28},
    {WII_MINUS, 0, 201, 3, 28, 28},
    {WII_ONE, 0, 3, 36, 28, 28},
    {WII_TWO, 0, 36, 36, 28, 28},
    {WII_TWO, 0, 1, 1, 38, 38},
};
/* mark, format, width, height, first place, how many */
static const PadSheet k_sheets[] = {
    {0x1E3A430Au, 5, 256, 256, 0, 5},
    {0xD15D424Fu, 5, 40, 40, 5, 1},
};
