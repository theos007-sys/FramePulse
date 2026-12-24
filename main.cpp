#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <gdiplus.h>
#include <string>
#include <vector>
#include <sstream>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <memory>
#include <unordered_map>

#include "telemetry.h"
#include "etw_monitor.h"
#include "analyzer.h"
#include "osd_toast.h"
#include "settings_window.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

using Gdiplus::Color;
using Gdiplus::Graphics;
using Gdiplus::GraphicsPath;
using Gdiplus::Pen;
using Gdiplus::SolidBrush;
using Gdiplus::LinearGradientBrush;
using Gdiplus::RectF;
using Gdiplus::PointF;

static const Color C_BG       (255, 11, 14, 21);
static const Color C_HEADER   (255, 16, 20, 30);
static const Color C_CARD     (255, 20, 25, 37);
static const Color C_CARD_ALT (255, 24, 31, 46);
static const Color C_ITEM     (255, 14, 18, 28);
static const Color C_ITEM_HOV (255, 22, 29, 44);
static const Color C_BORDER   (255, 39, 49, 68);
static const Color C_TEXT     (255, 240, 244, 252);
static const Color C_MUTED    (255, 136, 150, 176);
static const Color C_CYAN     (255, 56, 189, 248);
static const Color C_GREEN    (255, 34, 197, 94);
static const Color C_AMBER    (255, 245, 158, 11);
static const Color C_RED      (255, 239, 68, 68);
static const Color C_PURPLE   (255, 168, 85, 247);
static const Color C_BTN      (255, 30, 38, 55);
static const Color C_BTN_HOV  (255, 43, 55, 78);
static const Color C_BTN_ACT  (255, 22, 70, 106);

static constexpr UINT_PTR TIMER_UPDATE  = 1;
static constexpr int UPDATE_INTERVAL_MS = 100;

static constexpr int HOTKEY_CLICKTHRU   = 101;
static constexpr int HOTKEY_HUDCYCLE    = 102;
static constexpr int HOTKEY_BASELINE    = 103;
static constexpr int HOTKEY_RESET       = 104;

static constexpr int WARMUP_SEC_PRESETS[3]  = { 0, 15, 30 };
static constexpr ULONGLONG COOLDOWN_MS_PRESETS[3] = { 2000, 4000, 8000 };
static constexpr ULONGLONG TOAST_DUR_PRESETS[3]   = { 3000, 5000, 8000 };
static constexpr int OPACITY_PRESETS[4] = { 100, 85, 70, 55 };


static constexpr UINT WM_TRAYICON         = WM_APP + 1;
static constexpr UINT WM_RESTORE_INSTANCE = WM_APP + 2;
static constexpr WORD IDI_APPICON         = 101;
static constexpr UINT IDM_TRAY_RESTORE  = 3301;
static constexpr UINT IDM_TRAY_MINI     = 3302;
static constexpr UINT IDM_TRAY_PILL     = 3303;
static constexpr UINT IDM_TRAY_SETTINGS = 3305;
static constexpr UINT IDM_TRAY_EXIT     = 3306;
static constexpr UINT IDM_TRAY_GHOST    = 3307;


enum class HudMode {
    Full = 0,
    Mini = 1,
    MicroPill = 2
};

struct BaselineSnapshot {
    bool active = false;
    double avgFps = 0.0;
    double low1Fps = 0.0;
    double low01Fps = 0.0;
    double avgFrameMs = 0.0;
    int stutterCount = 0;
};

struct ButtonRect {
    RECT rc{};
    const char* id = "";
    std::string label;
    bool active = false;
};

struct EventCardHit {
    RECT rc{};
    RECT quickFixRc{};
    bool hasQuickFix = false;
    QuickFixAction quickFix = QuickFixAction::None;
    size_t eventIndex = 0;
};

struct AppState {
    TelemetryCollector telemetry;
    EtwFrameMonitor etw;
    StutterAnalyzer analyzer;
    OsdToastWindow toast;
    SettingsWindow settingsWin;

    FrameMetrics frames;
    FrameMetrics lastSessionFrames;
    bool hasLastSession = false;
    ULONGLONG lastTrayTipTick = 0;
    std::wstring lastTrayTip;
    TelemetrySnapshot snap;
    BaselineSnapshot baseline;

    UINT dpi = 96;
    int monitorHz = 60;
    bool alwaysOnTop = false;
    HudMode hudMode = HudMode::Full;
    MinimizeAction minimizeAction = MinimizeAction::Normal;
    bool clickThrough = false;
    int opacityIdx = 0;
    bool startMinimizedTray = false;
    int warmupGraceIdx = 1;
    int alertCooldownIdx = 1;
    bool ignoreUnfocused = true;
    bool autoResetOnSwitch = true;
    int toastDurationIdx = 1;
    int toastFilterIdx = 0;
    bool hotkeysEnabled = true;
    int hkHudIdx = 0;
    int hkGhostIdx = 0;
    int hkBaseIdx = 0;
    int hkResetIdx = 0;
    DWORD lastActiveGamePid = 0;
    bool autoGlassApplied = false;
    bool savedFullStateValid = false;
    bool savedFullAlwaysOnTop = false;
    int scrollOffset = 0;
    std::string hoveredBtn;
    int hoveredCardIdx = -1;
    int hoveredQuickFixIdx = -1;
    bool trackingMouse = false;
    bool sensMenuOpen = false;
    RECT sensMenuAnchor{};
    RECT sensMenuRc{};
    RECT sensMenuItemRc[3]{};
    int hoveredSensItem = -1;

    ULONGLONG jsonCopiedUntil = 0;
    ULONGLONG txtCopiedUntil = 0;
    int copiedCardIdx = -1;
    ULONGLONG cardCopiedUntil = 0;
    ULONGLONG lastAlertFlashUntil = 0;

    std::string statusBannerMsg;
    Color statusBannerCol = C_AMBER;
    ULONGLONG statusBannerUntil = 0;

    std::string healthCheckMsg = "PC Ready Check: Scanning system...";
    ULONGLONG lastHealthCheckTick = 0;
    uint64_t loadingSuppressedExtra = 0;
    NOTIFYICONDATAW trayIcon{};
    bool trayAdded = false;
    bool trayIconOwned = false;
    bool hiddenToTray = false;

    std::vector<std::string> ignoredApps;
    std::vector<std::string> ignoredErrors;
    std::vector<std::string> seenBgApps;

    std::vector<ButtonRect> buttons;
    std::vector<EventCardHit> cardHits;

    // Persistent offscreen backbuffer & GDI+ font cache
    HDC backDC = NULL;
    HBITMAP backBmp = NULL;
    HGDIOBJ backOldBmp = NULL;
    int backW = 0;
    int backH = 0;
    std::unique_ptr<Gdiplus::FontFamily> famSegoe;
    std::unique_ptr<Gdiplus::FontFamily> famConsolas;
    std::unordered_map<uint64_t, std::unique_ptr<Gdiplus::Font>> fontCache;
};

static AppState g_app;

static const FrameMetrics& DisplayFrames() {
    if (g_app.frames.activePid != 0 && g_app.frames.avgFps > 0.5) return g_app.frames;
    if (g_app.hasLastSession) return g_app.lastSessionFrames;
    return g_app.frames;
}

static bool IsShowingLastSession() {
    return (g_app.frames.activePid == 0 && g_app.hasLastSession);
}

static void ShowStatusBanner(const std::string& msg, Color col, ULONGLONG durationMs = 2800) {
    g_app.statusBannerMsg = msg;
    g_app.statusBannerCol = col;
    g_app.statusBannerUntil = GetTickCount64() + durationMs;
}

static int S(int px) { return MulDiv(px, (int)g_app.dpi, 96); }
static float Sf(float px) { return px * ((float)g_app.dpi / 96.0f); }

static UINT QueryWindowDpi(HWND hwnd) {
    typedef UINT(WINAPI* PFN_GetDpiForWindow)(HWND);
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        auto fn = (PFN_GetDpiForWindow)GetProcAddress(u32, "GetDpiForWindow");
        if (fn) { UINT d = fn(hwnd); if (d >= 96) return d; }
    }
    HDC hdc = GetDC(hwnd);
    UINT d = (UINT)GetDeviceCaps(hdc, LOGPIXELSX);
    ReleaseDC(hwnd, hdc);
    return d >= 96 ? d : 96;
}

static int QueryMonitorRefreshHz(HWND hwnd) {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (hMon) {
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30) {
                return (int)dm.dmDisplayFrequency;
            }
        }
    }
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30) {
        return (int)dm.dmDisplayFrequency;
    }
    return 60;
}

static std::wstring GetExeDir() {
    wchar_t path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (len == 0) return L".";
    std::wstring p(path, len);
    size_t slash = p.find_last_of(L"\\/");
    if (slash != std::wstring::npos) return p.substr(0, slash);
    return L".";
}

static std::wstring GetIniPath() {
    return GetExeDir() + L"\\framepulse.ini";
}

static bool IsStartWithWindowsEnabled() {
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_READ, &hKey) != ERROR_SUCCESS) return false;
    DWORD type = 0, cb = 0;
    LONG st = RegQueryValueExW(hKey, L"FramePulse", NULL, &type, NULL, &cb);
    RegCloseKey(hKey);
    return (st == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && cb > sizeof(wchar_t));
}

static void SetStartWithWindows(bool enable) {
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) return;
    if (enable) {
        wchar_t exePath[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(NULL, exePath, MAX_PATH);
        if (len > 0) {
            std::wstring val = std::wstring(L"\"") + exePath + L"\"";
            RegSetValueExW(hKey, L"FramePulse", 0, REG_SZ,
                           (const BYTE*)val.c_str(), (DWORD)((val.size() + 1) * sizeof(wchar_t)));
        }
    } else {
        RegDeleteValueW(hKey, L"FramePulse");
    }
    RegCloseKey(hKey);
}

static void ApplyGlobalHotkeys(HWND hwnd) {
    UnregisterHotKey(hwnd, HOTKEY_HUDCYCLE);
    UnregisterHotKey(hwnd, HOTKEY_CLICKTHRU);
    UnregisterHotKey(hwnd, HOTKEY_BASELINE);
    UnregisterHotKey(hwnd, HOTKEY_RESET);
    if (!g_app.hotkeysEnabled) return;

    auto regPreset = [&](int id, int idx, UINT vkLetter, UINT vkFn) {
        if (idx == 0) RegisterHotKey(hwnd, id, MOD_CONTROL | MOD_ALT, vkLetter);
        else if (idx == 1) RegisterHotKey(hwnd, id, MOD_CONTROL | MOD_SHIFT, vkLetter);
        else if (idx == 2) RegisterHotKey(hwnd, id, MOD_ALT, vkFn);
    };
    regPreset(HOTKEY_HUDCYCLE,  g_app.hkHudIdx,   'M', VK_F9);
    regPreset(HOTKEY_CLICKTHRU, g_app.hkGhostIdx, 'T', VK_F10);
    regPreset(HOTKEY_BASELINE,  g_app.hkBaseIdx,  'B', VK_F11);
    regPreset(HOTKEY_RESET,     g_app.hkResetIdx, 'R', VK_F12);
}

static bool EqualsIgnoreCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i])) return false;
    }
    return true;
}

static void RememberBgApp(const std::string& name) {
    if (name.empty()) return;
    for (const auto& existing : g_app.seenBgApps) {
        if (EqualsIgnoreCase(existing, name)) return;
    }
    g_app.seenBgApps.push_back(name);
    if (g_app.seenBgApps.size() > 16) {
        g_app.seenBgApps.erase(g_app.seenBgApps.begin());
    }
}

static std::wstring Utf8ToWideIni(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
    std::wstring w(n > 0 ? n - 1 : 0, 0);
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}

static std::string WideToUtf8Ini(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
    std::string s(n > 0 ? n - 1 : 0, 0);
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, NULL, NULL);
    return s;
}

static void SaveSettings(HWND hwnd) {
    std::wstring ini = GetIniPath();
    auto writeInt = [&](const wchar_t* key, int val) {
        wchar_t buf[32]{};
        swprintf(buf, 32, L"%d", val);
        WritePrivateProfileStringW(L"Preferences", key, buf, ini.c_str());
    };
    int saveOp = g_app.autoGlassApplied ? 0 : g_app.opacityIdx;
    bool savePin = g_app.savedFullStateValid ? g_app.savedFullAlwaysOnTop : g_app.alwaysOnTop;
    writeInt(L"OpacityIdx", saveOp);
    writeInt(L"ToastCorner", (int)g_app.toast.GetCorner());
    writeInt(L"Sensitivity", (int)g_app.etw.GetSensitivity());
    writeInt(L"AlwaysOnTop", savePin ? 1 : 0);
    writeInt(L"SuppressLoading", g_app.etw.GetSuppressLoading() ? 1 : 0);
    writeInt(L"JudderEnabled", g_app.etw.GetJudderEnabled() ? 1 : 0);
    writeInt(L"MinimizeAction", (int)g_app.minimizeAction);
    writeInt(L"StartMinimizedTray", g_app.startMinimizedTray ? 1 : 0);
    writeInt(L"WarmupGraceIdx", g_app.warmupGraceIdx);
    writeInt(L"AlertCooldownIdx", g_app.alertCooldownIdx);
    writeInt(L"IgnoreUnfocused", g_app.ignoreUnfocused ? 1 : 0);
    writeInt(L"AutoResetOnSwitch", g_app.autoResetOnSwitch ? 1 : 0);
    writeInt(L"ToastDurationIdx", g_app.toastDurationIdx);
    writeInt(L"ToastFilterIdx", g_app.toastFilterIdx);
    writeInt(L"HotkeysEnabled", g_app.hotkeysEnabled ? 1 : 0);
    writeInt(L"HkHudIdx", g_app.hkHudIdx);
    writeInt(L"HkGhostIdx", g_app.hkGhostIdx);
    writeInt(L"HkBaseIdx", g_app.hkBaseIdx);
    writeInt(L"HkResetIdx", g_app.hkResetIdx);
    auto writeList = [&](const wchar_t* key, const std::vector<std::string>& list) {
        std::string joined;
        for (size_t i = 0; i < list.size(); ++i) {
            if (i > 0) joined += ";";
            joined += list[i];
        }
        std::wstring wJoined = Utf8ToWideIni(joined);
        WritePrivateProfileStringW(L"Preferences", key, wJoined.c_str(), ini.c_str());
    };
    writeList(L"IgnoredApps", g_app.ignoredApps);
    writeList(L"IgnoredErrors", g_app.ignoredErrors);
    WritePrivateProfileStringW(L"Preferences", L"IgnoreAntivirus", NULL, ini.c_str());
    WritePrivateProfileStringW(L"Preferences", L"IgnoreBgApps", NULL, ini.c_str());

    if (g_app.hudMode == HudMode::Full && !g_app.hiddenToTray && !IsIconic(hwnd)) {
        RECT rc{};
        if (GetWindowRect(hwnd, &rc)) {
            writeInt(L"WindowX", rc.left);
            writeInt(L"WindowY", rc.top);
        }
    }
}

