#include "telemetry/fps_monitor.h"

#include <evntrace.h>
#include <evntcons.h>
#include <dwmapi.h>
#include <psapi.h>
#include <shlobj.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace pm {

FpsMonitor* FpsMonitor::s_instance = nullptr;

namespace {

static const wchar_t* kEtwSessionName = L"PulseMon_ETW_FPS_Session";

// Microsoft-Windows-DXGI {CA11C036-0102-4A2D-A6AD-F03CFED5D3C9}
static const GUID kGuidDxgi = {
    0xca11c036, 0x0102, 0x4a2d, { 0xa6, 0xad, 0xf0, 0x3c, 0xfe, 0xd5, 0xd3, 0xc9 }
};
// Microsoft-Windows-D3D9 {783ACA0A-790E-4D7F-8451-AA850511C6B9}
static const GUID kGuidD3d9 = {
    0x783aca0a, 0x790e, 0x4d7f, { 0x84, 0x51, 0xaa, 0x85, 0x05, 0x11, 0xc6, 0xb9 }
};
// Microsoft-Windows-DxgKrnl {802EC45A-1E99-4B83-9920-87C98277BA9D}
static const GUID kGuidDxgKrnl = {
    0x802ec45a, 0x1e99, 0x4b83, { 0x99, 0x20, 0x87, 0xc9, 0x82, 0x77, 0xba, 0x9d }
};

bool guidEqual(const GUID& a, const GUID& b) {
    return std::memcmp(&a, &b, sizeof(GUID)) == 0;
}

bool isIgnoredShellProcess(const std::string& lowerName) {
    if (lowerName.rfind("pulsemon", 0) == 0) return true;
    static const char* kIgnored[] = {
        "dwm.exe", "csrss.exe", "explorer.exe", "pulsemon.exe",
        "startmenuexperiencehost.exe", "searchhost.exe", "shellexperiencehost.exe",
        "textinputhost.exe", "lockapp.exe", "widgets.exe", "applicationframehost.exe",
        "sihost.exe", "taskhostw.exe", "systemsettings.exe",
        "gamebar.exe", "xboxgamebar.exe", "gamebarftserver.exe",
        "rtss.exe", "nvcontainer.exe", "nvidia overlay.exe"
    };
    for (const char* ig : kIgnored) {
        if (lowerName == ig) return true;
    }
    return false;
}

std::string toLowerCopy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// RTSS Shared Memory v2 minimal header & app entry
struct RtssHeader {
    DWORD dwSignature;
    DWORD dwVersion;
    DWORD dwAppEntrySize;
    DWORD dwAppArrOffset;
    DWORD dwAppArrSize;
    DWORD dwOSDEntrySize;
    DWORD dwOSDArrOffset;
    DWORD dwOSDArrSize;
    DWORD dwOSDFrame;
};

struct RtssAppEntry {
    DWORD dwProcessID;
    char  szName[MAX_PATH];
    DWORD dwFlags;
    DWORD dwTime0;
    DWORD dwTime1;
    DWORD dwFrames;
    DWORD dwFrameTime; // microseconds
};

std::string getDocumentsDir() {
    wchar_t path[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, path))) {
        return wideToUtf8(path);
    }
    return ".";
}

} // namespace

FpsMonitor::FpsMonitor() {
    selfPid_ = GetCurrentProcessId();
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    qpcFreq_ = (f.QuadPart > 0) ? f.QuadPart : 10000000LL;
}

FpsMonitor::~FpsMonitor() {
    stop();
}

void FpsMonitor::start(double primaryRefreshHz) {
    primaryRefreshHz_ = (primaryRefreshHz > 10.0) ? primaryRefreshHz : 60.0;
    if (running_.exchange(true)) return;
    s_instance = this;
    etwThread_ = std::thread(&FpsMonitor::etwThreadMain, this);
}

