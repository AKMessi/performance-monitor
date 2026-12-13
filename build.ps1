param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root

if ($Clean -and (Test-Path "build")) {
    Remove-Item -Recurse -Force "build"
}
New-Item -ItemType Directory -Force -Path "build", "dist" | Out-Null

$sources = @(
    "src/main.cpp",
    "src/telemetry/hardware_id.cpp",
    "src/telemetry/cpu_monitor.cpp",
    "src/telemetry/baremetal_sensors.cpp",
    "src/telemetry/memory_monitor.cpp",
    "src/telemetry/gpu_monitor.cpp",
    "src/telemetry/fps_monitor.cpp",
    "src/telemetry/storage_monitor.cpp",
    "src/telemetry/network_monitor.cpp",
    "src/telemetry/power_monitor.cpp",
    "src/telemetry/process_monitor.cpp",
    "src/telemetry/telemetry_engine.cpp",
    "src/ui/dashboard_window.cpp",
    "src/ui/overlay_window.cpp",
    "src/ui/tray_icon.cpp"
)

$gpp = Get-Command g++ -ErrorAction SilentlyContinue
if ($gpp) {
    Write-Host "[PulseMon] Building single standalone EXE with MinGW-w64 g++ ($Config)..." -ForegroundColor Cyan
    & windres "resources/PulseMon.rc" -O coff -o "build/PulseMon.res"
    if ($LASTEXITCODE -ne 0) { throw "windres failed" }

    $optFlags = if ($Config -eq "Release") {
        @("-O3", "-DNDEBUG", "-ffunction-sections", "-fdata-sections", "-s", "-Wl,--gc-sections")
    } else {
        @("-O0", "-g")
    }

    $libs = @(
        "-lkernel32", "-luser32", "-lgdi32", "-ladvapi32", "-lshell32",
        "-lole32", "-loleaut32", "-luuid", "-lcomctl32",
        "-ld2d1", "-ldwrite", "-ldwmapi", "-ldxgi", "-ld3d11",
        "-lpdh", "-lpowrprof", "-liphlpapi", "-lpsapi", "-lsetupapi",
        "-lwbemuuid", "-ltdh", "-lntdll", "-lwinmm", "-lwindowscodecs", "-luxtheme"
    )

    $args = @(
        "-std=c++20", "-municode", "-mwindows",
        "-DUNICODE", "-D_UNICODE", "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX",
        "-DWINVER=0x0A00", "-D_WIN32_WINNT=0x0A00", '-DPULSEMON_VERSION_STR="1.0.0"',
        "-Isrc",
        "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Wno-unused-parameter",
        "-finput-charset=UTF-8", "-fexec-charset=UTF-8",
        "-static", "-static-libgcc", "-static-libstdc++"
    ) + $optFlags + $sources + @("build/PulseMon.res", "-o", "dist/PulseMon.exe") + $libs

    & g++ @args
    if ($LASTEXITCODE -ne 0) { throw "g++ build failed" }

    $info = Get-Item "dist/PulseMon.exe"
    Write-Host ("[PulseMon] Built dist/PulseMon.exe ({0:N0} bytes / {1:N2} KB)" -f $info.Length, ($info.Length / 1024.0)) -ForegroundColor Green
} else {
    Write-Host "[PulseMon] Building via CMake (MSVC)..." -ForegroundColor Cyan
    & cmake -B build -A x64
    if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }
    & cmake --build build --config $Config
    if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }
    Copy-Item "build/$Config/PulseMon.exe" "dist/PulseMon.exe" -Force
    $info = Get-Item "dist/PulseMon.exe"
    Write-Host ("[PulseMon] Built dist/PulseMon.exe ({0:N0} bytes / {1:N2} KB)" -f $info.Length, ($info.Length / 1024.0)) -ForegroundColor Green
}
