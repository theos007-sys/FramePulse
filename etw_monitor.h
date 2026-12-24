#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <psapi.h>
#include <string>
#include <vector>
#include <deque>
#include <unordered_map>
#include <algorithm>
#include <mutex>
#include <atomic>
#include <cmath>
#include <cstdio>

static const GUID GUID_DXGI = {
    0xCA11C036, 0x0102, 0x4A2D, { 0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9 }
};
static const GUID GUID_DXGKRNL = {
    0x802EC45A, 0x1E99, 0x4B83, { 0x99, 0x20, 0x87, 0xC9, 0x82, 0x77, 0xBA, 0x9D }
};
static const GUID GUID_D3D9 = {
    0x783ACA0A, 0x790E, 0x4D7F, { 0x84, 0x51, 0xAA, 0x85, 0x05, 0x11, 0xC6, 0xB9 }
};
static const GUID GUID_ANTIMALWARE = {
    0x0A002690, 0x3839, 0x4E3A, { 0xB3, 0xB6, 0x96, 0xD8, 0xDF, 0x86, 0x8D, 0x99 }
};
static const GUID GUID_D3D12 = {
    0x5D8087DD, 0x3A9B, 0x4F56, { 0x90, 0xDF, 0x49, 0x19, 0x6C, 0xDC, 0x4F, 0x11 }
};
static const GUID GUID_DWMCORE = {
    0x9E9BBA3C, 0x2E38, 0x40CB, { 0x99, 0xF4, 0x9E, 0x82, 0x81, 0x42, 0x51, 0x64 }
};
static const GUID GUID_AUDIO = {
    0xAE4BD3BE, 0xF36F, 0x45B6, { 0x8D, 0x21, 0xBD, 0xD6, 0xFB, 0x83, 0x28, 0x53 }
};

static const wchar_t* ETW_SESSION_NAME = L"FramePulseLiveMonitorSession";

enum class StutterSensitivity {
    Standard = 0,     // >2.1x median & >=22ms
    Competitive = 1,  // >1.75x median & >=16ms
    SevereOnly = 2    // >2.8x median & >=40ms
};

struct ProviderHealth {
    bool dxgi = false;
    bool dxgkrnl = false;
    bool d3d12 = false;
    bool dwm = false;
    bool defender = false;
    bool audio = false;

    int EnabledCount() const {
        return (int)dxgi + (int)dxgkrnl + (int)d3d12 + (int)dwm + (int)defender + (int)audio;
    }
};

struct FrameMetrics {
    DWORD activePid = 0;
    std::string activeProcName;
    bool lockedTarget = false;
    bool targetFocused = true;
    bool etwRunning = false;
    std::string etwStatus = "Starting ETW...";
    ProviderHealth health;

    double avgFps = 0.0;
    double baselineFps = 0.0;
    double low1Fps = 0.0;
    double low01Fps = 0.0;
    double avgFrameMs = 0.0;
    double medianFrameMs = 0.0;
    double p95FrameMs = 0.0;
    double p99FrameMs = 0.0;
    double lastFrameMs = 0.0;
    double maxSpikeMs = 0.0;
    uint64_t totalFrames = 0;
    uint64_t unfocusedExcluded = 0;
    uint64_t pauseExcluded = 0;
    uint64_t loadingExcluded = 0;
    double sessionDurationMin = 0.0;

    std::string periodicPattern;
    std::vector<float> recentFrameTimes;
};

struct FrameSpikeSignal {
    bool isStutter = false;
    bool isFpsDrop = false;
    bool isJudder = false;
    double spikeMs = 0.0;
    double medianMs = 0.0;
    double currentFps = 0.0;
    double baselineFps = 0.0;
    DWORD pid = 0;
    std::string procName;

    bool defenderScanActive = false;
    int  defenderEvents = 0;
    bool d3d12PsoActive = false;
    int  d3d12PsoEvents = 0;
    bool dwmGlitchActive = false;
    int  dwmGlitchEvents = 0;
    bool audioGlitchActive = false;
    int  audioGlitchEvents = 0;
};

