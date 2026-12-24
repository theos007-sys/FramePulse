#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <powrprof.h>
#include <winternl.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <thread>
#include <atomic>
#include <mutex>

typedef int nvmlReturn_t;
typedef void* nvmlDevice_t;
struct nvmlUtilization_t { unsigned int gpu; unsigned int memory; };
struct nvmlMemory_t { unsigned long long total; unsigned long long free; unsigned long long used; };

static constexpr nvmlReturn_t NVML_SUCCESS = 0;
static constexpr unsigned int NVML_TEMPERATURE_GPU = 0;
static constexpr unsigned int NVML_CLOCK_GRAPHICS = 0;

static constexpr unsigned long long NVML_THROTTLE_SW_POWER_CAP      = 0x0000000000000004ULL;
static constexpr unsigned long long NVML_THROTTLE_HW_SLOWDOWN       = 0x0000000000000008ULL;
static constexpr unsigned long long NVML_THROTTLE_SW_THERMAL        = 0x0000000000000020ULL;
static constexpr unsigned long long NVML_THROTTLE_HW_THERMAL        = 0x0000000000000040ULL;
static constexpr unsigned long long NVML_THROTTLE_HW_POWER_BRAKE    = 0x0000000000000080ULL;

struct FullProcPerfInfo {
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG InterruptCount;
};

struct ProcessorPowerInfo {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
};

struct TelemetrySnapshot {
    // CPU
    double cpuTotalPct = 0.0;
    double cpuMaxCorePct = 0.0;
    double cpuDpcIrqPct = 0.0;
    double cpuKernelPct = 0.0;
    int cpuCoreCount = 0;
    unsigned long cpuCurrentMhz = 0;
    unsigned long cpuMaxMhz = 0;
    bool cpuThrottling = false;

    // GPU
    bool gpuAvailable = false;
    bool gpuIsNvml = false;
    std::string gpuName = "Unknown GPU";
    double gpuUtilPct = 0.0;
    double gpuMemCtrlPct = 0.0;
    double vramUsedMB = 0.0;
    double vramTotalMB = 0.0;
    double vramPct = 0.0;
    int gpuTempC = 0;
    int gpuFanPct = -1;
    unsigned int gpuClockMhz = 0;
    double gpuPowerW = 0.0;
    double gpuPowerLimitW = 0.0;
    unsigned long long gpuThrottleMask = 0;
    bool gpuThermalThrottle = false;
    bool gpuPowerThrottle = false;

    // RAM & Disk
    double ramUsedGB = 0.0;
    double ramTotalGB = 0.0;
    double ramPct = 0.0;
    double diskBusyPct = 0.0;
    double diskQueueLen = 0.0;

    // Target Game Process
    DWORD targetPid = 0;
    double gameWorkingSetMB = 0.0;
    double gamePageFaultsPerSec = 0.0;
    double gameDiskReadMBs = 0.0;

    // Top Background Process
    std::string topBgProcName;
    DWORD topBgProcPid = 0;
    double topBgProcCpuPct = 0.0;
};

