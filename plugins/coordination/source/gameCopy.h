#pragma once

#include "gameCopies.h"
#include "pluginHost.h"

#include <string>

// What the plugin needs of the game, in handlers/gameCopy.cpp; texts are UTF-8, and all but installGameCopy runs on the
// game's main thread.

// Takes a line the player entered in the game's chat, on the main thread; true when it was this plugin's command, which
// the game then does not see.
typedef bool (*PlayerLineHandler)(const std::string& line);
// In Load.
void installGameCopy(const PluginHost* host, PlayerLineHandler takePlayerLine);

// Asked every frame.
CopyIdentity currentGameIdentity();

// Only while the identity's state is inWorld: runs the line as if the player had typed it in the game's chat, and shows a
// line in the chat.
void runGameLine(const std::string& line);
void printGameLine(const std::string& line);
