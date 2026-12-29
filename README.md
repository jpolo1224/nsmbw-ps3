<h1 align="center">New Super Mario Bros. Wii for PlayStation 3</h1>

<p align="center">
  The whole Mushroom Kingdom at up to 60 FPS, for one to four players
</p>

<p align="center">
  <a href="https://discord.gg/RJD3N5F3x9"><b>Join our Discord</b></a> for help, news and feedback
</p>

This is [NSMBWiicompiled](https://github.com/ral1009/NSMBWiicompiled), the PC version of New Super Mario Bros. Wii, running natively on the PlayStation 3.

## Features

- **The whole game, natively.** The Wii and the PS3 both have PowerPC processors, so the game's own code runs directly on the console.
- **One to four players** on one screen.
- **Up to 1080p,** in 16:9 or 4:3. Change the resolution while you play. 720p is best on a PS3.
- **HD texture packs.** The game converts them to the PS3's own texture format and keeps the result.
- **Motion controls.** Tilt the controller to steer lifts and platforms, or use the right stick.
- **Rumble,** just like the Wii Remote.
- **Copy files from USB.** Your game and texture packs are found on a USB drive. No file manager or FTP needed.
- **An options menu inside the game.** Change any button, set each volume, and turn on extras such as infinite lives, unlimited time, a death counter or a level timer.

## What you need

- A PlayStation 3 that can run homebrew, or [ARMSX3](https://github.com/ARMSX2/ARMSX3) on Android.
- Your own copy of New Super Mario Bros. Wii, **US version, revision 2 (SMNE01)**. **The game is not included, and we can't help you find it.**
- [Dolphin](https://dolphin-emu.org) on a computer, to extract the disc.
- About 500 MB of free space on the console, and a USB drive.

## Installation

1. Install `nsmbw.pkg` like any other package.
2. In Dolphin, right-click the game and choose **Properties**. The **Info** tab shows the revision. In the **Filesystem** tab, right-click the disc and extract all of it.
3. Copy the extracted folder to a USB drive. It has the folders `sys` and `files` in it, and its name doesn't matter.
4. Plug the drive in and start the game. It finds the files and copies them to the console, so you only need the drive once.

**Why not the ISO itself?** Wii discs are encrypted, and the port doesn't include Nintendo's keys. Dolphin extracts the disc for you, and you only have to do it once.

## HD textures

1. Get the **DDS** version of a pack made for Dolphin. PNG packs don't work. If it isn't a `.zip`, extract it and pack it again as one.
2. Put the zip in a folder named `nsmbw` on a USB drive.
3. Start the game with the drive plugged in and choose **Yes** when it asks.

You can turn them off under **Graphics** in the options menu.

## Controls

| Button | In a level |
| --- | --- |
| Left stick or D-pad | Move |
| Cross | Jump |
| Square or Triangle | Run, grab |
| L1, R1, L2 or R2 | Spin |
| Circle | Bubble, when playing together |
| Tilt the controller, or right stick | Tilt lifts and platforms |
| Start | Pause |

Every player can change their buttons, and how far to tilt, under **Input** in the options menu. Buttons can tilt platforms too: set L2 to **Tilt left** and R2 to **Tilt right**, for example. **Shake to spin** is there too: turn it on to spin by shaking the controller. Choose **Options** in the pause menu or in the menu on the world map to open it.

## Good to know

- Your saves and settings are in `dev_hdd0/game/NSMBPS301/USRDIR/data/`. Copy that folder to back them up.
- The aspect ratio and the language change the next time you start the game.
- If the picture gets less smooth, choose a lower resolution.
- If something goes wrong, please open an issue and say what you were doing and what you were playing on. `USRDIR/log.txt` helps a lot.

## How it works

Nothing from the game is in this repository. `tools/lift` reads the game's program from your own disc and changes only the instructions a PS3 treats differently, and `tools/lift/sim.cpp` runs the original and the changed code side by side and compares every register and every write. GitHub Actions compiles the rest: the renderer, sound, controllers and the PC version's own code. The two are joined on the computer that has the disc.

| Folder | What's in it |
| --- | --- |
| `ps3/src` | Sound, controllers, options, HD textures and USB import |
| `ps3/gx` | The renderer: the Wii's graphics commands on the PS3's RSX and SPUs |
| `ps3/port`, `ps3/compat` | What joins the game, the PC version's code and the PS3 |
| `tools` | The scripts that prepare, join, sign and package everything |

## Credits

This port exists because of the people whose work it's built on:

- **[NSMBWiicompiled](https://github.com/ral1009/NSMBWiicompiled)** by ral1009 and contributors: the PC version and its options menu. If you enjoy this, thank them first.
- **[WiiCompiled](https://github.com/patchzyy/Wiicompiled)** by patchzyy and contributors: the project it is based on.
- **[mkwps3](https://github.com/rooklz/mkwps3)** by rooklz: the PS3 renderer this one started from.
- **[Dolphin](https://dolphin-emu.org)** by the Dolphin team: the free sound table and first-start files, and years of knowledge about the Wii.
- **[sms-pc-port](https://github.com/chasem-dev/sms-pc-port)** by chasem-dev and contributors: the texture encoder.
- **[PSL1GHT and ps3toolchain](https://github.com/ps3dev)** by the PS3 homebrew community.

PS3 port by [jpolo1224](https://github.com/jpolo1224).

## Licenses

This port is licensed under the [GPL-3.0](LICENSE), like the projects it is based on. Parts with another license have it next to them, and the package includes all of them in `USRDIR/licenses.txt`.

This is a free fan project. It is not affiliated with or endorsed by Nintendo or Sony.