class TelemetryCollector {
public:
    bool Init() {
        DWORD activeCount = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        if (activeCount == 0) {
            SYSTEM_INFO si{};
            GetSystemInfo(&si);
            activeCount = si.dwNumberOfProcessors;
        }
        numCores_ = std::max(1, (int)activeCount);

        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (ntdll) {
            pNtQuerySystemInformation_ = (PFN_NtQuerySystemInformation)
                GetProcAddress(ntdll, "NtQuerySystemInformation");
        }
        prevCoreInfo_.resize(numCores_);
        currCoreInfo_.resize(numCores_);
        hasPrevCores_ = false;

        InitNvml();

        if (PdhOpenQueryW(NULL, 0, &pdhQuery_) == ERROR_SUCCESS) {
            PdhAddEnglishCounterW(pdhQuery_, L"\\PhysicalDisk(_Total)\\% Disk Time", 0, &hDiskTime_);
            PdhAddEnglishCounterW(pdhQuery_, L"\\PhysicalDisk(_Total)\\Current Disk Queue Length", 0, &hDiskQueue_);
            if (!nvmlReady_) {
                PdhAddEnglishCounterW(pdhQuery_, L"\\GPU Engine(*)\\Utilization Percentage", 0, &hGpuEngineWild_);
                PdhAddEnglishCounterW(pdhQuery_, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &hGpuVramWild_);
            }
            PdhCollectQueryData(pdhQuery_);
            pdhReady_ = true;
        }

        lastBgScanTick_ = 0;
        lastGameIoTick_ = 0;

        {
            TelemetrySnapshot initSnap;
            initSnap.cpuCoreCount = numCores_;
            SampleMemory(initSnap);
            if (nvmlReady_) {
                initSnap.gpuAvailable = true;
                initSnap.gpuIsNvml = true;
                initSnap.gpuName = nvmlGpuName_;
            }
            std::lock_guard<std::mutex> lk(snapMtx_);
            latestSnap_ = initSnap;
        }

        StartSamplerThread();
        return true;
    }

    void Shutdown() {
        StopSamplerThread();
        if (pdhQuery_) {
            PdhCloseQuery(pdhQuery_);
            pdhQuery_ = NULL;
        }
        if (nvmlReady_ && pNvmlShutdown_) {
            pNvmlShutdown_();
            nvmlReady_ = false;
        }
        if (hNvml_) {
            FreeLibrary(hNvml_);
            hNvml_ = NULL;
        }
    }

    // Non-blocking UI-thread read (< 0.05 ms)
    TelemetrySnapshot Sample(DWORD targetPid) {
        desiredTargetPid_.store(targetPid, std::memory_order_relaxed);
        TelemetrySnapshot snap;
        {
            std::lock_guard<std::mutex> lk(snapMtx_);
            snap = latestSnap_;
        }
        snap.targetPid = targetPid;
        return snap;
    }

    // Lightweight Pre-Game PC Health Check (zero process snapshots on UI thread)
    std::string RunPreGameHealthCheck(const TelemetrySnapshot& snap) const {
        std::vector<std::string> warnings;

        if (winUpdateSeen_.load(std::memory_order_relaxed)) {
            warnings.push_back("Windows Update active in background");
        }

        ULARGE_INTEGER freeBytes{};
        if (GetDiskFreeSpaceExW(L"C:\\", &freeBytes, NULL, NULL)) {
            double freeGB = (double)freeBytes.QuadPart / (1024.0 * 1024.0 * 1024.0);
            if (freeGB < 15.0) {
                char b[64]{};
                snprintf(b, sizeof(b), "Low C: space (%.1f GB free)", freeGB);
                warnings.push_back(b);
            }
        }

        SYSTEM_POWER_STATUS sps{};
        if (GetSystemPowerStatus(&sps)) {
            if (sps.Reserved1 == 1) warnings.push_back("Battery Saver is ON");
            else if (sps.ACLineStatus == 0) warnings.push_back("Running on battery power");
        }

        if (snap.ramPct >= 78.0) {
            char b[64]{};
            snprintf(b, sizeof(b), "High idle RAM (%.0f%% used)", snap.ramPct);
            warnings.push_back(b);
        }

        if (warnings.empty()) {
            return "PC Ready Check: All clear — no background stutter traps detected.";
        }
        std::string out = "Pre-Game Warning: ";
        for (size_t i = 0; i < warnings.size() && i < 2; ++i) {
            if (i > 0) out += "  |  ";
            out += warnings[i];
        }
        return out;
    }

private:
    typedef NTSTATUS(NTAPI* PFN_NtQuerySystemInformation)(
        SYSTEM_INFORMATION_CLASS, PVOID, ULONG, PULONG);
    PFN_NtQuerySystemInformation pNtQuerySystemInformation_ = nullptr;

    int numCores_ = 1;
    std::vector<FullProcPerfInfo> prevCoreInfo_;
    std::vector<FullProcPerfInfo> currCoreInfo_;
    bool hasPrevCores_ = false;

