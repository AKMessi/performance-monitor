cmake_minimum_required(VERSION 3.20)
project(PulseMon VERSION 1.0.4 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    # Static CRT (/MT) so PulseMon.exe is 100% standalone with zero VCRUNTIME dependency
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(PULSEMON_SOURCES
    src/main.cpp
    src/telemetry/hardware_id.cpp
    src/telemetry/cpu_monitor.cpp
    src/telemetry/baremetal_sensors.cpp
    src/telemetry/memory_monitor.cpp
    src/telemetry/gpu_monitor.cpp
    src/telemetry/npu_monitor.cpp
    src/telemetry/fps_monitor.cpp
    src/telemetry/storage_monitor.cpp
    src/telemetry/network_monitor.cpp
    src/telemetry/power_monitor.cpp
    src/telemetry/process_monitor.cpp
    src/telemetry/telemetry_engine.cpp
    src/ui/dashboard_window.cpp
    src/ui/overlay_window.cpp
    src/ui/tray_icon.cpp
    resources/PulseMon.rc
)

add_executable(PulseMon WIN32 ${PULSEMON_SOURCES})

target_include_directories(PulseMon PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(PulseMon PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A00000B
)

if(MSVC)
    target_compile_options(PulseMon PRIVATE
        /W4 /permissive- /utf-8 /EHsc
        $<$<CONFIG:Release>:/O2 /GL /Gy /Gw /DNDEBUG>
    )
    target_link_options(PulseMon PRIVATE
        /MANIFEST:NO
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
    )
else()
    # MinGW-w64 UCRT static standalone build
    target_compile_options(PulseMon PRIVATE
        -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter -Wno-cast-function-type
        -finput-charset=UTF-8 -fexec-charset=UTF-8
        $<$<CONFIG:Release>:-O3 -flto -ffunction-sections -fdata-sections -DNDEBUG>
    )
    target_link_options(PulseMon PRIVATE
        -municode -mwindows
        -static -static-libgcc -static-libstdc++
        $<$<CONFIG:Release>:-s -flto -Wl,--gc-sections>
    )
endif()

target_link_libraries(PulseMon PRIVATE
    kernel32
    user32
    gdi32
    advapi32
    shell32
    ole32
    oleaut32
    uuid
    comctl32
    d2d1
    dwrite
    dwmapi
    dxgi
    d3d11
    pdh
    powrprof
    iphlpapi
    ws2_32
    psapi
    setupapi
    wbemuuid
    tdh
    ntdll
    winmm
    windowscodecs
    uxtheme
)
