#pragma once

#include "pluginHost.h"

// Remembers when the last few thousand frames were presented and what processor time the game had used by then. The command
// frames <seconds> on the loader's pipe tells of the last so many seconds (10 without a number, 60 at most): "ok seconds=<the
// time the frames cover> frames=<count> perSecond=<frames a second> median=<ms> slowest1Percent=<ms, the least of the slowest
// hundredth> longest=<ms> processor=<ms a frame, over all processor cores>".
void installFrameTimes(const PluginHost* host);

// At every present.
void noteFrame();