void FpsMonitor::stop() {
    if (!running_.exchange(false)) return;

    if (benchmarkActive_.load()) {
        toggleBenchmarkRecording();
    }

    // Stop ETW session to unblock ProcessTrace cleanly
    const size_t propsSize = sizeof(EVENT_TRACE_PROPERTIES) + 256 * sizeof(wchar_t);
    std::vector<uint8_t> propBuf(propsSize, 0);
    auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(propBuf.data());
    props->Wnode.BufferSize = static_cast<ULONG>(propsSize);
    props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    ControlTraceW(0, kEtwSessionName, props, EVENT_TRACE_CONTROL_STOP);

    if (traceHandle_ != 0 && traceHandle_ != INVALID_PROCESSTRACE_HANDLE) {
        CloseTrace(traceHandle_);
        traceHandle_ = 0;
    }

    if (etwThread_.joinable()) {
        etwThread_.join();
    }
    if (s_instance == this) s_instance = nullptr;
}

void WINAPI FpsMonitor::etwEventCallback(void* eventRecordPtr) {
    auto* rec = reinterpret_cast<PEVENT_RECORD>(eventRecordPtr);
    if (!rec || !s_instance || !s_instance->running_.load()) return;

    const GUID& prov = rec->EventHeader.ProviderId;
    const USHORT id = rec->EventHeader.EventDescriptor.Id;
    const uint32_t pid = rec->EventHeader.ProcessId;
    const int64_t ts = rec->EventHeader.TimeStamp.QuadPart;

    if (pid == 0 || pid == s_instance->selfPid_) return;

    if (guidEqual(prov, kGuidDxgi)) {
        // DXGI Present_Start (42) or PresentMultiplaneOverlay_Start (55)
        if (id == 42 || id == 55) {
            s_instance->onPresentEvent(pid, ts, 1);
        }
    } else if (guidEqual(prov, kGuidD3d9)) {
        // D3D9 Present_Start (1)
        if (id == 1) {
            s_instance->onPresentEvent(pid, ts, 2);
        }
    } else if (guidEqual(prov, kGuidDxgKrnl)) {
        // DxgKrnl Present (184) covers Vulkan/OpenGL/DX; PresentHistory (171) & Detailed (215) are separate deduplicated fallbacks
        if (id == 184) {
            s_instance->onPresentEvent(pid, ts, 3);
        } else if (id == 171) {
            s_instance->onPresentEvent(pid, ts, 4);
        } else if (id == 215) {
            s_instance->onPresentEvent(pid, ts, 5);
        }
    }
}

