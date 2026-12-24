<div align="center">

# FramePulse v5

### Live game performance telemetry, stutter diagnostics, and actionable PC health checks

[![Platform](https://img.shields.io/badge/Platform-Windows-0078D6?style=for-the-badge&logo=windows&logoColor=white)](https://github.com/theos007-sys/FramePulse)
[![Language](https://img.shields.io/badge/Language-C%2B%2B-00599C?style=for-the-badge&logo=cplusplus&logoColor=white)](https://github.com/theos007-sys/FramePulse)
[![Architecture](https://img.shields.io/badge/Build-x64-2ea44f?style=for-the-badge)](https://github.com/theos007-sys/FramePulse)

**FramePulse** is a standalone Windows monitor that turns live performance data into a clear, immediate picture of what is happening under the hood.

[**Download FramePulse.exe**](https://raw.githubusercontent.com/theos007-sys/FramePulse/main/FramePulse.exe)

</div>

---

## What it does

FramePulse tracks your gaming session, highlights frametime spikes, identifies likely CPU/GPU bottlenecks, and gives you plain-English context instead of a wall of numbers.

| Live telemetry | Diagnostic tools | Presentation |
|---|---|---|
| FPS and frametime curve | Session smoothness grades | Full dashboard |
| P50, P95, P99 and max frametimes | CPU vs. GPU bottleneck state | Compact mini HUD |
| CPU, GPU, RAM and thermal data | Stutter root-cause hints | Micro FPS pill |
| Active monitor refresh target | Pre-game PC readiness check | Adjustable glass effect |

## Highlights

- **Three-stage HUD:** switch with `Ctrl + Alt + M` between a full dashboard, mini HUD, and draggable FPS pill.
- **Ghost mode:** use `Ctrl + Alt + T` to make the overlay click-through.
- **Refresh-aware target:** compares live frametimes against the detected monitor refresh budget.
- **Useful percentile data:** see P50, P95, P99, and maximum frametimes at a glance.
- **Session grading:** track smoothness with S, A, B, C, or D grades.
- **Before/after comparison:** establish a baseline and compare the next session.
- **Smarter stutter filtering:** suppress loading, streaming, and Alt-Tab transition noise.
- **Export-ready reports:** copy a Discord/Reddit-friendly summary or structured JSON snapshot.
- **Persistent preferences:** window position and settings are stored in `framepulse.ini`.

## Quick start

1. Download `FramePulse.exe`.
2. Place it anywhere you want to keep its settings and output.
3. Run the executable.
4. Launch your game or benchmark.
5. Use `Ctrl + Alt + M` to cycle overlay modes.

Windows may display a SmartScreen warning for an unsigned executable. Verify the downloaded file and source before running it.

## Default controls

| Action | Shortcut |
|---|---|
| Cycle HUD mode | `Ctrl + Alt + M` |
| Toggle ghost click-through | `Ctrl + Alt + T` |
| Open preferences | Settings menu |

Exact shortcuts can be managed from the Settings menu.

## Build

FramePulse is a native C++17 Windows application using GDI+, PDH, ETW, and Windows system APIs.

A current x64 Windows build is included at [`FramePulse.exe`](FramePulse.exe).

For a local MinGW build:

```bat
build.bat
```

For an MSVC build, use the compiler command documented in [`build.bat`](build.bat).

## Project files

- `main.cpp` — application entry point and core UI
- `analyzer.h` — performance interpretation and diagnostics
- `etw_monitor.h` — Windows ETW monitoring
- `telemetry.h` — system and GPU telemetry
- `settings_window.h` — preferences interface
- `osd_toast.h` — overlay notifications
- `framepulse.ini` — saved preferences

## Privacy

FramePulse is designed for local desktop monitoring. Review the source before distributing builds and verify which telemetry providers and system information your build accesses.

## Contributing

Bug reports, feature requests, and pull requests are welcome. Include Windows version, GPU model, driver version, FramePulse mode, and steps to reproduce any issue.

<div align="center">

**Made for cleaner, faster, more informed gaming sessions.**

</div>
