#pragma once

// Whether the game is showing a loading screen. Frame pacing does not wait then: a game that draws its loading
// screen once for each piece it loads would load as slowly as the rate allows. The default knows no loading screen;
// a game whose loading needs it replaces handlers/gameLoading.cpp.
bool isGameLoading();
