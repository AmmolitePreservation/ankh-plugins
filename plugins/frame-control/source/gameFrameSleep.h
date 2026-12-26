#pragma once

// Takes the game's own wait between frames out of its loop, so that frame pacing alone sets the rate: a game that draws ten
// frames a second whenever another window is active would keep to that whatever backgroundFramesPerSecond says. In Load. The
// default leaves the game as it is; a game with such a wait replaces handlers/gameFrameSleep.cpp.
void replaceGameFrameSleep();