static void LoadSettings(HWND hwnd) {
    std::wstring ini = GetIniPath();
    g_app.opacityIdx = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"OpacityIdx", 0, ini.c_str()), 0, 3);
    int tc = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"ToastCorner", 0, ini.c_str()), 0, 4);
    g_app.toast.SetCorner((ToastCorner)tc);
    int sens = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"Sensitivity", 0, ini.c_str()), 0, 2);
    g_app.etw.SetSensitivity((StutterSensitivity)sens);
    g_app.alwaysOnTop = (GetPrivateProfileIntW(L"Preferences", L"AlwaysOnTop", 0, ini.c_str()) != 0);
    g_app.etw.SetSuppressLoading(GetPrivateProfileIntW(L"Preferences", L"SuppressLoading", 1, ini.c_str()) != 0);
    g_app.etw.SetJudderEnabled(GetPrivateProfileIntW(L"Preferences", L"JudderEnabled", 1, ini.c_str()) != 0);
    int ma = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"MinimizeAction", 0, ini.c_str()), 0, 3);
    g_app.minimizeAction = (MinimizeAction)ma;
    g_app.startMinimizedTray = (GetPrivateProfileIntW(L"Preferences", L"StartMinimizedTray", 0, ini.c_str()) != 0);
    g_app.warmupGraceIdx     = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"WarmupGraceIdx", 1, ini.c_str()), 0, 2);
    g_app.alertCooldownIdx   = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"AlertCooldownIdx", 1, ini.c_str()), 0, 2);
    g_app.ignoreUnfocused    = (GetPrivateProfileIntW(L"Preferences", L"IgnoreUnfocused", 1, ini.c_str()) != 0);
    g_app.autoResetOnSwitch  = (GetPrivateProfileIntW(L"Preferences", L"AutoResetOnSwitch", 1, ini.c_str()) != 0);
    g_app.toastDurationIdx   = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"ToastDurationIdx", 1, ini.c_str()), 0, 2);
    g_app.toastFilterIdx     = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"ToastFilterIdx", 0, ini.c_str()), 0, 1);
    g_app.hotkeysEnabled     = (GetPrivateProfileIntW(L"Preferences", L"HotkeysEnabled", 1, ini.c_str()) != 0);
    g_app.hkHudIdx           = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"HkHudIdx", 0, ini.c_str()), 0, 3);
    g_app.hkGhostIdx         = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"HkGhostIdx", 0, ini.c_str()), 0, 3);
    g_app.hkBaseIdx          = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"HkBaseIdx", 0, ini.c_str()), 0, 3);
    g_app.hkResetIdx         = std::clamp((int)GetPrivateProfileIntW(L"Preferences", L"HkResetIdx", 0, ini.c_str()), 0, 3);

    g_app.etw.SetWarmupGraceSec(WARMUP_SEC_PRESETS[g_app.warmupGraceIdx]);
    g_app.etw.SetIgnoreUnfocused(g_app.ignoreUnfocused);
    g_app.analyzer.SetAlertCooldownMs(COOLDOWN_MS_PRESETS[g_app.alertCooldownIdx]);
    g_app.toast.SetDurationMs(TOAST_DUR_PRESETS[g_app.toastDurationIdx]);
    g_app.toast.SetCriticalOnly(g_app.toastFilterIdx == 1);

    auto readList = [&](const wchar_t* key, std::vector<std::string>& out) {
        out.clear();
        wchar_t buf[2048]{};
        GetPrivateProfileStringW(L"Preferences", key, L"", buf, 2048, ini.c_str());
        std::string s = WideToUtf8Ini(buf);
        size_t start = 0;
        while (start < s.size()) {
            size_t semi = s.find(';', start);
            std::string token = (semi == std::string::npos) ? s.substr(start) : s.substr(start, semi - start);
            if (!token.empty()) {
                bool dup = false;
                for (const auto& ex : out) {
                    if (EqualsIgnoreCase(ex, token)) { dup = true; break; }
                }
                if (!dup) out.push_back(token);
            }
            if (semi == std::string::npos) break;
            start = semi + 1;
        }
    };
    readList(L"IgnoredApps", g_app.ignoredApps);
    readList(L"IgnoredErrors", g_app.ignoredErrors);

    // Migrate legacy IgnoreAntivirus / IgnoreBgApps flags if present
    auto ensureErr = [&](const std::string& tag) {
        for (const auto& ex : g_app.ignoredErrors) {
            if (EqualsIgnoreCase(ex, tag)) return;
        }
        g_app.ignoredErrors.push_back(tag);
    };
    if (GetPrivateProfileIntW(L"Preferences", L"IgnoreAntivirus", 0, ini.c_str()) != 0) {
        ensureErr("ANTIVIRUS SCAN");
    }
    if (GetPrivateProfileIntW(L"Preferences", L"IgnoreBgApps", 0, ini.c_str()) != 0) {
        ensureErr("BACKGROUND APP");
    }
    g_app.analyzer.ApplyIgnoreRules(g_app.ignoredApps, g_app.ignoredErrors);

    int wx = (int)GetPrivateProfileIntW(L"Preferences", L"WindowX", -99999, ini.c_str());
    int wy = (int)GetPrivateProfileIntW(L"Preferences", L"WindowY", -99999, ini.c_str());
    if (wx != -99999 && wy != -99999) {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (wx >= vx - 100 && wx <= vx + vw - 150 && wy >= vy - 40 && wy <= vy + vh - 100) {
            SetWindowPos(hwnd, NULL, wx, wy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
}

static std::wstring ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
    std::wstring w(n > 0 ? n - 1 : 0, 0);
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}

static void LaunchQuickFix(QuickFixAction act) {
    switch (act) {
    case QuickFixAction::WindowsSecurity:
        ShellExecuteW(NULL, L"open", L"windowsdefender://threatsettings", NULL, NULL, SW_SHOWNORMAL);
        break;
    case QuickFixAction::PowerPlan:
        ShellExecuteW(NULL, L"open", L"control.exe", L"powercfg.cpl", NULL, SW_SHOWNORMAL);
        break;
    case QuickFixAction::TaskManager:
        ShellExecuteW(NULL, L"open", L"taskmgr.exe", NULL, NULL, SW_SHOWNORMAL);
        break;
    case QuickFixAction::DisplaySettings:
        ShellExecuteW(NULL, L"open", L"ms-settings:display", NULL, NULL, SW_SHOWNORMAL);
        break;
    case QuickFixAction::SoundSettings:
        ShellExecuteW(NULL, L"open", L"ms-settings:sound", NULL, NULL, SW_SHOWNORMAL);
        break;
    case QuickFixAction::StorageSettings:
        ShellExecuteW(NULL, L"open", L"ms-settings:storagesense", NULL, NULL, SW_SHOWNORMAL);
        break;
    default:
        break;
    }
}

static bool CopyUtf8ToClipboard(HWND hwnd, const std::string& utf8) {
    std::wstring w = ToWide(utf8);
    if (!OpenClipboard(hwnd)) return false;
    EmptyClipboard();
    size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hMem) { CloseClipboard(); return false; }
    void* ptr = GlobalLock(hMem);
    if (ptr) {
        memcpy(ptr, w.c_str(), bytes);
        GlobalUnlock(hMem);
        SetClipboardData(CF_UNICODETEXT, hMem);
    } else {
        GlobalFree(hMem);
    }
    CloseClipboard();
    return true;
}

static std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '\"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
            else out.push_back((char)c);
        }
    }
    return out;
}

static std::string BuildSessionJson() {
    const auto& f = DisplayFrames();
    const auto& s = g_app.snap;
    const auto& evs = g_app.analyzer.GetEvents();
    SessionGrade grade = g_app.analyzer.ComputeGrade(f);
    char num[128]{};
    std::ostringstream os;

    os << "{\n";
    os << "  \"app\": \"FramePulse v5\",\n";
    os << "  \"monitor_hz\": " << g_app.monitorHz << ",\n";
    os << "  \"session_grade\": \"" << grade.letter << " (" << grade.label << ")\",\n";
    os << "  \"game\": {\n";
    os << "    \"process\": \"" << JsonEscape(f.activePid ? f.activeProcName : "None") << "\",\n";
    os << "    \"pid\": " << f.activePid << ",\n";
    snprintf(num, sizeof(num), "%.1f", f.avgFps);       os << "    \"avg_fps\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.1f", f.baselineFps);  os << "    \"baseline_fps_10s\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.1f", f.low1Fps);      os << "    \"low_1pct_fps\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.1f", f.low01Fps);     os << "    \"low_01pct_fps\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.2f", f.avgFrameMs);   os << "    \"avg_frametime_ms\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.2f", f.medianFrameMs);os << "    \"p50_frametime_ms\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.2f", f.p95FrameMs);   os << "    \"p95_frametime_ms\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.2f", f.p99FrameMs);   os << "    \"p99_frametime_ms\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.2f", f.maxSpikeMs);   os << "    \"max_spike_ms\": " << num << ",\n";
    os << "    \"total_frames\": " << f.totalFrames << ",\n";
    os << "    \"unfocused_excluded\": " << f.unfocusedExcluded << ",\n";
    os << "    \"pause_excluded\": " << f.pauseExcluded << "\n";
    os << "  },\n";
    if (g_app.baseline.active) {
        os << "  \"baseline_comparison\": {\n";
        snprintf(num, sizeof(num), "%.1f", f.avgFps - g_app.baseline.avgFps);
        os << "    \"delta_avg_fps\": " << num << ",\n";
        snprintf(num, sizeof(num), "%.1f", f.low1Fps - g_app.baseline.low1Fps);
        os << "    \"delta_1pct_low_fps\": " << num << ",\n";
        snprintf(num, sizeof(num), "%.2f", f.avgFrameMs - g_app.baseline.avgFrameMs);
        os << "    \"delta_frametime_ms\": " << num << "\n";
        os << "  },\n";
    }
    os << "  \"hardware\": {\n";
    os << "    \"gpu_name\": \"" << JsonEscape(s.gpuName) << "\",\n";
    snprintf(num, sizeof(num), "%.1f", s.gpuUtilPct);   os << "    \"gpu_load_pct\": " << num << ",\n";
    os << "    \"gpu_temp_c\": " << s.gpuTempC << ",\n";
    os << "    \"gpu_fan_pct\": " << s.gpuFanPct << ",\n";
    os << "    \"gpu_clock_mhz\": " << s.gpuClockMhz << ",\n";
    snprintf(num, sizeof(num), "%.1f", s.gpuPowerW);    os << "    \"gpu_power_w\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.1f", s.gpuPowerLimitW); os << "    \"gpu_power_limit_w\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.2f", s.vramUsedMB / 1024.0);  os << "    \"vram_used_gb\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.2f", s.vramTotalMB / 1024.0); os << "    \"vram_total_gb\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.1f", s.vramPct);      os << "    \"vram_pct\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.1f", s.cpuTotalPct);  os << "    \"cpu_total_pct\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.1f", s.cpuMaxCorePct);os << "    \"cpu_max_core_pct\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.1f", s.cpuDpcIrqPct); os << "    \"cpu_dpc_irq_pct\": " << num << ",\n";
    os << "    \"cpu_clock_mhz\": " << s.cpuCurrentMhz << ",\n";
    snprintf(num, sizeof(num), "%.1f", s.ramUsedGB);    os << "    \"ram_used_gb\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.1f", s.ramTotalGB);   os << "    \"ram_total_gb\": " << num << ",\n";
    snprintf(num, sizeof(num), "%.1f", s.diskBusyPct);  os << "    \"disk_busy_pct\": " << num << ",\n";
    os << "    \"top_bg_app\": \"" << JsonEscape(s.topBgProcName) << "\",\n";
    snprintf(num, sizeof(num), "%.1f", s.topBgProcCpuPct); os << "    \"top_bg_cpu_pct\": " << num << "\n";
    os << "  },\n";
    os << "  \"etw_sensors_enabled\": " << f.health.EnabledCount() << ",\n";
    os << "  \"periodic_pattern\": \"" << JsonEscape(f.periodicPattern) << "\",\n";
    os << "  \"top_causes_summary\": \"" << JsonEscape(g_app.analyzer.GetTopCausesSummary()) << "\",\n";
    os << "  \"events\": [\n";
    size_t limit = std::min<size_t>(evs.size(), 25);
    for (size_t i = 0; i < limit; ++i) {
        const auto& e = evs[i];
        os << "    {\n";
        os << "      \"time\": \"" << JsonEscape(e.timestamp) << "\",\n";
        os << "      \"severity\": \"" << (e.severity == Severity::Critical ? "critical" : "warning") << "\",\n";
        os << "      \"cause\": \"" << JsonEscape(e.causeTag) << "\",\n";
        os << "      \"details\": \"" << JsonEscape(e.summary) << "\",\n";
        os << "      \"fix\": \"" << JsonEscape(e.fixHint) << "\"\n";
        os << "    }" << (i + 1 < limit ? "," : "") << "\n";
    }
    os << "  ]\n";
    os << "}\n";
    return os.str();
}

static std::string BuildPlainTextSummary() {
    const auto& f = DisplayFrames();
    const auto& s = g_app.snap;
    const auto& evs = g_app.analyzer.GetEvents();
    SessionGrade grade = g_app.analyzer.ComputeGrade(f);
    char line[256]{};
    std::ostringstream os;

    std::string proc = f.activePid ? f.activeProcName : "Idle (No active game)";
    os << "FramePulse v5 Report — " << proc;
    if (grade.tier > 0) os << "  [Grade " << grade.letter << ": " << grade.label << "]";
    os << "\n";

    double targetMs = 1000.0 / (double)std::max(30, g_app.monitorHz);
    if (f.activePid && f.avgFps > 0.5) {
        snprintf(line, sizeof(line), "FPS: Avg %.0f | 1%% Low %.0f | 0.1%% Low %.0f | Monitor: %dHz (%.1fms target)\n",
                 f.avgFps, f.low1Fps, f.low01Fps, g_app.monitorHz, targetMs);
        os << line;
        snprintf(line, sizeof(line), "Frametime: P50 %.1fms | P95 %.1fms | P99 %.1fms | Max %.1fms\n",
                 f.medianFrameMs, f.p95FrameMs, f.p99FrameMs, f.maxSpikeMs);
        os << line;
        if (g_app.baseline.active) {
            snprintf(line, sizeof(line), "Vs Baseline: %+.0f Avg FPS | %+.0f 1%% Low | %+.1fms Frametime\n",
                     f.avgFps - g_app.baseline.avgFps, f.low1Fps - g_app.baseline.low1Fps,
                     f.avgFrameMs - g_app.baseline.avgFrameMs);
            os << line;
        }
    } else {
        snprintf(line, sizeof(line), "Monitor: %dHz (%.1fms target) | %s\n",
                 g_app.monitorHz, targetMs, g_app.healthCheckMsg.c_str());
        os << line;
    }

    if (s.gpuIsNvml) {
        snprintf(line, sizeof(line), "GPU: %s — %.0f%% load, %d\xC2\xB0" "C, %u MHz, %.0fW/%.0fW, VRAM %.1f/%.1f GB\n",
                 s.gpuName.c_str(), s.gpuUtilPct, s.gpuTempC, s.gpuClockMhz,
                 s.gpuPowerW, s.gpuPowerLimitW, s.vramUsedMB / 1024.0, s.vramTotalMB / 1024.0);
    } else {
        snprintf(line, sizeof(line), "GPU: %s — %.0f%% load\n", s.gpuName.c_str(), s.gpuUtilPct);
    }
    os << line;

    snprintf(line, sizeof(line), "CPU: %.0f%% total (Max Core %.0f%%, Driver Lag %.1f%%) | RAM: %.1f/%.1f GB | Disk: %.0f%%\n",
             s.cpuTotalPct, s.cpuMaxCorePct, s.cpuDpcIrqPct, s.ramUsedGB, s.ramTotalGB, s.diskBusyPct);
    os << line;

    os << "Verdict: " << (!f.periodicPattern.empty() ? f.periodicPattern : g_app.analyzer.GetTopCausesSummary()) << "\n";

    if (!evs.empty()) {
        os << "\nRecent Stutter / Drop Events:\n";
        size_t lim = std::min<size_t>(evs.size(), 5);
        for (size_t i = 0; i < lim; ++i) {
            const auto& e = evs[i];
            os << "- [" << e.timestamp << "] " << e.causeTag << ": " << e.summary << "\n";
            os << "  Fix: " << e.fixHint << "\n";
        }
    }
    return os.str();
}