    HMODULE hNvml_ = NULL;
    bool nvmlReady_ = false;
    nvmlDevice_t nvmlDev_ = nullptr;
    std::string nvmlGpuName_;

    typedef nvmlReturn_t(*PFN_nvmlInit)();
    typedef nvmlReturn_t(*PFN_nvmlShutdown)();
    typedef nvmlReturn_t(*PFN_nvmlDeviceGetHandleByIndex)(unsigned int, nvmlDevice_t*);
    typedef nvmlReturn_t(*PFN_nvmlDeviceGetName)(nvmlDevice_t, char*, unsigned int);
    typedef nvmlReturn_t(*PFN_nvmlDeviceGetUtilizationRates)(nvmlDevice_t, nvmlUtilization_t*);
    typedef nvmlReturn_t(*PFN_nvmlDeviceGetMemoryInfo)(nvmlDevice_t, nvmlMemory_t*);
    typedef nvmlReturn_t(*PFN_nvmlDeviceGetTemperature)(nvmlDevice_t, unsigned int, unsigned int*);
    typedef nvmlReturn_t(*PFN_nvmlDeviceGetFanSpeed)(nvmlDevice_t, unsigned int*);
    typedef nvmlReturn_t(*PFN_nvmlDeviceGetClockInfo)(nvmlDevice_t, unsigned int, unsigned int*);
    typedef nvmlReturn_t(*PFN_nvmlDeviceGetPowerUsage)(nvmlDevice_t, unsigned int*);
    typedef nvmlReturn_t(*PFN_nvmlDeviceGetEnforcedPowerLimit)(nvmlDevice_t, unsigned int*);
    typedef nvmlReturn_t(*PFN_nvmlDeviceGetCurrentClocksThrottleReasons)(nvmlDevice_t, unsigned long long*);

    PFN_nvmlShutdown pNvmlShutdown_ = nullptr;
    PFN_nvmlDeviceGetUtilizationRates pNvmlUtil_ = nullptr;
    PFN_nvmlDeviceGetMemoryInfo pNvmlMem_ = nullptr;
    PFN_nvmlDeviceGetTemperature pNvmlTemp_ = nullptr;
    PFN_nvmlDeviceGetFanSpeed pNvmlFan_ = nullptr;
    PFN_nvmlDeviceGetClockInfo pNvmlClock_ = nullptr;
    PFN_nvmlDeviceGetPowerUsage pNvmlPower_ = nullptr;
    PFN_nvmlDeviceGetEnforcedPowerLimit pNvmlPowerLim_ = nullptr;
    PFN_nvmlDeviceGetCurrentClocksThrottleReasons pNvmlThrottle_ = nullptr;

    PDH_HQUERY pdhQuery_ = NULL;
    PDH_HCOUNTER hDiskTime_ = NULL;
    PDH_HCOUNTER hDiskQueue_ = NULL;
    PDH_HCOUNTER hGpuEngineWild_ = NULL;
    PDH_HCOUNTER hGpuVramWild_ = NULL;
    bool pdhReady_ = false;

    DWORD lastTrackedPid_ = 0;
    ULONGLONG lastGameIoTick_ = 0;
    ULONGLONG lastGameReadBytes_ = 0;
    DWORD lastGamePageFaults_ = 0;

    struct ProcTimePrev { ULONGLONG kernelPlusUser; std::string name; };
    std::unordered_map<DWORD, ProcTimePrev> prevProcTimes_;
    ULONGLONG lastBgScanTick_ = 0;
    std::mutex bgMtx_;
    std::string cachedBgName_;
    DWORD cachedBgPid_ = 0;
    double cachedBgCpu_ = 0.0;
    std::atomic<bool> winUpdateSeen_{ false };

    // Fast hardware telemetry thread (steady ~180ms cadence) + separate slow background process scanner
    std::atomic<bool> samplerStop_{ false };
    std::atomic<DWORD> desiredTargetPid_{ 0 };
    std::thread samplerThread_;
    std::thread bgProcThread_;
    std::mutex snapMtx_;
    TelemetrySnapshot latestSnap_;

