#pragma once

// For a game whose game.cfg says exclusiveFullscreen=refused, in every program of its folder that loads the loader: a Direct3D 8
// or 9 device in exclusive fullscreen, and a change of the display's mode, stop the program with the reason before Windows or
// the graphics driver sees them. display-guard makes the game's requests windowed and answers its mode changes itself; the
// loader's hooks lie beneath every plugin's, so what reaches them is what display-guard let through, or was not there to
// change. Call it before any plugin loads, after initializeHookRegistry and with the session log open. getsPlugins is false for
// a program of the folder that is not the game, whose requests nothing turns windowed.
void refuseExclusiveFullscreen(bool getsPlugins);
