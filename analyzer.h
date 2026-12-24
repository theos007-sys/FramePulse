#pragma once

#include "telemetry.h"
#include "etw_monitor.h"
#include <string>
#include <vector>
#include <deque>
#include <unordered_map>
#include <cstdio>
#include <cctype>
#include <algorithm>
#include <cmath>

enum class Severity {
    Info,
    Warning,
    Critical
};

enum class QuickFixAction {
    None = 0,
    WindowsSecurity,
    PowerPlan,
    TaskManager,
    DisplaySettings,
    SoundSettings,
    StorageSettings
};

struct DiagnosticEvent {
    std::string timestamp;
    Severity severity = Severity::Warning;
    std::string causeTag;
    std::string summary;
    std::string fixHint;
    QuickFixAction quickFix = QuickFixAction::None;
    std::string quickFixLabel;
    std::string bgProcName;
};

struct SessionGrade {
    std::string letter = "--";
    std::string label = "Waiting";
    int tier = 0; // 0=idle, 1=S, 2=A, 3=B, 4=C, 5=D
};

inline const std::vector<std::string>& AllErrorCauseTags() {
    static const std::vector<std::string> tags = {
        "ANTIVIRUS SCAN",
        "BACKGROUND APP",
        "SHADER LOADING",
        "WINDOWS DISPLAY GLITCH",
        "AUDIO / DRIVER LAG",
        "DRIVER / USB SPIKE",
        "GAME LOADING HITCH",
        "GAME ENGINE / LAG",
        "UNEVEN FRAME PACING",
        "GPU OVERHEATING",
        "GPU MEMORY FULL",
        "GPU POWER LIMIT",
        "GPU MAXED (100%)",
        "CPU SLOWING DOWN",
        "CPU LIMIT (1 CORE)",
        "CPU MAXED OUT",
        "PC MEMORY FULL",
        "DRIVE BUSY"
    };
    return tags;
}

class StutterAnalyzer {
public:
    void Reset() {
        events_.clear();
        causeCounts_.clear();
        lastCauseTick_.clear();
        totalEvents_ = 0;
    }

    void SetAlertCooldownMs(ULONGLONG ms) {
        cooldownMs_ = ms;
    }

    ULONGLONG GetAlertCooldownMs() const {
        return cooldownMs_;
    }

