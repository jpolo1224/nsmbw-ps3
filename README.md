# New Super Mario Bros. Wii for PS3 (work in progress)

Not playable yet. Nothing from the game is in this repository: you need your own disc image.

The Wii and the PS3 both have PowerPC processors, so the game's own code is kept wherever the PS3 can run it as it is, and only
the instructions a PS3 treats differently are changed (`tools/lift`). `tools/lift/sim.cpp` runs the original and the changed code
side by side and compares every register and every write.

Based on [NSMBWiicompiled](https://github.com/ral1009/NSMBWiicompiled) and
[WiiCompiled](https://github.com/patchzyy/Wiicompiled). License: GPL-3.0.
