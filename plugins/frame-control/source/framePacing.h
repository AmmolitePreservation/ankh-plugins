#pragma once

#include "configuration.h"

// Holds the game's presents to the configured frame rates by waiting before each one, unless both are unlimited, and notes
// each for the command frames (frameTimes). initializeHookRegistry comes first.
void installFramePacing(const Configuration& configuration);
bool isFramePacingOn();
