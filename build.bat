@echo off
setlocal

set ROOT=%~dp0
set ROOT=%ROOT:~0,-1%
set BUILD_DIR=%ROOT%\build
set CONFIG=Release

echo Configuring CMake (clang-cl preset)...
cmake --preset clang -S "%ROOT%"
if errorlevel 1 exit /b %errorlevel%

echo Building %CONFIG%...
cmake --build "%BUILD_DIR%" --config %CONFIG%
if errorlevel 1 exit /b %errorlevel%

echo.
echo Build complete. Executables in: %BUILD_DIR%\bin\%CONFIG%\
echo (MSVC fallback: cmake --preset msvc, then cmake --build build-msvc --config Release)

endlocal
