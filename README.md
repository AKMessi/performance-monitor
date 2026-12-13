# PulseMon — Bare-Metal Windows Performance Monitor

**PulseMon** is an ultra-lightweight, single-executable (`PulseMon.exe`), hardware-accelerated performance monitor for Windows 10 & 11 built directly on bare-metal hardware interfaces and kernel APIs — **zero installers, zero runtimes, zero external DLL dependencies**.

## Download

Grab the single standalone **`PulseMon.exe`** from [GitHub Releases](https://github.com/AKMessi/performance-monitor/releases).

## Bare-Metal Architecture & Metrics

| Subsystem | Bare-Metal Sources | Live Metrics |
|---|---|---|
| **Game FPS & Frame Pacing** | Kernel **ETW** (`DXGI`, `D3D9`, `DxgKrnl` with QPC hardware timestamps), **RTSS SharedMem v2**, **DWM** | Instant & Avg FPS, Frametime (ms), true **1% Low** & **0.1% Low FPS**, P99 latency, Jitter, Stutter count, Live Oscilloscope, CSV Benchmark Logging (`Ctrl+Shift+R`) — **zero DLL injection (anti-cheat safe!)** |
| **CPU & Per-Core Telemetry** | Direct **`CPUID`**, `GetLogicalProcessorInformationEx` (P-Core/E-Core & >64-core Processor Groups), **`ntdll!NtQuerySystemInformation`**, Kernel Hardware **`APERF/MPERF`** | Total / User / Kernel / DPC / ISR %, **Per-Core Live Usage %**, **Per-Core Live Boost Clocks (MHz)**, Peak/Avg Clock, Thermal/Power Throttle limit, L1/L2/L3 caches, ISA flags, IRQs/s, Context Switches/s |
| **CPU Thermal & Power** | Cascading Multi-Source Engine: **HWiNFO SHM2**, **LibreHardwareMonitor WMI**, **Windows EMI RAPL** (`IOCTL_EMI_GET_MEASUREMENT`), **AMD APU Die**, **PawnIO** detection, Smart dummy-filtered **ACPI** | CPU Package / Die Temp (°C/°F), CPU Package Power (W), Core Voltage (V), active telemetry source badge |
| **Multi-GPU & VRAM** | **DXGI 1.6**, **NVIDIA NVML** (`nvml.dll`), **AMD ADL2 PMLog / OverdriveN** (`atiadlxx.dll`), **Intel IGCL** (`ControlLib.dll`), Universal **WDDM** | Multi-GPU switcher, GPU Load %, Edge / **Hotspot (Junction)** / VRAM Temps, Core & Memory Clocks (MHz), Dedicated & Shared VRAM (GB & %), Board Power (W), Voltage (mV), Fan RPM/%, PCIe Gen/Width, Throttle Flags, WDDM 3D/Copy/Decode/Encode engines |
| **Memory & Paging** | Raw **SMBIOS Type 17** (`GetSystemFirmwareTable('RSMB')`), `GlobalMemoryStatusEx`, `GetPerformanceInfo`, `NtQuerySystemInformation` | Installed RAM DIMMs & real DDR MT/s speed, Used/Available GB, Commit Charge, Standby Cache, Kernel Paged & Non-Paged Pools, Page & Hard Faults/sec |
| **Storage & Drives** | Direct `IOCTL_STORAGE_QUERY_PROPERTY` (`StorageDeviceTemperatureProperty`, `StorageDeviceProperty`) + PDH `PhysicalDisk` | Per-drive Model, Bus Type (`NVMe`/`SATA`/`USB`), Capacity, Live Read/Write MB/s, Active %, IOPS, Latency (ms), Queue Depth, **Bare-Metal Drive Temperature (°C)** |
| **Network & System** | 64-bit Kernel `GetIfTable2` (`iphlpapi.dll`), Async ICMP Ping (`IcmpSendEcho`), `PowerGetActiveScheme`, Battery IOCTLs, `NtQuerySystemInformation(SystemProcessInformation)` | Live Down/Up Mbps & MB/s, Link Speed, Packet Errors, Live Ping (ms), Active Power Plan, Laptop Battery Watts & Wear %, Live Sortable Top Processes |

## Built-In In-Game HUD Overlay & Hotkeys

PulseMon includes a hardware-rendered, per-pixel alpha, click-through **In-Game HUD Overlay** (Full Card with live frametime graph or Compact Strip):

- **`Ctrl + Shift + O`** — Toggle In-Game HUD Overlay
- **`Ctrl + Shift + P`** — Cycle HUD Screen Corner (TL / TR / BL / BR) & Compact Bar mode
- **`Ctrl + Shift + R`** — Start / Stop Frametime Benchmark CSV recording (saved to `Documents\PulseMon_Bench_*.csv`)

> **Tip for Full Kernel ETW Game FPS**: Click **⚡ Elevate ETW** inside PulseMon (or run as Administrator) to enable real-time Kernel ETW tracing across all DirectX 9/10/11/12, Vulkan, and OpenGL games without injecting any hooks.

## CLI Diagnostics

```powershell
PulseMon.exe --dump                       # Print live bare-metal telemetry snapshot to console
PulseMon.exe --dump-json snapshot.json    # Export full telemetry snapshot to JSON
PulseMon.exe --self-test                  # Automated smoke test (exit code 0 on pass)
```

## Building from Source

### MinGW-w64 (UCRT) or MSVC via PowerShell
```powershell
.\build.ps1 -Config Release
# Output: dist\PulseMon.exe
```

### CMake (Visual Studio 2022 / Static CRT)
```powershell
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

## License

MIT License — see [LICENSE](LICENSE).
