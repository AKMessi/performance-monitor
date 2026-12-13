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
New-Item -ItemType Directory -Force -Path "build\obj", "dist" | Out-Null

$sources = @(
    "src/main.cpp",
    "src/telemetry/hardware_id.cpp",
    "src/telemetry/cpu_monitor.cpp",
    "src/telemetry/baremetal_sensors.cpp",
    "src/telemetry/memory_monitor.cpp",
    "src/telemetry/gpu_monitor.cpp",
    "src/telemetry/npu_monitor.cpp",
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
    Write-Host "[PulseMon] Building single standalone EXE with MinGW-w64 g++ ($Config, parallel)..." -ForegroundColor Cyan
    & windres "resources/PulseMon.rc" -O coff -o "build/PulseMon.res"
    if ($LASTEXITCODE -ne 0) { throw "windres failed" }

    $optFlags = if ($Config -eq "Release") {
        @("-O3", "-DNDEBUG", "-ffunction-sections", "-fdata-sections")
    } else {
        @("-O0", "-g")
    }

    $commonFlags = @(
        "-std=c++20",
        "-DUNICODE", "-D_UNICODE", "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX",
        "-DWINVER=0x0A00", "-D_WIN32_WINNT=0x0A00",
        "-Isrc",
        "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Wno-unused-parameter", "-Wno-cast-function-type",
        "-finput-charset=UTF-8", "-fexec-charset=UTF-8"
    ) + $optFlags

    # Compile object files in parallel (up to CPU logical core count)
    $maxJobs = [Math]::Max(2, [Environment]::ProcessorCount)
    $jobs = @()
    $objs = @()

    # Find newest header timestamp so any .h struct change automatically rebuilds affected .o files
    $newestHeaderTime = [DateTime]::MinValue
    Get-ChildItem -Recurse "src" -Filter "*.h" | ForEach-Object {
        if ($_.LastWriteTimeUtc -gt $newestHeaderTime) { $newestHeaderTime = $_.LastWriteTimeUtc }
    }

    foreach ($src in $sources) {
        $base = ($src -replace '[\\/]', '_') -replace '\.cpp$', '.o'
        $obj = "build/obj/$base"
        $objs += $obj

        # Skip up-to-date objects unless Clean or any header/source changed
        $needCompile = $Clean -or -not (Test-Path $obj)
        if (-not $needCompile) {
            $objTime = (Get-Item $obj).LastWriteTimeUtc
            $srcTime = (Get-Item $src).LastWriteTimeUtc
            if ($srcTime -gt $objTime -or $newestHeaderTime -gt $objTime) { $needCompile = $true }
        }
        if (-not $needCompile) { continue }

        while (($jobs | Where-Object { -not $_.Proc.HasExited }).Count -ge $maxJobs) {
            Start-Sleep -Milliseconds 40
        }

        $argList = ($commonFlags + @("-c", $src, "-o", $obj)) -join " "
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $gpp.Source
        $psi.Arguments = $argList
        $psi.WorkingDirectory = $root
        $psi.UseShellExecute = $false
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $proc = [System.Diagnostics.Process]::Start($psi)
        $jobs += [PSCustomObject]@{ Src = $src; Proc = $proc }
    }

    $failed = $false
    foreach ($j in $jobs) {
        $stdout = $j.Proc.StandardOutput.ReadToEnd()
        $stderr = $j.Proc.StandardError.ReadToEnd()
        $j.Proc.WaitForExit()
        if ($stdout) { Write-Host $stdout }
        if ($stderr) { Write-Host $stderr }
        if ($j.Proc.ExitCode -ne 0) {
            Write-Host "[ERROR] Failed compiling $($j.Src)" -ForegroundColor Red
            $failed = $true
        }
    }
    if ($failed) { throw "Compilation failed" }

    $linkFlags = @(
        "-municode", "-mwindows",
        "-static", "-static-libgcc", "-static-libstdc++"
    )
    if ($Config -eq "Release") {
        $linkFlags += @("-s", "-Wl,--gc-sections")
    }

    $libs = @(
        "-lkernel32", "-luser32", "-lgdi32", "-ladvapi32", "-lshell32",
        "-lole32", "-loleaut32", "-luuid", "-lcomctl32",
        "-ld2d1", "-ldwrite", "-ldwmapi", "-ldxgi", "-ld3d11",
        "-lpdh", "-lpowrprof", "-liphlpapi", "-lpsapi", "-lsetupapi",
        "-lwbemuuid", "-ltdh", "-lntdll", "-lwinmm", "-lwindowscodecs", "-luxtheme"
    )

    Write-Host "[PulseMon] Linking dist/PulseMon.exe..." -ForegroundColor Cyan
    & g++ @linkFlags @objs "build/PulseMon.res" -o "dist/PulseMon.exe" @libs
    if ($LASTEXITCODE -ne 0) { throw "g++ link failed" }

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