void FpsMonitor::etwThreadMain() {
    const size_t propsSize = sizeof(EVENT_TRACE_PROPERTIES) + 256 * sizeof(wchar_t);
    std::vector<uint8_t> propBuf(propsSize, 0);
    auto* props = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(propBuf.data());
    props->Wnode.BufferSize = static_cast<ULONG>(propsSize);
    props->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    props->Wnode.ClientContext = 1; // Hardware QPC clock!
    props->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    props->BufferSize = 64;
    props->MinimumBuffers = 8;
    props->MaximumBuffers = 32;
    props->FlushTimer = 1;
    props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);

    // Clean up any leftover session from a previous crash
    ControlTraceW(0, kEtwSessionName, props, EVENT_TRACE_CONTROL_STOP);

    std::memset(propBuf.data(), 0, propsSize);
    props->Wnode.BufferSize = static_cast<ULONG>(propsSize);
    props->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    props->Wnode.ClientContext = 1; // Hardware QPC
    props->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    props->BufferSize = 64;
    props->MinimumBuffers = 8;
    props->MaximumBuffers = 32;
    props->FlushTimer = 1;
    props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);

    TRACEHANDLE hSession = 0;
    ULONG st = StartTraceW(&hSession, kEtwSessionName, props);
    if (st == ERROR_ACCESS_DENIED) {
        etwDenied_.store(true);
        etwActive_.store(false);
        return;
    }
    if (st != ERROR_SUCCESS) {
        etwActive_.store(false);
        return;
    }
    sessionHandle_ = hSession;

    // Exact OS-verified ETW provider keywords (confirmed via `logman query providers`):
    //   Microsoft-Windows-DXGI:    0x2 (Events -> Present_Start=42, PresentMPO_Start=55)
    //   Microsoft-Windows-D3D9:    0x2 (Events -> Present_Start=1)
    //   Microsoft-Windows-DxgKrnl: 0x08000000 (Present) | 0x1 (Base) -> Vulkan/OpenGL/DX Present=184
    ULONG stDxgi = EnableTraceEx2(hSession, &kGuidDxgi, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                                  TRACE_LEVEL_VERBOSE, 0x2ULL, 0, 0, nullptr);
    ULONG stD3d9 = EnableTraceEx2(hSession, &kGuidD3d9, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                                  TRACE_LEVEL_VERBOSE, 0x2ULL, 0, 0, nullptr);
    ULONG stDxgk = EnableTraceEx2(hSession, &kGuidDxgKrnl, EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                                  TRACE_LEVEL_INFORMATION, 0x08000001ULL, 0, 0, nullptr);

    if (stDxgi != ERROR_SUCCESS && stD3d9 != ERROR_SUCCESS && stDxgk != ERROR_SUCCESS) {
        if (stDxgi == ERROR_ACCESS_DENIED || stDxgk == ERROR_ACCESS_DENIED) {
            etwDenied_.store(true);
        }
        ControlTraceW(hSession, kEtwSessionName, props, EVENT_TRACE_CONTROL_STOP);
        sessionHandle_ = 0;
        etwActive_.store(false);
        return;
    }

    EVENT_TRACE_LOGFILEW logFile{};
    logFile.LoggerName = const_cast<LPWSTR>(kEtwSessionName);
    logFile.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    logFile.EventRecordCallback = reinterpret_cast<PEVENT_RECORD_CALLBACK>(&FpsMonitor::etwEventCallback);

    TRACEHANDLE hTrace = OpenTraceW(&logFile);
    if (hTrace == INVALID_PROCESSTRACE_HANDLE) {
        ControlTraceW(hSession, kEtwSessionName, props, EVENT_TRACE_CONTROL_STOP);
        sessionHandle_ = 0;
        etwActive_.store(false);
        return;
    }
    traceHandle_ = hTrace;
    etwActive_.store(true);

    // Blocks until ControlTrace STOP is called
    ProcessTrace(&hTrace, 1, nullptr, nullptr);

    etwActive_.store(false);
    CloseTrace(hTrace);
    traceHandle_ = 0;

    std::memset(propBuf.data(), 0, propsSize);
    props->Wnode.BufferSize = static_cast<ULONG>(propsSize);
    props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    ControlTraceW(hSession, kEtwSessionName, props, EVENT_TRACE_CONTROL_STOP);
    sessionHandle_ = 0;
}

std::string FpsMonitor::resolveProcessName(uint32_t pid) {
    auto it = procNameCache_.find(pid);
    if (it != procNameCache_.end()) return it->second;

    std::string name;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h) {
        wchar_t buf[MAX_PATH] = {};
        DWORD sz = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, buf, &sz)) {
            std::wstring full(buf, sz);
            size_t slash = full.find_last_of(L"\\/");
            name = wideToUtf8((slash != std::wstring::npos) ? full.substr(slash + 1) : full);
        }
        CloseHandle(h);
    }
    if (name.empty()) name = "PID_" + std::to_string(pid);
    procNameCache_[pid] = name;
    return name;
}

