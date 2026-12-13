# PulseMon — Bare-Metal Windows Performance Monitor

**PulseMon** is an ultra-lightweight, single-executable (`PulseMon.exe`), hardware-accelerated performance monitor for Windows 10 & 11 built directly on bare-metal hardware interfaces and kernel APIs — **zero installers, zero runtimes, zero external DLL dependencies**.

## Download

Grab the single standalone native executable for your architecture from [GitHub Releases](https://github.com/AKMessi/performance-monitor/releases):

| File | Platform | Supported Systems |
|---|---|---|
| **`PulseMon-x64.exe`** | Windows x64 (64-bit) | Intel & AMD Desktops/Laptops, Windows 10 (1507–22H2), Windows 11, Server 2016–2025 |
| **`PulseMon-arm64.exe`** | Windows ARM64 (Native) | Qualcomm Snapdragon X Elite / X Plus, Surface Pro ARM, Parallels / VMware Windows 11 ARM64 |

*(Windows does not have a single PE binary format that runs natively on both x64 and ARM64 CPUs, so each release ships a dedicated native zero-dependency `.exe` for both architectures.)*

## Bare-Metal Architecture & Metrics

| Subsystem | Bare-Metal Sources | Live Metrics |
|---|---|---|
| **Game FPS & Frame Pacing** | Kernel **ETW** (`DXGI`, `D3D9`, `DxgKrnl` with QPC hardware timestamps), **RTSS SharedMem v2**, **DWM** | Instant & Avg FPS, Frametime (ms), true **1% Low** & **0.1% Low FPS**, P99 latency, Jitter, Stutter count, Live Oscilloscope, CSV Benchmark Logging (`Ctrl+Shift+R`) — **zero DLL injection (anti-cheat safe!)** |
| **CPU & Per-Core Telemetry** | Direct **`CPUID`**, `GetLogicalProcessorInformationEx` (P-Core/E-Core & >64-core Processor Groups), **`ntdll!NtQuerySystemInformation`**, Kernel Hardware **`APERF/MPERF`** | Total / User / Kernel / DPC / ISR %, **Per-Core Live Usage %**, **Per-Core Live Boost Clocks (MHz)**, Peak/Avg Clock, Thermal/Power Throttle limit, L1/L2/L3 caches, ISA flags, IRQs/s, Context Switches/s |
| **CPU Thermal & Power** | Cascading Multi-Source Engine: **HWiNFO SHM2**, **LibreHardwareMonitor WMI**, **Windows EMI RAPL** (`IOCTL_EMI_GET_MEASUREMENT`), **AMD APU Die**, **PawnIO** detection, Smart dummy-filtered **ACPI** | CPU Package / Die Temp (°C/°F), CPU Package Power (W), Core Voltage (V), active telemetry source badge |
| **Multi-GPU, VRAM & AI NPU** | **DXGI 1.6**, **DXCore MCDM** + **`D3DKMTQueryStatistics`** (auto-detects Qualcomm Hexagon / Intel AI Boost / AMD Ryzen AI NPUs), **NVIDIA NVML** (`nvml.dll`), **AMD ADL2 PMLog / OverdriveN** (`atiadlxx.dll`), **Intel IGCL** (`ControlLib.dll`), Universal **WDDM** | Multi-GPU switcher, GPU Load %, Edge / **Hotspot (Junction)** / VRAM Temps, Core & Memory Clocks (MHz), Dedicated & Shared VRAM (GB & %), Board Power (W), Voltage (mV), Fan RPM/%, PCIe Gen/Width, Throttle Flags, WDDM engines, **Auto-detected NPU Utilization % & Memory** |
| **Memory & Paging** | Raw **SMBIOS Type 17** (`GetSystemFirmwareTable('RSMB')`), `GlobalMemoryStatusEx`, `GetPerformanceInfo`, `NtQuerySystemInformation` | Installed RAM DIMMs & real DDR MT/s speed, Used/Available GB, Commit Charge, Standby Cache, Kernel Paged & Non-Paged Pools, Page & Hard Faults/sec |
| **Storage & Drives** | Direct `IOCTL_STORAGE_QUERY_PROPERTY` (`StorageDeviceTemperatureProperty`, `StorageDeviceProperty`) + PDH `PhysicalDisk` | Per-drive Model, Bus Type (`NVMe`/`SATA`/`USB`), Capacity, Live Read/Write MB/s, Active %, IOPS, Latency (ms), Queue Depth, **Bare-Metal Drive Temperature (°C)** |
| **Network & System** | Routing-aware `GetBestInterface` + Dual NDIS **`GetIfTable2Ex` (`MibIfTableNormal` + `MibIfTableRaw`)** + PDH `\Network Interface` & `\Network Adapter` fusion, Async ICMP Ping (`IcmpSendEcho`), `PowerGetActiveScheme`, Battery IOCTLs, `NtQuerySystemInformation(SystemProcessInformation)` | Live Down/Up Mbps & MB/s (accurate on ARM64 Wi-Fi / NetAdapterCx / WDI / VPNs), Link Speed, Packet Errors, Live Ping (ms), Active Power Plan, Laptop Battery Watts & Wear %, Live Sortable Top Processes |

## Built-In Customizable In-Game HUD Overlay & Hotkeys

PulseMon includes a featherweight, hardware **DirectComposition MPO** click-through **In-Game HUD Overlay** (with automatic RTSS FSE OSD bridge) featuring **16 independently toggleable metrics**, **4 one-click presets** (`Minimal FPS`, `Gaming Pro`, `Thermal & Power`, `Full Bare-Metal`), **Full Card** or **Compact Horizontal Bar** modes, adjustable transparency, smart auto-hiding of unsupported sensors, and a **live 1:1 WYSIWYG preview** inside the **HUD Overlay** tab:

- **Selectable Metrics**: Game FPS & Frametime, 1% / 0.1% Lows & P99, Live Frametime Oscilloscope, GPU Load & Temp, GPU Hotspot Temp, GPU Core/Mem Clocks, GPU Power/Voltage/Fan, Dedicated / Unified UMA GPU Memory, CPU Load & Temp, CPU Boost Clocks, CPU Package Power, Per-Core Mini Bars, Auto-Detected AI NPU Load & Memory, RAM Usage, Disk Read/Write I/O, and Network Speed & Ping.
- **`Ctrl + Shift + O`** — Toggle Click-Through HUD Overlay
- **`Ctrl + Shift + P`** — Cycle HUD Screen Corner (TL / TR / BL / BR) & Compact Bar mode
- **`Ctrl + Shift + R`** — Start / Stop Frametime Benchmark CSV recording (saved to `Documents\PulseMon_Bench_*.csv`)
- **`PulseMon.exe --overlay`** — Launch directly into ultra-lightweight **HUD-Only + System Tray** mode without opening the dashboard window.

> **Out-of-the-Box Kernel ETW Game FPS**: Release builds (`PulseMon-x64.exe` & `PulseMon-arm64.exe`) request Administrator elevation on launch so real-time Kernel ETW game FPS (`DXGI`, `D3D9`, `DxgKrnl`) works automatically across all DirectX 9/10/11/12, Vulkan, OpenGL, and ARM64 games without injecting any hooks.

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

### CMake (MSVC Static CRT)
```powershell
cmake -B build -A x64
cmake --build build --config Release
```

## License

MIT License — see [LICENSE](LICENSE).
