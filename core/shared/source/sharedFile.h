#pragma once

#include <functional>
#include <string>

// Files the games running at once all read and change.

// Changes the file at path: edit gets its contents, empty when there is no such file, and changes them or returns why it
// could not, which leaves the file alone. The games take turns, and the changed file takes the old one's place whole, so
// one read at any moment is never half written. label names the file in what this returns: why the file was not changed,
// edit's own reason included, or an empty string. The file's folder must exist.
typedef std::function<std::string(std::string& contents)> FileEdit;
std::string editFileInTurn(const std::string& path, const std::string& label, const FileEdit& edit);

// No file or folder is there.
bool isPathMissing(const std::string& path);