void FpsMonitor::onPresentEvent(uint32_t pid, int64_t qpcTimestamp, int apiKind) {
    std::lock_guard<std::mutex> lock(mutex_);

    auto& stream = streams_[pid];
    if (stream.pid == 0) {
        stream.pid = pid;
        stream.name = resolveProcessName(pid);
    }

    // Deduplicate DxgKrnl if DXGI or D3D9 is already reporting presents for this PID
    if (apiKind == 1) {
        stream.lastDxgiQpc = qpcTimestamp;
        stream.api = "DXGI (D3D11/12)";
    } else if (apiKind == 2) {
        stream.lastD3d9Qpc = qpcTimestamp;
        stream.api = "Direct3D 9";
    } else if (apiKind == 3) {
        int64_t recent = std::max(stream.lastDxgiQpc, stream.lastD3d9Qpc);
        if (recent > 0 && (qpcTimestamp - recent) < qpcFreq_) {
            return; // Already counted by DXGI/D3D9!
        }
        stream.lastDxgkPresentQpc = qpcTimestamp;
        stream.api = "DxgKrnl (VK/GL/DX)";
    } else if (apiKind == 4) {
        int64_t recent = std::max({ stream.lastDxgiQpc, stream.lastD3d9Qpc, stream.lastDxgkPresentQpc });
        if (recent > 0 && (qpcTimestamp - recent) < qpcFreq_) {
            return; // Already counted by DXGI/D3D9/DxgKrnl Present!
        }
        stream.lastDxgkHistQpc = qpcTimestamp;
        stream.api = "DxgKrnl Flip";
    } else if (apiKind == 5) {
        int64_t recent = std::max({ stream.lastDxgiQpc, stream.lastD3d9Qpc, stream.lastDxgkPresentQpc, stream.lastDxgkHistQpc });
        if (recent > 0 && (qpcTimestamp - recent) < qpcFreq_) {
            return; // Already counted by DXGI/D3D9/DxgKrnl Present/PresentHistory!
        }
        stream.api = "DxgKrnl Flip";
    }

    if (stream.lastPresentQpc > 0 && qpcTimestamp > stream.lastPresentQpc) {
        double dtMs = (static_cast<double>(qpcTimestamp - stream.lastPresentQpc) * 1000.0) /
                      static_cast<double>(qpcFreq_);
        if (dtMs >= 0.15 && dtMs <= 2000.0) {
            float ft = static_cast<float>(dtMs);
            stream.frames.emplace_back(qpcTimestamp, ft);
            if (stream.frames.size() > 1000) {
                stream.frames.pop_front();
            }
            ++stream.totalFrames;

            // If benchmark recording active and this is the tracked PID, write CSV row
            if (benchmarkActive_.load() && benchFile_.is_open() &&
                (activeTrackedPid_ == 0 || pid == activeTrackedPid_)) {
                if (activeTrackedPid_ == 0) activeTrackedPid_ = pid;
                double elapsedMs = (static_cast<double>(qpcTimestamp - benchStartQpc_) * 1000.0) /
                                   static_cast<double>(qpcFreq_);
                ++benchFrameCount_;
                benchFrametimes_.push_back(ft);
                benchFile_ << benchFrameCount_ << ","
                           << std::fixed << std::setprecision(3) << elapsedMs << ","
                           << std::fixed << std::setprecision(3) << ft << ","
                           << std::fixed << std::setprecision(2) << (1000.0 / ft) << ","
                           << stream.name << "\n";
            }
        }
    }
    stream.lastPresentQpc = qpcTimestamp;
}

