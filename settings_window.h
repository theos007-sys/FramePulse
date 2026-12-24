#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <gdiplus.h>
#include <tlhelp32.h>
#include <string>
#include <vector>
#include <memory>
#include <unordered_map>
#include <functional>
#include <algorithm>
#include <cctype>
#include <unordered_set>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

enum class MinimizeAction {
    Normal = 0,
    MiniHud = 1,
    MicroPill = 2,
    SystemTray = 3
};

struct FramePulseSettings {
    // General
    MinimizeAction minimizeAction = MinimizeAction::Normal;
    int opacityIdx = 0;         // 0=100%, 1=85%, 2=70%, 3=55%
    bool alwaysOnTop = false;
    bool clickThrough = false;
    bool startWithWindows = false;
    bool startMinimizedTray = false;

    // Detection
    int sensitivity = 0;        // 0=Std, 1=Comp, 2=Sev
    int warmupGraceIdx = 1;     // 0=Off, 1=15s, 2=30s
    int alertCooldownIdx = 1;   // 0=2s, 1=4s, 2=8s
    bool suppressLoading = true;
    bool judderEnabled = true;
    bool ignoreUnfocused = true;
    bool autoResetOnSwitch = true;

    // Notifications
    int toastCorner = 0;        // 0=TR, 1=TL, 2=BR, 3=BL, 4=Off
    int toastDurationIdx = 1;   // 0=3s, 1=5s, 2=8s
    int toastFilterIdx = 0;     // 0=All, 1=Critical Only

    // Hotkeys
    bool hotkeysEnabled = true;
    int hkHudIdx = 0;           // 0=Ctrl+Alt+M, 1=Ctrl+Shift+M, 2=Alt+F9, 3=Disabled
    int hkGhostIdx = 0;         // 0=Ctrl+Alt+T, 1=Ctrl+Shift+T, 2=Alt+F10, 3=Disabled
    int hkBaseIdx = 0;          // 0=Ctrl+Alt+B, 1=Ctrl+Shift+B, 2=Alt+F11, 3=Disabled
    int hkResetIdx = 0;         // 0=Ctrl+Alt+R, 1=Ctrl+Shift+R, 2=Alt+F12, 3=Disabled

    // Ignore lists (excluded from alerts & Session Grade, applied on Save & Apply)
    std::vector<std::string> ignoredApps;
    std::vector<std::string> ignoredErrors;
    std::vector<std::string> detectedBgApps; // background apps seen spiking this session
    std::vector<std::string> allErrorTags;   // canonical list of FramePulse error causeTags

    // Read-only About info (populated when opening Settings)
    std::string aboutEtwStatus;
    std::string aboutGpuName;
    int aboutMonitorHz = 60;
    std::wstring aboutConfigDir;
    std::string aboutSpecsCopyText;
};

class SettingsWindow {
public:
    using ApplyCallback = std::function<void(const FramePulseSettings&)>;
    using TestToastCallback = std::function<void(int, int)>;

    void Open(HINSTANCE hInst, HWND owner, UINT dpi, const FramePulseSettings& current,
              ApplyCallback onApply, TestToastCallback onTestToast = nullptr) {
        onApply_ = std::move(onApply);
        onTestToast_ = std::move(onTestToast);
        draft_ = current;
        dpi_ = dpi >= 96 ? dpi : 96;
        owner_ = owner;
        selAppIdx_ = -1;
        selErrIdx_ = -1;
        appScroll_ = 0;
        errScroll_ = 0;
        CloseOverlays();

        if (hwnd_ && IsWindow(hwnd_)) {
            ShowWindow(hwnd_, SW_SHOW);
            SetForegroundWindow(hwnd_);
            InvalidateRect(hwnd_, NULL, FALSE);
            return;
        }

        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.style = CS_HREDRAW | CS_VREDRAW;
            wc.lpfnWndProc = WndProc;
            wc.hInstance = hInst;
            wc.hCursor = LoadCursor(NULL, IDC_ARROW);
            wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
            wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
            wc.lpszClassName = L"FramePulseSettingsWnd";
            RegisterClassExW(&wc);
            registered = true;
        }

        int w = S(700);
        int h = S(556);
        int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
        RECT orc{};
        if (owner && GetWindowRect(owner, &orc)) {
            x = orc.left + ((orc.right - orc.left) - w) / 2;
            y = orc.top  + ((orc.bottom - orc.top) - h) / 2;
            RECT work{};
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
            x = std::clamp(x, (int)work.left + 10, std::max((int)work.left + 10, (int)work.right - w - 10));
            y = std::clamp(y, (int)work.top + 10,  std::max((int)work.top + 10,  (int)work.bottom - h - 10));
        }

        hwnd_ = CreateWindowExW(
            WS_EX_DLGMODALFRAME,
            L"FramePulseSettingsWnd",
            L"FramePulse Settings",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
            x, y, w, h,
            owner, NULL, hInst, this);

        if (hwnd_) {
            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
            DWORD cornerPref = 2;
            DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));
            ShowWindow(hwnd_, SW_SHOW);
            UpdateWindow(hwnd_);
            SetForegroundWindow(hwnd_);
        }
    }

    void Close() {
        if (hwnd_ && IsWindow(hwnd_)) {
            DestroyWindow(hwnd_);
            hwnd_ = NULL;
        }
    }