class EtwFrameMonitor {
public:
    static EtwFrameMonitor* g_instance;

    bool Start() {
        g_instance = this;
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        qpcFreq_ = (double)freq.QuadPart;
        selfPid_ = GetCurrentProcessId();
        sessionStartTick_ = GetTickCount64();

        running_ = true;
        etwThread_ = CreateThread(NULL, 0, EtwThreadProc, this, 0, NULL);
        return etwThread_ != NULL;
    }

    void Stop() {
        running_ = false;
        StopSession();
        if (etwThread_) {
            WaitForSingleObject(etwThread_, 2000);
            CloseHandle(etwThread_);
            etwThread_ = NULL;
        }
    }

    void SetSensitivity(StutterSensitivity s) {
        sensitivity_.store((int)s, std::memory_order_relaxed);
    }

    StutterSensitivity GetSensitivity() const {
        return (StutterSensitivity)sensitivity_.load(std::memory_order_relaxed);
    }

    void SetSuppressLoading(bool en) {
        suppressLoading_.store(en, std::memory_order_relaxed);
    }

    bool GetSuppressLoading() const {
        return suppressLoading_.load(std::memory_order_relaxed);
    }

    void SetJudderEnabled(bool en) {
        judderEnabled_.store(en, std::memory_order_relaxed);
    }

    bool GetJudderEnabled() const {
        return judderEnabled_.load(std::memory_order_relaxed);
    }

    void SetWarmupGraceSec(int sec) {
        warmupGraceSec_.store(std::clamp(sec, 0, 60), std::memory_order_relaxed);
    }

    int GetWarmupGraceSec() const {
        return warmupGraceSec_.load(std::memory_order_relaxed);
    }

    void SetIgnoreUnfocused(bool en) {
        ignoreUnfocused_.store(en, std::memory_order_relaxed);
    }

    bool GetIgnoreUnfocused() const {
        return ignoreUnfocused_.load(std::memory_order_relaxed);
    }

    void ToggleLockTarget() {
        std::lock_guard<std::mutex> lk(mtx_);
        if (lockedPid_ != 0) lockedPid_ = 0;
        else if (activePid_ != 0) lockedPid_ = activePid_;
    }

    void ResetStats() {
        std::lock_guard<std::mutex> lk(mtx_);
        frameWindow_.clear();
        graphHistory_.clear();
        fpsHistory10s_.clear();
        stutterTicks_.clear();
        periodicPattern_.clear();
        maxSpikeMs_ = 0.0;
        totalFrames_ = 0;
        unfocusedExcluded_ = 0;
        pauseExcluded_ = 0;
        loadingExcluded_ = 0;
        transitionGraceUntil_ = 0;
        ULONGLONG now = GetTickCount64();
        pidSwitchTick_ = now;
        sessionStartTick_ = now;
    }