static std::string BuildEventCardText(const DiagnosticEvent& e) {
    std::string proc = g_app.frames.activePid ? g_app.frames.activeProcName : "Unknown Game";
    std::ostringstream os;
    os << "[FramePulse] " << e.timestamp << " | " << proc << "\n";
    os << "Cause: " << e.causeTag << "\n";
    os << "Details: " << e.summary << "\n";
    os << "How to fix: " << e.fixHint << "\n";
    return os.str();
}

static void ToggleSensMenu(HWND hwnd, const RECT& btnRc) {
    g_app.sensMenuOpen = !g_app.sensMenuOpen;
    g_app.sensMenuAnchor = btnRc;
    g_app.hoveredSensItem = -1;
    InvalidateRect(hwnd, NULL, FALSE);
}

static void InitTrayIcon(HWND hwnd) {
    if (g_app.trayAdded) return;
    ZeroMemory(&g_app.trayIcon, sizeof(g_app.trayIcon));
    g_app.trayIcon.cbSize = sizeof(NOTIFYICONDATAW);
    g_app.trayIcon.hWnd = hwnd;
    g_app.trayIcon.uID = 1;
    g_app.trayIcon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_app.trayIcon.uCallbackMessage = WM_TRAYICON;
    HINSTANCE hInst = (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE);
    g_app.trayIcon.hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    if (g_app.trayIcon.hIcon) {
        g_app.trayIconOwned = true;
    } else {
        g_app.trayIcon.hIcon = LoadIconW(NULL, MAKEINTRESOURCEW(32512));
        g_app.trayIconOwned = false;
    }
    wcsncpy(g_app.trayIcon.szTip, L"FramePulse v5 — Live FPS & Stutter Monitor", 127);
    if (Shell_NotifyIconW(NIM_ADD, &g_app.trayIcon)) {
        g_app.trayAdded = true;
    }
}

static void UpdateTrayTooltip() {
    if (!g_app.trayAdded) return;
    char tip[128]{};
    const auto& f = g_app.frames;
    if (f.activePid != 0 && f.avgFps > 0.5) {
        SessionGrade gr = g_app.analyzer.ComputeGrade(f);
        snprintf(tip, sizeof(tip), "FramePulse — %s | %.0f FPS | 1%%L %.0f | %dC | Grade %s",
                 f.activeProcName.c_str(), f.avgFps, f.low1Fps, g_app.snap.gpuTempC, gr.letter.c_str());
    } else if (g_app.snap.gpuIsNvml && g_app.snap.gpuTempC > 0) {
        snprintf(tip, sizeof(tip), "FramePulse — Idle | GPU %dC | CPU %.0f%%",
                 g_app.snap.gpuTempC, g_app.snap.cpuTotalPct);
    } else {
        snprintf(tip, sizeof(tip), "FramePulse v5 — Live FPS & Stutter Monitor");
    }
    std::wstring wtip = ToWide(tip);
    if (wtip.size() > 127) wtip.resize(127);
    if (wtip != g_app.lastTrayTip) {
        g_app.lastTrayTip = wtip;
        wcsncpy(g_app.trayIcon.szTip, wtip.c_str(), 127);
        g_app.trayIcon.szTip[127] = L'\0';
        Shell_NotifyIconW(NIM_MODIFY, &g_app.trayIcon);
    }
}

static void RemoveTrayIcon() {
    if (g_app.trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &g_app.trayIcon);
        g_app.trayAdded = false;
    }
    if (g_app.trayIconOwned && g_app.trayIcon.hIcon) {
        DestroyIcon(g_app.trayIcon.hIcon);
        g_app.trayIcon.hIcon = NULL;
        g_app.trayIconOwned = false;
    }
}

static void HideToTray(HWND hwnd) {
    g_app.sensMenuOpen = false;
    g_app.hoveredSensItem = -1;
    InitTrayIcon(hwnd);
    g_app.hiddenToTray = true;
    ShowWindow(hwnd, SW_HIDE);
}

static void RestoreFromTray(HWND hwnd) {
    g_app.hiddenToTray = false;
    ShowWindow(hwnd, SW_SHOW);
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void ApplyWindowStyle(HWND hwnd) {
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    LONG_PTR visBit = (style & WS_VISIBLE);
    int pct = OPACITY_PRESETS[g_app.opacityIdx];

    if (g_app.hudMode == HudMode::MicroPill) {
        style = WS_POPUP | visBit;
        ex |= WS_EX_TOOLWINDOW;
        ex &= ~WS_EX_APPWINDOW;
    } else {
        style = WS_OVERLAPPEDWINDOW | visBit;
        ex &= ~WS_EX_TOOLWINDOW;
        ex |= WS_EX_APPWINDOW;
    }

    if (pct < 100 || g_app.clickThrough || g_app.hudMode == HudMode::MicroPill) ex |= WS_EX_LAYERED;
    else ex &= ~WS_EX_LAYERED;

    if (g_app.clickThrough) {
        ex |= WS_EX_TRANSPARENT;
        g_app.alwaysOnTop = true;
    } else {
        ex &= ~WS_EX_TRANSPARENT;
    }

    SetWindowLongPtrW(hwnd, GWL_STYLE, style);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);

    if (ex & WS_EX_LAYERED) {
        BYTE alpha = (BYTE)std::clamp((int)std::round(255.0 * pct / 100.0), 80, 255);
        SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
    }

    SetWindowPos(hwnd, g_app.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST,
                 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOACTIVATE);
}

static void OpenSettingsDialog(HWND hwnd) {
    g_app.sensMenuOpen = false;
    g_app.hoveredSensItem = -1;
    FramePulseSettings cur;
    cur.minimizeAction     = g_app.minimizeAction;
    cur.opacityIdx         = g_app.opacityIdx;
    cur.alwaysOnTop        = g_app.alwaysOnTop;
    cur.clickThrough       = g_app.clickThrough;
    cur.startWithWindows   = IsStartWithWindowsEnabled();
    cur.startMinimizedTray = g_app.startMinimizedTray;

    cur.sensitivity        = (int)g_app.etw.GetSensitivity();
    cur.warmupGraceIdx     = g_app.warmupGraceIdx;
    cur.alertCooldownIdx   = g_app.alertCooldownIdx;
    cur.suppressLoading    = g_app.etw.GetSuppressLoading();
    cur.judderEnabled      = g_app.etw.GetJudderEnabled();
    cur.ignoreUnfocused    = g_app.ignoreUnfocused;
    cur.autoResetOnSwitch  = g_app.autoResetOnSwitch;

    cur.toastCorner        = (int)g_app.toast.GetCorner();
    cur.toastDurationIdx   = g_app.toastDurationIdx;
    cur.toastFilterIdx     = g_app.toastFilterIdx;

    cur.hotkeysEnabled     = g_app.hotkeysEnabled;
    cur.hkHudIdx           = g_app.hkHudIdx;
    cur.hkGhostIdx         = g_app.hkGhostIdx;
    cur.hkBaseIdx          = g_app.hkBaseIdx;
    cur.hkResetIdx         = g_app.hkResetIdx;

    cur.ignoredApps        = g_app.ignoredApps;
    cur.ignoredErrors      = g_app.ignoredErrors;
    cur.detectedBgApps     = g_app.seenBgApps;

    cur.aboutEtwStatus     = g_app.frames.etwRunning ? "Active (Universal ETW Present Hooks)" : g_app.frames.etwStatus;
    cur.aboutGpuName       = g_app.snap.gpuName + (g_app.snap.gpuIsNvml ? " (NVML Direct)" : " (Windows PDH)");
    cur.aboutMonitorHz     = g_app.monitorHz;
    cur.aboutConfigDir     = GetExeDir();
    {
        char sp[256]{};
        snprintf(sp, sizeof(sp),
                 "FramePulse v5 | GPU: %s | CPU Cores: %d | RAM: %.1f GB | Display: %d Hz | ETW: %s",
                 cur.aboutGpuName.c_str(), g_app.snap.cpuCoreCount, g_app.snap.ramTotalGB,
                 g_app.monitorHz, cur.aboutEtwStatus.c_str());
        cur.aboutSpecsCopyText = sp;
    }
    if (!g_app.snap.topBgProcName.empty() && g_app.snap.topBgProcCpuPct >= 2.0) {
        bool found = false;
        for (const auto& ex : cur.detectedBgApps) {
            if (EqualsIgnoreCase(ex, g_app.snap.topBgProcName)) { found = true; break; }
        }
        if (!found) cur.detectedBgApps.push_back(g_app.snap.topBgProcName);
    }
    cur.allErrorTags = AllErrorCauseTags();

    HINSTANCE hInst = (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE);
    g_app.settingsWin.Open(hInst, hwnd, g_app.dpi, cur, [hwnd](const FramePulseSettings& ns) {
        g_app.minimizeAction     = ns.minimizeAction;
        g_app.opacityIdx         = std::clamp(ns.opacityIdx, 0, 3);
        g_app.autoGlassApplied   = false;
        g_app.alwaysOnTop        = ns.alwaysOnTop;
        g_app.clickThrough       = ns.clickThrough;
        g_app.startMinimizedTray = ns.startMinimizedTray;
        SetStartWithWindows(ns.startWithWindows);

        g_app.etw.SetSensitivity((StutterSensitivity)std::clamp(ns.sensitivity, 0, 2));
        g_app.warmupGraceIdx     = std::clamp(ns.warmupGraceIdx, 0, 2);
        g_app.alertCooldownIdx   = std::clamp(ns.alertCooldownIdx, 0, 2);
        g_app.etw.SetSuppressLoading(ns.suppressLoading);
        g_app.etw.SetJudderEnabled(ns.judderEnabled);
        g_app.ignoreUnfocused    = ns.ignoreUnfocused;
        g_app.autoResetOnSwitch  = ns.autoResetOnSwitch;
        g_app.etw.SetWarmupGraceSec(WARMUP_SEC_PRESETS[g_app.warmupGraceIdx]);
        g_app.etw.SetIgnoreUnfocused(g_app.ignoreUnfocused);
        g_app.analyzer.SetAlertCooldownMs(COOLDOWN_MS_PRESETS[g_app.alertCooldownIdx]);

        g_app.toast.SetCorner((ToastCorner)std::clamp(ns.toastCorner, 0, 4));
        g_app.toastDurationIdx   = std::clamp(ns.toastDurationIdx, 0, 2);
        g_app.toastFilterIdx     = std::clamp(ns.toastFilterIdx, 0, 1);
        g_app.toast.SetDurationMs(TOAST_DUR_PRESETS[g_app.toastDurationIdx]);
        g_app.toast.SetCriticalOnly(g_app.toastFilterIdx == 1);

        g_app.hotkeysEnabled     = ns.hotkeysEnabled;
        g_app.hkHudIdx           = std::clamp(ns.hkHudIdx, 0, 3);
        g_app.hkGhostIdx         = std::clamp(ns.hkGhostIdx, 0, 3);
        g_app.hkBaseIdx          = std::clamp(ns.hkBaseIdx, 0, 3);
        g_app.hkResetIdx         = std::clamp(ns.hkResetIdx, 0, 3);
        ApplyGlobalHotkeys(hwnd);

        g_app.ignoredApps        = ns.ignoredApps;
        g_app.ignoredErrors      = ns.ignoredErrors;
        g_app.analyzer.ApplyIgnoreRules(g_app.ignoredApps, g_app.ignoredErrors);
        int maxSc = std::max(0, (int)g_app.analyzer.GetEvents().size() - 1);
        g_app.scrollOffset = std::clamp(g_app.scrollOffset, 0, maxSc);
        ApplyWindowStyle(hwnd);
        SaveSettings(hwnd);
        ShowStatusBanner("Settings saved and applied.", C_GREEN, 2000);
        InvalidateRect(hwnd, NULL, FALSE);
    }, [](int previewCorner, int previewDurIdx) {
        ToastCorner prev = g_app.toast.GetCorner();
        ULONGLONG prevDur = g_app.toast.GetDurationMs();
        g_app.toast.SetDurationMs(TOAST_DUR_PRESETS[std::clamp(previewDurIdx, 0, 2)]);
        DiagnosticEvent sample;
        sample.timestamp = "PREVIEW";
        sample.severity = Severity::Warning;
        if (previewCorner == (int)ToastCorner::Off) {
            g_app.toast.SetCorner(ToastCorner::TopRight);
            sample.causeTag = "TOAST IS OFF";
            sample.summary = "Pick a screen corner (TR/TL/BR/BL) to enable in-game popups.";
        } else {
            g_app.toast.SetCorner((ToastCorner)std::clamp(previewCorner, 0, 3));
            sample.causeTag = "TOAST PREVIEW";
            sample.summary = "Stutter alerts will appear right here while you game.";
        }
        g_app.toast.ShowEvent(sample, g_app.dpi, true);
        g_app.toast.SetCorner(prev);
        g_app.toast.SetDurationMs(prevDur);
    });
}

