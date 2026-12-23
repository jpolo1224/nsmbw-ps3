#pragma once
// The player's own files. Makes sure the game's are on the console, taking them from a USB drive if they are not, and
// offers to copy HD texture packs. false: there is no game and the player gave up. To be called before gx::start().
bool import_files();