    FrameMetrics GetMetricsAndDetectSpikes(FrameSpikeSignal& outSignal) {
        HWND fg = GetForegroundWindow();
        DWORD fgPid = 0;
        if (fg) GetWindowThreadProcessId(fg, &fgPid);
        cachedFgPid_.store(fgPid, std::memory_order_relaxed);

        std::lock_guard<std::mutex> lk(mtx_);
        FrameMetrics m;
        m.etwRunning = etwActive_.load();
        m.etwStatus = etwStatus_;
        m.health = health_;
        m.lockedTarget = (lockedPid_ != 0);

        ULONGLONG now = GetTickCount64();

        if (lockedPid_ != 0) {
            if (activePid_ != lockedPid_) SwitchActivePid(lockedPid_, now);
        } else {
            SelectBestGamePid(now, fgPid);
        }

        m.activePid = activePid_;
        m.targetFocused = (activePid_ != 0 && (fgPid == activePid_ || fgPid == selfPid_));
        if (activePid_ != 0) {
            m.activeProcName = GetProcessNameCached(activePid_);
        }

        while (!frameWindow_.empty() && (now - frameWindow_.front().tickMs > 5000)) {
            frameWindow_.pop_front();
        }
        while (!fpsHistory10s_.empty() && (now - fpsHistory10s_.front().first > 10000)) {
            fpsHistory10s_.pop_front();
        }

        auto pruneTicks = [now](std::deque<ULONGLONG>& q) {
            while (!q.empty() && (now - q.front() > 400)) q.pop_front();
        };
        pruneTicks(defenderTicks_);
        pruneTicks(d3d12PsoTicks_);
        pruneTicks(dwmGlitchTicks_);
        pruneTicks(audioGlitchTicks_);

        m.totalFrames = totalFrames_;
        m.unfocusedExcluded = unfocusedExcluded_;
        m.pauseExcluded = pauseExcluded_;
        m.loadingExcluded = loadingExcluded_;
        m.maxSpikeMs = maxSpikeMs_;
        m.periodicPattern = periodicPattern_;
        m.sessionDurationMin = std::max(0.05, (double)(now - sessionStartTick_) / 60000.0);
        m.recentFrameTimes.assign(graphHistory_.begin(), graphHistory_.end());

        if (frameWindow_.size() >= 8) {
            double sum1s = 0.0;
            int cnt1s = 0;
            double maxRecentSpike = 0.0;
            for (auto it = frameWindow_.rbegin(); it != frameWindow_.rend(); ++it) {
                if (now - it->tickMs <= 1000) {
                    sum1s += it->ftMs;
                    cnt1s++;
                    if (now - it->tickMs <= 280 && it->ftMs > maxRecentSpike) {
                        maxRecentSpike = it->ftMs;
                    }
                } else {
                    break;
                }
            }

            if (cnt1s > 0 && sum1s > 0.0) {
                m.avgFrameMs = sum1s / cnt1s;
                m.avgFps = 1000.0 / m.avgFrameMs;
                fpsHistory10s_.push_back({ now, m.avgFps });
            }

            if (!fpsHistory10s_.empty()) {
                double sumB = 0.0;
                for (const auto& kv : fpsHistory10s_) sumB += kv.second;
                m.baselineFps = sumB / fpsHistory10s_.size();
            }

            std::vector<double> sorted;
            sorted.reserve(frameWindow_.size());
            for (const auto& f : frameWindow_) sorted.push_back(f.ftMs);
            std::sort(sorted.begin(), sorted.end());

            size_t n = sorted.size();
            m.medianFrameMs = sorted[n / 2];
            m.p95FrameMs = sorted[(size_t)std::min<size_t>(n - 1, (size_t)(n * 0.95))];
            m.p99FrameMs = sorted[(size_t)std::min<size_t>(n - 1, (size_t)(n * 0.99))];
            m.lastFrameMs = frameWindow_.back().ftMs;

            size_t idx1 = (size_t)std::min<size_t>(n - 1, (size_t)(n * 0.99));
            double sumWorst1 = 0.0;
            size_t cntWorst1 = 0;
            for (size_t i = idx1; i < n; ++i) { sumWorst1 += sorted[i]; cntWorst1++; }
            if (cntWorst1 > 0 && sumWorst1 > 0.0) m.low1Fps = 1000.0 / (sumWorst1 / cntWorst1);

            size_t idx01 = (size_t)std::min<size_t>(n - 1, (size_t)(n * 0.999));
            if (sorted[idx01] > 0.0) m.low01Fps = 1000.0 / sorted[idx01];

            int judderJumps = 0;
            double judderDeltaThresh = std::max(6.5, m.medianFrameMs * 0.65);
            for (size_t i = frameWindow_.size() > 1 ? frameWindow_.size() - 1 : 0; i > 0; --i) {
                if (now - frameWindow_[i].tickMs > 500) break;
                double diff = std::abs(frameWindow_[i].ftMs - frameWindow_[i - 1].ftMs);
                if (diff >= judderDeltaThresh) judderJumps++;
            }

            ULONGLONG warmupMs = (ULONGLONG)std::max(0, warmupGraceSec_.load(std::memory_order_relaxed)) * 1000ULL;
            bool warmedUp = (warmupMs == 0) ? ((now - pidSwitchTick_) > 1200) : ((now - pidSwitchTick_) > warmupMs);
            bool inLoadingGrace = suppressLoading_.load(std::memory_order_relaxed) && (now < transitionGraceUntil_);
            bool focusOk = !ignoreUnfocused_.load(std::memory_order_relaxed) || m.targetFocused;
            if (warmedUp && !inLoadingGrace && focusOk && m.medianFrameMs > 1.0 && m.medianFrameMs < 200.0) {
                StutterSensitivity sens = GetSensitivity();
                double mult = 2.1, addMs = 12.0, floorMs = 22.0, dropRatio = 0.72;
                if (sens == StutterSensitivity::Competitive) {
                    mult = 1.75; addMs = 8.0; floorMs = 16.0; dropRatio = 0.78;
                } else if (sens == StutterSensitivity::SevereOnly) {
                    mult = 2.8; addMs = 20.0; floorMs = 40.0; dropRatio = 0.60;
                }

                double stutterThresh = std::max({ m.medianFrameMs * mult, m.medianFrameMs + addMs, floorMs });

                auto populateCulprits = [&]() {
                    outSignal.pid = activePid_;
                    outSignal.procName = m.activeProcName;
                    outSignal.medianMs = m.medianFrameMs;
                    outSignal.currentFps = m.avgFps;
                    outSignal.baselineFps = m.baselineFps;

                    outSignal.defenderEvents = (int)defenderTicks_.size();
                    outSignal.defenderScanActive = outSignal.defenderEvents >= 2;
                    outSignal.d3d12PsoEvents = (int)d3d12PsoTicks_.size();
                    outSignal.d3d12PsoActive = outSignal.d3d12PsoEvents >= 1;
                    outSignal.dwmGlitchEvents = (int)dwmGlitchTicks_.size();
                    outSignal.dwmGlitchActive = outSignal.dwmGlitchEvents >= 1;
                    outSignal.audioGlitchEvents = (int)audioGlitchTicks_.size();
                    outSignal.audioGlitchActive = outSignal.audioGlitchEvents >= 1;
                };

                if (maxRecentSpike >= stutterThresh && (now - lastStutterAlertTick_ > 900)) {
                    outSignal.isStutter = true;
                    outSignal.spikeMs = maxRecentSpike;
                    populateCulprits();
                    lastStutterAlertTick_ = now;
                    RecordStutterForPeriodicity(now);
                    m.periodicPattern = periodicPattern_;
                } else if (m.baselineFps >= 30.0 && m.avgFps > 2.0 &&
                           m.avgFps < m.baselineFps * dropRatio &&
                           (now - lastDropAlertTick_ > 2500)) {
                    outSignal.isFpsDrop = true;
                    outSignal.spikeMs = m.avgFrameMs;
                    populateCulprits();
                    lastDropAlertTick_ = now;
                } else if (judderEnabled_.load(std::memory_order_relaxed) &&
                           sens != StutterSensitivity::SevereOnly &&
                           judderJumps >= 5 && (now - lastJudderAlertTick_ > 3000)) {
                    outSignal.isJudder = true;
                    outSignal.spikeMs = maxRecentSpike > 0.0 ? maxRecentSpike : m.avgFrameMs;
                    populateCulprits();
                    lastJudderAlertTick_ = now;
                }
            }
        }
        return m;
    }

private:
    struct FrameSample { ULONGLONG tickMs; double ftMs; };
    struct PidTrack {
        LONGLONG lastTs = 0;
        ULONGLONG lastDxgiTick = 0;
        ULONGLONG lastSeenTick = 0;
        ULONGLONG windowStartTick = 0;
        uint32_t framesInWindow = 0;
    };

