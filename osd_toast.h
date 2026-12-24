#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <gdiplus.h>
#include <string>
#include <algorithm>
#include "analyzer.h"

enum class ToastCorner {
    TopRight = 0,
    TopLeft = 1,
    BottomRight = 2,
    BottomLeft = 3,
    Off = 4
};

class OsdToastWindow {
public:
    bool Create(HINSTANCE hInst) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = ToastProc;
        wc.hInstance = hInst;
        wc.lpszClassName = L"FramePulseOsdToastWnd";
        RegisterClassExW(&wc);

        hwnd_ = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            wc.lpszClassName,
            L"",
            WS_POPUP,
            0, 0, 410, 70,
            NULL, NULL, hInst, this);

        return hwnd_ != NULL;
    }

    void Destroy() {
        if (hwnd_) {
            DestroyWindow(hwnd_);
            hwnd_ = NULL;
        }
    }

    void SetCorner(ToastCorner c) {
        corner_ = c;
        if (corner_ == ToastCorner::Off && hwnd_ && visible_) {
            visible_ = false;
            KillTimer(hwnd_, 1);
            ShowWindow(hwnd_, SW_HIDE);
        }
    }

    void CycleCorner() {
        int next = ((int)corner_ + 1) % 5;
        SetCorner((ToastCorner)next);
    }

    ToastCorner GetCorner() const { return corner_; }

    void SetDurationMs(ULONGLONG ms) { durationMs_ = std::clamp<ULONGLONG>(ms, 1500, 12000); }
    ULONGLONG GetDurationMs() const { return durationMs_; }

    void SetCriticalOnly(bool critOnly) { criticalOnly_ = critOnly; }
    bool GetCriticalOnly() const { return criticalOnly_; }

    std::string GetButtonLabel() const {
        switch (corner_) {
        case ToastCorner::TopRight:    return "Toast: TR";
        case ToastCorner::TopLeft:     return "Toast: TL";
        case ToastCorner::BottomRight: return "Toast: BR";
        case ToastCorner::BottomLeft:  return "Toast: BL";
        default:                       return "Toast: OFF";
        }
    }

    void ShowEvent(const DiagnosticEvent& ev, UINT dpi, bool isPreview = false) {
        if (!hwnd_ || corner_ == ToastCorner::Off) return;
        if (!isPreview && criticalOnly_ && ev.severity != Severity::Critical) return;
        current_ = ev;
        dpi_ = dpi >= 96 ? dpi : 96;
        showStartTick_ = GetTickCount64();
        visible_ = true;

        int w = MulDiv(410, (int)dpi_, 96);
        int h = MulDiv(70, (int)dpi_, 96);
        int margin = MulDiv(18, (int)dpi_, 96);

        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

        int x = work.right - w - margin;
        int y = work.top + margin;
        if (corner_ == ToastCorner::TopLeft) {
            x = work.left + margin; y = work.top + margin;
        } else if (corner_ == ToastCorner::BottomRight) {
            x = work.right - w - margin; y = work.bottom - h - margin;
        } else if (corner_ == ToastCorner::BottomLeft) {
            x = work.left + margin; y = work.bottom - h - margin;
        }

        SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetLayeredWindowAttributes(hwnd_, 0, 230, LWA_ALPHA);
        InvalidateRect(hwnd_, NULL, FALSE);
        SetTimer(hwnd_, 1, 80, NULL);
    }

