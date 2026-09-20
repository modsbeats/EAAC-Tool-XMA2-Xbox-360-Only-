#include "process_util.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <vector>

namespace putil {

int RunHidden(const std::string& exe_path, const std::string& args, int timeout_ms) {
    if (!FileExists(exe_path)) return -1;

    std::string cmdline = "\"" + exe_path + "\" " + args;
    std::vector<char> cmd(cmdline.begin(), cmdline.end());
    cmd.push_back('\0');

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    BOOL created = CreateProcessA(
        nullptr, cmd.data(), nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);

    if (!created) return -1;

    DWORD wait = WaitForSingleObject(pi.hProcess, DWORD(timeout_ms));
    DWORD exit_code = DWORD(-1);
    if (wait == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exit_code);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return int(exit_code);
}

bool FileExists(const std::string& path) {
    DWORD attrs = GetFileAttributesA(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

std::string MakeTempFilePath(const std::string& extension) {
    char temp_dir[MAX_PATH];
    GetTempPathA(MAX_PATH, temp_dir);
    char temp_file[MAX_PATH];
    GetTempFileNameA(temp_dir, "eax", 0, temp_file);
    std::string path(temp_file);
    // GetTempFileNameA already creates the file with a .tmp-like name; we
    // just repurpose the path with our own extension.
    size_t dot = path.find_last_of('.');
    if (dot != std::string::npos) path = path.substr(0, dot);
    return path + extension;
}

} // namespace putil
