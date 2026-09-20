cmake_minimum_required(VERSION 3.16)
project(eaac_tool CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
    message(WARNING
        "This project targets Windows (Win32 GUI + ffmpeg.exe subprocess).\n"
        "Configure with a MinGW-w64 toolchain on non-Windows hosts, e.g.:\n"
        "  cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake")
endif()

add_executable(eaac_tool WIN32
    src/main.cpp
    src/eaac_core.cpp
    src/snu_container.cpp
    src/mus_container.cpp
    src/sbk_container.cpp
    src/xma2_bridge.cpp
    src/wav_io.cpp
    src/process_util.cpp
)

target_include_directories(eaac_tool PRIVATE src)

if(WIN32 OR MINGW)
    target_link_libraries(eaac_tool PRIVATE comctl32 comdlg32 winmm shell32)
    if(MINGW)
        # Static-link the MinGW runtime so the built exe doesn't depend on
        # libstdc++-6.dll / libgcc_s_seh-1.dll / libwinpthread-1.dll being
        # present on the target machine (their absence is what causes
        # "application was unable to start correctly (0xc000007b)").
        target_link_options(eaac_tool PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endif()

# Ship ffmpeg.exe next to the built binary if present in third_party/.
if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/ffmpeg.exe")
    add_custom_command(TARGET eaac_tool POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/third_party/ffmpeg.exe" "$<TARGET_FILE_DIR:eaac_tool>")
endif()