bool FpsMonitor::readRtssSharedMemory(FpsTelemetry& out) {
    HANDLE hMap = OpenFileMappingA(FILE_MAP_READ, FALSE, "RTSSSharedMemoryV2");
    if (!hMap) return false;

    const void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        CloseHandle(hMap);
        return false;
    }

    bool found = false;
    const auto* base = reinterpret_cast<const uint8_t*>(view);
    const auto* hdr = reinterpret_cast<const RtssHeader*>(base);

    // Signature 'RTSS' = 0x52545353 (little-endian: 0x53535452)
    if ((hdr->dwSignature == 0x52545353 || hdr->dwSignature == 0x53535452) &&
        hdr->dwAppEntrySize >= sizeof(RtssAppEntry) &&
        hdr->dwAppArrSize > 0 && hdr->dwAppArrSize <= 256) {
        DWORD nowTick = GetTickCount();
        DWORD fgPid = 0;
        if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &fgPid);

        const RtssAppEntry* best = nullptr;
        for (DWORD i = 0; i < hdr->dwAppArrSize; ++i) {
            const auto* app = reinterpret_cast<const RtssAppEntry*>(
                base + hdr->dwAppArrOffset + static_cast<size_t>(i) * hdr->dwAppEntrySize);
            if (app->dwProcessID == 0 || app->dwTime1 <= app->dwTime0 || app->dwFrames == 0) continue;
            if ((nowTick - app->dwTime1) > 2500) continue; // stale
            if (app->dwProcessID == fgPid) {
                best = app;
                break;
            }
            if (!best || app->dwFrames > best->dwFrames) best = app;
        }

        if (best) {
            double fps = 1000.0 * static_cast<double>(best->dwFrames) / static_cast<double>(best->dwTime1 - best->dwTime0);
            double ftMs = (best->dwFrameTime > 0) ? (static_cast<double>(best->dwFrameTime) / 1000.0)
                                                  : ((fps > 0.1) ? (1000.0 / fps) : 0.0);
            out.active = true;
            out.source = "RTSS SharedMem";
            out.processId = best->dwProcessID;
            std::string full(best->szName, strnlen(best->szName, MAX_PATH));
            size_t slash = full.find_last_of("\\/");
            out.processName = (slash != std::string::npos) ? full.substr(slash + 1) : full;
            out.graphicsApi = "RTSS Hook";
            out.fps = fps;
            out.fpsInstant = (ftMs > 0.1) ? (1000.0 / ftMs) : fps;
            out.frametimeMs = ftMs;
            out.frametimeAvgMs = (fps > 0.1) ? (1000.0 / fps) : ftMs;
            found = true;
        }
    }

    UnmapViewOfFile(view);
    CloseHandle(hMap);
    return found;
}

double FpsMonitor::queryDwmRefreshHz() const {
    DWM_TIMING_INFO dti{};
    dti.cbSize = sizeof(dti);
    if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &dti)) &&
        dti.rateRefresh.uiDenominator > 0 && dti.rateRefresh.uiNumerator > 0) {
        double hz = static_cast<double>(dti.rateRefresh.uiNumerator) /
                    static_cast<double>(dti.rateRefresh.uiDenominator);
        if (hz >= 23.0 && hz <= 1000.0) return hz;
    }
    return primaryRefreshHz_;
}

bool FpsMonitor::toggleBenchmarkRecording() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!benchmarkActive_.load()) {
        // Start recording
        std::time_t t = std::time(nullptr);
        std::tm tmBuf{};
        localtime_s(&tmBuf, &t);
        std::ostringstream oss;
        oss << getDocumentsDir() << "\\PulseMon_Bench_"
            << std::put_time(&tmBuf, "%Y%m%d_%H%M%S") << ".csv";
        benchPath_ = oss.str();
        benchFile_.open(benchPath_, std::ios::out | std::ios::trunc);
        if (!benchFile_.is_open()) return false;

        benchFile_ << "Frame,ElapsedMs,FrametimeMs,InstantFPS,Process\n";
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        benchStartQpc_ = now.QuadPart;
        benchFrameCount_ = 0;
        benchFrametimes_.clear();
        benchFrametimes_.reserve(10000);
        benchmarkActive_.store(true);
        return true;
    } else {
        // Stop & append benchmark summary
        benchmarkActive_.store(false);
        if (benchFile_.is_open()) {
            if (!benchFrametimes_.empty()) {
                std::vector<float> sorted = benchFrametimes_;
                std::sort(sorted.begin(), sorted.end(), std::greater<float>());
                double sum = 0.0;
                for (float v : sorted) sum += v;
                double avgFt = sum / static_cast<double>(sorted.size());
                double avgFps = (avgFt > 0.01) ? (1000.0 / avgFt) : 0.0;

                size_t n1 = std::max<size_t>(1, sorted.size() / 100);
                double sum1 = 0.0;
                for (size_t i = 0; i < n1; ++i) sum1 += sorted[i];
                double fps1Low = 1000.0 / (sum1 / static_cast<double>(n1));

                size_t n01 = std::max<size_t>(1, sorted.size() / 1000);
                double sum01 = 0.0;
                for (size_t i = 0; i < n01; ++i) sum01 += sorted[i];
                double fps01Low = 1000.0 / (sum01 / static_cast<double>(n01));

                benchFile_ << "\n# PulseMon Benchmark Summary\n"
                           << "# TotalFrames," << sorted.size() << "\n"
                           << "# AvgFPS," << std::fixed << std::setprecision(2) << avgFps << "\n"
                           << "# 1PctLowFPS," << std::fixed << std::setprecision(2) << fps1Low << "\n"
                           << "# 0.1PctLowFPS," << std::fixed << std::setprecision(2) << fps01Low << "\n"
                           << "# AvgFrametimeMs," << std::fixed << std::setprecision(3) << avgFt << "\n";
            }
            benchFile_.close();
        }
        lastBenchPath_ = benchPath_;
        return false;
    }
}