    void StartSamplerThread() {
        samplerStop_.store(false);
        samplerThread_ = std::thread([this]() {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
            while (!samplerStop_.load()) {
                ULONGLONG t0 = GetTickCount64();
                DWORD pid = desiredTargetPid_.load(std::memory_order_relaxed);
                TelemetrySnapshot snap;
                snap.cpuCoreCount = numCores_;
                snap.targetPid = pid;

                SampleCpuCores(snap);
                SampleCpuClocks(snap);
                SampleMemory(snap);
                SampleGpu(snap);
                SamplePdh(snap);
                SampleTargetProcess(snap, pid);
                {
                    std::lock_guard<std::mutex> bgLk(bgMtx_);
                    snap.topBgProcName = cachedBgName_;
                    snap.topBgProcPid = cachedBgPid_;
                    snap.topBgProcCpuPct = cachedBgCpu_;
                }

                {
                    std::lock_guard<std::mutex> lk(snapMtx_);
                    latestSnap_ = std::move(snap);
                }

                ULONGLONG elapsed = GetTickCount64() - t0;
                int remainMs = (elapsed < 180) ? (int)(180 - elapsed) : 20;
                while (remainMs > 0 && !samplerStop_.load()) {
                    int step = std::min(remainMs, 25);
                    Sleep((DWORD)step);
                    remainMs -= step;
                }
            }
        });

        bgProcThread_ = std::thread([this]() {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            while (!samplerStop_.load()) {
                DWORD pid = desiredTargetPid_.load(std::memory_order_relaxed);
                ScanBackgroundProcesses(pid);
                for (int i = 0; i < 40 && !samplerStop_.load(); ++i) {
                    Sleep(50);
                }
            }
        });
    }

    void StopSamplerThread() {
        samplerStop_.store(true);
        if (samplerThread_.joinable()) {
            samplerThread_.join();
        }
        if (bgProcThread_.joinable()) {
            bgProcThread_.join();
        }
    }

    void InitNvml() {
        hNvml_ = LoadLibraryW(L"nvml.dll");
        if (!hNvml_) {
            wchar_t pf[MAX_PATH]{};
            if (GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH) > 0) {
                std::wstring path = std::wstring(pf) + L"\\NVIDIA Corporation\\NVSMI\\nvml.dll";
                hNvml_ = LoadLibraryW(path.c_str());
            }
        }
        if (!hNvml_) return;

        auto pInit = (PFN_nvmlInit)GetProcAddress(hNvml_, "nvmlInit_v2");
        if (!pInit) pInit = (PFN_nvmlInit)GetProcAddress(hNvml_, "nvmlInit");
        pNvmlShutdown_ = (PFN_nvmlShutdown)GetProcAddress(hNvml_, "nvmlShutdown");
        auto pGetHandle = (PFN_nvmlDeviceGetHandleByIndex)GetProcAddress(hNvml_, "nvmlDeviceGetHandleByIndex_v2");
        if (!pGetHandle) pGetHandle = (PFN_nvmlDeviceGetHandleByIndex)GetProcAddress(hNvml_, "nvmlDeviceGetHandleByIndex");
        auto pGetName = (PFN_nvmlDeviceGetName)GetProcAddress(hNvml_, "nvmlDeviceGetName");

        pNvmlUtil_ = (PFN_nvmlDeviceGetUtilizationRates)GetProcAddress(hNvml_, "nvmlDeviceGetUtilizationRates");
        pNvmlMem_ = (PFN_nvmlDeviceGetMemoryInfo)GetProcAddress(hNvml_, "nvmlDeviceGetMemoryInfo");
        pNvmlTemp_ = (PFN_nvmlDeviceGetTemperature)GetProcAddress(hNvml_, "nvmlDeviceGetTemperature");
        pNvmlFan_ = (PFN_nvmlDeviceGetFanSpeed)GetProcAddress(hNvml_, "nvmlDeviceGetFanSpeed");
        pNvmlClock_ = (PFN_nvmlDeviceGetClockInfo)GetProcAddress(hNvml_, "nvmlDeviceGetClockInfo");
        pNvmlPower_ = (PFN_nvmlDeviceGetPowerUsage)GetProcAddress(hNvml_, "nvmlDeviceGetPowerUsage");
        pNvmlPowerLim_ = (PFN_nvmlDeviceGetEnforcedPowerLimit)GetProcAddress(hNvml_, "nvmlDeviceGetEnforcedPowerLimit");
        pNvmlThrottle_ = (PFN_nvmlDeviceGetCurrentClocksThrottleReasons)GetProcAddress(hNvml_, "nvmlDeviceGetCurrentClocksThrottleReasons");