    static bool EqualsIgnoreCase(const std::string& a, const std::string& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
        }
        return true;
    }

    bool IsAppIgnored(const std::string& proc) const {
        if (proc.empty()) return false;
        for (const auto& ig : ignoredApps_) {
            if (EqualsIgnoreCase(ig, proc)) return true;
        }
        return false;
    }

    bool IsErrorIgnored(const std::string& causeTag) const {
        if (causeTag.empty()) return false;
        for (const auto& ig : ignoredErrors_) {
            if (EqualsIgnoreCase(ig, causeTag)) return true;
        }
        return false;
    }

    void ApplyIgnoreRules(const std::vector<std::string>& ignoredApps,
                          const std::vector<std::string>& ignoredErrors) {
        ignoredApps_ = ignoredApps;
        ignoredErrors_ = ignoredErrors;

        std::deque<DiagnosticEvent> kept;
        causeCounts_.clear();
        totalEvents_ = 0;
        for (const auto& ev : events_) {
            if (IsErrorIgnored(ev.causeTag)) continue;
            if (ev.causeTag == "BACKGROUND APP" && IsAppIgnored(ev.bgProcName)) continue;
            kept.push_back(ev);
            causeCounts_[ev.causeTag]++;
            totalEvents_++;
        }
        events_ = std::move(kept);
    }

    SessionGrade ComputeGrade(const FrameMetrics& f) const {
        SessionGrade g;
        if (f.activePid == 0 || f.totalFrames < 30 || f.avgFps < 1.0) return g;

        double ratio = (f.low1Fps / f.avgFps) * 100.0;
        double stuttersPerMin = (double)totalEvents_ / std::max(0.25, f.sessionDurationMin);

        if (ratio >= 80.0 && stuttersPerMin <= 0.6) {
            g.letter = "S"; g.label = "Butter Smooth"; g.tier = 1;
        } else if (ratio >= 68.0 && stuttersPerMin <= 2.2) {
            g.letter = "A"; g.label = "Very Smooth"; g.tier = 2;
        } else if (ratio >= 54.0 && stuttersPerMin <= 5.0) {
            g.letter = "B"; g.label = "Playable"; g.tier = 3;
        } else if (ratio >= 38.0 && stuttersPerMin <= 10.0) {
            g.letter = "C"; g.label = "Choppy"; g.tier = 4;
        } else {
            g.letter = "D"; g.label = "Heavy Stutter"; g.tier = 5;
        }
        return g;
    }

    bool Evaluate(const FrameSpikeSignal& sig, const TelemetrySnapshot& t, DiagnosticEvent& outEvent) {
        if (!sig.isStutter && !sig.isFpsDrop && !sig.isJudder) return false;

        DiagnosticEvent ev;
        ev.timestamp = GetTimeString();

        char metricBuf[160]{};
        if (sig.isStutter) {
            snprintf(metricBuf, sizeof(metricBuf), "%.1f ms stutter (normal %.1f ms)", sig.spikeMs, sig.medianMs);
            ev.severity = (sig.spikeMs >= 45.0) ? Severity::Critical : Severity::Warning;
        } else if (sig.isFpsDrop) {
            snprintf(metricBuf, sizeof(metricBuf), "FPS dropped %.0f -> %.0f", sig.baselineFps, sig.currentFps);
            ev.severity = (sig.currentFps < sig.baselineFps * 0.55) ? Severity::Critical : Severity::Warning;
        } else {
            snprintf(metricBuf, sizeof(metricBuf), "Uneven frames (normal %.1f ms, peak %.1f ms)", sig.medianMs, sig.spikeMs);
            ev.severity = Severity::Warning;
        }

        char detailBuf[256]{};

        if (t.gpuAvailable && t.gpuThermalThrottle) {
            ev.causeTag = "GPU OVERHEATING";
            ev.severity = Severity::Critical;
            snprintf(detailBuf, sizeof(detailBuf), "%s | GPU hit %d\xC2\xB0" "C @ %u MHz and slowed down",
                     metricBuf, t.gpuTempC, t.gpuClockMhz);
            ev.fixHint = "Your graphics card is too hot. Clean dust from your PC fans, improve airflow, or raise GPU fan speed.";
        }
        else if (t.gpuAvailable && t.vramTotalMB > 0.0 && t.vramPct >= 92.0) {
            ev.causeTag = "GPU MEMORY FULL";
            ev.severity = Severity::Critical;
            snprintf(detailBuf, sizeof(detailBuf), "%s | Graphics memory %.1f/%.1f GB (%.0f%% full)",
                     metricBuf, t.vramUsedMB / 1024.0, t.vramTotalMB / 1024.0, t.vramPct);
            ev.fixHint = "Graphics memory ran out. Lower Texture Quality in-game, turn off Ray Tracing, or close web browsers.";
            ev.quickFix = QuickFixAction::TaskManager;
            ev.quickFixLabel = "Task Mgr";
        }
        else if (sig.defenderScanActive) {
            ev.causeTag = "ANTIVIRUS SCAN";
            ev.severity = Severity::Critical;
            snprintf(detailBuf, sizeof(detailBuf), "%s | Windows Defender scanned files (%d events)",
                     metricBuf, sig.defenderEvents);
            ev.fixHint = "Windows Security scanned files mid-game. Add your game folder to Windows Security -> Exclusions.";
            ev.quickFix = QuickFixAction::WindowsSecurity;
            ev.quickFixLabel = "Security";
        }
        else if (sig.d3d12PsoActive && sig.isStutter) {
            ev.causeTag = "SHADER LOADING";
            snprintf(detailBuf, sizeof(detailBuf), "%s | Game compiled new DirectX 12 shaders (%d events)",
                     metricBuf, sig.d3d12PsoEvents);
            ev.fixHint = "The game is preparing new visual effects for the first time. This usually clears up after a few minutes of play.";
        }
        else if (sig.dwmGlitchActive) {
            ev.causeTag = "WINDOWS DISPLAY GLITCH";
            snprintf(detailBuf, sizeof(detailBuf), "%s | Windows desktop display dropped frames (%d events)",
                     metricBuf, sig.dwmGlitchEvents);
            ev.fixHint = "Windows briefly clashed with the game display. Try Fullscreen mode or match refresh rates on dual monitors.";
            ev.quickFix = QuickFixAction::DisplaySettings;
            ev.quickFixLabel = "Display";
        }
        else if (!t.topBgProcName.empty() && t.topBgProcCpuPct >= 10.0) {
            ev.causeTag = "BACKGROUND APP";
            ev.bgProcName = t.topBgProcName;
            snprintf(detailBuf, sizeof(detailBuf), "%s | %s used %.1f%% CPU in the background",
                     metricBuf, t.topBgProcName.c_str(), t.topBgProcCpuPct);
            ev.fixHint = "Close or pause " + t.topBgProcName + " while playing so it stops stealing processor power.";
            ev.quickFix = QuickFixAction::TaskManager;
            ev.quickFixLabel = "Task Mgr";
        }
        else if (t.cpuThrottling && t.cpuMaxMhz > 0) {
            ev.causeTag = "CPU SLOWING DOWN";
            ev.severity = Severity::Critical;
            snprintf(detailBuf, sizeof(detailBuf), "%s | Processor dropped to %lu/%lu MHz under load",
                     metricBuf, t.cpuCurrentMhz, t.cpuMaxMhz);
            ev.fixHint = "Your processor slowed down (likely heat or power limit). Check CPU cooler temps and use High Performance power mode.";
            ev.quickFix = QuickFixAction::PowerPlan;
            ev.quickFixLabel = "Power";
        }
        else if (sig.audioGlitchActive) {
            ev.causeTag = "AUDIO / DRIVER LAG";
            snprintf(detailBuf, sizeof(detailBuf), "%s | Sound glitch detected (%d events), driver lag %.1f%%",
                     metricBuf, sig.audioGlitchEvents, t.cpuDpcIrqPct);
            ev.fixHint = "A sound or USB driver delayed your PC. Update audio drivers or lower mouse/controller polling rate to 1000 Hz.";
            ev.quickFix = QuickFixAction::SoundSettings;
            ev.quickFixLabel = "Sound";
        }
        else if (t.cpuDpcIrqPct >= 10.0 || t.cpuKernelPct >= 28.0) {
            ev.causeTag = "DRIVER / USB SPIKE";
            snprintf(detailBuf, sizeof(detailBuf), "%s | System driver lag spiked to %.1f%%",
                     metricBuf, t.cpuDpcIrqPct);
            ev.fixHint = "A Windows driver briefly paused the CPU. Close RGB/overlay apps, update drivers, or try 1000 Hz USB polling.";
            ev.quickFix = QuickFixAction::TaskManager;
            ev.quickFixLabel = "Task Mgr";
        }
        else if (t.ramPct >= 92.0) {
            ev.causeTag = "PC MEMORY FULL";
            ev.severity = Severity::Critical;
            snprintf(detailBuf, sizeof(detailBuf), "%s | System RAM %.1f/%.1f GB (%.0f%% full)",
                     metricBuf, t.ramUsedGB, t.ramTotalGB, t.ramPct);
            ev.fixHint = "Your PC ran out of RAM and slowed down. Close extra Chrome tabs, Discord, or other background programs.";
            ev.quickFix = QuickFixAction::TaskManager;
            ev.quickFixLabel = "Task Mgr";
        }
        else if (t.diskBusyPct >= 80.0 || t.diskQueueLen >= 3.0) {
            ev.causeTag = "DRIVE BUSY";
            snprintf(detailBuf, sizeof(detailBuf), "%s | Storage drive %.0f%% busy (queue %.1f)",
                     metricBuf, t.diskBusyPct, t.diskQueueLen);
            ev.fixHint = "Your drive is busy with another task. Pause downloads or Windows Updates while gaming, or use an SSD.";
            ev.quickFix = QuickFixAction::StorageSettings;
            ev.quickFixLabel = "Storage";
        }
        else if (sig.isStutter && (t.gameDiskReadMBs >= 25.0 || t.gamePageFaultsPerSec >= 3500.0)) {
            ev.causeTag = "GAME LOADING HITCH";
            snprintf(detailBuf, sizeof(detailBuf), "%s | Game read %.1f MB/s from storage",
                     metricBuf, t.gameDiskReadMBs);
            ev.fixHint = "The game paused briefly while loading map files. Keep the game on an SSD and set Shader Cache to 10GB+.";
            ev.quickFix = QuickFixAction::StorageSettings;
            ev.quickFixLabel = "Storage";
        }
        else if (t.gpuAvailable && t.gpuPowerThrottle && t.gpuUtilPct >= 88.0) {
            ev.causeTag = "GPU POWER LIMIT";
            snprintf(detailBuf, sizeof(detailBuf), "%s | GPU hit %.0fW/%.0fW power limit (%d\xC2\xB0" "C)",
                     metricBuf, t.gpuPowerW, t.gpuPowerLimitW, t.gpuTempC);
            ev.fixHint = "Your graphics card hit its power ceiling. Cap your FPS slightly lower for steadier gameplay.";
            ev.quickFix = QuickFixAction::PowerPlan;
            ev.quickFixLabel = "Power";
        }
        else if (t.cpuMaxCorePct >= 92.0 && (!t.gpuAvailable || t.gpuUtilPct < 88.0)) {
            ev.causeTag = "CPU LIMIT (1 CORE)";
            snprintf(detailBuf, sizeof(detailBuf), "%s | Main CPU core %.0f%% maxed, GPU waiting at %.0f%%",
                     metricBuf, t.cpuMaxCorePct, t.gpuUtilPct);
            ev.fixHint = "Your processor is holding back FPS. Lower View Distance, Shadows, Crowd Density, or Physics in-game.";
        }
        else if (t.cpuTotalPct >= 90.0) {
            ev.causeTag = "CPU MAXED OUT";
            snprintf(detailBuf, sizeof(detailBuf), "%s | Total CPU %.0f%% maxed (GPU %.0f%%)",
                     metricBuf, t.cpuTotalPct, t.gpuUtilPct);
            ev.fixHint = "Your processor is completely full. Close background apps, browsers, or screen recorders while playing.";
            ev.quickFix = QuickFixAction::TaskManager;
            ev.quickFixLabel = "Task Mgr";
        }
        else if (t.gpuAvailable && t.gpuUtilPct >= 96.0) {
            ev.causeTag = "GPU MAXED (100%)";
            snprintf(detailBuf, sizeof(detailBuf), "%s | GPU 100%% @ %u MHz (%d\xC2\xB0" "C), CPU %.0f%%",
                     metricBuf, t.gpuClockMhz, t.gpuTempC, t.cpuTotalPct);
            ev.fixHint = "Your graphics card is working at full capacity. Turn on DLSS/FSR or lower Lighting, Fog, and Shadows.";
        }
        else if (sig.isJudder) {
            ev.causeTag = "UNEVEN FRAME PACING";
            snprintf(detailBuf, sizeof(detailBuf), "%s | Choppy frame timing (CPU %.0f%%, GPU %.0f%%)",
                     metricBuf, t.cpuTotalPct, t.gpuUtilPct);
            ev.fixHint = "Frames are arriving unevenly. Cap your FPS 3-5 below your monitor refresh rate and enable NVIDIA Reflex.";
            ev.quickFix = QuickFixAction::DisplaySettings;
            ev.quickFixLabel = "Display";
        }
        else {
            ev.causeTag = "GAME ENGINE / LAG";
            snprintf(detailBuf, sizeof(detailBuf), "%s | Hardware had headroom (CPU %.0f%%, GPU %.0f%%)",
                     metricBuf, t.cpuTotalPct, t.gpuUtilPct);
            ev.fixHint = "Your PC hardware was fine — this brief pause came from the game itself or online server lag.";
        }

        if (IsErrorIgnored(ev.causeTag)) return false;
        if (ev.causeTag == "BACKGROUND APP" && IsAppIgnored(ev.bgProcName)) return false;

        ev.summary = detailBuf;
        events_.push_front(ev);
        if (events_.size() > 120) events_.pop_back();

        ULONGLONG nowTick = GetTickCount64();
        if (cooldownMs_ > 0) {
            auto itCd = lastCauseTick_.find(ev.causeTag);
            if (itCd != lastCauseTick_.end() && (nowTick - itCd->second) < cooldownMs_) {
                return false;
            }
            lastCauseTick_[ev.causeTag] = nowTick;
        }
        causeCounts_[ev.causeTag]++;
        totalEvents_++;
        outEvent = ev;
        return true;
    }

    const std::deque<DiagnosticEvent>& GetEvents() const { return events_; }
    int GetTotalEvents() const { return totalEvents_; }

    std::string GetTopCausesSummary() const {
        if (totalEvents_ == 0) {
            return "No stutters or FPS drops detected yet — gameplay is running smoothly.";
        }
        std::vector<std::pair<std::string, int>> ranked(causeCounts_.begin(), causeCounts_.end());
        std::sort(ranked.begin(), ranked.end(),
                  [](const auto& a, const auto& b) { return a.second > b.second; });

        std::string out = "Top Causes: ";
        int shown = 0;
        for (const auto& kv : ranked) {
            if (shown >= 3) break;
            if (shown > 0) out += "   |   ";
            int pct = (int)std::round(100.0 * kv.second / totalEvents_);
            char buf[96]{};
            snprintf(buf, sizeof(buf), "%s (%d%%, %dx)", kv.first.c_str(), pct, kv.second);
            out += buf;
            shown++;
        }
        return out;
    }

private:
    std::deque<DiagnosticEvent> events_;
    std::unordered_map<std::string, int> causeCounts_;
    std::unordered_map<std::string, ULONGLONG> lastCauseTick_;
    ULONGLONG cooldownMs_ = 4000;
    int totalEvents_ = 0;
    std::vector<std::string> ignoredApps_;
    std::vector<std::string> ignoredErrors_;

    static std::string GetTimeString() {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char buf[16]{};
        snprintf(buf, sizeof(buf), "%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
        return buf;
    }
};