static void AddRoundPath(GraphicsPath& path, RectF r, float rad) {
    float maxR = std::min(r.Width, r.Height) * 0.5f;
    rad = std::min(rad, maxR);
    if (rad <= 0.5f) { path.AddRectangle(r); return; }
    float d = rad * 2.0f;
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

static void FillRoundCard(Graphics& g, RectF r, float rad, Color fill, Color border, float borderW = 1.0f) {
    GraphicsPath p;
    AddRoundPath(p, r, rad);
    SolidBrush br(fill);
    Pen pen(border, borderW);
    g.FillPath(&br, &p);
    g.DrawPath(&pen, &p);
}

static Gdiplus::Font* GetCachedFont(const wchar_t* family, float scaledPx, int style) {
    bool isConsolas = (family && family[0] == L'C');
    if (!g_app.famSegoe) g_app.famSegoe = std::make_unique<Gdiplus::FontFamily>(L"Segoe UI");
    if (!g_app.famConsolas) g_app.famConsolas = std::make_unique<Gdiplus::FontFamily>(L"Consolas");
    uint32_t szKey = (uint32_t)std::max(1, (int)std::lround(scaledPx * 4.0f));
    uint64_t key = ((uint64_t)(isConsolas ? 1 : 0) << 40) | ((uint64_t)szKey << 8) | (uint64_t)(style & 0xFF);
    auto it = g_app.fontCache.find(key);
    if (it != g_app.fontCache.end()) return it->second.get();
    Gdiplus::FontFamily* fam = isConsolas ? g_app.famConsolas.get() : g_app.famSegoe.get();
    auto f = std::make_unique<Gdiplus::Font>(fam, (float)szKey * 0.25f, style, Gdiplus::UnitPixel);
    Gdiplus::Font* ptr = f.get();
    g_app.fontCache.emplace(key, std::move(f));
    return ptr;
}

static void ReleaseRenderCache() {
    g_app.fontCache.clear();
    g_app.famSegoe.reset();
    g_app.famConsolas.reset();
    if (g_app.backDC) {
        if (g_app.backOldBmp) SelectObject(g_app.backDC, g_app.backOldBmp);
        if (g_app.backBmp) DeleteObject(g_app.backBmp);
        DeleteDC(g_app.backDC);
        g_app.backDC = NULL;
        g_app.backBmp = NULL;
        g_app.backOldBmp = NULL;
        g_app.backW = 0;
        g_app.backH = 0;
    }
}

static HDC EnsureBackBuffer(HDC hdc, int w, int h) {
    if (g_app.backDC && g_app.backW == w && g_app.backH == h) return g_app.backDC;
    if (g_app.backDC) {
        if (g_app.backOldBmp) SelectObject(g_app.backDC, g_app.backOldBmp);
        if (g_app.backBmp) DeleteObject(g_app.backBmp);
        DeleteDC(g_app.backDC);
    }
    g_app.backDC = CreateCompatibleDC(hdc);
    g_app.backBmp = CreateCompatibleBitmap(hdc, w, h);
    g_app.backOldBmp = SelectObject(g_app.backDC, g_app.backBmp);
    g_app.backW = w;
    g_app.backH = h;
    return g_app.backDC;
}

static void DrawStr(Graphics& g, const std::string& text, RectF r, const wchar_t* family, float sizePx,
                    int style, Color col, Gdiplus::StringAlignment align = Gdiplus::StringAlignmentNear, bool wrap = false) {
    Gdiplus::Font* font = GetCachedFont(family, Sf(sizePx), style);
    SolidBrush br(col);
    Gdiplus::StringFormat sf;
    sf.SetAlignment(align);
    sf.SetLineAlignment(wrap ? Gdiplus::StringAlignmentNear : Gdiplus::StringAlignmentCenter);
    sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    if (!wrap) sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    std::wstring w = ToWide(text);
    g.DrawString(w.c_str(), -1, font, r, &sf, &br);
}

static void DrawProgressBar(Graphics& g, RectF r, double pct, Color col) {
    FillRoundCard(g, r, r.Height * 0.5f, Color(255, 29, 36, 51), Color(255, 44, 54, 74));
    double clamped = std::clamp(pct, 0.0, 100.0);
    float fw = (float)(r.Width * (clamped / 100.0));
    if (fw >= r.Height * 0.6f) {
        GraphicsPath p;
        AddRoundPath(p, RectF(r.X, r.Y, fw, r.Height), r.Height * 0.5f);
        SolidBrush br(col);
        g.FillPath(&br, &p);
    }
}

static void DrawGearIcon(Graphics& g, float cx, float cy, float rOuter, Color col, Color fill) {
    // Solid 6-tooth Font Awesome fa-gear silhouette
    constexpr float PI = 3.14159265f;
    float rBody = rOuter * 0.74f;
    float rBase = rOuter * 0.60f;
    float rHole = rOuter * 0.34f;
    SolidBrush solidBr(col);

    // 6 chunky tapered teeth (top/bottom aligned like fa-solid fa-gear)
    for (int i = 0; i < 6; ++i) {
        float a = -PI * 0.5f + (float)i * (PI / 3.0f);
        float daBase = 0.25f;
        float daTip  = 0.16f;
        PointF pts[4] = {
            PointF(cx + cosf(a - daBase) * rBase,  cy + sinf(a - daBase) * rBase),
            PointF(cx + cosf(a - daTip)  * rOuter, cy + sinf(a - daTip)  * rOuter),
            PointF(cx + cosf(a + daTip)  * rOuter, cy + sinf(a + daTip)  * rOuter),
            PointF(cx + cosf(a + daBase) * rBase,  cy + sinf(a + daBase) * rBase)
        };
        g.FillPolygon(&solidBr, pts, 4);
    }

    // Solid gear body + crisp circular center cutout
    g.FillEllipse(&solidBr, cx - rBody, cy - rBody, rBody * 2.0f, rBody * 2.0f);
    SolidBrush holeBr(fill);
    g.FillEllipse(&holeBr, cx - rHole, cy - rHole, rHole * 2.0f, rHole * 2.0f);
}

static void DrawButton(Graphics& g, const ButtonRect& br) {
    bool hov = (!g_app.hoveredBtn.empty() && g_app.hoveredBtn == br.id);
    Color fill = br.active ? C_BTN_ACT : (hov ? C_BTN_HOV : C_BTN);
    Color bdr  = br.active ? C_CYAN : (hov ? Color(255, 86, 108, 146) : C_BORDER);
    RectF rf((float)br.rc.left, (float)br.rc.top,
             (float)(br.rc.right - br.rc.left), (float)(br.rc.bottom - br.rc.top));
    FillRoundCard(g, rf, Sf(6), fill, bdr);
    if (strcmp(br.id, "settings") == 0) {
        Color icoCol = (br.active || hov) ? C_CYAN : C_TEXT;
        DrawGearIcon(g, rf.X + rf.Width * 0.5f, rf.Y + rf.Height * 0.5f, Sf(7.5f), icoCol, fill);
    } else {
        DrawStr(g, br.label, rf, L"Segoe UI", 10.2f, Gdiplus::FontStyleRegular, C_TEXT, Gdiplus::StringAlignmentCenter);
    }
}

static Color ColorForPct(double pct, double warn = 75.0, double crit = 90.0) {
    if (pct >= crit) return C_RED;
    if (pct >= warn) return C_AMBER;
    return C_GREEN;
}

static Color ColorForTemp(int tempC) {
    if (tempC >= 84) return C_RED;
    if (tempC >= 75) return C_AMBER;
    return C_GREEN;
}

static Color ColorForGrade(int tier) {
    switch (tier) {
    case 1: return C_GREEN;
    case 2: return C_CYAN;
    case 3: return C_AMBER;
    case 4: return Color(255, 249, 115, 22);
    case 5: return C_RED;
    default: return C_MUTED;
    }
}

static void DrawFrametimeCurve(Graphics& g, RectF plot, const std::vector<float>& hist, bool showGuides) {
    float pad = Sf(3);
    float pw = plot.Width - pad * 2.0f;
    float ph = plot.Height - pad * 2.0f;
    if (pw < 10.0f || ph < 10.0f) return;

    float maxScale = 40.0f;
    for (float v : hist) if (v > maxScale) maxScale = std::min(v, 100.0f);

    float guideW = Sf(68);
    float drawW = showGuides ? (pw - guideW) : pw;
    if (drawW < 10.0f) drawW = pw;

    float targetMs = 1000.0f / (float)std::max(30, g_app.monitorHz);

    if (showGuides) {
        auto drawGuide = [&](float ms, const std::string& lbl, Color lineCol, Color txtCol) {
            float yPos = plot.Y + plot.Height - pad - (ms / maxScale) * ph;
            if (yPos > plot.Y + Sf(6) && yPos < plot.Y + plot.Height - Sf(6)) {
                Pen dash(lineCol, 1.0f);
                dash.SetDashStyle(Gdiplus::DashStyleDot);
                g.DrawLine(&dash, plot.X + pad, yPos, plot.X + pad + drawW, yPos);
                DrawStr(g, lbl, RectF(plot.X + pad + drawW + Sf(2), yPos - Sf(7), guideW - Sf(2), Sf(14)),
                        L"Consolas", 9.6f, Gdiplus::FontStyleRegular, txtCol, Gdiplus::StringAlignmentFar);
            }
        };

        char hzLbl[32]{};
        snprintf(hzLbl, sizeof(hzLbl), "%dHz %.1f", g_app.monitorHz, targetMs);
        drawGuide(targetMs, hzLbl, Color(175, 56, 189, 248), C_CYAN);

        if (std::fabs(targetMs - 16.67f) > 2.2f) {
            drawGuide(16.67f, "60Hz 16.7", Color(120, 82, 98, 128), C_MUTED);
        }
        drawGuide(33.33f, "30Hz 33.3", Color(120, 120, 82, 82), C_MUTED);
    }

    if (hist.size() < 2) return;

    int n = (int)hist.size();
    std::vector<PointF> pts;
    pts.reserve(n);
    float baseY = plot.Y + plot.Height - pad;

    for (int i = 0; i < n; ++i) {
        float x = plot.X + pad + ((float)i / (float)(n - 1)) * drawW;
        float norm = std::clamp(hist[i] / maxScale, 0.0f, 1.0f);
        float y = baseY - norm * ph;
        pts.push_back(PointF(x, y));
    }

    GraphicsPath area;
    area.AddLine(pts.front().X, baseY, pts.front().X, pts.front().Y);
    area.AddLines(pts.data(), n);
    area.AddLine(pts.back().X, pts.back().Y, pts.back().X, baseY);
    area.CloseFigure();
    LinearGradientBrush areaBr(
        PointF(plot.X, plot.Y), PointF(plot.X, baseY),
        Color(75, 56, 189, 248), Color(10, 56, 189, 248));
    g.FillPath(&areaBr, &area);

    float warnMs = std::max(16.7f, targetMs * 1.15f);
    for (int i = 1; i < n; ++i) {
        float v = std::max(hist[i], hist[i - 1]);
        Color segCol = (v > 33.3f) ? C_RED : ((v > warnMs) ? C_AMBER : C_GREEN);
        Pen segPen(segCol, (v > 25.0f) ? 2.0f : 1.5f);
        g.DrawLine(&segPen, pts[i - 1], pts[i]);
    }
}

static void PaintMicroPill(Graphics& g, int w, int h) {
    g_app.buttons.clear();
    g_app.cardHits.clear();
    ULONGLONG now = GetTickCount64();

    bool alertActive = (now < g_app.lastAlertFlashUntil && !g_app.analyzer.GetEvents().empty());
    Color bdrCol = alertActive ? C_RED : (g_app.frames.activePid ? C_CYAN : C_BORDER);
    FillRoundCard(g, RectF(1.0f, 1.0f, (float)w - 2.0f, (float)h - 2.0f), (float)h * 0.45f, C_HEADER, bdrCol, 1.5f);

    Color dotCol = alertActive ? C_RED : (g_app.frames.activePid ? C_GREEN : C_AMBER);
    SolidBrush dotBr(dotCol);
    g.FillEllipse(&dotBr, Sf(12), (float)h * 0.5f - Sf(4), Sf(8), Sf(8));

    SessionGrade grade = g_app.analyzer.ComputeGrade(g_app.frames);
    char line[160]{};
    if (alertActive) {
        const auto& e = g_app.analyzer.GetEvents().front();
        snprintf(line, sizeof(line), "%s  |  FPS %.0f  |  1%%L %.0f  |  %d\xC2\xB0" "C",
                 e.causeTag.c_str(), g_app.frames.avgFps, g_app.frames.low1Fps, g_app.snap.gpuTempC);
    } else if (g_app.frames.activePid && g_app.frames.avgFps > 0.5) {
        snprintf(line, sizeof(line), "%.0f FPS  |  1%%L %.0f  |  %d\xC2\xB0" "C  |  Grade %s",
                 g_app.frames.avgFps, g_app.frames.low1Fps, g_app.snap.gpuTempC, grade.letter.c_str());
    } else {
        snprintf(line, sizeof(line), "FramePulse  |  Waiting for game  |  GPU %d\xC2\xB0" "C", g_app.snap.gpuTempC);
    }

    std::string pillTxt = line;
    if (g_app.clickThrough) pillTxt += "  [GHOST: Ctrl+Alt+T]";
    DrawStr(g, pillTxt, RectF(Sf(26), 0.0f, (float)w - Sf(148), (float)h),
            L"Consolas", 11.2f, Gdiplus::FontStyleBold, alertActive ? C_AMBER : C_TEXT);

    ButtonRect btnFull { { w - S(56),  S(8), w - S(10), h - S(8) }, "hud",   "Full",  false };
    ButtonRect btnGhost{ { w - S(114), S(8), w - S(62), h - S(8) }, "ghost", "Ghost", g_app.clickThrough };
    g_app.buttons.push_back(btnFull);
    g_app.buttons.push_back(btnGhost);
    DrawButton(g, btnGhost);
    DrawButton(g, btnFull);
}

static void PaintMiniMode(Graphics& g, int w, int h) {
    g_app.buttons.clear();
    g_app.cardHits.clear();
    float pad = Sf(10);

    SolidBrush topBr(C_CYAN);
    g.FillRectangle(&topBr, 0.0f, 0.0f, (float)w, Sf(2));

    Color dotCol = g_app.frames.activePid ? C_GREEN : (g_app.frames.etwRunning ? C_AMBER : C_RED);
    SolidBrush dotBr(dotCol);
    g.FillEllipse(&dotBr, pad, Sf(13), Sf(8), Sf(8));

    std::string proc = g_app.frames.activePid ? g_app.frames.activeProcName : "Waiting for 3D game...";
    if (g_app.clickThrough) proc += "  [GHOST: Ctrl+Alt+T]";
    DrawStr(g, proc, RectF(pad + Sf(14), Sf(7), (float)w - Sf(232), Sf(21)),
            L"Segoe UI", 12.0f, Gdiplus::FontStyleBold, C_TEXT);

    char opLbl[24]{};
    snprintf(opLbl, sizeof(opLbl), "%d%%", OPACITY_PRESETS[g_app.opacityIdx]);

    ButtonRect btnHud  { { w - S(10) - S(48),  S(6), w - S(10),          S(27) }, "hud",     "Pill",  true };
    ButtonRect btnGhost{ { w - S(10) - S(106), S(6), w - S(10) - S(54),  S(27) }, "ghost",   "Ghost", g_app.clickThrough };
    ButtonRect btnOp   { { w - S(10) - S(156), S(6), w - S(10) - S(112), S(27) }, "opacity", opLbl,   g_app.opacityIdx > 0 };
    ButtonRect btnFul  { { w - S(10) - S(206), S(6), w - S(10) - S(162), S(27) }, "full",    "Full",  false };
    g_app.buttons.push_back(btnHud);
    g_app.buttons.push_back(btnGhost);
    g_app.buttons.push_back(btnOp);
    g_app.buttons.push_back(btnFul);
    DrawButton(g, btnFul);
    DrawButton(g, btnOp);
    DrawButton(g, btnGhost);
    DrawButton(g, btnHud);

    SessionGrade grade = g_app.analyzer.ComputeGrade(g_app.frames);
    char kpi[160]{};
    if (g_app.frames.activePid && g_app.frames.avgFps > 0.5) {
        snprintf(kpi, sizeof(kpi), "FPS %.0f | 1%%L %.0f | %.1f ms | GPU %.0f%% (%d\xC2\xB0" "C) | Grade %s",
                 g_app.frames.avgFps, g_app.frames.low1Fps, g_app.frames.avgFrameMs,
                 g_app.snap.gpuUtilPct, g_app.snap.gpuTempC, grade.letter.c_str());
    } else {
        snprintf(kpi, sizeof(kpi), "FPS -- | 1%%L -- | -- ms | GPU %.0f%% (%d\xC2\xB0" "C) | CPU %.0f%%",
                 g_app.snap.gpuUtilPct, g_app.snap.gpuTempC, g_app.snap.cpuTotalPct);
    }
    DrawStr(g, kpi, RectF(pad, Sf(32), (float)w - pad * 2, Sf(20)),
            L"Consolas", 11.2f, Gdiplus::FontStyleRegular, C_CYAN);

    RectF gRc(pad, Sf(56), (float)w - pad * 2, Sf(52));
    FillRoundCard(g, gRc, Sf(6), C_CARD, C_BORDER);
    DrawFrametimeCurve(g, gRc, g_app.frames.recentFrameTimes, false);

    RectF ban(pad, Sf(114), (float)w - pad * 2, (float)h - Sf(114) - pad);
    FillRoundCard(g, ban, Sf(6), C_CARD_ALT, C_BORDER);
    const auto& evs = g_app.analyzer.GetEvents();
    if (evs.empty()) {
        DrawStr(g, "Gameplay smooth — no stutter or FPS drop detected.",
                RectF(ban.X + Sf(10), ban.Y, ban.Width - Sf(20), ban.Height),
                L"Segoe UI", 11.0f, Gdiplus::FontStyleRegular, C_GREEN);
    } else {
        const auto& e = evs.front();
        Color c = (e.severity == Severity::Critical) ? C_RED : C_AMBER;
        std::string line = "[" + e.timestamp + "] " + e.causeTag + " — " + e.summary;
        DrawStr(g, line, RectF(ban.X + Sf(10), ban.Y, ban.Width - Sf(20), ban.Height),
                L"Segoe UI", 11.0f, Gdiplus::FontStyleRegular, c);
    }
}

static void PaintFullDashboard(Graphics& g, int w, int h) {
    g_app.buttons.clear();
    g_app.cardHits.clear();
    ULONGLONG now = GetTickCount64();
    float pad = Sf(16);
    float hdrH = Sf(52);

    // ---- 1. Top Header Bar ----
    SolidBrush hdrBr(C_HEADER);
    g.FillRectangle(&hdrBr, 0.0f, 0.0f, (float)w, hdrH);
    SolidBrush topAcc(C_CYAN);
    g.FillRectangle(&topAcc, 0.0f, 0.0f, (float)w, Sf(2));
    Pen sepPen(C_BORDER, 1.0f);
    g.DrawLine(&sepPen, 0.0f, hdrH, (float)w, hdrH);

    DrawStr(g, "FramePulse", RectF(pad, Sf(8), Sf(108), hdrH - Sf(14)),
            L"Segoe UI", 17.0f, Gdiplus::FontStyleBold, C_TEXT);

    Color dotCol = g_app.frames.activePid ? (g_app.frames.targetFocused ? C_GREEN : C_AMBER)
                                          : (g_app.frames.etwRunning ? C_AMBER : C_RED);
    float pillX = pad + Sf(110);
    SolidBrush glowBr(Color(55, dotCol.GetR(), dotCol.GetG(), dotCol.GetB()));
    g.FillEllipse(&glowBr, pillX - Sf(2), hdrH * 0.5f - Sf(6), Sf(12), Sf(12));
    SolidBrush dotBr(dotCol);
    g.FillEllipse(&dotBr, pillX, hdrH * 0.5f - Sf(4), Sf(8), Sf(8));

    const FrameMetrics& df = DisplayFrames();
    bool lastSess = IsShowingLastSession();
    if (lastSess) dotCol = C_CYAN;
    std::string targetTxt;
    if (g_app.frames.activePid != 0) {
        targetTxt = (g_app.frames.lockedTarget ? "[LOCK] " : "") + g_app.frames.activeProcName;
        if (!g_app.frames.targetFocused) targetTxt += " [Unfocused]";
    } else if (lastSess) {
        targetTxt = "[LAST SESSION] " + df.activeProcName + " (Click Reset to clear)";
    } else {
        targetTxt = g_app.frames.etwRunning ? "Waiting for any 3D game..." : g_app.frames.etwStatus;
    }

    // Toolbar buttons (right-aligned, compact & crisp)
    int bx = w - S(16);
    auto addBtn = [&](const char* id, const std::string& label, int bwPx, bool active) {
        int bw = S(bwPx);
        bx -= bw;
        ButtonRect br{ { bx, S(13), bx + bw, S(39) }, id, label, active };
        g_app.buttons.push_back(br);
        DrawButton(g, br);
        bx -= S(5);
    };

    char opLabel[24]{};
    snprintf(opLabel, sizeof(opLabel), "Glass %d%%", OPACITY_PRESETS[g_app.opacityIdx]);
    bool jsonCopied = (now < g_app.jsonCopiedUntil);
    bool txtCopied  = (now < g_app.txtCopiedUntil);

    StutterSensitivity sens = g_app.etw.GetSensitivity();
    std::string sensLbl = (sens == StutterSensitivity::Competitive) ? "Sens: Comp \xE2\x96\xBE"
                        : ((sens == StutterSensitivity::SevereOnly) ? "Sens: Sev \xE2\x96\xBE" : "Sens: Std \xE2\x96\xBE");

    addBtn("settings", "", 30, g_app.alwaysOnTop || g_app.clickThrough);
    addBtn("reset",    "Reset", 46, false);
    addBtn("copyjson", jsonCopied ? "Copied!" : "JSON", 50, jsonCopied);
    addBtn("copytxt",  txtCopied ? "Copied!" : "Copy Txt", 64, txtCopied);
    addBtn("baseline", g_app.baseline.active ? "Clear Base" : "Baseline", 68, g_app.baseline.active);
    addBtn("hud",      "Mini HUD", 64, false);
    addBtn("sens",     sensLbl, 76, sens != StutterSensitivity::Standard);
    addBtn("opacity",  opLabel, 68, g_app.opacityIdx > 0);
    addBtn("lock",     g_app.frames.lockedTarget ? "Unlock" : "Lock", 48, g_app.frames.lockedTarget);

    DrawStr(g, targetTxt, RectF(pillX + Sf(14), Sf(8), (float)bx - (pillX + Sf(16)), hdrH - Sf(16)),
            L"Segoe UI", 11.5f, Gdiplus::FontStyleBold, dotCol);

    // ---- 2. KPI Strip (4 Metric Cards + 5th Session Grade Card) ----
    float y = hdrH + Sf(12);
    float kpiH = Sf(74);
    float gap = Sf(10);
    float gradeW = Sf(146);
    float cardW = ((float)w - pad * 2.0f - gap * 4.0f - gradeW) / 4.0f;

    bool hasFrames = (df.activePid != 0 && df.avgFps > 0.5);
    struct KpiDef { std::string title; std::string val; std::string sub; Color col; Color subCol; };
    char b1[32], b2[32], b3[32], b4[32], s1[64], s2[64], s3[64], s4[64];
    Color sc1 = C_MUTED, sc2 = C_MUTED, sc3 = C_MUTED, sc4 = C_MUTED;

    if (hasFrames) {
        snprintf(b1, sizeof(b1), "%.0f", df.avgFps);
        snprintf(b2, sizeof(b2), "%.0f", df.low1Fps);
        snprintf(b3, sizeof(b3), "%.0f", df.low01Fps);
        snprintf(b4, sizeof(b4), "%.1f ms", df.avgFrameMs);

        if (g_app.baseline.active && g_app.baseline.avgFps > 1.0) {
            double d1 = df.avgFps - g_app.baseline.avgFps;
            double d2 = df.low1Fps - g_app.baseline.low1Fps;
            double d3 = df.low01Fps - g_app.baseline.low01Fps;
            double d4 = df.avgFrameMs - g_app.baseline.avgFrameMs;
            snprintf(s1, sizeof(s1), "%+.0f FPS vs Base", d1); sc1 = (d1 >= 0.0) ? C_GREEN : C_RED;
            snprintf(s2, sizeof(s2), "%+.0f 1%%L vs Base", d2); sc2 = (d2 >= 0.0) ? C_GREEN : C_RED;
            snprintf(s3, sizeof(s3), "%+.0f 0.1%%L vs Base", d3); sc3 = (d3 >= 0.0) ? C_GREEN : C_RED;
            snprintf(s4, sizeof(s4), "%+.1f ms vs Base", d4); sc4 = (d4 <= 0.0) ? C_GREEN : C_RED;
        } else {
            snprintf(s1, sizeof(s1), "10s Base: %.0f FPS", df.baselineFps);
            int stab = (int)std::clamp(std::round(100.0 * df.low1Fps / df.avgFps), 0.0, 100.0);
            snprintf(s2, sizeof(s2), "Smoothness: %d%% of Avg", stab);
            snprintf(s3, sizeof(s3), "Worst hitch floor");
            snprintf(s4, sizeof(s4), "Med %.1f | Max %.1f ms", df.medianFrameMs, df.maxSpikeMs);
        }
    } else {
        snprintf(b1, sizeof(b1), "--"); snprintf(b2, sizeof(b2), "--");
        snprintf(b3, sizeof(b3), "--"); snprintf(b4, sizeof(b4), "-- ms");
        snprintf(s1, sizeof(s1), "Waiting for game");
        snprintf(s2, sizeof(s2), "Stutter stability");
        snprintf(s3, sizeof(s3), "Worst hitch floor");
        snprintf(s4, sizeof(s4), "Peak spike: --");
    }

    Color fpsCol   = !hasFrames ? C_MUTED : ((df.avgFps >= 60.0) ? C_GREEN : (df.avgFps >= 30.0 ? C_AMBER : C_RED));
    Color low1Col  = !hasFrames ? C_MUTED : ((df.low1Fps >= 45.0) ? C_CYAN : C_AMBER);
    Color low01Col = !hasFrames ? C_MUTED : ((df.low01Fps >= 30.0) ? C_CYAN : C_RED);
    Color ftCol    = !hasFrames ? C_MUTED : ((df.maxSpikeMs >= 40.0) ? C_RED : ((df.maxSpikeMs >= 25.0) ? C_AMBER : C_GREEN));

    std::vector<KpiDef> kpis = {
        { "AVG FPS",      b1, s1, fpsCol, sc1 },
        { "1% LOW FPS",   b2, s2, low1Col, sc2 },
        { "0.1% LOW FPS", b3, s3, low01Col, sc3 },
        { "FRAMETIME",    b4, s4, ftCol, sc4 }
    };

    for (int i = 0; i < 4; ++i) {
        RectF r(pad + i * (cardW + gap), y, cardW, kpiH);
        FillRoundCard(g, r, Sf(8), C_CARD, C_BORDER);
        SolidBrush abr(kpis[i].col);
        g.FillRectangle(&abr, r.X + Sf(2), r.Y + Sf(12), Sf(3), r.Height - Sf(24));

        DrawStr(g, kpis[i].title, RectF(r.X + Sf(14), r.Y + Sf(6),  r.Width - Sf(18), Sf(16)), L"Segoe UI", 10.2f, Gdiplus::FontStyleBold, C_MUTED);
        DrawStr(g, kpis[i].val,   RectF(r.X + Sf(14), r.Y + Sf(22), r.Width - Sf(18), Sf(30)), L"Segoe UI", 21.5f, Gdiplus::FontStyleBold, kpis[i].col);
        DrawStr(g, kpis[i].sub,   RectF(r.X + Sf(14), r.Y + Sf(52), r.Width - Sf(18), Sf(16)), L"Segoe UI", 10.2f, Gdiplus::FontStyleRegular, kpis[i].subCol);
    }

    // 5th Card: Session Smoothness Grade (S / A / B / C / D)
    SessionGrade grade = g_app.analyzer.ComputeGrade(df);
    Color gCol = ColorForGrade(grade.tier);
    RectF grRc(pad + 4.0f * (cardW + gap), y, gradeW, kpiH);
    FillRoundCard(g, grRc, Sf(8), C_CARD, grade.tier > 0 ? gCol : C_BORDER);
    DrawStr(g, "SESSION GRADE", RectF(grRc.X + Sf(10), grRc.Y + Sf(6), grRc.Width - Sf(20), Sf(16)),
            L"Segoe UI", 10.0f, Gdiplus::FontStyleBold, C_MUTED, Gdiplus::StringAlignmentCenter);
    DrawStr(g, grade.letter, RectF(grRc.X + Sf(10), grRc.Y + Sf(21), grRc.Width - Sf(20), Sf(31)),
            L"Segoe UI", 24.0f, Gdiplus::FontStyleBold, gCol, Gdiplus::StringAlignmentCenter);
    DrawStr(g, grade.label, RectF(grRc.X + Sf(8), grRc.Y + Sf(52), grRc.Width - Sf(16), Sf(16)),
            L"Segoe UI", 10.2f, Gdiplus::FontStyleBold, gCol, Gdiplus::StringAlignmentCenter);

    // ---- 3. Live Frametime Curve + Monitor Target + Percentiles ----
    y += kpiH + Sf(10);
    float graphH = Sf(102);
    RectF gCard(pad, y, (float)w - pad * 2.0f, graphH);
    FillRoundCard(g, gCard, Sf(8), C_CARD, C_BORDER);

    char curveLeft[128]{};
    snprintf(curveLeft, sizeof(curveLeft), "LIVE FRAMETIME CURVE (ms)  —  Monitor Target: %dHz (%.1fms)",
             g_app.monitorHz, 1000.0 / (double)std::max(30, g_app.monitorHz));
    DrawStr(g, curveLeft,
            RectF(gCard.X + Sf(12), gCard.Y + Sf(5), gCard.Width * 0.54f, Sf(16)),
            L"Segoe UI", 10.2f, Gdiplus::FontStyleBold, C_MUTED);

    char pctRight[128]{};
    if (hasFrames) {
        snprintf(pctRight, sizeof(pctRight), "P50: %.1fms  |  P95: %.1fms  |  P99: %.1fms  |  Max: %.1fms",
                 df.medianFrameMs, df.p95FrameMs,
                 df.p99FrameMs, df.maxSpikeMs);
    } else {
        snprintf(pctRight, sizeof(pctRight), "P50: --  |  P95: --  |  P99: --  |  Max: --");
    }
    DrawStr(g, pctRight,
            RectF(gCard.X + gCard.Width * 0.50f, gCard.Y + Sf(5), gCard.Width * 0.50f - Sf(12), Sf(16)),
            L"Consolas", 10.2f, Gdiplus::FontStyleBold, hasFrames ? C_CYAN : C_MUTED, Gdiplus::StringAlignmentFar);

    RectF plot(gCard.X + Sf(12), gCard.Y + Sf(24), gCard.Width - Sf(24), gCard.Height - Sf(32));
    FillRoundCard(g, plot, Sf(6), C_ITEM, Color(255, 34, 42, 58));

    if (df.recentFrameTimes.size() >= 2) {
        DrawFrametimeCurve(g, plot, df.recentFrameTimes, true);
    } else {
        DrawStr(g, "Launch or Alt-Tab into any DirectX / Vulkan / OpenGL game to start live frame capture...",
                plot, L"Segoe UI", 11.2f, Gdiplus::FontStyleRegular, C_MUTED, Gdiplus::StringAlignmentCenter);
    }

    // ---- 4. Live CPU vs. GPU Bottleneck Balance Bar ----
    y += graphH + Sf(10);
    float balH = Sf(42);
    RectF balRc(pad, y, (float)w - pad * 2.0f, balH);
    FillRoundCard(g, balRc, Sf(8), C_CARD, C_BORDER);

    const auto& s = g_app.snap;
    double cpuPressure = std::max(s.cpuMaxCorePct, s.cpuTotalPct);
    double gpuPressure = s.gpuAvailable ? s.gpuUtilPct : 0.0;
    double balance = 0.5;
    std::string balText = "Waiting for game load to measure CPU vs. GPU balance...";
    Color balCol = C_MUTED;

    if (gpuPressure > 15.0 || cpuPressure > 25.0) {
        double diff = (gpuPressure - cpuPressure) / 100.0;
        balance = std::clamp(0.5 + diff * 0.55, 0.06, 0.94);

        if (gpuPressure >= 94.0 && cpuPressure < 88.0) {
            balText = "GPU-Limited — Graphics card is at max. Lower Shadows/Fog or turn on DLSS/FSR for higher FPS.";
            balCol = C_AMBER;
        } else if (cpuPressure >= 88.0 && gpuPressure < 86.0) {
            balText = "CPU-Limited — Processor is holding back FPS. Lower View Distance/Physics, or raise Textures freely.";
            balCol = C_PURPLE;
        } else {
            balText = "Well Balanced — Your CPU and GPU are working together smoothly.";
            balCol = C_GREEN;
        }
    }

    DrawStr(g, "CPU", RectF(balRc.X + Sf(12), balRc.Y + Sf(4), Sf(34), Sf(16)), L"Segoe UI", 10.2f, Gdiplus::FontStyleBold, C_PURPLE);
    DrawStr(g, "GPU", RectF(balRc.X + Sf(214), balRc.Y + Sf(4), Sf(34), Sf(16)), L"Segoe UI", 10.2f, Gdiplus::FontStyleBold, C_CYAN, Gdiplus::StringAlignmentFar);

    RectF track(balRc.X + Sf(46), balRc.Y + Sf(9), Sf(164), Sf(7));
    LinearGradientBrush trackBr(PointF(track.X, track.Y), PointF(track.X + track.Width, track.Y),
                                Color(180, 168, 85, 247), Color(180, 56, 189, 248));
    GraphicsPath tp;
    AddRoundPath(tp, track, track.Height * 0.5f);
    g.FillPath(&trackBr, &tp);

    float midX = track.X + track.Width * 0.5f;
    Pen midPen(Color(140, 255, 255, 255), 1.0f);
    g.DrawLine(&midPen, midX, track.Y - Sf(2), midX, track.Y + track.Height + Sf(2));

    float needleX = track.X + (float)(track.Width * balance);
    SolidBrush nGlow(Color(80, balCol.GetR(), balCol.GetG(), balCol.GetB()));
    g.FillEllipse(&nGlow, needleX - Sf(7), track.Y - Sf(3.5f), Sf(14), Sf(14));
    SolidBrush nDot(C_TEXT);
    g.FillEllipse(&nDot, needleX - Sf(4), track.Y - Sf(0.5f), Sf(8), Sf(8));

    DrawStr(g, balText, RectF(balRc.X + Sf(258), balRc.Y + Sf(3), balRc.Width - Sf(270), balRc.Height - Sf(6)),
            L"Segoe UI", 11.0f, Gdiplus::FontStyleRegular, balCol);
    DrawStr(g, "CPU vs GPU Balance", RectF(balRc.X + Sf(46), balRc.Y + Sf(22), Sf(164), Sf(15)),
            L"Segoe UI", 9.5f, Gdiplus::FontStyleRegular, C_MUTED, Gdiplus::StringAlignmentCenter);

    // ---- 5. Hardware Telemetry Cards (2 Columns) ----
    y += balH + Sf(10);
    float hwH = Sf(110);
    float halfW = ((float)w - pad * 2.0f - gap) * 0.5f;

    // Left: GPU & VRAM
    RectF gpuRc(pad, y, halfW, hwH);
    FillRoundCard(g, gpuRc, Sf(8), C_CARD, C_BORDER);

    std::string gpuTitle = "GPU: " + s.gpuName;
    if (s.gpuThermalThrottle) gpuTitle += "  [HOT]";
    else if (s.gpuPowerThrottle) gpuTitle += "  [PWR CAP]";
    DrawStr(g, gpuTitle, RectF(gpuRc.X + Sf(12), gpuRc.Y + Sf(7), gpuRc.Width - Sf(88), Sf(18)),
            L"Segoe UI", 12.0f, Gdiplus::FontStyleBold, s.gpuThermalThrottle ? C_RED : C_TEXT);

    if (s.gpuIsNvml && s.gpuTempC > 0) {
        char tempBadge[32]{};
        snprintf(tempBadge, sizeof(tempBadge), "%d\xC2\xB0" "C", s.gpuTempC);
        Color tCol = ColorForTemp(s.gpuTempC);
        RectF tRc(gpuRc.X + gpuRc.Width - Sf(66), gpuRc.Y + Sf(6), Sf(54), Sf(20));
        FillRoundCard(g, tRc, Sf(5), Color(255, 24, 32, 46), tCol);
        DrawStr(g, tempBadge, tRc, L"Consolas", 11.2f, Gdiplus::FontStyleBold, tCol, Gdiplus::StringAlignmentCenter);
    }

    char gpuLine[160]{};
    if (s.gpuIsNvml) {
        if (s.gpuFanPct >= 0) {
            snprintf(gpuLine, sizeof(gpuLine), "Load %.0f%%  |  %u MHz  |  %.0fW/%.0fW  |  Fan %d%%",
                     s.gpuUtilPct, s.gpuClockMhz, s.gpuPowerW, s.gpuPowerLimitW, s.gpuFanPct);
        } else {
            snprintf(gpuLine, sizeof(gpuLine), "Load %.0f%%  |  %u MHz  |  %.0fW / %.0fW",
                     s.gpuUtilPct, s.gpuClockMhz, s.gpuPowerW, s.gpuPowerLimitW);
        }
    } else {
        snprintf(gpuLine, sizeof(gpuLine), "3D Load %.0f%%   (Windows PDH fallback)", s.gpuUtilPct);
    }
    DrawStr(g, gpuLine, RectF(gpuRc.X + Sf(12), gpuRc.Y + Sf(28), gpuRc.Width - Sf(24), Sf(17)),
            L"Consolas", 11.0f, Gdiplus::FontStyleRegular, C_CYAN);
    DrawProgressBar(g, RectF(gpuRc.X + Sf(12), gpuRc.Y + Sf(48), gpuRc.Width - Sf(24), Sf(8)),
                    s.gpuUtilPct, ColorForPct(s.gpuUtilPct, 85.0, 96.0));

    char vramLine[128]{};
    if (s.vramTotalMB > 0.0) {
        snprintf(vramLine, sizeof(vramLine), "VRAM %.1f / %.1f GB (%.0f%%)   |   Mem Ctrl %.0f%%",
                 s.vramUsedMB / 1024.0, s.vramTotalMB / 1024.0, s.vramPct, s.gpuMemCtrlPct);
    } else {
        snprintf(vramLine, sizeof(vramLine), "VRAM Used: %.0f MB", s.vramUsedMB);
    }
    DrawStr(g, vramLine, RectF(gpuRc.X + Sf(12), gpuRc.Y + Sf(65), gpuRc.Width - Sf(24), Sf(17)),
            L"Consolas", 11.0f, Gdiplus::FontStyleRegular, C_TEXT);
    DrawProgressBar(g, RectF(gpuRc.X + Sf(12), gpuRc.Y + Sf(85), gpuRc.Width - Sf(24), Sf(8)),
                    s.vramPct, ColorForPct(s.vramPct, 82.0, 92.0));

    // Right: CPU, Driver Lag, RAM & Top BG App
    RectF cpuRc(pad + halfW + gap, y, halfW, hwH);
    FillRoundCard(g, cpuRc, Sf(8), C_CARD, C_BORDER);

    char cpuTitle[128]{};
    snprintf(cpuTitle, sizeof(cpuTitle), "CPU (%dT): %.0f%%  |  Max Core %.0f%%  |  %lu MHz%s",
             s.cpuCoreCount, s.cpuTotalPct, s.cpuMaxCorePct, s.cpuCurrentMhz,
             s.cpuThrottling ? " [SLOWED]" : "");
    DrawStr(g, cpuTitle, RectF(cpuRc.X + Sf(12), cpuRc.Y + Sf(7), cpuRc.Width - Sf(24), Sf(18)),
            L"Segoe UI", 12.0f, Gdiplus::FontStyleBold, s.cpuThrottling ? C_RED : C_TEXT);

    char cpuSub[128]{};
    snprintf(cpuSub, sizeof(cpuSub), "Driver Lag %.1f%%  |  RAM %.1f/%.1f GB (%.0f%%)  |  Disk %.0f%%",
             s.cpuDpcIrqPct, s.ramUsedGB, s.ramTotalGB, s.ramPct, s.diskBusyPct);
    DrawStr(g, cpuSub, RectF(cpuRc.X + Sf(12), cpuRc.Y + Sf(28), cpuRc.Width - Sf(24), Sf(17)),
            L"Consolas", 11.0f, Gdiplus::FontStyleRegular, C_CYAN);
    DrawProgressBar(g, RectF(cpuRc.X + Sf(12), cpuRc.Y + Sf(48), cpuRc.Width - Sf(24), Sf(8)),
                    s.cpuMaxCorePct, ColorForPct(s.cpuMaxCorePct, 80.0, 92.0));

    char bgLine[160]{};
    if (!s.topBgProcName.empty()) {
        snprintf(bgLine, sizeof(bgLine), "Top BG App: %s (%.1f%% CPU)  |  Game Read %.1f MB/s",
                 s.topBgProcName.c_str(), s.topBgProcCpuPct, s.gameDiskReadMBs);
    } else {
        snprintf(bgLine, sizeof(bgLine), "Top BG App: None  |  Game Read %.1f MB/s", s.gameDiskReadMBs);
    }
    DrawStr(g, bgLine, RectF(cpuRc.X + Sf(12), cpuRc.Y + Sf(65), cpuRc.Width - Sf(24), Sf(17)),
            L"Consolas", 11.0f, Gdiplus::FontStyleRegular, (s.topBgProcCpuPct >= 10.0) ? C_AMBER : C_TEXT);
    DrawProgressBar(g, RectF(cpuRc.X + Sf(12), cpuRc.Y + Sf(85), cpuRc.Width - Sf(24), Sf(8)),
                    s.ramPct, ColorForPct(s.ramPct, 80.0, 92.0));

    // ---- 6. Summary, Pre-Game PC Health Check & Periodic Pattern Banner ----
    y += hwH + Sf(10);
    float sumH = Sf(32);
    RectF sumRc(pad, y, (float)w - pad * 2.0f, sumH);
    FillRoundCard(g, sumRc, Sf(6), C_CARD_ALT, C_BORDER);

    std::string bannerLeft;
    Color sumCol = C_GREEN;
    if (!g_app.frames.periodicPattern.empty()) {
        bannerLeft = g_app.frames.periodicPattern;
        sumCol = C_RED;
    } else if (g_app.analyzer.GetTotalEvents() > 0) {
        bannerLeft = g_app.analyzer.GetTopCausesSummary();
        sumCol = C_AMBER;
    } else if (g_app.frames.activePid == 0) {
        bannerLeft = g_app.healthCheckMsg;
        sumCol = (bannerLeft.rfind("Pre-Game Warning", 0) == 0) ? C_AMBER : C_GREEN;
    } else {
        bannerLeft = g_app.analyzer.GetTopCausesSummary();
        sumCol = C_GREEN;
    }

    DrawStr(g, bannerLeft, RectF(sumRc.X + Sf(12), sumRc.Y, sumRc.Width - Sf(250), sumRc.Height),
            L"Segoe UI", 11.3f, Gdiplus::FontStyleBold, sumCol);

    char sensorTxt[96]{};
    snprintf(sensorTxt, sizeof(sensorTxt), "ETW %d/6  |  Ctrl+Alt+M HUD  |  Ctrl+Alt+T Ghost",
             g_app.frames.health.EnabledCount());
    DrawStr(g, sensorTxt, RectF(sumRc.X + sumRc.Width - Sf(245), sumRc.Y, Sf(235), sumRc.Height),
            L"Segoe UI", 10.0f, Gdiplus::FontStyleRegular, C_MUTED, Gdiplus::StringAlignmentFar);

    // ---- 7. Live Stutter & FPS Drop Log (Click to Copy + One-Click Quick Fix) ----
    y += sumH + Sf(10);
    RectF feedRc(pad, y, (float)w - pad * 2.0f, (float)h - y - pad);
    FillRoundCard(g, feedRc, Sf(8), C_CARD, C_BORDER);

    const auto& evs = g_app.analyzer.GetEvents();
    char feedHdr[180]{};
    snprintf(feedHdr, sizeof(feedHdr),
             "LIVE STUTTER & FPS DROP LOG (%zu events — click card to copy)  |  Filtered: %llu unfocused, %llu loading/pause",
             evs.size(),
             (unsigned long long)g_app.frames.unfocusedExcluded,
             (unsigned long long)(g_app.frames.pauseExcluded + g_app.frames.loadingExcluded + g_app.loadingSuppressedExtra));
    DrawStr(g, feedHdr, RectF(feedRc.X + Sf(12), feedRc.Y + Sf(6), feedRc.Width - Sf(24), Sf(16)),
            L"Segoe UI", 10.0f, Gdiplus::FontStyleBold, C_MUTED);

    float rowY = feedRc.Y + Sf(27);
    float rowH = Sf(47);

    if (evs.empty()) {
        DrawStr(g, "Monitoring active. Any stutter, choppy frame pacing, or FPS drop will appear here with a plain-English explanation, one-click Windows Quick Fix button, and click-to-copy.",
                RectF(feedRc.X + Sf(14), rowY + Sf(8), feedRc.Width - Sf(28), feedRc.Height - Sf(42)),
                L"Segoe UI", 11.2f, Gdiplus::FontStyleRegular, C_MUTED, Gdiplus::StringAlignmentNear, true);
    } else {
        int maxScroll = std::max(0, (int)evs.size() - 1);
        g_app.scrollOffset = std::clamp(g_app.scrollOffset, 0, maxScroll);

        for (size_t i = (size_t)g_app.scrollOffset; i < evs.size(); ++i) {
            if (rowY + rowH > feedRc.Y + feedRc.Height - Sf(6)) break;
            const auto& e = evs[i];

            RectF itemRc(feedRc.X + Sf(10), rowY, feedRc.Width - Sf(20), rowH - Sf(4));
            EventCardHit hit{};
            hit.rc = { (LONG)itemRc.X, (LONG)itemRc.Y, (LONG)(itemRc.X + itemRc.Width), (LONG)(itemRc.Y + itemRc.Height) };
            hit.eventIndex = i;

            bool isHov = (g_app.hoveredCardIdx == (int)i);
            bool isCopied = (g_app.copiedCardIdx == (int)i && now < g_app.cardCopiedUntil);

            FillRoundCard(g, itemRc, Sf(6), isHov ? C_ITEM_HOV : C_ITEM,
                          isCopied ? C_GREEN : (isHov ? C_CYAN : Color(255, 34, 42, 58)));

            bool crit = (e.severity == Severity::Critical);
            Color badgeCol = crit ? C_RED : C_AMBER;
            SolidBrush sevBr(badgeCol);
            g.FillRectangle(&sevBr, itemRc.X + Sf(2), itemRc.Y + Sf(6), Sf(3), itemRc.Height - Sf(12));

            DrawStr(g, e.timestamp, RectF(itemRc.X + Sf(10), itemRc.Y + Sf(4), Sf(60), Sf(18)),
                    L"Consolas", 10.8f, Gdiplus::FontStyleRegular, C_MUTED);

            RectF badgeRc(itemRc.X + Sf(72), itemRc.Y + Sf(3), Sf(162), Sf(18));
            FillRoundCard(g, badgeRc, Sf(4), crit ? Color(255, 52, 22, 27) : Color(255, 48, 37, 18), badgeCol);
            DrawStr(g, e.causeTag, badgeRc, L"Segoe UI", 9.6f, Gdiplus::FontStyleBold, badgeCol, Gdiplus::StringAlignmentCenter);

            float rightEdge = itemRc.X + itemRc.Width - Sf(8);
            if (isCopied || isHov) {
                float cw = Sf(56);
                rightEdge -= cw;
                RectF cpRc(rightEdge, itemRc.Y + Sf(4), cw, Sf(18));
                FillRoundCard(g, cpRc, Sf(4), isCopied ? Color(255, 20, 62, 38) : C_BTN, isCopied ? C_GREEN : C_CYAN);
                DrawStr(g, isCopied ? "Copied!" : "Copy", cpRc, L"Segoe UI", 9.6f, Gdiplus::FontStyleBold,
                        isCopied ? C_GREEN : C_TEXT, Gdiplus::StringAlignmentCenter);
                rightEdge -= Sf(6);
            }

            if (e.quickFix != QuickFixAction::None && !e.quickFixLabel.empty()) {
                float qw = Sf(68);
                rightEdge -= qw;
                RectF qfRc(rightEdge, itemRc.Y + Sf(4), qw, Sf(18));
                bool qfHov = (g_app.hoveredQuickFixIdx == (int)i);
                FillRoundCard(g, qfRc, Sf(4), qfHov ? C_BTN_ACT : Color(255, 24, 48, 72), C_CYAN);
                DrawStr(g, e.quickFixLabel, qfRc, L"Segoe UI", 9.6f, Gdiplus::FontStyleBold, C_CYAN, Gdiplus::StringAlignmentCenter);

                hit.hasQuickFix = true;
                hit.quickFix = e.quickFix;
                hit.quickFixRc = { (LONG)qfRc.X, (LONG)qfRc.Y, (LONG)(qfRc.X + qfRc.Width), (LONG)(qfRc.Y + qfRc.Height) };
                rightEdge -= Sf(6);
            }

            g_app.cardHits.push_back(hit);

            DrawStr(g, e.summary, RectF(itemRc.X + Sf(242), itemRc.Y + Sf(3), rightEdge - (itemRc.X + Sf(242)), Sf(18)),
                    L"Segoe UI", 11.0f, Gdiplus::FontStyleRegular, C_TEXT);
            DrawStr(g, "Tip: " + e.fixHint, RectF(itemRc.X + Sf(72), itemRc.Y + Sf(22), itemRc.Width - Sf(82), Sf(18)),
                    L"Segoe UI", 10.3f, Gdiplus::FontStyleRegular, C_CYAN);

            rowY += rowH;
        }
    }
}

static void SetHudMode(HWND hwnd, HudMode mode) {
    g_app.sensMenuOpen = false;
    g_app.hoveredSensItem = -1;
    HudMode prevMode = g_app.hudMode;
    g_app.hudMode = mode;
    if (mode == HudMode::Mini || mode == HudMode::MicroPill) {
        if (prevMode == HudMode::Full && !g_app.savedFullStateValid) {
            g_app.savedFullAlwaysOnTop = g_app.alwaysOnTop;
            g_app.savedFullStateValid = true;
        }
        g_app.alwaysOnTop = true;
        if (g_app.opacityIdx == 0) {
            g_app.opacityIdx = 1;
            g_app.autoGlassApplied = true;
        }
        ApplyWindowStyle(hwnd);
        if (mode == HudMode::Mini) {
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, S(540), S(178), SWP_NOMOVE | SWP_SHOWWINDOW);
        } else {
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, S(500), S(42), SWP_NOMOVE | SWP_SHOWWINDOW);
        }
    } else {
        g_app.clickThrough = false;
        if (g_app.autoGlassApplied) {
            g_app.opacityIdx = 0;
            g_app.autoGlassApplied = false;
        }
        if (g_app.savedFullStateValid) {
            g_app.alwaysOnTop = g_app.savedFullAlwaysOnTop;
            g_app.savedFullStateValid = false;
        }
        ApplyWindowStyle(hwnd);
        SetWindowPos(hwnd, g_app.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST,
                     0, 0, S(1080), S(730), SWP_NOMOVE | SWP_SHOWWINDOW);
    }
    InvalidateRect(hwnd, NULL, FALSE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_app.dpi = QueryWindowDpi(hwnd);
        g_app.monitorHz = QueryMonitorRefreshHz(hwnd);
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        DWORD cornerPref = 2;
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));

        SetWindowPos(hwnd, NULL, 0, 0, S(1080), S(730), SWP_NOMOVE | SWP_NOZORDER);

        g_app.toast.Create((HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
        g_app.telemetry.Init();
        g_app.etw.Start();

        LoadSettings(hwnd);
        ApplyGlobalHotkeys(hwnd);
        ApplyWindowStyle(hwnd);
        InitTrayIcon(hwnd);

        SetTimer(hwnd, TIMER_UPDATE, UPDATE_INTERVAL_MS, NULL);
        return 0;
    }
    case WM_DISPLAYCHANGE: {
        g_app.monitorHz = QueryMonitorRefreshHz(hwnd);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    case WM_DPICHANGED: {
        g_app.dpi = HIWORD(wp);
        g_app.monitorHz = QueryMonitorRefreshHz(hwnd);
        RECT* suggested = (RECT*)lp;
        if (suggested) {
            SetWindowPos(hwnd, NULL, suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lp;
        if (g_app.hudMode == HudMode::MicroPill) {
            mmi->ptMinTrackSize.x = S(380);
            mmi->ptMinTrackSize.y = S(38);
        } else if (g_app.hudMode == HudMode::Mini) {
            mmi->ptMinTrackSize.x = S(420);
            mmi->ptMinTrackSize.y = S(155);
        } else {
            mmi->ptMinTrackSize.x = S(960);
            mmi->ptMinTrackSize.y = S(580);
        }
        return 0;
    }
    case WM_NCHITTEST: {
        if (g_app.hudMode == HudMode::MicroPill) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            ScreenToClient(hwnd, &pt);
            for (const auto& b : g_app.buttons) {
                if (PtInRect(&b.rc, pt)) return HTCLIENT;
            }
            return HTCAPTION;
        }
        break;
    }
    case WM_SYSCOMMAND: {
        if ((wp & 0xFFF0) == SC_MINIMIZE && g_app.hudMode == HudMode::Full) {
            if (g_app.minimizeAction == MinimizeAction::MiniHud) {
                SetHudMode(hwnd, HudMode::Mini);
                return 0;
            } else if (g_app.minimizeAction == MinimizeAction::MicroPill) {
                SetHudMode(hwnd, HudMode::MicroPill);
                return 0;
            } else if (g_app.minimizeAction == MinimizeAction::SystemTray) {
                SaveSettings(hwnd);
                HideToTray(hwnd);
                return 0;
            }
        }
        break;
    }
    case WM_RESTORE_INSTANCE: {
        RestoreFromTray(hwnd);
        return 0;
    }
    case WM_TRAYICON: {
        if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
            if (g_app.hiddenToTray || IsIconic(hwnd)) RestoreFromTray(hwnd);
            else SetForegroundWindow(hwnd);
        } else if (lp == WM_RBUTTONUP) {
            HMENU hMenu = CreatePopupMenu();
            AppendMenuW(hMenu, MF_STRING, IDM_TRAY_RESTORE,  L"Restore Dashboard");
            AppendMenuW(hMenu, MF_STRING, IDM_TRAY_MINI,     L"Switch to Mini HUD");
            AppendMenuW(hMenu, MF_STRING, IDM_TRAY_PILL,     L"Switch to Micro Pill");
            AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(hMenu, MF_STRING | (g_app.clickThrough ? MF_CHECKED : 0), IDM_TRAY_GHOST,
                        g_app.clickThrough ? L"Disable Ghost Mode (Click-Through)" : L"Enable Ghost Mode (Click-Through)");
            AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(hMenu, MF_STRING, IDM_TRAY_SETTINGS, L"Settings...");
            AppendMenuW(hMenu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(hMenu, MF_STRING, IDM_TRAY_EXIT,     L"Exit FramePulse");
            POINT pt{};
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            TrackPopupMenu(hMenu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
            DestroyMenu(hMenu);
        }
        return 0;
    }
    case WM_COMMAND: {
        UINT cmd = LOWORD(wp);
        if (cmd == IDM_TRAY_RESTORE) {
            RestoreFromTray(hwnd);
            if (g_app.hudMode != HudMode::Full) SetHudMode(hwnd, HudMode::Full);
        } else if (cmd == IDM_TRAY_MINI) {
            RestoreFromTray(hwnd);
            SetHudMode(hwnd, HudMode::Mini);
        } else if (cmd == IDM_TRAY_PILL) {
            RestoreFromTray(hwnd);
            SetHudMode(hwnd, HudMode::MicroPill);
        } else if (cmd == IDM_TRAY_GHOST) {
            g_app.clickThrough = !g_app.clickThrough;
            if (g_app.clickThrough && g_app.hiddenToTray) RestoreFromTray(hwnd);
            ApplyWindowStyle(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (cmd == IDM_TRAY_SETTINGS) {
            RestoreFromTray(hwnd);
            OpenSettingsDialog(hwnd);
        } else if (cmd == IDM_TRAY_EXIT) {
            DestroyWindow(hwnd);
        }
        return 0;
    }
    case WM_HOTKEY: {
        if (wp == HOTKEY_HUDCYCLE) {
            if (g_app.hiddenToTray) RestoreFromTray(hwnd);
            int next = ((int)g_app.hudMode + 1) % 3;
            SetHudMode(hwnd, (HudMode)next);
        } else if (wp == HOTKEY_CLICKTHRU) {
            g_app.clickThrough = !g_app.clickThrough;
            ApplyWindowStyle(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (wp == HOTKEY_BASELINE) {
            if (g_app.baseline.active) {
                g_app.baseline.active = false;
                ShowStatusBanner("Baseline cleared (hotkey).", C_CYAN, 1800);
            } else if (g_app.frames.activePid != 0 && g_app.frames.avgFps > 1.0) {
                g_app.baseline.active = true;
                g_app.baseline.avgFps = g_app.frames.avgFps;
                g_app.baseline.low1Fps = g_app.frames.low1Fps;
                g_app.baseline.low01Fps = g_app.frames.low01Fps;
                g_app.baseline.avgFrameMs = g_app.frames.avgFrameMs;
                g_app.baseline.stutterCount = g_app.analyzer.GetTotalEvents();
                char hkMsg[128]{};
                snprintf(hkMsg, sizeof(hkMsg), "Baseline locked at %.0f FPS (1%% Low %.0f).",
                         g_app.baseline.avgFps, g_app.baseline.low1Fps);
                ShowStatusBanner(hkMsg, C_GREEN, 2400);
            } else {
                ShowStatusBanner("No active game — launch a game first to capture a Baseline.", C_AMBER, 2600);
            }
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (wp == HOTKEY_RESET) {
            g_app.etw.ResetStats();
            g_app.analyzer.Reset();
            g_app.baseline.active = false;
            g_app.scrollOffset = 0;
            g_app.loadingSuppressedExtra = 0;
            g_app.hasLastSession = false;
            ShowStatusBanner("Session stats & log reset.", C_CYAN, 1800);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_TIMER: {
        if (wp == TIMER_UPDATE) {
            ULONGLONG now = GetTickCount64();
            FrameSpikeSignal sig;
            g_app.frames = g_app.etw.GetMetricsAndDetectSpikes(sig);
            if (g_app.frames.activePid != 0) {
                if (g_app.autoResetOnSwitch && g_app.lastActiveGamePid != 0 &&
                    g_app.frames.activePid != g_app.lastActiveGamePid) {
                    g_app.analyzer.Reset();
                    g_app.baseline.active = false;
                    g_app.scrollOffset = 0;
                    g_app.loadingSuppressedExtra = 0;
                }
                g_app.lastActiveGamePid = g_app.frames.activePid;
            }
            g_app.snap = g_app.telemetry.Sample(g_app.frames.activePid);
            if (g_app.frames.activePid != 0 && g_app.frames.totalFrames >= 30 && g_app.frames.avgFps > 0.5) {
                g_app.lastSessionFrames = g_app.frames;
                g_app.hasLastSession = true;
            }
            if (g_app.lastTrayTipTick == 0 || now - g_app.lastTrayTipTick >= 2000) {
                UpdateTrayTooltip();
                g_app.lastTrayTipTick = now;
            }

            if (g_app.frames.activePid == 0 && (g_app.lastHealthCheckTick == 0 || now - g_app.lastHealthCheckTick >= 5000)) {
                g_app.healthCheckMsg = g_app.telemetry.RunPreGameHealthCheck(g_app.snap);
                g_app.lastHealthCheckTick = now;
            }

            bool suppressThis = false;
            if (g_app.etw.GetSuppressLoading() && (sig.isStutter || sig.isFpsDrop)) {
                bool heavyMapLoad = (g_app.snap.gameDiskReadMBs >= 45.0 || g_app.snap.gamePageFaultsPerSec >= 6000.0);
                bool blackLoadScreen = (sig.spikeMs >= 280.0 && g_app.snap.gpuAvailable && g_app.snap.gpuUtilPct < 20.0);
                if (heavyMapLoad || blackLoadScreen) {
                    suppressThis = true;
                    g_app.loadingSuppressedExtra++;
                }
            }
            if (!g_app.snap.topBgProcName.empty() && g_app.snap.topBgProcCpuPct >= 5.0) {
                RememberBgApp(g_app.snap.topBgProcName);
            }
            DiagnosticEvent newEv;
            if (!suppressThis && g_app.analyzer.Evaluate(sig, g_app.snap, newEv)) {
                if (newEv.causeTag == "BACKGROUND APP" && !newEv.bgProcName.empty()) {
                    RememberBgApp(newEv.bgProcName);
                }
                g_app.lastAlertFlashUntil = now + 3500;
                g_app.toast.ShowEvent(newEv, g_app.dpi);
            }
            if (!g_app.hiddenToTray) InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!g_app.trackingMouse) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_app.trackingMouse = true;
        }
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (g_app.sensMenuOpen && g_app.hudMode == HudMode::Full) {
            int nextSens = -1;
            for (int i = 0; i < 3; ++i) {
                if (PtInRect(&g_app.sensMenuItemRc[i], pt)) { nextSens = i; break; }
            }
            if (nextSens != g_app.hoveredSensItem) {
                g_app.hoveredSensItem = nextSens;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        std::string nextHov;
        for (const auto& b : g_app.buttons) {
            if (PtInRect(&b.rc, pt)) { nextHov = b.id; break; }
        }
        int nextCard = -1, nextQf = -1;
        if (nextHov.empty()) {
            for (const auto& c : g_app.cardHits) {
                if (PtInRect(&c.rc, pt)) {
                    nextCard = (int)c.eventIndex;
                    if (c.hasQuickFix && PtInRect(&c.quickFixRc, pt)) nextQf = (int)c.eventIndex;
                    break;
                }
            }
        }
        if (nextHov != g_app.hoveredBtn || nextCard != g_app.hoveredCardIdx || nextQf != g_app.hoveredQuickFixIdx) {
            g_app.hoveredBtn = nextHov;
            g_app.hoveredCardIdx = nextCard;
            g_app.hoveredQuickFixIdx = nextQf;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE: {
        g_app.trackingMouse = false;
        if (!g_app.hoveredBtn.empty() || g_app.hoveredCardIdx != -1 || g_app.hoveredQuickFixIdx != -1) {
            g_app.hoveredBtn.clear();
            g_app.hoveredCardIdx = -1;
            g_app.hoveredQuickFixIdx = -1;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_SETCURSOR: {
        if (LOWORD(lp) == HTCLIENT && (g_app.hoveredSensItem != -1 || !g_app.hoveredBtn.empty() || g_app.hoveredCardIdx != -1)) {
            SetCursor(LoadCursor(NULL, IDC_HAND));
            return TRUE;
        }
        break;
    }
    case WM_LBUTTONUP: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        if (g_app.sensMenuOpen && g_app.hudMode == HudMode::Full) {
            for (int i = 0; i < 3; ++i) {
                if (PtInRect(&g_app.sensMenuItemRc[i], pt)) {
                    g_app.etw.SetSensitivity((StutterSensitivity)i);
                    g_app.sensMenuOpen = false;
                    g_app.hoveredSensItem = -1;
                    SaveSettings(hwnd);
                    InvalidateRect(hwnd, NULL, FALSE);
                    return 0;
                }
            }
            g_app.sensMenuOpen = false;
            g_app.hoveredSensItem = -1;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        for (const auto& b : g_app.buttons) {
            if (PtInRect(&b.rc, pt)) {
                std::string id = b.id;
                RECT btnRc = b.rc;
                if (id == "lock") {
                    if (!g_app.frames.lockedTarget && g_app.frames.activePid == 0) {
                        ShowStatusBanner("No active game to lock — launch a game first.", C_AMBER, 2600);
                    } else {
                        g_app.etw.ToggleLockTarget();
                        ShowStatusBanner(g_app.frames.lockedTarget ? "Target unlocked (auto-detecting games)." : "Locked onto current game process.", C_CYAN, 2000);
                    }
                } else if (id == "settings") {
                    OpenSettingsDialog(hwnd);
                    return 0;
                } else if (id == "opacity") {
                    g_app.opacityIdx = (g_app.opacityIdx + 1) % 4;
                    g_app.autoGlassApplied = false;
                    ApplyWindowStyle(hwnd);
                    SaveSettings(hwnd);

                } else if (id == "sens") {
                    ToggleSensMenu(hwnd, btnRc);
                    return 0;
                } else if (id == "hud") {
                    int next = ((int)g_app.hudMode + 1) % 3;
                    SetHudMode(hwnd, (HudMode)next);
                } else if (id == "full") {
                    SetHudMode(hwnd, HudMode::Full);
                } else if (id == "ghost") {
                    g_app.clickThrough = !g_app.clickThrough;
                    ApplyWindowStyle(hwnd);
                } else if (id == "baseline") {
                    if (g_app.baseline.active) {
                        g_app.baseline.active = false;
                        ShowStatusBanner("Baseline cleared.", C_CYAN, 1800);
                    } else if (g_app.frames.activePid != 0 && g_app.frames.avgFps > 1.0) {
                        g_app.baseline.active = true;
                        g_app.baseline.avgFps = g_app.frames.avgFps;
                        g_app.baseline.low1Fps = g_app.frames.low1Fps;
                        g_app.baseline.low01Fps = g_app.frames.low01Fps;
                        g_app.baseline.avgFrameMs = g_app.frames.avgFrameMs;
                        g_app.baseline.stutterCount = g_app.analyzer.GetTotalEvents();
                        char baseMsg[128]{};
                        snprintf(baseMsg, sizeof(baseMsg), "Baseline locked at %.0f FPS (1%% Low %.0f) — live deltas active.",
                                 g_app.baseline.avgFps, g_app.baseline.low1Fps);
                        ShowStatusBanner(baseMsg, C_GREEN, 2600);
                    } else {
                        ShowStatusBanner("No active game — launch a game first to capture a Baseline FPS snapshot.", C_AMBER, 3000);
                    }
                } else if (id == "copyjson") {
                    if (CopyUtf8ToClipboard(hwnd, BuildSessionJson())) {
                        g_app.jsonCopiedUntil = GetTickCount64() + 1600;
                    }
                } else if (id == "copytxt") {
                    if (CopyUtf8ToClipboard(hwnd, BuildPlainTextSummary())) {
                        g_app.txtCopiedUntil = GetTickCount64() + 1600;
                    }
                } else if (id == "reset") {
                    g_app.etw.ResetStats();
                    g_app.analyzer.Reset();
                    g_app.baseline.active = false;
                    g_app.scrollOffset = 0;
                    g_app.loadingSuppressedExtra = 0;
                    g_app.hasLastSession = false;
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
        }
        // Check Quick Fix button OR click-to-copy on event cards
        for (const auto& c : g_app.cardHits) {
            if (PtInRect(&c.rc, pt)) {
                if (c.hasQuickFix && PtInRect(&c.quickFixRc, pt)) {
                    LaunchQuickFix(c.quickFix);
                    return 0;
                }
                const auto& evs = g_app.analyzer.GetEvents();
                if (c.eventIndex < evs.size()) {
                    if (CopyUtf8ToClipboard(hwnd, BuildEventCardText(evs[c.eventIndex]))) {
                        g_app.copiedCardIdx = (int)c.eventIndex;
                        g_app.cardCopiedUntil = GetTickCount64() + 1600;
                        InvalidateRect(hwnd, NULL, FALSE);
                    }
                }
                return 0;
            }
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        int maxSc = std::max(0, (int)g_app.analyzer.GetEvents().size() - 1);
        if (delta < 0) g_app.scrollOffset = std::min(maxSc, g_app.scrollOffset + 1);
        else if (delta > 0) g_app.scrollOffset = std::max(0, g_app.scrollOffset - 1);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && g_app.sensMenuOpen) {
            g_app.sensMenuOpen = false;
            g_app.hoveredSensItem = -1;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;
        if (w > 0 && h > 0) {
            HDC memDC = EnsureBackBuffer(hdc, w, h);

            Graphics g(memDC);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
            g.Clear(C_BG);

            if (g_app.hudMode == HudMode::MicroPill) PaintMicroPill(g, w, h);
            else if (g_app.hudMode == HudMode::Mini) PaintMiniMode(g, w, h);
            else {
                PaintFullDashboard(g, w, h);
                ULONGLONG paintNow = GetTickCount64();
                if (!g_app.statusBannerMsg.empty() && paintNow < g_app.statusBannerUntil) {
                    ULONGLONG rem = g_app.statusBannerUntil - paintNow;
                    float alphaMul = (rem < 400) ? ((float)rem / 400.0f) : 1.0f;
                    BYTE aBg  = (BYTE)std::clamp((int)std::lround(242.0f * alphaMul), 0, 242);
                    BYTE aBdr = (BYTE)std::clamp((int)std::lround(230.0f * alphaMul), 0, 230);
                    BYTE aTxt = (BYTE)std::clamp((int)std::lround(255.0f * alphaMul), 0, 255);
                    BYTE aShd = (BYTE)std::clamp((int)std::lround(125.0f * alphaMul), 0, 125);

                    float bw = std::min((float)w - Sf(48), Sf(540));
                    float bh = Sf(34);
                    float bx = ((float)w - bw) * 0.5f;
                    float by = (float)h - bh - Sf(18);
                    RectF brc(bx, by, bw, bh);

                    FillRoundCard(g, RectF(brc.X + Sf(2), brc.Y + Sf(4), brc.Width, brc.Height), Sf(10),
                                  Color(aShd, 0, 0, 0), Color(0, 0, 0, 0), 0.0f);
                    FillRoundCard(g, brc, Sf(10),
                                  Color(aBg, 18, 24, 36),
                                  Color(aBdr, g_app.statusBannerCol.GetR(), g_app.statusBannerCol.GetG(), g_app.statusBannerCol.GetB()),
                                  1.2f);
                    SolidBrush dotB(Color(aTxt, g_app.statusBannerCol.GetR(), g_app.statusBannerCol.GetG(), g_app.statusBannerCol.GetB()));
                    g.FillEllipse(&dotB, brc.X + Sf(14), brc.Y + (brc.Height - Sf(8)) * 0.5f, Sf(8), Sf(8));
                    DrawStr(g, g_app.statusBannerMsg, RectF(brc.X + Sf(28), brc.Y, brc.Width - Sf(40), brc.Height),
                            L"Segoe UI", 11.0f, Gdiplus::FontStyleBold, Color(aTxt, 240, 244, 252),
                            Gdiplus::StringAlignmentNear);
                }
                if (g_app.sensMenuOpen) {
                    static const char* kOpts[3] = {
                        "Standard — Balanced (everyday gaming)",
                        "Competitive — Sensitive (catches small hitches)",
                        "Severe Only — Major freezes only (40ms+)"
                    };
                    float menuW = Sf(316);
                    float itemH = Sf(30);
                    float pad = Sf(6);
                    float menuH = pad * 2.0f + itemH * 3.0f;
                    float mx = (float)g_app.sensMenuAnchor.left;
                    if (mx + menuW > (float)w - Sf(10)) mx = (float)w - Sf(10) - menuW;
                    if (mx < Sf(10)) mx = Sf(10);
                    float my = (float)g_app.sensMenuAnchor.bottom + Sf(5);

                    RectF mrc(mx, my, menuW, menuH);
                    g_app.sensMenuRc = { (LONG)mrc.X, (LONG)mrc.Y, (LONG)(mrc.X + mrc.Width), (LONG)(mrc.Y + mrc.Height) };

                    FillRoundCard(g, RectF(mrc.X + Sf(2), mrc.Y + Sf(4), mrc.Width, mrc.Height), Sf(8),
                                    Color(135, 0, 0, 0), Color(0, 0, 0, 0), 0.0f);
                    FillRoundCard(g, mrc, Sf(8), Color(255, 20, 26, 38), Color(255, 58, 74, 102), 1.0f);

                    int curIdx = (int)g_app.etw.GetSensitivity();
                    for (int i = 0; i < 3; ++i) {
                        RectF rrc(mrc.X + pad, mrc.Y + pad + i * itemH, mrc.Width - pad * 2.0f, itemH - Sf(2));
                        g_app.sensMenuItemRc[i] = { (LONG)rrc.X, (LONG)rrc.Y, (LONG)(rrc.X + rrc.Width), (LONG)(rrc.Y + rrc.Height) };
                        bool sel = (i == curIdx);
                        bool hov = (i == g_app.hoveredSensItem);
                        if (hov) {
                            FillRoundCard(g, rrc, Sf(5), Color(255, 34, 44, 64), Color(0, 0, 0, 0), 0.0f);
                        } else if (sel) {
                            FillRoundCard(g, rrc, Sf(5), Color(255, 16, 48, 40), Color(0, 0, 0, 0), 0.0f);
                        }
                        DrawStr(g, kOpts[i], RectF(rrc.X + Sf(10), rrc.Y, rrc.Width - Sf(30), rrc.Height), L"Segoe UI",
                                10.8f, sel ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                                sel ? Color(255, 52, 211, 153) : Color(255, 224, 232, 246),
                                Gdiplus::StringAlignmentNear);
                        if (sel) {
                            float cx = rrc.X + rrc.Width - Sf(19);
                            float cy = rrc.Y + rrc.Height * 0.5f;
                            Pen chkPen(Color(255, 52, 211, 153), Sf(2.0f));
                            chkPen.SetStartCap(Gdiplus::LineCapRound);
                            chkPen.SetEndCap(Gdiplus::LineCapRound);
                            chkPen.SetLineJoin(Gdiplus::LineJoinRound);
                            PointF pts[3] = {
                                PointF(cx,           cy + Sf(0.5f)),
                                PointF(cx + Sf(3.5f), cy + Sf(4.0f)),
                                PointF(cx + Sf(9.5f), cy - Sf(3.5f))
                            };
                            g.DrawLines(&chkPen, pts, 3);
                        }
                    }
                }
            }

            BitBlt(hdc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY: {
        SaveSettings(hwnd);
        RemoveTrayIcon();
        KillTimer(hwnd, TIMER_UPDATE);
        UnregisterHotKey(hwnd, HOTKEY_CLICKTHRU);
        UnregisterHotKey(hwnd, HOTKEY_HUDCYCLE);
        UnregisterHotKey(hwnd, HOTKEY_BASELINE);
        UnregisterHotKey(hwnd, HOTKEY_RESET);
        g_app.settingsWin.Close();
        g_app.toast.Destroy();
        ReleaseRenderCache();
        g_app.etw.Stop();
        g_app.telemetry.Shutdown();
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
    HANDLE hSingleMutex = CreateMutexW(NULL, TRUE, L"Local\\FramePulseSingleInstanceMutex");
    if (hSingleMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(L"FramePulseLiveMonitorWnd", NULL);
        if (existing) PostMessageW(existing, WM_RESTORE_INSTANCE, 0, 0);
        CloseHandle(hSingleMutex);
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    Gdiplus::GdiplusStartupInput gdipIn;
    ULONG_PTR gdipToken = 0;
    Gdiplus::GdiplusStartup(&gdipToken, &gdipIn, NULL);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APPICON));
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    wc.lpszClassName = L"FramePulseLiveMonitorWnd";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"FramePulse v5 — Live Game FPS & Stutter Root-Cause Monitor",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1080, 730,
        NULL, NULL, hInst, NULL);

    int ret = 1;
    if (hwnd) {
        if (g_app.startMinimizedTray) {
            HideToTray(hwnd);
        } else {
            ShowWindow(hwnd, nCmdShow);
            UpdateWindow(hwnd);
            SetForegroundWindow(hwnd);
        }
        MSG msg{};
        while (GetMessageW(&msg, NULL, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        ret = (int)msg.wParam;
    }

    Gdiplus::GdiplusShutdown(gdipToken);
    if (hSingleMutex) CloseHandle(hSingleMutex);
    return ret;
}
