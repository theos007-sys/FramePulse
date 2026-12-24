@echo off
setlocal
echo Building FramePulse.exe v5 (Windows x64, GDI+)...
where x86_64-w64-mingw32-g++ >nul 2>&1
if %errorlevel%==0 (
    x86_64-w64-mingw32-windres -I src src\FramePulse.rc -O coff -o src\FramePulse.res
    x86_64-w64-mingw32-g++ -O2 -std=c++17 -mwindows -static -static-libgcc -static-libstdc++ ^
        src\main.cpp src\FramePulse.res -o FramePulse.exe ^
        -ladvapi32 -lpdh -lpsapi -lpowrprof -ldwmapi -lshell32 -lgdi32 -lgdiplus -luser32
    del /q src\FramePulse.res 2>nul
    echo Done: FramePulse.exe
    exit /b 0
)

where g++ >nul 2>&1
if %errorlevel%==0 (
    windres -I src src\FramePulse.rc -O coff -o src\FramePulse.res
    g++ -O2 -std=c++17 -mwindows -static -static-libgcc -static-libstdc++ ^
        src\main.cpp src\FramePulse.res -o FramePulse.exe ^
        -ladvapi32 -lpdh -lpsapi -lpowrprof -ldwmapi -lshell32 -lgdi32 -lgdiplus -luser32
    del /q src\FramePulse.res 2>nul
    echo Done: FramePulse.exe
    exit /b 0
)

echo MinGW g++ not found in PATH. Run FramePulse.exe directly, or compile with MSVC:
echo   cl /O2 /std:c++17 /EHsc src\main.cpp /Fe:FramePulse.exe advapi32.lib pdh.lib psapi.lib powrprof.lib dwmapi.lib shell32.lib gdi32.lib gdiplus.lib user32.lib /link /SUBSYSTEM:WINDOWS
pause
