// process_util.h - run an external .exe with no visible window (this app
// is a GUI app with no console, and must not flash one up when it shells
// out to ffmpeg.exe or an external encoder).
#pragma once
#include <string>

namespace putil {

// Runs `exe_path` with `args` (a single command-line string, already
// escaped/quoted by the caller as needed), waits for it to exit, with no
// visible window. Returns the process exit code, or -1 if it couldn't be
// launched at all (exe_path missing, etc).
int RunHidden(const std::string& exe_path, const std::string& args,
              int timeout_ms = 60000);

bool FileExists(const std::string& path);

// Returns a fresh temp file path with the given extension (including the dot).
std::string MakeTempFilePath(const std::string& extension);

} // namespace putil
