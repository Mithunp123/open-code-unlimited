@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if not exist build mkdir build
cl.exe /nologo /std:c++20 /O2 /EHsc /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN ^
    /Fe:build\opencode_unlimited.exe ^
    src\main.cpp src\engine.cpp ^
    /link /SUBSYSTEM:WINDOWS ^
    ws2_32.lib iphlpapi.lib shell32.lib user32.lib gdi32.lib comctl32.lib ole32.lib dwmapi.lib advapi32.lib
endlocal
