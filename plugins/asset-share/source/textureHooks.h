#pragma once

#include "configuration.h"

// Lets the copies of a Direct3D 9 game that run side by side share the textures they all have: in system memory, where the
// game keeps those it uploads from, and on the graphics card. The game must run on a Direct3D 9Ex device, which display-guard
// gives it with presentation=flip; on another one nothing is shared.
void installTextureHooks(const Configuration& configuration);
