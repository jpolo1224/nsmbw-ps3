#pragma once
void overlay_tick();     // once a picture, by the game's thread: what lies over the game's picture is drawn up
void overlay_play();     // by the graphics thread, just before a finished picture is copied out
bool overlay_menu_open();
