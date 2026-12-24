# FramePulse v5 — Live Game FPS & Stutter Root-Cause Monitor

Standalone, zero-dependency Windows x64 `.exe` with **GDI+ anti-aliased dark-glass UI**, **3 overlay modes**, **6 live Windows ETW providers + NVIDIA NVML telemetry**, and beginner-friendly root-cause diagnostics.

## What's New in v5
- **Accurate GPU Thermal Detection**: Fixed false `[HOT]` warnings at 65–67°C caused by normal NVIDIA GPU Boost temperature-bin steps (`NVML_THROTTLE_SW_THERMAL`). True overheating now flags only on real thermal throttling (`>= 80°C` hardware cap or `>= 83°C` sustained), and the temp badge uses `<75°C` green / `75–83°C` amber / `>=84°C` red.
- **Loading / Transition Stutter Suppression**: Enabled by default—automatically ignores level-load freezes, heavy map-streaming spikes, and brief Alt-Tab focus transitions so loading screens don't spam alerts or lower your Session Grade.
- **Clean Dropdown Pickers (`Settings ▾`, `Toast ▾`, `Sens ▾`)**: Pick OSD toast corners, stutter sensitivity, loading-screen suppression, judder detection, Always-on-Top, Ghost Click-Through, or Reset Preferences directly from crisp popup menus.
- **Auto-Detected Monitor Target Line**: Reads your monitor's active refresh rate (e.g., `144Hz -> 6.9ms`, `165Hz -> 6.1ms`) and draws your real frametime budget line directly on the live curve.
- **Live Frametime Percentiles (`P50 / P95 / P99 / Max`)**: Displayed right in the frametime curve header so you can see both typical smoothness and tail-end spikes at a glance.
- **Pre-Game PC Ready Check**: While waiting for a game, automatically checks for background Windows Update (`TiWorker`), low `C:\` free space (`< 15 GB`), Battery Saver/battery power, and high idle RAM (`>= 78%`).
- **Plain-English `Copy Txt` + `JSON`**: Copy a clean, Discord/Reddit-ready text recap with **Copy Txt**, or a full structured snapshot with **JSON**.
- **Automatic Settings Persistence (`framepulse.ini`)**: Automatically saves and restores all preferences and window position next to `FramePulse.exe`.

## Core Features
- **Session Smoothness Grade (`S / A / B / C / D`)** & **Before / After Baseline Comparison (`Baseline`)**
- **Live CPU vs. GPU Bottleneck Bar** & **One-Click Windows Quick Fix Shortcuts**
- **3-Stage HUD Cycle (`Ctrl+Alt+M`)**: **Full Dashboard** → **Mini HUD** → **Draggable Micro FPS Pill**
- **Transparency (`Glass %`)** & **Ghost Click-Through (`Ctrl+Alt+T`)**.