    std::mutex mtx_;
    std::atomic<bool> running_{ false };
    std::atomic<bool> etwActive_{ false };
    std::atomic<DWORD> cachedFgPid_{ 0 };
    std::atomic<int> sensitivity_{ (int)StutterSensitivity::Standard };
    std::atomic<bool> suppressLoading_{ true };
    std::atomic<bool> judderEnabled_{ true };
    std::atomic<int> warmupGraceSec_{ 15 };
    std::atomic<bool> ignoreUnfocused_{ true };
    uint64_t loadingExcluded_ = 0;
    ULONGLONG transitionGraceUntil_ = 0;
    std::string etwStatus_ = "Initializing...";
    ProviderHealth health_;

    HANDLE etwThread_ = NULL;
    TRACEHANDLE sessionHandle_ = 0;
    TRACEHANDLE traceHandle_ = INVALID_PROCESSTRACE_HANDLE;
    double qpcFreq_ = 10000000.0;
    DWORD selfPid_ = 0;

    DWORD activePid_ = 0;
    DWORD lockedPid_ = 0;
    std::unordered_map<DWORD, PidTrack> pidTracks_;
    std::unordered_map<DWORD, std::string> pidNames_;
    std::deque<FrameSample> frameWindow_;
    std::deque<float> graphHistory_;
    std::deque<std::pair<ULONGLONG, double>> fpsHistory10s_;