        if (pInit && pGetHandle && pInit() == NVML_SUCCESS) {
            if (pGetHandle(0, &nvmlDev_) == NVML_SUCCESS) {
                nvmlReady_ = true;
                char nameBuf[96] = "NVIDIA GPU";
                if (pGetName) pGetName(nvmlDev_, nameBuf, sizeof(nameBuf));
                nvmlGpuName_ = nameBuf;
            }
        }
    }

    void SampleCpuCores(TelemetrySnapshot& snap) {
        if (!pNtQuerySystemInformation_) return;
        ULONG retLen = 0;
        NTSTATUS st = pNtQuerySystemInformation_(
            SystemProcessorPerformanceInformation,
            currCoreInfo_.data(),
            (ULONG)(currCoreInfo_.size() * sizeof(FullProcPerfInfo)),
            &retLen);
        if (st != 0) return;

        int actualCores = std::min(numCores_, (int)(retLen / sizeof(FullProcPerfInfo)));
        if (actualCores <= 0) return;

        if (!hasPrevCores_) {
            prevCoreInfo_ = currCoreInfo_;
            hasPrevCores_ = true;
            return;
        }

        double totalBusy = 0.0, maxCore = 0.0, totalKernel = 0.0, maxDpcIrq = 0.0;
        int validCores = 0;

        for (int i = 0; i < actualCores; ++i) {
            LONGLONG dIdle   = currCoreInfo_[i].IdleTime.QuadPart - prevCoreInfo_[i].IdleTime.QuadPart;
            LONGLONG dKernel = currCoreInfo_[i].KernelTime.QuadPart - prevCoreInfo_[i].KernelTime.QuadPart;
            LONGLONG dUser   = currCoreInfo_[i].UserTime.QuadPart - prevCoreInfo_[i].UserTime.QuadPart;
            LONGLONG dDpc    = currCoreInfo_[i].DpcTime.QuadPart - prevCoreInfo_[i].DpcTime.QuadPart;
            LONGLONG dIrq    = currCoreInfo_[i].InterruptTime.QuadPart - prevCoreInfo_[i].InterruptTime.QuadPart;

            LONGLONG total = dKernel + dUser;
            if (total <= 0) continue;

            LONGLONG kernelActive = std::max<LONGLONG>(0, dKernel - dIdle);
            LONGLONG busy = kernelActive + dUser;
            LONGLONG dpcIrq = std::max<LONGLONG>(0, dDpc + dIrq);

            double corePct = std::clamp(100.0 * (double)busy / (double)total, 0.0, 100.0);
            double kernPct = std::clamp(100.0 * (double)kernelActive / (double)total, 0.0, 100.0);
            double dpcPct  = std::clamp(100.0 * (double)dpcIrq / (double)total, 0.0, 100.0);

            totalBusy += corePct;
            totalKernel += kernPct;
            if (corePct > maxCore) maxCore = corePct;
            if (dpcPct > maxDpcIrq) maxDpcIrq = dpcPct;
            validCores++;
        }

        prevCoreInfo_ = currCoreInfo_;
        if (validCores > 0) {
            snap.cpuTotalPct = totalBusy / validCores;
            snap.cpuMaxCorePct = maxCore;
            snap.cpuKernelPct = totalKernel / validCores;
            snap.cpuDpcIrqPct = maxDpcIrq;
        }
    }

    void SampleCpuClocks(TelemetrySnapshot& snap) {
        std::vector<ProcessorPowerInfo> ppi(numCores_);
        NTSTATUS st = CallNtPowerInformation(
            ProcessorInformation, NULL, 0,
            ppi.data(), (ULONG)(ppi.size() * sizeof(ProcessorPowerInfo)));
        if (st == 0 && !ppi.empty()) {
            unsigned long maxCur = 0, maxBase = 0;
            for (const auto& p : ppi) {
                if (p.CurrentMhz > maxCur) maxCur = p.CurrentMhz;
                if (p.MaxMhz > maxBase) maxBase = p.MaxMhz;
            }
            snap.cpuCurrentMhz = maxCur;
            snap.cpuMaxMhz = maxBase;
            if (maxBase > 0 && snap.cpuTotalPct > 40.0) {
                snap.cpuThrottling = ((double)maxCur / (double)maxBase) < 0.78;
            }
        }
    }

    void SampleMemory(TelemetrySnapshot& snap) {
        MEMORYSTATUSEX ms{};
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms)) {
            snap.ramTotalGB = (double)ms.ullTotalPhys / (1024.0 * 1024.0 * 1024.0);
            snap.ramUsedGB = (double)(ms.ullTotalPhys - ms.ullAvailPhys) / (1024.0 * 1024.0 * 1024.0);
            snap.ramPct = (double)ms.dwMemoryLoad;
        }
    }

    void SampleGpu(TelemetrySnapshot& snap) {
        if (!nvmlReady_) return;
        snap.gpuAvailable = true;
        snap.gpuIsNvml = true;
        snap.gpuName = nvmlGpuName_;

        nvmlUtilization_t util{};
        if (pNvmlUtil_ && pNvmlUtil_(nvmlDev_, &util) == NVML_SUCCESS) {
            snap.gpuUtilPct = (double)util.gpu;
            snap.gpuMemCtrlPct = (double)util.memory;
        }
        nvmlMemory_t mem{};
        if (pNvmlMem_ && pNvmlMem_(nvmlDev_, &mem) == NVML_SUCCESS) {
            snap.vramUsedMB = (double)mem.used / (1024.0 * 1024.0);
            snap.vramTotalMB = (double)mem.total / (1024.0 * 1024.0);
            if (mem.total > 0) snap.vramPct = 100.0 * (double)mem.used / (double)mem.total;
        }
        unsigned int temp = 0;
        if (pNvmlTemp_ && pNvmlTemp_(nvmlDev_, NVML_TEMPERATURE_GPU, &temp) == NVML_SUCCESS) {
            snap.gpuTempC = (int)temp;
        }
        unsigned int fan = 0;
        if (pNvmlFan_ && pNvmlFan_(nvmlDev_, &fan) == NVML_SUCCESS) {
            snap.gpuFanPct = (int)fan;
        }
        unsigned int clk = 0;
        if (pNvmlClock_ && pNvmlClock_(nvmlDev_, NVML_CLOCK_GRAPHICS, &clk) == NVML_SUCCESS) {
            snap.gpuClockMhz = clk;
        }
        unsigned int pwr = 0, pwrLim = 0;
        if (pNvmlPower_ && pNvmlPower_(nvmlDev_, &pwr) == NVML_SUCCESS) {
            snap.gpuPowerW = (double)pwr / 1000.0;
        }
        if (pNvmlPowerLim_ && pNvmlPowerLim_(nvmlDev_, &pwrLim) == NVML_SUCCESS) {
            snap.gpuPowerLimitW = (double)pwrLim / 1000.0;
        }
        unsigned long long thr = 0;
        if (pNvmlThrottle_ && pNvmlThrottle_(nvmlDev_, &thr) == NVML_SUCCESS) {
            snap.gpuThrottleMask = thr;
            bool hwTherm = ((thr & NVML_THROTTLE_HW_THERMAL) != 0) && (snap.gpuTempC >= 80);
            bool swTherm = ((thr & NVML_THROTTLE_SW_THERMAL) != 0) && (snap.gpuTempC >= 83);
            snap.gpuThermalThrottle = hwTherm || swTherm || (snap.gpuTempC >= 85 && snap.gpuUtilPct > 50.0);
            snap.gpuPowerThrottle = ((thr & (NVML_THROTTLE_SW_POWER_CAP | NVML_THROTTLE_HW_POWER_BRAKE)) != 0)
                                    && (snap.gpuUtilPct >= 88.0);
        }
    }

    void SamplePdh(TelemetrySnapshot& snap) {
        if (!pdhReady_) return;
        if (PdhCollectQueryData(pdhQuery_) != ERROR_SUCCESS) return;

        PDH_FMT_COUNTERVALUE val{};
        if (hDiskTime_ && PdhGetFormattedCounterValue(hDiskTime_, PDH_FMT_DOUBLE, NULL, &val) == ERROR_SUCCESS) {
            snap.diskBusyPct = std::clamp(val.doubleValue, 0.0, 100.0);
        }
        if (hDiskQueue_ && PdhGetFormattedCounterValue(hDiskQueue_, PDH_FMT_DOUBLE, NULL, &val) == ERROR_SUCCESS) {
            snap.diskQueueLen = std::max(0.0, val.doubleValue);
        }

        if (!nvmlReady_ && hGpuEngineWild_) {
            DWORD bufSize = 0, itemCount = 0;
            PDH_STATUS st = PdhGetFormattedCounterArrayW(hGpuEngineWild_, PDH_FMT_DOUBLE, &bufSize, &itemCount, NULL);
            if (st == (PDH_STATUS)PDH_MORE_DATA && bufSize > 0) {
                std::vector<BYTE> buf(bufSize);
                auto items = (PPDH_FMT_COUNTERVALUE_ITEM_W)buf.data();
                if (PdhGetFormattedCounterArrayW(hGpuEngineWild_, PDH_FMT_DOUBLE, &bufSize, &itemCount, items) == ERROR_SUCCESS) {
                    double sum3D = 0.0;
                    for (DWORD i = 0; i < itemCount; ++i) {
                        if (items[i].szName && wcsstr(items[i].szName, L"engtype_3D")) {
                            sum3D += items[i].FmtValue.doubleValue;
                        }
                    }
                    snap.gpuAvailable = true;
                    snap.gpuName = "GPU (Windows PDH)";
                    snap.gpuUtilPct = std::clamp(sum3D, 0.0, 100.0);
                }
            }
        }
        if (!nvmlReady_ && hGpuVramWild_) {
            DWORD bufSize = 0, itemCount = 0;
            PDH_STATUS st = PdhGetFormattedCounterArrayW(hGpuVramWild_, PDH_FMT_DOUBLE, &bufSize, &itemCount, NULL);
            if (st == (PDH_STATUS)PDH_MORE_DATA && bufSize > 0) {
                std::vector<BYTE> buf(bufSize);
                auto items = (PPDH_FMT_COUNTERVALUE_ITEM_W)buf.data();
                if (PdhGetFormattedCounterArrayW(hGpuVramWild_, PDH_FMT_DOUBLE, &bufSize, &itemCount, items) == ERROR_SUCCESS) {
                    double maxVram = 0.0;
                    for (DWORD i = 0; i < itemCount; ++i) {
                        if (items[i].FmtValue.doubleValue > maxVram) maxVram = items[i].FmtValue.doubleValue;
                    }
                    snap.vramUsedMB = maxVram / (1024.0 * 1024.0);
                }
            }
        }
    }

    void SampleTargetProcess(TelemetrySnapshot& snap, DWORD targetPid) {
        if (targetPid == 0) return;
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, targetPid);
        if (!hProc) return;

        ULONGLONG now = GetTickCount64();
        PROCESS_MEMORY_COUNTERS pmc{};
        IO_COUNTERS io{};
        bool hasMem = GetProcessMemoryInfo(hProc, &pmc, sizeof(pmc)) != 0;
        bool hasIo = GetProcessIoCounters(hProc, &io) != 0;
        CloseHandle(hProc);

        if (hasMem) snap.gameWorkingSetMB = (double)pmc.WorkingSetSize / (1024.0 * 1024.0);

        if (targetPid != lastTrackedPid_) {
            lastTrackedPid_ = targetPid;
            lastGameIoTick_ = now;
            lastGameReadBytes_ = hasIo ? io.ReadTransferCount : 0;
            lastGamePageFaults_ = hasMem ? pmc.PageFaultCount : 0;
            return;
        }

        double dtSec = (double)(now - lastGameIoTick_) / 1000.0;
        if (dtSec >= 0.05) {
            if (hasIo && io.ReadTransferCount >= lastGameReadBytes_) {
                snap.gameDiskReadMBs = (double)(io.ReadTransferCount - lastGameReadBytes_) / (1024.0 * 1024.0) / dtSec;
            }
            if (hasMem && pmc.PageFaultCount >= lastGamePageFaults_) {
                snap.gamePageFaultsPerSec = (double)(pmc.PageFaultCount - lastGamePageFaults_) / dtSec;
            }
            lastGameIoTick_ = now;
            if (hasIo) lastGameReadBytes_ = io.ReadTransferCount;
            if (hasMem) lastGamePageFaults_ = pmc.PageFaultCount;
        }
    }

    void ScanBackgroundProcesses(DWORD targetPid) {
        ULONGLONG now = GetTickCount64();
        double dt100ns = (double)(now - lastBgScanTick_) * 10000.0;
        bool hasPrev = (lastBgScanTick_ != 0 && dt100ns > 100000.0);
        lastBgScanTick_ = now;

        HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (hSnap == INVALID_HANDLE_VALUE) return;

        DWORD selfPid = GetCurrentProcessId();
        std::unordered_map<DWORD, ProcTimePrev> nextMap;
        double bestCpu = 0.0;
        std::string bestName;
        DWORD bestPid = 0;
        bool sawWinUpd = false;

        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(hSnap, &pe)) {
            do {
                DWORD pid = pe.th32ProcessID;
                if (pid <= 4 || pid == selfPid || pid == targetPid) continue;

                if (_wcsicmp(pe.szExeFile, L"TiWorker.exe") == 0 ||
                    _wcsicmp(pe.szExeFile, L"TrustedInstaller.exe") == 0) {
                    sawWinUpd = true;
                }

                HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                if (!hp) continue;
                FILETIME ftCreate, ftExit, ftKernel, ftUser;
                if (GetProcessTimes(hp, &ftCreate, &ftExit, &ftKernel, &ftUser)) {
                    ULARGE_INTEGER k, u;
                    k.LowPart = ftKernel.dwLowDateTime; k.HighPart = ftKernel.dwHighDateTime;
                    u.LowPart = ftUser.dwLowDateTime;   u.HighPart = ftUser.dwHighDateTime;
                    ULONGLONG total = k.QuadPart + u.QuadPart;

                    char narrowName[MAX_PATH]{};
                    WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, narrowName, MAX_PATH, NULL, NULL);
                    std::string sname = narrowName;

                    if (hasPrev) {
                        auto it = prevProcTimes_.find(pid);
                        if (it != prevProcTimes_.end() && total >= it->second.kernelPlusUser) {
                            double delta = (double)(total - it->second.kernelPlusUser);
                            double cpuPct = 100.0 * delta / (dt100ns * (double)numCores_);
                            if (cpuPct > bestCpu) {
                                bestCpu = cpuPct;
                                bestName = sname;
                                bestPid = pid;
                            }
                        }
                    }
                    nextMap[pid] = { total, sname };
                }
                CloseHandle(hp);
            } while (Process32NextW(hSnap, &pe));
        }
        CloseHandle(hSnap);

        winUpdateSeen_.store(sawWinUpd, std::memory_order_relaxed);
        prevProcTimes_.swap(nextMap);
        {
            std::lock_guard<std::mutex> bgLk(bgMtx_);
            cachedBgName_ = bestName;
            cachedBgPid_ = bestPid;
            cachedBgCpu_ = std::clamp(bestCpu, 0.0, 100.0);
        }
    }
};
