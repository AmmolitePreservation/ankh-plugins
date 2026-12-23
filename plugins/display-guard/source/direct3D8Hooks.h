#pragma once

#include "configuration.h"

// A Direct3D 8 game's device draws into a window at the size the game asks for, copied into the picture. Its games fix the
// sizes they draw at, so renderResolution must be game.
void installDirect3D8Hooks(const Configuration& configuration);