private:
    struct HitBox {
        RECT rc{};
        std::string id;
    };

    struct PickerEntry {
        std::string name;
        bool detected = false;
        bool checked = false;
    };

    enum class PickerMode { None = 0, Apps = 1, Errors = 2 };

    struct DropdownState {
        std::string id;
        RECT anchorRc{};
        std::vector<std::string> options;
        int selectedIdx = 0;
        RECT menuRc{};
    };

    HWND hwnd_ = NULL;
    HWND owner_ = NULL;
    UINT dpi_ = 96;
    FramePulseSettings draft_;
    ApplyCallback onApply_;
    TestToastCallback onTestToast_;
    std::vector<HitBox> hits_;
    std::string hoveredId_;
    bool tracking_ = false;

    int activeTab_ = 0; // 0=General, 1=Detection, 2=Notifications, 3=Ignore List, 4=Hotkeys, 5=About
    ULONGLONG specsCopiedUntil_ = 0;
    int selAppIdx_ = -1;
    int selErrIdx_ = -1;
    int appScroll_ = 0;
    int errScroll_ = 0;
    RECT appBoxRc_{};
    RECT errBoxRc_{};

    // Custom dark-glass dropdown overlay
    DropdownState dd_;

    // Custom dark-glass modal picker overlay (+ Add App / + Add Error)
    PickerMode pickerMode_ = PickerMode::None;
    std::vector<PickerEntry> pickerItems_;
    std::string pickerQuery_;
    int pickerScroll_ = 0;
    RECT pickerListRc_{};
    RECT pickerCardRc_{};

    HDC backDC_ = NULL;
    HBITMAP backBmp_ = NULL;
    HGDIOBJ backOldBmp_ = NULL;
    int backW_ = 0;
    int backH_ = 0;
    std::unique_ptr<Gdiplus::FontFamily> famSegoe_;
    std::unordered_map<uint64_t, std::unique_ptr<Gdiplus::Font>> fontCache_;

    void ReleaseRenderCache() {
        fontCache_.clear();
        famSegoe_.reset();
        if (backDC_) {
            if (backOldBmp_) SelectObject(backDC_, backOldBmp_);
            if (backBmp_) DeleteObject(backBmp_);
            DeleteDC(backDC_);
            backDC_ = NULL;
            backBmp_ = NULL;
            backOldBmp_ = NULL;
            backW_ = 0;
            backH_ = 0;
        }
    }

    HDC EnsureBackBuffer(HDC hdc, int w, int h) {
        if (backDC_ && backW_ == w && backH_ == h) return backDC_;
        if (backDC_) {
            if (backOldBmp_) SelectObject(backDC_, backOldBmp_);
            if (backBmp_) DeleteObject(backBmp_);
            DeleteDC(backDC_);
        }
        backDC_ = CreateCompatibleDC(hdc);
        backBmp_ = CreateCompatibleBitmap(hdc, w, h);
        backOldBmp_ = SelectObject(backDC_, backBmp_);
        backW_ = w;
        backH_ = h;
        return backDC_;
    }

    Gdiplus::Font* GetCachedFont(float scaledPx, int style) {
        if (!famSegoe_) famSegoe_ = std::make_unique<Gdiplus::FontFamily>(L"Segoe UI");
        uint32_t szKey = (uint32_t)std::max(1, (int)std::lround(scaledPx * 4.0f));
        uint64_t key = ((uint64_t)szKey << 8) | (uint64_t)(style & 0xFF);
        auto it = fontCache_.find(key);
        if (it != fontCache_.end()) return it->second.get();
        auto f = std::make_unique<Gdiplus::Font>(famSegoe_.get(), (float)szKey * 0.25f, style, Gdiplus::UnitPixel);
        Gdiplus::Font* ptr = f.get();
        fontCache_.emplace(key, std::move(f));
        return ptr;
    }

    void CloseOverlays() {
        dd_.id.clear();
        dd_.options.clear();
        pickerMode_ = PickerMode::None;
        pickerItems_.clear();
        pickerQuery_.clear();
        pickerScroll_ = 0;
    }

    int S(int px) const { return MulDiv(px, (int)dpi_, 96); }
    float Sf(float px) const { return px * ((float)dpi_ / 96.0f); }

    static bool EqI(const std::string& a, const std::string& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
        }
        return true;
    }

    static std::string ToLowerStr(const std::string& s) {
        std::string r = s;
        for (char& c : r) c = (char)tolower((unsigned char)c);
        return r;
    }

    static bool ContainsI(const std::vector<std::string>& list, const std::string& item) {
        for (const auto& x : list) {
            if (EqI(x, item)) return true;
        }
        return false;
    }

    static bool SubstringI(const std::string& haystack, const std::string& needle) {
        if (needle.empty()) return true;
        return ToLowerStr(haystack).find(ToLowerStr(needle)) != std::string::npos;
    }

    static std::wstring ToWide(const std::string& s) {
        if (s.empty()) return L"";
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
        std::wstring w(n > 0 ? n - 1 : 0, 0);
        if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
        return w;
    }

    static std::string WideToUtf8(const std::wstring& w) {
        if (w.empty()) return "";
        int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
        std::string s(n > 0 ? n - 1 : 0, 0);
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, NULL, NULL);
        return s;
    }

    static bool IsSystemNoiseProcess(const std::string& name) {
        static const std::unordered_set<std::string> sysSkip = {
            "system", "[system process]", "registry", "smss.exe", "csrss.exe",
            "wininit.exe", "services.exe", "lsass.exe", "lsaiso.exe", "svchost.exe",
            "fontdrvhost.exe", "dwm.exe", "conhost.exe", "sihost.exe", "taskhostw.exe",
            "runtimebroker.exe", "explorer.exe", "ctfmon.exe", "dllhost.exe",
            "spoolsv.exe", "searchindexer.exe", "searchhost.exe",
            "startmenuexperiencehost.exe", "shellexperiencehost.exe",
            "textinputhost.exe", "applicationframehost.exe", "audiodg.exe",
            "memory compression", "idle", "system interrupts", "winlogon.exe",
            "wudfhost.exe", "dashost.exe", "framepulse.exe", "backgroundtaskhost.exe",
            "chxsmartscreen.exe", "crashpad_handler.exe", "crossdeviceresume.exe",
            "defendersessionhelper.exe", "gamebarpresencewriter.exe",
            "gameinputrawinputproxy.exe", "gameinputredistservice.exe",
            "gamingservices.exe", "gamingservicesnet.exe", "lockapp.exe",
            "microsoftstartfeedprovider.exe", "securityhealthsystray.exe",
            "securityhealthservice.exe", "smartscreen.exe", "widgets.exe",
            "widgetservice.exe", "phoneexperiencehost.exe", "useroobebroker.exe",
            "wmiprvse.exe", "aggregatorhost.exe", "compkgssrv.exe",
            "moUsocoreworker.exe", "mousocoreworker.exe", "trustedinstaller.exe",
            "tiworker.exe", "unsecapp.exe", "wlanext.exe", "vmmem"
        };
        std::string low = ToLowerStr(name);
        if (sysSkip.count(low)) return true;
        if (low.rfind("system", 0) == 0 && low.find(".exe") == std::string::npos) return true;
        return false;
    }

    static std::vector<std::string> EnumRunningUserApps() {
        std::vector<std::string> out;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return out;
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                std::string name = WideToUtf8(pe.szExeFile);
                if (name.empty() || IsSystemNoiseProcess(name)) continue;
                if (!ContainsI(out, name)) out.push_back(name);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
        std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) {
            return ToLowerStr(a) < ToLowerStr(b);
        });
        return out;
    }

    static void AddRoundPath(Gdiplus::GraphicsPath& path, Gdiplus::RectF r, float rad) {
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

    static void FillRound(Gdiplus::Graphics& g, Gdiplus::RectF r, float rad,
                          Gdiplus::Color fill, Gdiplus::Color border, float bw = 1.0f) {
        Gdiplus::GraphicsPath p;
        AddRoundPath(p, r, rad);
        Gdiplus::SolidBrush br(fill);
        Gdiplus::Pen pen(border, bw);
        g.FillPath(&br, &p);
        if (bw > 0.0f) g.DrawPath(&pen, &p);
    }

    void DrawText(Gdiplus::Graphics& g, const std::string& txt, Gdiplus::RectF r,
                  float sizePx, int style, Gdiplus::Color col,
                  Gdiplus::StringAlignment align = Gdiplus::StringAlignmentNear) {
        Gdiplus::Font* font = GetCachedFont(Sf(sizePx), style);
        Gdiplus::SolidBrush br(col);
        Gdiplus::StringFormat sf;
        sf.SetAlignment(align);
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        std::wstring w = ToWide(txt);
        g.DrawString(w.c_str(), -1, font, r, &sf, &br);
    }

    void DrawCheckboxIcon(Gdiplus::Graphics& g, Gdiplus::RectF cbRc, bool checked, bool hov) {
        Gdiplus::Color fill = checked ? Gdiplus::Color(255, 16, 185, 129)
                                      : (hov ? Gdiplus::Color(255, 34, 44, 62) : Gdiplus::Color(255, 18, 23, 34));
        Gdiplus::Color bdr  = checked ? Gdiplus::Color(255, 16, 185, 129)
                                      : (hov ? Gdiplus::Color(255, 100, 128, 166) : Gdiplus::Color(255, 70, 84, 110));
        FillRound(g, cbRc, Sf(4), fill, bdr);
        if (checked) {
            float sz = cbRc.Width;
            Gdiplus::Pen chkPen(Gdiplus::Color(255, 10, 14, 20), Sf(2.0f));
            chkPen.SetStartCap(Gdiplus::LineCapRound);
            chkPen.SetEndCap(Gdiplus::LineCapRound);
            chkPen.SetLineJoin(Gdiplus::LineJoinRound);
            Gdiplus::PointF pts[3] = {
                Gdiplus::PointF(cbRc.X + sz * 0.22f, cbRc.Y + sz * 0.52f),
                Gdiplus::PointF(cbRc.X + sz * 0.43f, cbRc.Y + sz * 0.73f),
                Gdiplus::PointF(cbRc.X + sz * 0.79f, cbRc.Y + sz * 0.29f)
            };
            g.DrawLines(&chkPen, pts, 3);
        }
    }

    void DrawDropdownRow(Gdiplus::Graphics& g, float x, float y, float w,
                         const std::string& id, const std::string& label, const std::string& valText, bool interactive) {
        float lblW = Sf(138);
        float boxX = x + lblW;
        float boxW = w - lblW;
        float rowH = Sf(30);

        DrawText(g, label, Gdiplus::RectF(x, y, lblW - Sf(6), rowH),
                 11.4f, Gdiplus::FontStyleRegular, Gdiplus::Color(255, 208, 218, 236));

        bool open = (dd_.id == id);
        bool hov = interactive && (hoveredId_ == id || open);
        Gdiplus::RectF box(boxX, y, boxW, rowH);
        FillRound(g, box, Sf(6),
                  hov ? Gdiplus::Color(255, 30, 39, 56) : Gdiplus::Color(255, 20, 25, 36),
                  open ? Gdiplus::Color(255, 16, 185, 129)
                       : (hov ? Gdiplus::Color(255, 72, 160, 140) : Gdiplus::Color(255, 48, 60, 82)));

        DrawText(g, valText, Gdiplus::RectF(box.X + Sf(10), box.Y, box.Width - Sf(28), box.Height),
                 11.2f, Gdiplus::FontStyleRegular, Gdiplus::Color(255, 240, 244, 252));
        DrawText(g, open ? "\xE2\x96\xB4" : "\xE2\x96\xBE",
                 Gdiplus::RectF(box.X + box.Width - Sf(22), box.Y, Sf(16), box.Height),
                 11.0f, Gdiplus::FontStyleRegular, Gdiplus::Color(255, 148, 163, 188), Gdiplus::StringAlignmentCenter);

        if (interactive) {
            hits_.push_back({ { (LONG)box.X, (LONG)box.Y, (LONG)(box.X + box.Width), (LONG)(box.Y + box.Height) }, id });
        }
    }

    void DrawCheckboxRow(Gdiplus::Graphics& g, float x, float y, float w,
                         const std::string& id, bool checked, const std::string& label, bool interactive) {
        float rowH = Sf(26);
        float cbSz = Sf(16);
        float cbY = y + (rowH - cbSz) * 0.5f;
        bool hov = interactive && (hoveredId_ == id);

        DrawCheckboxIcon(g, Gdiplus::RectF(x, cbY, cbSz, cbSz), checked, hov);
        DrawText(g, label, Gdiplus::RectF(x + cbSz + Sf(10), y, w - cbSz - Sf(10), rowH),
                 11.3f, Gdiplus::FontStyleRegular,
                 hov ? Gdiplus::Color(255, 248, 250, 255) : Gdiplus::Color(255, 224, 232, 246));

        if (interactive) {
            hits_.push_back({ { (LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + rowH) }, id });
        }
    }

    void DrawPillButton(Gdiplus::Graphics& g, Gdiplus::RectF rc, const std::string& id,
                        const std::string& label, bool enabled, bool primary = false, bool interactive = true) {
        bool hov = enabled && interactive && (hoveredId_ == id);
        Gdiplus::Color fill, bdr, txt;
        if (primary) {
            if (!enabled) {
                fill = Gdiplus::Color(255, 22, 68, 54);
                bdr  = Gdiplus::Color(255, 32, 84, 68);
                txt  = Gdiplus::Color(255, 110, 145, 134);
            } else {
                fill = hov ? Gdiplus::Color(255, 34, 211, 138) : Gdiplus::Color(255, 16, 185, 129);
                bdr  = fill;
                txt  = Gdiplus::Color(255, 10, 16, 22);
            }
        } else if (!enabled) {
            fill = Gdiplus::Color(255, 22, 26, 36);
            bdr  = Gdiplus::Color(255, 42, 48, 62);
            txt  = Gdiplus::Color(255, 92, 102, 120);
        } else {
            fill = hov ? Gdiplus::Color(255, 36, 44, 60) : Gdiplus::Color(255, 24, 29, 41);
            bdr  = hov ? Gdiplus::Color(255, 96, 114, 146) : Gdiplus::Color(255, 54, 64, 84);
            txt  = Gdiplus::Color(255, 226, 232, 246);
        }
        FillRound(g, rc, rc.Height * 0.5f, fill, bdr);
        DrawText(g, label, rc, primary ? 11.4f : 11.0f,
                 primary ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                 txt, Gdiplus::StringAlignmentCenter);
        if (enabled && interactive) {
            hits_.push_back({ { (LONG)rc.X, (LONG)rc.Y, (LONG)(rc.X + rc.Width), (LONG)(rc.Y + rc.Height) }, id });
        }
    }

    void DrawListBoxSection(Gdiplus::Graphics& g, float x, float y, float w, float boxH,
                            const std::string& title, const std::string& hint,
                            const std::vector<std::string>& items, int selIdx, int& scrollIdx,
                            const std::string& rowPrefix, const std::string& addId, const std::string& remId,
                            const std::string& emptyMsg, RECT& outBoxRc, bool interactive) {
        DrawText(g, title, Gdiplus::RectF(x, y, Sf(165), Sf(20)),
                 11.8f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 232, 238, 250));
        DrawText(g, hint, Gdiplus::RectF(x + Sf(160), y, w - Sf(160), Sf(20)),
                 9.8f, Gdiplus::FontStyleRegular, Gdiplus::Color(255, 128, 142, 168), Gdiplus::StringAlignmentFar);

        float by = y + Sf(25);
        Gdiplus::RectF box(x, by, w, boxH);
        FillRound(g, box, Sf(8), Gdiplus::Color(255, 22, 26, 36), Gdiplus::Color(255, 44, 54, 72));
        outBoxRc = { (LONG)box.X, (LONG)box.Y, (LONG)(box.X + box.Width), (LONG)(box.Y + box.Height) };

        if (items.empty()) {
            DrawText(g, emptyMsg, box, 10.6f, Gdiplus::FontStyleRegular,
                     Gdiplus::Color(255, 114, 126, 150), Gdiplus::StringAlignmentCenter);
        } else {
            float rowH = Sf(25);
            float pad = Sf(6);
            int maxVis = std::max(1, (int)((boxH - pad * 2.0f) / rowH));
            scrollIdx = std::clamp(scrollIdx, 0, std::max(0, (int)items.size() - maxVis));
            int start = scrollIdx;
            for (int i = 0; i < maxVis && (start + i) < (int)items.size(); ++i) {
                int idx = start + i;
                std::string rid = rowPrefix + std::to_string(idx);
                bool isSel = (idx == selIdx);
                bool isHov = interactive && (hoveredId_ == rid);
                Gdiplus::RectF rowRc(box.X + pad, box.Y + pad + i * rowH, box.Width - pad * 2.0f, rowH - Sf(2));
                if (isSel) {
                    FillRound(g, rowRc, Sf(5), Gdiplus::Color(255, 18, 62, 52), Gdiplus::Color(255, 16, 185, 129));
                } else if (isHov) {
                    FillRound(g, rowRc, Sf(5), Gdiplus::Color(255, 30, 36, 50), Gdiplus::Color(0, 0, 0, 0), 0.0f);
                }
                DrawText(g, items[idx], Gdiplus::RectF(rowRc.X + Sf(10), rowRc.Y, rowRc.Width - Sf(20), rowRc.Height),
                         11.0f, isSel ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                         isSel ? Gdiplus::Color(255, 240, 255, 248) : Gdiplus::Color(255, 214, 224, 242));
                if (interactive) {
                    hits_.push_back({ { (LONG)rowRc.X, (LONG)rowRc.Y, (LONG)(rowRc.X + rowRc.Width), (LONG)(rowRc.Y + rowRc.Height) }, rid });
                }
            }
            if ((int)items.size() > maxVis) {
                float trackH = boxH - Sf(14);
                float thumbH = std::max(Sf(18), trackH * ((float)maxVis / (float)items.size()));
                float frac = (float)start / (float)std::max(1, (int)items.size() - maxVis);
                Gdiplus::RectF thumb(box.X + box.Width - Sf(6), box.Y + Sf(7) + frac * (trackH - thumbH), Sf(3), thumbH);
                FillRound(g, thumb, Sf(1.5f), Gdiplus::Color(180, 100, 120, 150), Gdiplus::Color(0, 0, 0, 0), 0.0f);
            }
        }

        float btnY = by + boxH + Sf(8);
        float btnH = Sf(27);
        float remW = Sf(84);
        float addW = Sf(84);
        Gdiplus::RectF remRc(x + w - remW, btnY, remW, btnH);
        Gdiplus::RectF addRc(remRc.X - Sf(8) - addW, btnY, addW, btnH);
        DrawPillButton(g, addRc, addId, "+ Add", true, false, interactive);
        DrawPillButton(g, remRc, remId, "Remove", selIdx >= 0 && selIdx < (int)items.size(), false, interactive);
    }

    std::vector<int> FilteredPickerIndices() const {
        std::vector<int> out;
        for (int i = 0; i < (int)pickerItems_.size(); ++i) {
            if (SubstringI(pickerItems_[i].name, pickerQuery_)) out.push_back(i);
        }
        return out;
    }

    void DrawDropdownOverlay(Gdiplus::Graphics& g, int /*w*/, int h) {
        if (dd_.id.empty() || dd_.options.empty()) return;

        float itemH = Sf(28);
        float pad = Sf(5);
        float menuW = (float)(dd_.anchorRc.right - dd_.anchorRc.left);
        float menuH = pad * 2.0f + itemH * (float)dd_.options.size();
        float mx = (float)dd_.anchorRc.left;
        float my = (float)dd_.anchorRc.bottom + Sf(4);
        if (my + menuH > (float)h - Sf(12)) {
            my = (float)dd_.anchorRc.top - menuH - Sf(4);
        }

        Gdiplus::RectF mrc(mx, my, menuW, menuH);
        dd_.menuRc = { (LONG)mrc.X, (LONG)mrc.Y, (LONG)(mrc.X + mrc.Width), (LONG)(mrc.Y + mrc.Height) };

        // Drop shadow + dark glass menu card
        FillRound(g, Gdiplus::RectF(mrc.X + Sf(2), mrc.Y + Sf(4), mrc.Width, mrc.Height), Sf(8),
                  Gdiplus::Color(120, 0, 0, 0), Gdiplus::Color(0, 0, 0, 0), 0.0f);
        FillRound(g, mrc, Sf(8), Gdiplus::Color(255, 20, 26, 38), Gdiplus::Color(255, 58, 74, 102));

        for (int i = 0; i < (int)dd_.options.size(); ++i) {
            std::string oid = "dd_opt_" + std::to_string(i);
            bool sel = (i == dd_.selectedIdx);
            bool hov = (hoveredId_ == oid);
            Gdiplus::RectF rowRc(mrc.X + pad, mrc.Y + pad + i * itemH, mrc.Width - pad * 2.0f, itemH - Sf(2));
            if (hov) {
                FillRound(g, rowRc, Sf(5), Gdiplus::Color(255, 34, 44, 64), Gdiplus::Color(0, 0, 0, 0), 0.0f);
            } else if (sel) {
                FillRound(g, rowRc, Sf(5), Gdiplus::Color(255, 16, 48, 40), Gdiplus::Color(0, 0, 0, 0), 0.0f);
            }
            DrawText(g, dd_.options[i],
                     Gdiplus::RectF(rowRc.X + Sf(10), rowRc.Y, rowRc.Width - Sf(30), rowRc.Height),
                     11.0f, sel ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                     sel ? Gdiplus::Color(255, 52, 211, 153) : Gdiplus::Color(255, 224, 232, 246));
            if (sel) {
                float cx = rowRc.X + rowRc.Width - Sf(19);
                float cy = rowRc.Y + rowRc.Height * 0.5f;
                Gdiplus::Pen chkPen(Gdiplus::Color(255, 52, 211, 153), Sf(2.0f));
                chkPen.SetStartCap(Gdiplus::LineCapRound);
                chkPen.SetEndCap(Gdiplus::LineCapRound);
                chkPen.SetLineJoin(Gdiplus::LineJoinRound);
                Gdiplus::PointF pts[3] = {
                    Gdiplus::PointF(cx,           cy + Sf(0.5f)),
                    Gdiplus::PointF(cx + Sf(3.5f), cy + Sf(4.0f)),
                    Gdiplus::PointF(cx + Sf(9.5f), cy - Sf(3.5f))
                };
                g.DrawLines(&chkPen, pts, 3);
            }
            hits_.push_back({ { (LONG)rowRc.X, (LONG)rowRc.Y, (LONG)(rowRc.X + rowRc.Width), (LONG)(rowRc.Y + rowRc.Height) }, oid });
        }
    }

    void DrawPickerOverlay(Gdiplus::Graphics& g, int w, int h) {
        if (pickerMode_ == PickerMode::None) return;

        // Dim backdrop
        Gdiplus::SolidBrush dimBr(Gdiplus::Color(175, 6, 8, 14));
        g.FillRectangle(&dimBr, 0, 0, w, h);

        float cardW = Sf(450);
        float cardH = Sf(386);
        float cx = ((float)w - cardW) * 0.5f;
        float cy = ((float)h - cardH) * 0.5f;
        Gdiplus::RectF card(cx, cy, cardW, cardH);
        pickerCardRc_ = { (LONG)card.X, (LONG)card.Y, (LONG)(card.X + card.Width), (LONG)(card.Y + card.Height) };

        // Shadow + card frame
        FillRound(g, Gdiplus::RectF(card.X + Sf(3), card.Y + Sf(6), card.Width, card.Height), Sf(12),
                  Gdiplus::Color(140, 0, 0, 0), Gdiplus::Color(0, 0, 0, 0), 0.0f);
        FillRound(g, card, Sf(12), Gdiplus::Color(255, 17, 22, 33), Gdiplus::Color(255, 52, 66, 92));

        // Header
        float px = card.X + Sf(18);
        float pw = card.Width - Sf(36);
        std::string title = (pickerMode_ == PickerMode::Apps) ? "Add Apps to Ignore" : "Add Errors to Ignore";
        DrawText(g, title, Gdiplus::RectF(px, card.Y + Sf(14), pw - Sf(28), Sf(22)),
                 13.2f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 240, 244, 252));

        // Close X button
        Gdiplus::RectF closeRc(card.X + card.Width - Sf(36), card.Y + Sf(12), Sf(24), Sf(24));
        bool closeHov = (hoveredId_ == "pk_close");
        if (closeHov) {
            FillRound(g, closeRc, Sf(6), Gdiplus::Color(255, 42, 48, 64), Gdiplus::Color(0, 0, 0, 0), 0.0f);
        }
        DrawText(g, "\xC3\x97", closeRc, 15.0f, Gdiplus::FontStyleRegular,
                 closeHov ? Gdiplus::Color(255, 255, 255, 255) : Gdiplus::Color(255, 148, 163, 188),
                 Gdiplus::StringAlignmentCenter);
        hits_.push_back({ { (LONG)closeRc.X, (LONG)closeRc.Y, (LONG)(closeRc.X + closeRc.Width), (LONG)(closeRc.Y + closeRc.Height) }, "pk_close" });

        // Search input box
        float sy = card.Y + Sf(44);
        Gdiplus::RectF searchRc(px, sy, pw, Sf(30));
        FillRound(g, searchRc, Sf(7), Gdiplus::Color(255, 12, 16, 24), Gdiplus::Color(255, 52, 74, 98));
        if (pickerQuery_.empty()) {
            DrawText(g, "Type to filter...",
                     Gdiplus::RectF(searchRc.X + Sf(11), searchRc.Y, searchRc.Width - Sf(22), searchRc.Height),
                     10.8f, Gdiplus::FontStyleRegular, Gdiplus::Color(255, 108, 122, 148));
        } else {
            DrawText(g, pickerQuery_ + "|",
                     Gdiplus::RectF(searchRc.X + Sf(11), searchRc.Y, searchRc.Width - Sf(22), searchRc.Height),
                     11.0f, Gdiplus::FontStyleRegular, Gdiplus::Color(255, 238, 244, 252));
        }

        // Scrollable checklist container
        float ly = sy + Sf(38);
        float lh = Sf(238);
        Gdiplus::RectF listRc(px, ly, pw, lh);
        pickerListRc_ = { (LONG)listRc.X, (LONG)listRc.Y, (LONG)(listRc.X + listRc.Width), (LONG)(listRc.Y + listRc.Height) };
        FillRound(g, listRc, Sf(8), Gdiplus::Color(255, 12, 15, 23), Gdiplus::Color(255, 38, 48, 66));

        auto filtered = FilteredPickerIndices();
        if (filtered.empty()) {
            std::string emptyText = pickerItems_.empty()
                ? (pickerMode_ == PickerMode::Apps ? "No additional apps available" : "All error types are already ignored")
                : "No matches for \"" + pickerQuery_ + "\"";
            DrawText(g, emptyText, listRc, 10.8f, Gdiplus::FontStyleRegular,
                     Gdiplus::Color(255, 118, 130, 154), Gdiplus::StringAlignmentCenter);
        } else {
            float rowH = Sf(29);
            float pad = Sf(6);
            int maxVis = std::max(1, (int)((lh - pad * 2.0f) / rowH));
            pickerScroll_ = std::clamp(pickerScroll_, 0, std::max(0, (int)filtered.size() - maxVis));
            for (int i = 0; i < maxVis && (pickerScroll_ + i) < (int)filtered.size(); ++i) {
                int itemIdx = filtered[pickerScroll_ + i];
                const auto& entry = pickerItems_[itemIdx];
                std::string rid = "pk_row_" + std::to_string(itemIdx);
                bool hov = (hoveredId_ == rid);

                Gdiplus::RectF rowRc(listRc.X + pad, listRc.Y + pad + i * rowH,
                                     listRc.Width - pad * 2.0f - Sf(6), rowH - Sf(2));
                if (entry.checked) {
                    FillRound(g, rowRc, Sf(6), Gdiplus::Color(255, 16, 48, 40), Gdiplus::Color(255, 16, 130, 96));
                } else if (hov) {
                    FillRound(g, rowRc, Sf(6), Gdiplus::Color(255, 26, 33, 48), Gdiplus::Color(0, 0, 0, 0), 0.0f);
                }

                float cbSz = Sf(15);
                Gdiplus::RectF cbRc(rowRc.X + Sf(8), rowRc.Y + (rowRc.Height - cbSz) * 0.5f, cbSz, cbSz);
                DrawCheckboxIcon(g, cbRc, entry.checked, hov);

                float badgeSpace = entry.detected ? Sf(72) : Sf(10);
                DrawText(g, entry.name,
                         Gdiplus::RectF(cbRc.X + cbSz + Sf(10), rowRc.Y, rowRc.Width - cbSz - Sf(24) - badgeSpace, rowRc.Height),
                         11.0f, entry.checked ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                         entry.checked ? Gdiplus::Color(255, 240, 255, 248) : Gdiplus::Color(255, 218, 226, 244));

                if (entry.detected) {
                    Gdiplus::RectF badgeRc(rowRc.X + rowRc.Width - Sf(68), rowRc.Y + Sf(4), Sf(62), rowRc.Height - Sf(8));
                    FillRound(g, badgeRc, badgeRc.Height * 0.5f,
                              Gdiplus::Color(255, 20, 48, 66), Gdiplus::Color(255, 56, 189, 248));
                    DrawText(g, "Detected", badgeRc, 9.2f, Gdiplus::FontStyleBold,
                             Gdiplus::Color(255, 125, 211, 252), Gdiplus::StringAlignmentCenter);
                }

                hits_.push_back({ { (LONG)rowRc.X, (LONG)rowRc.Y, (LONG)(rowRc.X + rowRc.Width), (LONG)(rowRc.Y + rowRc.Height) }, rid });
            }
            if ((int)filtered.size() > maxVis) {
                float trackH = lh - Sf(14);
                float thumbH = std::max(Sf(20), trackH * ((float)maxVis / (float)filtered.size()));
                float frac = (float)pickerScroll_ / (float)std::max(1, (int)filtered.size() - maxVis);
                Gdiplus::RectF thumb(listRc.X + listRc.Width - Sf(6), listRc.Y + Sf(7) + frac * (trackH - thumbH), Sf(3), thumbH);
                FillRound(g, thumb, Sf(1.5f), Gdiplus::Color(180, 100, 120, 150), Gdiplus::Color(0, 0, 0, 0), 0.0f);
            }
        }

        // Footer buttons
        int checkedCount = 0;
        for (const auto& e : pickerItems_) if (e.checked) checkedCount++;

        float fy = card.Y + card.Height - Sf(44);
        std::string addLbl = checkedCount > 0 ? ("Add Selected (" + std::to_string(checkedCount) + ")") : "Add Selected";
        float addW = Sf(134);
        float canW = Sf(86);
        Gdiplus::RectF addRc(px + pw - addW, fy, addW, Sf(32));
        Gdiplus::RectF canRc(addRc.X - Sf(10) - canW, fy, canW, Sf(32));
        DrawPillButton(g, canRc, "pk_cancel", "Cancel", true, false, true);
        DrawPillButton(g, addRc, "pk_confirm", addLbl, checkedCount > 0, true, true);
    }

    void Paint(HWND hwnd) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;
        if (w <= 0 || h <= 0) { EndPaint(hwnd, &ps); return; }

        HDC memDC = EnsureBackBuffer(hdc, w, h);

        {
            Gdiplus::Graphics g(memDC);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
            hits_.clear();
            appBoxRc_ = {};
            errBoxRc_ = {};
            pickerListRc_ = {};
            pickerCardRc_ = {};

            bool baseInteractive = (pickerMode_ == PickerMode::None && dd_.id.empty());

            // Main background
            Gdiplus::SolidBrush bgBr(Gdiplus::Color(255, 14, 17, 25));
            g.FillRectangle(&bgBr, 0, 0, w, h);

            // Left Sidebar
            float sideW = Sf(156);
            Gdiplus::SolidBrush sideBr(Gdiplus::Color(255, 19, 23, 33));
            g.FillRectangle(&sideBr, 0.0f, 0.0f, sideW, (float)h);
            Gdiplus::Pen divPen(Gdiplus::Color(255, 34, 42, 58), 1.0f);
            g.DrawLine(&divPen, sideW, 0.0f, sideW, (float)h);

            // Sidebar tabs (5 main tabs + bottom-pinned About tab)
            auto drawTab = [&](int t, const char* lbl, float ty) {
                std::string tid = "tab_" + std::to_string(t);
                bool active = (activeTab_ == t);
                bool hov = baseInteractive && (hoveredId_ == tid);
                Gdiplus::RectF trc(Sf(12), ty, sideW - Sf(24), Sf(34));
                if (active) {
                    FillRound(g, trc, Sf(7), Gdiplus::Color(255, 16, 46, 38), Gdiplus::Color(255, 16, 185, 129));
                } else if (hov) {
                    FillRound(g, trc, Sf(7), Gdiplus::Color(255, 28, 34, 48), Gdiplus::Color(0, 0, 0, 0), 0.0f);
                }
                DrawText(g, lbl, Gdiplus::RectF(trc.X + Sf(14), trc.Y, trc.Width - Sf(20), trc.Height),
                         11.8f, active ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                         active ? Gdiplus::Color(255, 52, 211, 153) : Gdiplus::Color(255, 186, 198, 220));
                if (baseInteractive) {
                    hits_.push_back({ { (LONG)trc.X, (LONG)trc.Y, (LONG)(trc.X + trc.Width), (LONG)(trc.Y + trc.Height) }, tid });
                }
            };

            static const char* kTabs[] = { "General", "Detection", "Notifications", "Ignore List", "Hotkeys" };
            float tabY = Sf(20);
            for (int t = 0; t < 5; ++t) {
                drawTab(t, kTabs[t], tabY);
                tabY += Sf(40);
            }
            float aboutTabY = (float)h - Sf(104);
            g.DrawLine(&divPen, Sf(16), aboutTabY - Sf(10), sideW - Sf(16), aboutTabY - Sf(10));
            drawTab(5, "About", aboutTabY);

            // Right content area
            float cx = sideW + Sf(22);
            float cw = (float)w - sideW - Sf(44);
            float cy = Sf(20);

            if (activeTab_ == 0) {
                DrawText(g, "General Preferences", Gdiplus::RectF(cx, cy, cw, Sf(22)),
                         13.5f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 240, 244, 252));
                cy += Sf(34);

                static const char* kMinNames[] = {
                    "Normal — Minimize to Windows taskbar",
                    "Mini HUD — Compact floating FPS bar",
                    "Micro Pill — Ultra-tiny corner overlay",
                    "System Tray — Hide quietly to tray icon"
                };
                static const char* kOpNames[] = {
                    "100% — Solid dark panel (no transparency)",
                    "85% — Light glass (subtle see-through)",
                    "70% — Medium glass (translucent overlay)",
                    "55% — Clear glass (minimal obstruction)"
                };

                DrawDropdownRow(g, cx, cy, cw, "min_act", "On Minimize:",
                                kMinNames[std::clamp((int)draft_.minimizeAction, 0, 3)], baseInteractive);
                cy += Sf(42);
                DrawDropdownRow(g, cx, cy, cw, "opacity", "Glass Opacity:",
                                kOpNames[std::clamp(draft_.opacityIdx, 0, 3)], baseInteractive);
                cy += Sf(48);

                DrawCheckboxRow(g, cx, cy, cw, "pin", draft_.alwaysOnTop,
                                "Always on Top (Pin above other windows)", baseInteractive);
                cy += Sf(34);
                DrawCheckboxRow(g, cx, cy, cw, "ghost", draft_.clickThrough,
                                "Ghost Mode — Click-Through Overlay", baseInteractive);
                cy += Sf(42);

                DrawText(g, "Startup Behavior", Gdiplus::RectF(cx, cy, cw, Sf(18)),
                         11.2f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 148, 166, 194));
                cy += Sf(26);
                DrawCheckboxRow(g, cx, cy, cw, "start_win", draft_.startWithWindows,
                                "Start FramePulse automatically with Windows", baseInteractive);
                cy += Sf(34);
                DrawCheckboxRow(g, cx, cy, cw, "start_tray", draft_.startMinimizedTray,
                                "Start minimized quietly to System Tray", baseInteractive);
            } else if (activeTab_ == 1) {
                DrawText(g, "Frame Pacing & Stutter Detection", Gdiplus::RectF(cx, cy, cw, Sf(22)),
                         13.5f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 240, 244, 252));
                cy += Sf(34);

                static const char* kSensNames[] = {
                    "Standard — Balanced (everyday gaming)",
                    "Competitive — Sensitive (catches small hitches)",
                    "Severe Only — Major freezes only (40ms+)"
                };
                static const char* kWarmNames[] = {
                    "Off — Start detecting right away",
                    "15 sec — Skip launch & menu hitches (recommended)",
                    "30 sec — Skip slow shader / anti-cheat starts"
                };
                static const char* kCoolNames[] = {
                    "Fast — 2 sec between repeat alerts",
                    "Normal — 4 sec (recommended)",
                    "Calm — 8 sec (less card & toast spam)"
                };

                DrawDropdownRow(g, cx, cy, cw, "sens", "Stutter Sensitivity:",
                                kSensNames[std::clamp(draft_.sensitivity, 0, 2)], baseInteractive);
                cy += Sf(40);
                DrawDropdownRow(g, cx, cy, cw, "warmup", "Startup Warmup:",
                                kWarmNames[std::clamp(draft_.warmupGraceIdx, 0, 2)], baseInteractive);
                cy += Sf(40);
                DrawDropdownRow(g, cx, cy, cw, "cooldown", "Alert Cooldown:",
                                kCoolNames[std::clamp(draft_.alertCooldownIdx, 0, 2)], baseInteractive);
                cy += Sf(46);

                DrawCheckboxRow(g, cx, cy, cw, "sup_load", draft_.suppressLoading,
                                "Suppress Loading / Transition Stutters (Map loads)", baseInteractive);
                cy += Sf(32);
                DrawCheckboxRow(g, cx, cy, cw, "judder", draft_.judderEnabled,
                                "Enable Judder Detection (Uneven frame pacing)", baseInteractive);
                cy += Sf(32);
                DrawCheckboxRow(g, cx, cy, cw, "ign_unfoc", draft_.ignoreUnfocused,
                                "Ignore Alt-Tab / Unfocused Game Spikes", baseInteractive);
                cy += Sf(32);
                DrawCheckboxRow(g, cx, cy, cw, "auto_rst", draft_.autoResetOnSwitch,
                                "Auto-Reset Session & Baseline on Game Switch", baseInteractive);
            } else if (activeTab_ == 2) {
                DrawText(g, "In-Game Notifications", Gdiplus::RectF(cx, cy, cw, Sf(22)),
                         13.5f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 240, 244, 252));
                cy += Sf(34);

                static const char* kToastNames[] = {
                    "Top-Right — Popup in top-right corner",
                    "Top-Left — Popup in top-left corner",
                    "Bottom-Right — Popup in bottom-right corner",
                    "Bottom-Left — Popup in bottom-left corner",
                    "Off — Disable in-game popup alerts"
                };
                static const char* kDurNames[] = {
                    "Short — 3 seconds on screen",
                    "Normal — 5 seconds on screen",
                    "Long — 8 seconds on screen"
                };
                static const char* kFiltNames[] = {
                    "All Alerts — Warnings & critical freezes",
                    "Critical Only — Severe freezes & major drops"
                };

                float testW = Sf(68);
                DrawDropdownRow(g, cx, cy, cw - testW - Sf(8), "toast", "In-Game OSD Toast:",
                                kToastNames[std::clamp(draft_.toastCorner, 0, 4)], baseInteractive);
                Gdiplus::RectF testRc(cx + cw - testW, cy, testW, Sf(30));
                DrawPillButton(g, testRc, "test_toast", "Test", true, false, baseInteractive);
                cy += Sf(42);
                DrawDropdownRow(g, cx, cy, cw, "toast_dur", "Toast Duration:",
                                kDurNames[std::clamp(draft_.toastDurationIdx, 0, 2)], baseInteractive);
                cy += Sf(42);
                DrawDropdownRow(g, cx, cy, cw, "toast_filt", "Toast Filter:",
                                kFiltNames[std::clamp(draft_.toastFilterIdx, 0, 1)], baseInteractive);
                cy += Sf(48);

                DrawText(g, "Popups appear briefly in your chosen corner when a non-ignored",
                         Gdiplus::RectF(cx, cy, cw, Sf(18)), 10.6f, Gdiplus::FontStyleRegular,
                         Gdiplus::Color(255, 148, 162, 188));
                DrawText(g, "stutter or FPS drop is detected while playing a game.",
                         Gdiplus::RectF(cx, cy + Sf(19), cw, Sf(18)), 10.6f, Gdiplus::FontStyleRegular,
                         Gdiplus::Color(255, 148, 162, 188));
            } else if (activeTab_ == 3) {
                float boxH = Sf(134);
                DrawListBoxSection(
                    g, cx, cy, cw, boxH,
                    "Ignored Apps List", "Background apps won't lower grade",
                    draft_.ignoredApps, selAppIdx_, appScroll_,
                    "app_row_", "add_app", "rem_app",
                    "No ignored apps yet — click + Add to select an app",
                    appBoxRc_, baseInteractive);

                cy += Sf(25) + boxH + Sf(44);
                DrawListBoxSection(
                    g, cx, cy, cw, boxH,
                    "Ignored Error List", "Alert types won't lower grade",
                    draft_.ignoredErrors, selErrIdx_, errScroll_,
                    "err_row_", "add_err", "rem_err",
                    "No ignored errors yet — click + Add to select an error type",
                    errBoxRc_, baseInteractive);
            } else if (activeTab_ == 4) {
                DrawText(g, "Global In-Game Hotkeys", Gdiplus::RectF(cx, cy, cw, Sf(22)),
                         13.5f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 240, 244, 252));
                cy += Sf(34);

                DrawCheckboxRow(g, cx, cy, cw, "hk_en", draft_.hotkeysEnabled,
                                "Enable Global Hotkeys (works while inside any game)", baseInteractive);
                cy += Sf(42);

                static const char* kHkHud[]   = { "Ctrl + Alt + M", "Ctrl + Shift + M", "Alt + F9",  "Disabled" };
                static const char* kHkGhost[] = { "Ctrl + Alt + T", "Ctrl + Shift + T", "Alt + F10", "Disabled" };
                static const char* kHkBase[]  = { "Ctrl + Alt + B", "Ctrl + Shift + B", "Alt + F11", "Disabled" };
                static const char* kHkReset[] = { "Ctrl + Alt + R", "Ctrl + Shift + R", "Alt + F12", "Disabled" };

                bool hkInt = baseInteractive && draft_.hotkeysEnabled;
                DrawDropdownRow(g, cx, cy, cw, "hk_hud",   "Cycle HUD Mode:",
                                kHkHud[std::clamp(draft_.hkHudIdx, 0, 3)], hkInt);
                cy += Sf(42);
                DrawDropdownRow(g, cx, cy, cw, "hk_ghost", "Toggle Ghost Mode:",
                                kHkGhost[std::clamp(draft_.hkGhostIdx, 0, 3)], hkInt);
                cy += Sf(42);
                DrawDropdownRow(g, cx, cy, cw, "hk_base",  "Capture Baseline:",
                                kHkBase[std::clamp(draft_.hkBaseIdx, 0, 3)], hkInt);
                cy += Sf(42);
                DrawDropdownRow(g, cx, cy, cw, "hk_reset", "Reset Session:",
                                kHkReset[std::clamp(draft_.hkResetIdx, 0, 3)], hkInt);
                cy += Sf(46);

                DrawText(g, "Tip: Use Capture Baseline in-game to compare FPS before and after",
                         Gdiplus::RectF(cx, cy, cw, Sf(18)), 10.6f, Gdiplus::FontStyleRegular,
                         Gdiplus::Color(255, 148, 162, 188));
                DrawText(g, "changing graphics settings without Alt-Tabbing.",
                         Gdiplus::RectF(cx, cy + Sf(19), cw, Sf(18)), 10.6f, Gdiplus::FontStyleRegular,
                         Gdiplus::Color(255, 148, 162, 188));
            } else {
                DrawText(g, "About FramePulse", Gdiplus::RectF(cx, cy, cw, Sf(22)),
                         13.5f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 240, 244, 252));
                cy += Sf(34);

                // Brand banner card
                Gdiplus::RectF heroRc(cx, cy, cw, Sf(78));
                FillRound(g, heroRc, Sf(10), Gdiplus::Color(255, 20, 26, 38), Gdiplus::Color(255, 42, 54, 76));

                // Draw mini vector pulse badge inside hero card
                Gdiplus::RectF icoRc(heroRc.X + Sf(16), heroRc.Y + Sf(15), Sf(48), Sf(48));
                FillRound(g, icoRc, Sf(11), Gdiplus::Color(255, 12, 18, 30), Gdiplus::Color(255, 56, 189, 248), 1.3f);
                Gdiplus::Pen pulsePen(Gdiplus::Color(255, 45, 212, 191), Sf(2.4f));
                pulsePen.SetStartCap(Gdiplus::LineCapRound);
                pulsePen.SetEndCap(Gdiplus::LineCapRound);
                pulsePen.SetLineJoin(Gdiplus::LineJoinRound);
                float ix = icoRc.X, iy = icoRc.Y, is = icoRc.Width;
                Gdiplus::PointF pPts[6] = {
                    Gdiplus::PointF(ix + is * 0.14f, iy + is * 0.52f),
                    Gdiplus::PointF(ix + is * 0.34f, iy + is * 0.52f),
                    Gdiplus::PointF(ix + is * 0.44f, iy + is * 0.24f),
                    Gdiplus::PointF(ix + is * 0.56f, iy + is * 0.78f),
                    Gdiplus::PointF(ix + is * 0.66f, iy + is * 0.52f),
                    Gdiplus::PointF(ix + is * 0.86f, iy + is * 0.52f)
                };
                g.DrawLines(&pulsePen, pPts, 6);

                DrawText(g, "FramePulse v5", Gdiplus::RectF(icoRc.X + is + Sf(16), heroRc.Y + Sf(14), cw - Sf(96), Sf(24)),
                         15.5f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 240, 244, 252));
                DrawText(g, "Universal Live FPS, Frametime Pacing & ETW Stutter Diagnostics",
                         Gdiplus::RectF(icoRc.X + is + Sf(16), heroRc.Y + Sf(40), cw - Sf(96), Sf(20)),
                         10.8f, Gdiplus::FontStyleRegular, Gdiplus::Color(255, 148, 166, 194));
                cy += Sf(92);

                // Live Engine & Hardware Status Card
                Gdiplus::RectF statRc(cx, cy, cw, Sf(142));
                FillRound(g, statRc, Sf(9), Gdiplus::Color(255, 18, 22, 33), Gdiplus::Color(255, 38, 48, 66));

                auto drawInfoRow = [&](float ry, const char* k, const std::string& v, Gdiplus::Color vc) {
                    DrawText(g, k, Gdiplus::RectF(statRc.X + Sf(14), ry, Sf(145), Sf(24)),
                             10.8f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 148, 162, 188));
                    DrawText(g, v, Gdiplus::RectF(statRc.X + Sf(162), ry, statRc.Width - Sf(176), Sf(24)),
                             10.8f, Gdiplus::FontStyleRegular, vc);
                };

                char hzTxt[64]{};
                double targetMs = 1000.0 / (double)std::max(30, draft_.aboutMonitorHz);
                snprintf(hzTxt, sizeof(hzTxt), "%d Hz (%.1f ms frame budget)", draft_.aboutMonitorHz, targetMs);

                drawInfoRow(statRc.Y + Sf(14), "ETW Engine:",
                            draft_.aboutEtwStatus.empty() ? "Active (Universal Present Hooks)" : draft_.aboutEtwStatus,
                            Gdiplus::Color(255, 52, 211, 153));
                drawInfoRow(statRc.Y + Sf(44), "GPU Telemetry:",
                            draft_.aboutGpuName.empty() ? "Auto-Detected" : draft_.aboutGpuName,
                            Gdiplus::Color(255, 224, 232, 246));
                drawInfoRow(statRc.Y + Sf(74), "Display Target:", hzTxt,
                            Gdiplus::Color(255, 56, 189, 248));
                drawInfoRow(statRc.Y + Sf(104), "Diagnostics Core:",
                            "18 Lean Root-Cause Rules (DirectX / Vulkan / OpenGL)",
                            Gdiplus::Color(255, 224, 232, 246));
                cy += Sf(158);

                bool copied = (GetTickCount64() < specsCopiedUntil_);
                Gdiplus::RectF cfgRc(cx, cy, Sf(164), Sf(34));
                Gdiplus::RectF cpyRc(cx + Sf(176), cy, Sf(154), Sf(34));
                DrawPillButton(g, cfgRc, "open_cfg", "Open Config Folder", true, false, baseInteractive);
                DrawPillButton(g, cpyRc, "copy_specs", copied ? "Copied!" : "Copy System Info", true, copied, baseInteractive);
            }

            // Bottom Footer Bar
            float footY = (float)h - Sf(48);
            g.DrawLine(&divPen, sideW, footY - Sf(10), (float)w, footY - Sf(10));

            Gdiplus::RectF rstRc(Sf(16), footY, Sf(124), Sf(34));
            DrawPillButton(g, rstRc, "reset", "Reset Defaults", true, false, baseInteractive);

            float okW = Sf(116);
            float canW = Sf(92);
            Gdiplus::RectF okRc((float)w - Sf(22) - okW, footY, okW, Sf(34));
            Gdiplus::RectF canRc(okRc.X - Sf(10) - canW, footY, canW, Sf(34));
            DrawPillButton(g, canRc, "cancel", "Cancel", true, false, baseInteractive);
            DrawPillButton(g, okRc, "save", "Save & Apply", true, true, baseInteractive);

            // Overlays drawn on top (with their own interactive hitboxes)
            if (!dd_.id.empty()) {
                DrawDropdownOverlay(g, w, h);
            }
            if (pickerMode_ != PickerMode::None) {
                DrawPickerOverlay(g, w, h);
            }
        }

        BitBlt(hdc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
        EndPaint(hwnd, &ps);
    }

    void OpenDropdown(const std::string& id, RECT anchor, const std::vector<std::string>& opts, int selIdx) {
        dd_.id = id;
        dd_.anchorRc = anchor;
        dd_.options = opts;
        dd_.selectedIdx = selIdx;
    }

    void OpenAppPicker() {
        pickerMode_ = PickerMode::Apps;
        pickerItems_.clear();
        pickerQuery_.clear();
        pickerScroll_ = 0;

        // 1. Detected spiking background apps (excluding system noise & already ignored)
        for (const auto& app : draft_.detectedBgApps) {
            if (IsSystemNoiseProcess(app)) continue;
            if (ContainsI(draft_.ignoredApps, app)) continue;
            pickerItems_.push_back({ app, true, false });
        }

        // 2. Currently running non-system user apps
        auto running = EnumRunningUserApps();
        for (const auto& app : running) {
            if (ContainsI(draft_.ignoredApps, app)) continue;
            bool dup = false;
            for (const auto& e : pickerItems_) {
                if (EqI(e.name, app)) { dup = true; break; }
            }
            if (!dup) pickerItems_.push_back({ app, false, false });
        }
    }

    void OpenErrorPicker() {
        pickerMode_ = PickerMode::Errors;
        pickerItems_.clear();
        pickerQuery_.clear();
        pickerScroll_ = 0;

        for (const auto& tag : draft_.allErrorTags) {
            if (ContainsI(draft_.ignoredErrors, tag)) continue;
            pickerItems_.push_back({ tag, false, false });
        }
    }

    void ApplyDropdownPick(int idx) {
        if (dd_.id == "min_act") draft_.minimizeAction = (MinimizeAction)idx;
        else if (dd_.id == "opacity") draft_.opacityIdx = idx;
        else if (dd_.id == "toast") draft_.toastCorner = idx;
        else if (dd_.id == "toast_dur") draft_.toastDurationIdx = idx;
        else if (dd_.id == "toast_filt") draft_.toastFilterIdx = idx;
        else if (dd_.id == "sens") draft_.sensitivity = idx;
        else if (dd_.id == "warmup") draft_.warmupGraceIdx = idx;
        else if (dd_.id == "cooldown") draft_.alertCooldownIdx = idx;
        else if (dd_.id == "hk_hud") draft_.hkHudIdx = idx;
        else if (dd_.id == "hk_ghost") draft_.hkGhostIdx = idx;
        else if (dd_.id == "hk_base") draft_.hkBaseIdx = idx;
        else if (dd_.id == "hk_reset") draft_.hkResetIdx = idx;
        dd_.id.clear();
        dd_.options.clear();
    }

    void HandleClick(HWND hwnd, const std::string& id, RECT rc) {
        if (id.rfind("dd_opt_", 0) == 0) {
            ApplyDropdownPick(std::stoi(id.substr(7)));
            InvalidateRect(hwnd, NULL, FALSE);
            return;
        }
        if (id == "pk_close" || id == "pk_cancel") {
            CloseOverlays();
            InvalidateRect(hwnd, NULL, FALSE);
            return;
        }
        if (id.rfind("pk_row_", 0) == 0) {
            int idx = std::stoi(id.substr(7));
            if (idx >= 0 && idx < (int)pickerItems_.size()) {
                pickerItems_[idx].checked = !pickerItems_[idx].checked;
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return;
        }
        if (id == "pk_confirm") {
            if (pickerMode_ == PickerMode::Apps) {
                for (const auto& e : pickerItems_) {
                    if (e.checked && !ContainsI(draft_.ignoredApps, e.name)) {
                        draft_.ignoredApps.push_back(e.name);
                        selAppIdx_ = (int)draft_.ignoredApps.size() - 1;
                    }
                }
            } else if (pickerMode_ == PickerMode::Errors) {
                for (const auto& e : pickerItems_) {
                    if (e.checked && !ContainsI(draft_.ignoredErrors, e.name)) {
                        draft_.ignoredErrors.push_back(e.name);
                        selErrIdx_ = (int)draft_.ignoredErrors.size() - 1;
                    }
                }
            }
            CloseOverlays();
            InvalidateRect(hwnd, NULL, FALSE);
            return;
        }

        if (id.rfind("tab_", 0) == 0) {
            activeTab_ = std::clamp(std::stoi(id.substr(4)), 0, 5);
        } else if (id == "min_act") {
            OpenDropdown("min_act", rc, {
                "Normal — Minimize to Windows taskbar",
                "Mini HUD — Compact floating FPS bar",
                "Micro Pill — Ultra-tiny corner overlay",
                "System Tray — Hide quietly to tray icon"
            }, (int)draft_.minimizeAction);
        } else if (id == "opacity") {
            OpenDropdown("opacity", rc, {
                "100% — Solid dark panel (no transparency)",
                "85% — Light glass (subtle see-through)",
                "70% — Medium glass (translucent overlay)",
                "55% — Clear glass (minimal obstruction)"
            }, draft_.opacityIdx);
        } else if (id == "toast") {
            OpenDropdown("toast", rc, {
                "Top-Right — Popup in top-right corner",
                "Top-Left — Popup in top-left corner",
                "Bottom-Right — Popup in bottom-right corner",
                "Bottom-Left — Popup in bottom-left corner",
                "Off — Disable in-game popup alerts"
            }, draft_.toastCorner);
        } else if (id == "test_toast") {
            if (onTestToast_) onTestToast_(draft_.toastCorner, draft_.toastDurationIdx);
        } else if (id == "toast_dur") {
            OpenDropdown("toast_dur", rc, {
                "Short — 3 seconds on screen",
                "Normal — 5 seconds on screen",
                "Long — 8 seconds on screen"
            }, draft_.toastDurationIdx);
        } else if (id == "toast_filt") {
            OpenDropdown("toast_filt", rc, {
                "All Alerts — Warnings & critical freezes",
                "Critical Only — Severe freezes & major drops"
            }, draft_.toastFilterIdx);
        } else if (id == "sens") {
            OpenDropdown("sens", rc, {
                "Standard — Balanced (everyday gaming)",
                "Competitive — Sensitive (catches small hitches)",
                "Severe Only — Major freezes only (40ms+)"
            }, draft_.sensitivity);
        } else if (id == "warmup") {
            OpenDropdown("warmup", rc, {
                "Off — Start detecting right away",
                "15 sec — Skip launch & menu hitches (recommended)",
                "30 sec — Skip slow shader / anti-cheat starts"
            }, draft_.warmupGraceIdx);
        } else if (id == "cooldown") {
            OpenDropdown("cooldown", rc, {
                "Fast — 2 sec between repeat alerts",
                "Normal — 4 sec (recommended)",
                "Calm — 8 sec (less card & toast spam)"
            }, draft_.alertCooldownIdx);
        } else if (id == "hk_hud") {
            OpenDropdown("hk_hud", rc, { "Ctrl + Alt + M", "Ctrl + Shift + M", "Alt + F9", "Disabled" }, draft_.hkHudIdx);
        } else if (id == "hk_ghost") {
            OpenDropdown("hk_ghost", rc, { "Ctrl + Alt + T", "Ctrl + Shift + T", "Alt + F10", "Disabled" }, draft_.hkGhostIdx);
        } else if (id == "hk_base") {
            OpenDropdown("hk_base", rc, { "Ctrl + Alt + B", "Ctrl + Shift + B", "Alt + F11", "Disabled" }, draft_.hkBaseIdx);
        } else if (id == "hk_reset") {
            OpenDropdown("hk_reset", rc, { "Ctrl + Alt + R", "Ctrl + Shift + R", "Alt + F12", "Disabled" }, draft_.hkResetIdx);
        } else if (id == "pin") {
            draft_.alwaysOnTop = !draft_.alwaysOnTop;
        } else if (id == "ghost") {
            draft_.clickThrough = !draft_.clickThrough;
        } else if (id == "start_win") {
            draft_.startWithWindows = !draft_.startWithWindows;
        } else if (id == "start_tray") {
            draft_.startMinimizedTray = !draft_.startMinimizedTray;
        } else if (id == "sup_load") {
            draft_.suppressLoading = !draft_.suppressLoading;
        } else if (id == "judder") {
            draft_.judderEnabled = !draft_.judderEnabled;
        } else if (id == "ign_unfoc") {
            draft_.ignoreUnfocused = !draft_.ignoreUnfocused;
        } else if (id == "auto_rst") {
            draft_.autoResetOnSwitch = !draft_.autoResetOnSwitch;
        } else if (id == "hk_en") {
            draft_.hotkeysEnabled = !draft_.hotkeysEnabled;
        } else if (id == "open_cfg") {
            if (!draft_.aboutConfigDir.empty()) {
                ShellExecuteW(NULL, L"open", draft_.aboutConfigDir.c_str(), NULL, NULL, SW_SHOWNORMAL);
            }
        } else if (id == "copy_specs") {
            if (!draft_.aboutSpecsCopyText.empty() && OpenClipboard(hwnd)) {
                EmptyClipboard();
                std::wstring wtxt = ToWide(draft_.aboutSpecsCopyText);
                HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, (wtxt.size() + 1) * sizeof(wchar_t));
                if (hMem) {
                    void* dst = GlobalLock(hMem);
                    if (dst) {
                        memcpy(dst, wtxt.c_str(), (wtxt.size() + 1) * sizeof(wchar_t));
                        GlobalUnlock(hMem);
                        SetClipboardData(CF_UNICODETEXT, hMem);
                    }
                }
                CloseClipboard();
                specsCopiedUntil_ = GetTickCount64() + 1600;
            }
        } else if (id.rfind("app_row_", 0) == 0) {
            selAppIdx_ = std::stoi(id.substr(8));
        } else if (id.rfind("err_row_", 0) == 0) {
            selErrIdx_ = std::stoi(id.substr(8));
        } else if (id == "add_app") {
            OpenAppPicker();
        } else if (id == "rem_app") {
            if (selAppIdx_ >= 0 && selAppIdx_ < (int)draft_.ignoredApps.size()) {
                draft_.ignoredApps.erase(draft_.ignoredApps.begin() + selAppIdx_);
                if (selAppIdx_ >= (int)draft_.ignoredApps.size()) selAppIdx_ = (int)draft_.ignoredApps.size() - 1;
            }
        } else if (id == "add_err") {
            OpenErrorPicker();
        } else if (id == "rem_err") {
            if (selErrIdx_ >= 0 && selErrIdx_ < (int)draft_.ignoredErrors.size()) {
                draft_.ignoredErrors.erase(draft_.ignoredErrors.begin() + selErrIdx_);
                if (selErrIdx_ >= (int)draft_.ignoredErrors.size()) selErrIdx_ = (int)draft_.ignoredErrors.size() - 1;
            }
        } else if (id == "reset") {
            auto keepDet = draft_.detectedBgApps;
            auto keepTags = draft_.allErrorTags;
            auto keepEtw = draft_.aboutEtwStatus;
            auto keepGpu = draft_.aboutGpuName;
            int keepHz   = draft_.aboutMonitorHz;
            auto keepDir = draft_.aboutConfigDir;
            auto keepSpc = draft_.aboutSpecsCopyText;
            draft_ = FramePulseSettings{};
            draft_.detectedBgApps = keepDet;
            draft_.allErrorTags = keepTags;
            draft_.aboutEtwStatus = keepEtw;
            draft_.aboutGpuName = keepGpu;
            draft_.aboutMonitorHz = keepHz;
            draft_.aboutConfigDir = keepDir;
            draft_.aboutSpecsCopyText = keepSpc;
            selAppIdx_ = -1;
            selErrIdx_ = -1;
            appScroll_ = 0;
            errScroll_ = 0;
        } else if (id == "cancel") {
            DestroyWindow(hwnd);
            return;
        } else if (id == "save") {
            if (onApply_) onApply_(draft_);
            DestroyWindow(hwnd);
            return;
        }
        InvalidateRect(hwnd, NULL, FALSE);
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        SettingsWindow* self = (SettingsWindow*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (msg == WM_NCCREATE) {
            auto* cs = (CREATESTRUCTW*)lp;
            self = (SettingsWindow*)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
            return TRUE;
        }
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

        switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            self->Paint(hwnd);
            return 0;
        case WM_MOUSEMOVE: {
            if (!self->tracking_) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                self->tracking_ = true;
            }
            POINT pt{ (short)LOWORD(lp), (short)HIWORD(lp) };
            std::string next;
            for (const auto& hb : self->hits_) {
                if (PtInRect(&hb.rc, pt)) { next = hb.id; break; }
            }
            if (next != self->hoveredId_) {
                self->hoveredId_ = next;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            self->tracking_ = false;
            if (!self->hoveredId_.empty()) {
                self->hoveredId_.clear();
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && !self->hoveredId_.empty()) {
                SetCursor(LoadCursor(NULL, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            int step = (delta > 0) ? -1 : 1;
            POINT pt{ (short)LOWORD(lp), (short)HIWORD(lp) };
            ScreenToClient(hwnd, &pt);
            if (self->pickerMode_ != PickerMode::None) {
                if (PtInRect(&self->pickerListRc_, pt)) {
                    self->pickerScroll_ = std::max(0, self->pickerScroll_ + step);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            } else if (self->dd_.id.empty()) {
                if (PtInRect(&self->appBoxRc_, pt)) {
                    self->appScroll_ = std::max(0, self->appScroll_ + step);
                    InvalidateRect(hwnd, NULL, FALSE);
                } else if (PtInRect(&self->errBoxRc_, pt)) {
                    self->errScroll_ = std::max(0, self->errScroll_ + step);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT pt{ (short)LOWORD(lp), (short)HIWORD(lp) };
            for (const auto& hb : self->hits_) {
                if (PtInRect(&hb.rc, pt)) {
                    self->HandleClick(hwnd, hb.id, hb.rc);
                    return 0;
                }
            }
            // Clicking outside an open dropdown or picker card closes it
            if (!self->dd_.id.empty() && !PtInRect(&self->dd_.menuRc, pt)) {
                self->dd_.id.clear();
                self->dd_.options.clear();
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (self->pickerMode_ != PickerMode::None && !PtInRect(&self->pickerCardRc_, pt)) {
                self->CloseOverlays();
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            return 0;
        }
        case WM_CHAR: {
            if (self->pickerMode_ != PickerMode::None) {
                wchar_t ch = (wchar_t)wp;
                if (ch == L'\b') {
                    if (!self->pickerQuery_.empty()) {
                        self->pickerQuery_.pop_back();
                        self->pickerScroll_ = 0;
                        InvalidateRect(hwnd, NULL, FALSE);
                    }
                } else if (ch >= 32 && ch < 127 && self->pickerQuery_.size() < 40) {
                    self->pickerQuery_.push_back((char)ch);
                    self->pickerScroll_ = 0;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            break;
        }
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                if (!self->dd_.id.empty() || self->pickerMode_ != PickerMode::None) {
                    self->CloseOverlays();
                    InvalidateRect(hwnd, NULL, FALSE);
                } else {
                    DestroyWindow(hwnd);
                }
                return 0;
            }
            break;
        case WM_DESTROY:
            self->ReleaseRenderCache();
            self->CloseOverlays();
            self->hwnd_ = NULL;
            self->hoveredId_.clear();
            self->tracking_ = false;
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};
