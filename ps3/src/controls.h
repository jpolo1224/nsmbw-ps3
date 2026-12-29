// What each player's buttons do in a course, and how far the controller has to lean (pads.cpp; changed in the port's menu)
#pragma once
#include <cstdint>
namespace controls {
enum Button { CROSS, CIRCLE, SQUARE, TRIANGLE, L1, R1, L2, R2, BUTTONS };
enum Action { JUMP, RUN, SPIN, BUBBLE, NOTHING, TILT_LEFT, TILT_RIGHT, ACTIONS };
enum { PLAYERS = 4, TILTS = 4, SHAKES = 4 };  // off, low, medium, high
int action(int player, int button);
void setAction(int player, int button, int action);
int tilt(int player);
void setTilt(int player, int tilt);
int shake(int player);            // how hard the controller has to be shaken to spin: off, then from hard to light
void setShake(int player, int shake);
void standard(int player);
bool here(int player);
bool hasMotion(int player);
void save();                      // writes them if something has changed
enum Press : uint32_t { UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8, SELECT = 16, BACK = 32, TAB_LEFT = 64, TAB_RIGHT = 128 };
uint32_t presses();               // new ones since the last picture, and directions that repeat while they are held
}