void FpsMonitor::sample(FpsTelemetry& out, BareMetalStatus& status) {
    out.displayRefreshHz = queryDwmRefreshHz();
    out.etwRunning = etwActive_.load();
    out.etwAccessDenied = etwDenied_.load();
    status.etwFpsOk = out.etwRunning;

    LARGE_INTEGER nowQpc{};
    QueryPerformanceCounter(&nowQpc);

    // Check benchmark status
    {
        std::lock_guard<std::mutex> lock(mutex_);
        out.benchmarkRecording = benchmarkActive_.load();
        out.benchmarkFrames = benchFrameCount_;
        out.lastBenchmarkPath = lastBenchPath_;
        if (out.benchmarkRecording && nowQpc.QuadPart > benchStartQpc_) {
            out.benchmarkElapsedSec = static_cast<double>(nowQpc.QuadPart - benchStartQpc_) /
                                      static_cast<double>(qpcFreq_);
        }
    }

    // 1. Primary: Kernel ETW PresentMon-grade stream
    if (out.etwRunning) {
        DWORD fgPid = 0;
        if (HWND fg = GetForegroundWindow()) {
            GetWindowThreadProcessId(fg, &fgPid);
            // Resolve real UWP / Microsoft Store / Xbox App child CoreWindow PID behind ApplicationFrameHost
            wchar_t cls[64] = {};
            if (GetClassNameW(fg, cls, 64) > 0 && std::wcscmp(cls, L"ApplicationFrameWindow") == 0) {
                if (HWND core = FindWindowExW(fg, nullptr, L"Windows.UI.Core.CoreWindow", nullptr)) {
                    DWORD corePid = 0;
                    GetWindowThreadProcessId(core, &corePid);
                    if (corePid != 0) fgPid = corePid;
                }
            }
        }

        std::lock_guard<std::mutex> lock(mutex_);

        // Prune dead/stale streams (> 8s inactive)
        for (auto it = streams_.begin(); it != streams_.end(); ) {
            if ((nowQpc.QuadPart - it->second.lastPresentQpc) > qpcFreq_ * 8) {
                it = streams_.erase(it);
            } else {
                ++it;
            }
        }

        // Select best active 3D/game PID
        const PidStream* chosen = nullptr;
        const int64_t activeWindow = qpcFreq_ * 2; // last 2 seconds

        auto isEligible = [&](const PidStream& s) {
            if (s.frames.size() < 2) return false;
            if ((nowQpc.QuadPart - s.lastPresentQpc) > activeWindow) return false;
            if (isIgnoredShellProcess(toLowerCopy(s.name))) return false;
            return true;
        };

        // Prefer foreground window if it's actively rendering frames
        auto fgIt = streams_.find(fgPid);
        if (fgIt != streams_.end() && isEligible(fgIt->second)) {
            chosen = &fgIt->second;
        }

        // Otherwise pick highest recent frame count stream (e.g., game on primary monitor while PulseMon focused)
        if (!chosen) {
            size_t bestRecent = 0;
            for (const auto& kv : streams_) {
                if (!isEligible(kv.second)) continue;
                size_t recent = 0;
                for (auto rit = kv.second.frames.rbegin(); rit != kv.second.frames.rend(); ++rit) {
                    if ((nowQpc.QuadPart - rit->first) <= qpcFreq_) ++recent;
                    else break;
                }
                if (recent > bestRecent) {
                    bestRecent = recent;
                    chosen = &kv.second;
                }
            }
        }

        if (chosen) {
            activeTrackedPid_ = chosen->pid;
            out.active = true;
            out.source = "ETW Kernel";
            out.processId = chosen->pid;
            out.processName = chosen->name;
            out.graphicsApi = chosen->api;
            out.totalFrames = chosen->totalFrames;

            // Compute exact FPS over trailing 1.0 second window
            int64_t oneSecCutoff = nowQpc.QuadPart - qpcFreq_;
            size_t count1s = 0;
            double sumFt1s = 0.0;
            for (auto rit = chosen->frames.rbegin(); rit != chosen->frames.rend(); ++rit) {
                if (rit->first < oneSecCutoff) break;
                sumFt1s += rit->second;
                ++count1s;
            }

            if (count1s > 0 && sumFt1s > 0.1) {
                out.frametimeAvgMs = sumFt1s / static_cast<double>(count1s);
                out.fps = 1000.0 / out.frametimeAvgMs;
            }

            float latestFt = chosen->frames.back().second;
            out.frametimeMs = latestFt;
            out.fpsInstant = (latestFt > 0.1f) ? (1000.0 / latestFt) : 0.0;

            // Copy up to last 600 frames for statistical 1% / 0.1% lows, P99, Jitter, Stutters
            std::vector<float> window;
            window.reserve(chosen->frames.size());
            double sumAll = 0.0;
            for (const auto& f : chosen->frames) {
                window.push_back(f.second);
                sumAll += f.second;
            }

            if (!window.empty()) {
                double mean = sumAll / static_cast<double>(window.size());
                double varSum = 0.0;
                uint32_t stutters = 0;
                double stutterThresh = std::max(mean * 2.0, mean + 12.0);
                for (float ft : window) {
                    double d = ft - mean;
                    varSum += d * d;
                    if (ft > stutterThresh) ++stutters;
                }
                out.frametimeJitterMs = std::sqrt(varSum / static_cast<double>(window.size()));
                out.stutterCount = stutters;

                std::sort(window.begin(), window.end(), std::greater<float>()); // slowest first
                size_t p99Idx = std::min<size_t>(window.size() - 1, window.size() / 100);
                out.frametimeP99Ms = window[p99Idx];

                size_t n1 = std::max<size_t>(1, window.size() / 100);
                double sum1 = 0.0;
                for (size_t i = 0; i < n1; ++i) sum1 += window[i];
                out.fps1PctLow = 1000.0 / (sum1 / static_cast<double>(n1));

                size_t n01 = std::max<size_t>(1, window.size() / 1000);
                double sum01 = 0.0;
                for (size_t i = 0; i < n01; ++i) sum01 += window[i];
                out.fps01PctLow = 1000.0 / (sum01 / static_cast<double>(n01));
            }

            // Recent frametimes for oscilloscope graph
            size_t take = std::min(chosen->frames.size(), kFrametimeGraphLen);
            out.recentFrametimesMs.resize(take);
            size_t startIdx = chosen->frames.size() - take;
            for (size_t i = 0; i < take; ++i) {
                out.recentFrametimesMs[i] = chosen->frames[startIdx + i].second;
            }
            return;
        }
    }

    // 2. Fallback: RTSS Shared Memory (works even WITHOUT Admin if RTSS/Afterburner is installed!)
    if (readRtssSharedMemory(out)) {
        status.rtssShmFound = true;
        return;
    }

    // 3. Idle / Non-Admin status
    out.active = false;
    if (out.etwRunning) {
        out.source = "ETW Ready";
        out.processName = "Waiting for 3D game";
    } else if (out.etwAccessDenied) {
        out.source = "Run as Admin (ETW FPS)";
        out.processName = "Run as Admin for all games";
    } else {
        out.source = "Standby";
        out.processName = "No active 3D app";
    }
}

} // namespace pm