    std::deque<ULONGLONG> defenderTicks_;
    std::deque<ULONGLONG> d3d12PsoTicks_;
    std::deque<ULONGLONG> dwmGlitchTicks_;
    std::deque<ULONGLONG> audioGlitchTicks_;

    std::deque<ULONGLONG> stutterTicks_;
    std::string periodicPattern_;

    double maxSpikeMs_ = 0.0;
    uint64_t totalFrames_ = 0;
    uint64_t unfocusedExcluded_ = 0;
    uint64_t pauseExcluded_ = 0;
    ULONGLONG sessionStartTick_ = 0;
    ULONGLONG pidSwitchTick_ = 0;
    ULONGLONG lastStutterAlertTick_ = 0;
    ULONGLONG lastDropAlertTick_ = 0;
    ULONGLONG lastJudderAlertTick_ = 0;

    void RecordStutterForPeriodicity(ULONGLONG now) {
        stutterTicks_.push_back(now);
        if (stutterTicks_.size() > 14) stutterTicks_.pop_front();
        if (stutterTicks_.size() < 4) return;

        std::vector<double> intervals;
        for (size_t i = 1; i < stutterTicks_.size(); ++i) {
            double sec = (double)(stutterTicks_[i] - stutterTicks_[i - 1]) / 1000.0;
            if (sec >= 1.2 && sec <= 60.0) intervals.push_back(sec);
        }
        if (intervals.size() < 3) return;

        double bestPeriod = 0.0;
        int bestMatches = 0;
        for (double cand : intervals) {
            int matches = 0;
            double sum = 0.0;
            for (double v : intervals) {
                if (std::abs(v - cand) <= cand * 0.16) {
                    matches++;
                    sum += v;
                }
            }
            if (matches >= 3 && matches > bestMatches) {
                bestMatches = matches;
                bestPeriod = sum / matches;
            }
        }

        if (bestMatches >= 3 && bestPeriod > 0.0) {
            char buf[128]{};
            snprintf(buf, sizeof(buf), "Repeating stutter every ~%.1fs (%dx) — check RGB, overlay, or polling apps",
                     bestPeriod, bestMatches);
            periodicPattern_ = buf;
        }
    }

    static bool IsIgnoredProcess(const std::string& name) {
        std::string low = name;
        for (char& c : low) c = (char)tolower((unsigned char)c);
        static const char* kIgnore[] = {
            "dwm.exe", "explorer.exe", "framepulse.exe", "taskmgr.exe",
            "chrome.exe", "msedge.exe", "firefox.exe", "brave.exe", "opera.exe",
            "discord.exe", "spotify.exe", "obs64.exe", "steamwebhelper.exe",
            "searchhost.exe", "shellexperiencehost.exe", "startmenuexperiencehost.exe",
            "textinputhost.exe", "applicationframehost.exe", "systemsettings.exe",
            "nvidia share.exe", "nvidia overlay.exe", "rtss.exe", "msiafterburner.exe",
            "code.exe", "devenv.exe", "windowsterminal.exe", "conhost.exe",
            "lockapp.exe", "widgets.exe", "phoneexperiencehost.exe"
        };
        for (const char* ig : kIgnore) if (low == ig) return true;
        return false;
    }

