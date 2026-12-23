The renderer of [mkwps3](https://github.com/rooklz/mkwps3) by rooklz (commit d5400cc, GPL-3.0, see LICENSE):
it turns the Wii's graphics commands into drawing on the PS3's RSX. `ps3/src/gx_front.cpp` feeds it, and follows
mkwps3's `gx_hw.cpp`. Changed here: where the command ring lies in memory, the picture's size (this game draws 640 pixels
wide), the screen mode, how a rectangle is cleared, and the folder for debug files.
