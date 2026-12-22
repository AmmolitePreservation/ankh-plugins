#pragma once

#include "pluginHost.h"

// Puts this copy on the list of the game's running copies and keeps what the game says of itself there, runs the lines
// other copies send it, and takes the player's /copies commands. In Load.
void installCoordination(const PluginHost* host);