private:
    HWND hwnd_ = NULL;
    ToastCorner corner_ = ToastCorner::TopRight;
    bool visible_ = false;
    UINT dpi_ = 96;
    ULONGLONG showStartTick_ = 0;
    ULONGLONG durationMs_ = 5000;
    bool criticalOnly_ = false;
    DiagnosticEvent current_;

    int S(int px) const { return MulDiv(px, (int)dpi_, 96); }

    static std::wstring ToWide(const std::string& s) {
        if (s.empty()) return L"";
        int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
        std::wstring w(n > 0 ? n - 1 : 0, 0);
        if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
        return w;
    }

    static void AddRoundRectPath(Gdiplus::GraphicsPath& path, Gdiplus::RectF r, float rad) {
        float d = rad * 2.0f;
        path.AddArc(r.X, r.Y, d, d, 180, 90);
        path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
        path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
        path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
        path.CloseFigure();
    }

    void Paint(HDC hdc, int w, int h) {
        HDC memDC = CreateCompatibleDC(hdc);
        HBITMAP memBmp = CreateCompatibleBitmap(hdc, w, h);
        HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

        Gdiplus::Graphics g(memDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

        g.Clear(Gdiplus::Color(255, 13, 17, 26));

        bool crit = (current_.severity == Severity::Critical);
        Gdiplus::Color accent = crit ? Gdiplus::Color(255, 239, 68, 68)
                                     : Gdiplus::Color(255, 245, 158, 11);

        Gdiplus::GraphicsPath cardPath;
        AddRoundRectPath(cardPath, Gdiplus::RectF(1.0f, 1.0f, (float)w - 2.0f, (float)h - 2.0f), (float)S(8));
        Gdiplus::SolidBrush bgBrush(Gdiplus::Color(255, 18, 23, 35));
        Gdiplus::Pen borderPen(accent, 1.5f);
        g.FillPath(&bgBrush, &cardPath);
        g.DrawPath(&borderPen, &cardPath);

        Gdiplus::SolidBrush barBrush(accent);
        g.FillRectangle(&barBrush, (float)S(4), (float)S(10), (float)S(4), (float)(h - S(20)));

        Gdiplus::FontFamily fam(L"Segoe UI");
        Gdiplus::Font titleFont(&fam, (float)S(12), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font bodyFont(&fam, (float)S(11), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush titleBrush(accent);
        Gdiplus::SolidBrush textBrush(Gdiplus::Color(255, 238, 242, 248));

        Gdiplus::StringFormat sf;
        sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

        std::wstring title = ToWide("STUTTER: " + current_.causeTag + "  (" + current_.timestamp + ")");
        std::wstring body  = ToWide(current_.summary);

        g.DrawString(title.c_str(), -1, &titleFont,
                     Gdiplus::RectF((float)S(16), (float)S(10), (float)(w - S(26)), (float)S(20)), &sf, &titleBrush);
        g.DrawString(body.c_str(), -1, &bodyFont,
                     Gdiplus::RectF((float)S(16), (float)S(34), (float)(w - S(26)), (float)S(24)), &sf, &textBrush);

        BitBlt(hdc, 0, 0, w, h, memDC, 0, 0, SRCCOPY);
        SelectObject(memDC, oldBmp);
        DeleteObject(memBmp);
        DeleteDC(memDC);
    }

    static LRESULT CALLBACK ToastProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        OsdToastWindow* self = (OsdToastWindow*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (msg == WM_NCCREATE) {
            auto* cs = (CREATESTRUCTW*)lp;
            self = (OsdToastWindow*)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
        }
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

        switch (msg) {
        case WM_TIMER: {
            ULONGLONG elapsed = GetTickCount64() - self->showStartTick_;
            ULONGLONG dur = self->durationMs_;
            ULONGLONG fadeStart = (dur > 900) ? (dur - 900) : (dur / 2);
            if (elapsed >= dur) {
                self->visible_ = false;
                KillTimer(hwnd, 1);
                ShowWindow(hwnd, SW_HIDE);
            } else if (elapsed > fadeStart) {
                double frac = 1.0 - (double)(elapsed - fadeStart) / (double)(dur - fadeStart);
                BYTE alpha = (BYTE)std::clamp((int)(230.0 * frac), 0, 230);
                SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
            }
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            if (rc.right > 0 && rc.bottom > 0) self->Paint(hdc, rc.right, rc.bottom);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY:
            KillTimer(hwnd, 1);
            self->visible_ = false;
            self->hwnd_ = NULL;
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};
