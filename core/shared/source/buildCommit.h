#pragma once

// The commit this build was made from (build.ps1). The build writes its value into one source file, so a new commit compiles that
// file alone.
extern const char buildCommit[];