    std::string GetProcessNameCached(DWORD pid) {
        auto it = pidNames_.find(pid);
        if (it != pidNames_.end()) return it->second;

        std::string result = "PID_" + std::to_string(pid);
        HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hp) {
            wchar_t path[MAX_PATH]{};
            DWORD sz = MAX_PATH;
            if (QueryFullProcessImageNameW(hp, 0, path, &sz)) {
                wchar_t* slash = wcsrchr(path, L'\\');
                wchar_t* fname = slash ? (slash + 1) : path;
                char utf8[MAX_PATH]{};
                WideCharToMultiByte(CP_UTF8, 0, fname, -1, utf8, MAX_PATH, NULL, NULL);
                result = utf8;
            }
            CloseHandle(hp);
        }
        pidNames_[pid] = result;
        return result;
    }

    void SelectBestGamePid(ULONGLONG now, DWORD fgPid) {
        if (fgPid != 0 && fgPid != selfPid_) {
            auto it = pidTracks_.find(fgPid);
            if (it != pidTracks_.end() && (now - it->second.lastSeenTick < 1500)) {
                std::string pname = GetProcessNameCached(fgPid);
                if (!IsIgnoredProcess(pname)) {
                    if (activePid_ != fgPid) SwitchActivePid(fgPid, now);
                    return;
                }
            }
        }

        if (activePid_ != 0) {
            auto it = pidTracks_.find(activePid_);
            if (it != pidTracks_.end() && (now - it->second.lastSeenTick < 2500)) return;
        }

        DWORD bestPid = 0;
        uint32_t bestCount = 0;
        for (auto it = pidTracks_.begin(); it != pidTracks_.end(); ) {
            if (now - it->second.lastSeenTick > 4000) {
                pidNames_.erase(it->first);
                it = pidTracks_.erase(it);
                continue;
            }
            std::string pname = GetProcessNameCached(it->first);
            if (!IsIgnoredProcess(pname) && it->second.framesInWindow > bestCount) {
                bestCount = it->second.framesInWindow;
                bestPid = it->first;
            }
            ++it;
        }
        if (bestPid != 0 && bestPid != activePid_) {
            SwitchActivePid(bestPid, now);
        } else if (bestPid == 0 && activePid_ != 0) {
            auto it = pidTracks_.find(activePid_);
            if (it == pidTracks_.end() || (now - it->second.lastSeenTick > 4000)) {
                activePid_ = 0;
                frameWindow_.clear();
                graphHistory_.clear();
            }
        }
    }

    void SwitchActivePid(DWORD newPid, ULONGLONG now) {
        activePid_ = newPid;
        pidSwitchTick_ = now;
        sessionStartTick_ = now;
        lastStutterAlertTick_ = now;
        lastDropAlertTick_ = now;
        lastJudderAlertTick_ = now;
        frameWindow_.clear();
        graphHistory_.clear();
        fpsHistory10s_.clear();
        stutterTicks_.clear();
        periodicPattern_.clear();
        maxSpikeMs_ = 0.0;
        totalFrames_ = 0;
    }

    void OnPresentEvent(DWORD pid, LONGLONG rawTs, bool isDxgi) {
        if (pid <= 4 || pid == selfPid_) return;

        ULONGLONG now = GetTickCount64();
        DWORD fgPid = cachedFgPid_.load(std::memory_order_relaxed);
        std::lock_guard<std::mutex> lk(mtx_);

        auto& tr = pidTracks_[pid];
        if (isDxgi) tr.lastDxgiTick = now;
        else if (now - tr.lastDxgiTick < 1000) return;

        tr.lastSeenTick = now;
        if (now - tr.windowStartTick >= 1000) {
            tr.windowStartTick = now;
            tr.framesInWindow = 1;
        } else {
            tr.framesInWindow++;
        }

        if (tr.lastTs != 0 && rawTs > tr.lastTs) {
            double ftMs = (rawTs > 100000000000000000LL)
                ? ((double)(rawTs - tr.lastTs) / 10000.0)
                : ((double)(rawTs - tr.lastTs) * 1000.0 / qpcFreq_);

            tr.lastTs = rawTs;
            if (pid == activePid_) {
                if (ftMs > 1500.0) {
                    pauseExcluded_++;
                    if (suppressLoading_.load(std::memory_order_relaxed)) transitionGraceUntil_ = now + 2500;
                    return;
                }
                if (suppressLoading_.load(std::memory_order_relaxed) && ftMs > 400.0) {
                    loadingExcluded_++;
                    transitionGraceUntil_ = now + 2500;
                    return;
                }
                if (ftMs < 0.4) return;
                if (fgPid != 0 && fgPid != activePid_ && fgPid != selfPid_) {
                    unfocusedExcluded_++;
                    if (suppressLoading_.load(std::memory_order_relaxed)) transitionGraceUntil_ = now + 1500;
                    return;
                }
                frameWindow_.push_back({ now, ftMs });
                graphHistory_.push_back((float)ftMs);
                if (graphHistory_.size() > 160) graphHistory_.pop_front();
                if (ftMs > maxSpikeMs_) maxSpikeMs_ = ftMs;
                totalFrames_++;
            }
            return;
        }
        tr.lastTs = rawTs;
    }

    void OnCulpritEvent(const GUID& prov, USHORT id, DWORD pid) {
        ULONGLONG now = GetTickCount64();
        std::lock_guard<std::mutex> lk(mtx_);

        if (IsEqualGUID(prov, GUID_ANTIMALWARE)) {
            defenderTicks_.push_back(now);
            if (defenderTicks_.size() > 64) defenderTicks_.pop_front();
        } else if (IsEqualGUID(prov, GUID_D3D12)) {
            if (pid == activePid_ && activePid_ != 0) {
                if (id == 33 || id == 34 || id == 45 || id == 46 || id == 114 || id == 115) {
                    d3d12PsoTicks_.push_back(now);
                    if (d3d12PsoTicks_.size() > 32) d3d12PsoTicks_.pop_front();
                }
            }
        } else if (IsEqualGUID(prov, GUID_DWMCORE)) {
            if (id == 71 || id == 72 || id == 108 || id == 109 || id == 260) {
                dwmGlitchTicks_.push_back(now);
                if (dwmGlitchTicks_.size() > 32) dwmGlitchTicks_.pop_front();
            }
        } else if (IsEqualGUID(prov, GUID_AUDIO)) {
            if (id == 65 || id == 66 || id == 86 || id == 87 || id == 100 || id == 101) {
                audioGlitchTicks_.push_back(now);
                if (audioGlitchTicks_.size() > 32) audioGlitchTicks_.pop_front();
            }
        }
    }

    static VOID WINAPI EventRecordCallback(PEVENT_RECORD ev) {
        if (!g_instance || !g_instance->running_) return;
        const GUID& prov = ev->EventHeader.ProviderId;
        USHORT id = ev->EventHeader.EventDescriptor.Id;
        DWORD pid = ev->EventHeader.ProcessId;
        LONGLONG ts = ev->EventHeader.TimeStamp.QuadPart;

        if (IsEqualGUID(prov, GUID_DXGI)) {
            if (id == 42 || id == 55) g_instance->OnPresentEvent(pid, ts, true);
        } else if (IsEqualGUID(prov, GUID_D3D9)) {
            if (id == 1) g_instance->OnPresentEvent(pid, ts, true);
        } else if (IsEqualGUID(prov, GUID_DXGKRNL)) {
            if (id == 184) g_instance->OnPresentEvent(pid, ts, false);
        } else {
            g_instance->OnCulpritEvent(prov, id, pid);
        }
    }

    void StopSession() {
        size_t bufSize = sizeof(EVENT_TRACE_PROPERTIES) + 512;
        std::vector<BYTE> buf(bufSize, 0);
        auto props = (PEVENT_TRACE_PROPERTIES)buf.data();
        props->Wnode.BufferSize = (ULONG)bufSize;
        props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
        ControlTraceW(0, ETW_SESSION_NAME, props, EVENT_TRACE_CONTROL_STOP);

        if (traceHandle_ != INVALID_PROCESSTRACE_HANDLE) {
            CloseTrace(traceHandle_);
            traceHandle_ = INVALID_PROCESSTRACE_HANDLE;
        }
    }

    static DWORD WINAPI EtwThreadProc(LPVOID param) {
        ((EtwFrameMonitor*)param)->RunEtwLoop();
        return 0;
    }

    void RunEtwLoop() {
        StopSession();

        size_t bufSize = sizeof(EVENT_TRACE_PROPERTIES) + 512;
        std::vector<BYTE> buf(bufSize, 0);
        auto props = (PEVENT_TRACE_PROPERTIES)buf.data();
        props->Wnode.BufferSize = (ULONG)bufSize;
        props->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        props->Wnode.ClientContext = 1;
        props->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
        props->BufferSize = 64;
        props->MinimumBuffers = 8;
        props->MaximumBuffers = 32;
        props->FlushTimer = 1;
        props->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);

        ULONG status = StartTraceW(&sessionHandle_, ETW_SESSION_NAME, props);
        if (status != ERROR_SUCCESS) {
            std::lock_guard<std::mutex> lk(mtx_);
            etwStatus_ = (status == ERROR_ACCESS_DENIED)
                ? "Run as Administrator for live FPS capture"
                : ("ETW StartTrace error " + std::to_string(status));
            etwActive_ = false;
            return;
        }

        ProviderHealth h;
        h.dxgi     = (EnableTraceEx2(sessionHandle_, &GUID_DXGI, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0xFFFFFFFFFFFFFFFFULL, 0, 0, NULL) == ERROR_SUCCESS);
        EnableTraceEx2(sessionHandle_, &GUID_D3D9, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0xFFFFFFFFFFFFFFFFULL, 0, 0, NULL);
        h.dxgkrnl  = (EnableTraceEx2(sessionHandle_, &GUID_DXGKRNL, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0x0000000000000041ULL, 0, 0, NULL) == ERROR_SUCCESS);
        h.d3d12    = (EnableTraceEx2(sessionHandle_, &GUID_D3D12, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0x00000000000000FFULL, 0, 0, NULL) == ERROR_SUCCESS);
        h.dwm      = (EnableTraceEx2(sessionHandle_, &GUID_DWMCORE, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0x00000000000000FFULL, 0, 0, NULL) == ERROR_SUCCESS);
        h.defender = (EnableTraceEx2(sessionHandle_, &GUID_ANTIMALWARE, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, 0x00000000000000FFULL, 0, 0, NULL) == ERROR_SUCCESS);
        h.audio    = (EnableTraceEx2(sessionHandle_, &GUID_AUDIO, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_WARNING, 0xFFFFFFFFFFFFFFFFULL, 0, 0, NULL) == ERROR_SUCCESS);

        EVENT_TRACE_LOGFILEW log{};
        log.LoggerName = (LPWSTR)ETW_SESSION_NAME;
        log.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
        log.EventRecordCallback = EventRecordCallback;

        traceHandle_ = OpenTraceW(&log);
        if (traceHandle_ == INVALID_PROCESSTRACE_HANDLE) {
            std::lock_guard<std::mutex> lk(mtx_);
            etwStatus_ = "ETW OpenTrace failed";
            etwActive_ = false;
            return;
        }

        {
            std::lock_guard<std::mutex> lk(mtx_);
            health_ = h;
            etwStatus_ = "ETW Live (" + std::to_string(h.EnabledCount()) + "/6 sensors)";
            etwActive_ = true;
        }

        ProcessTrace(&traceHandle_, 1, NULL, NULL);
        etwActive_ = false;
    }
};

EtwFrameMonitor* EtwFrameMonitor::g_instance = nullptr;
