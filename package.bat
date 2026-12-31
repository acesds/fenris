@echo off
setlocal

set ROOT=%~dp0
set ROOT=%ROOT:~0,-1%
set BIN_DIR=%ROOT%\build\bin\Release
set DIST_DIR=%ROOT%\dist

rem The version comes from the project() line in CMakeLists.txt.
set VERSION=
for /f "tokens=3" %%v in ('findstr /b /c:"project(fenris VERSION" "%ROOT%\CMakeLists.txt"') do set VERSION=%%v
if not defined VERSION (
    echo Could not read the version from CMakeLists.txt.
    exit /b 1
)

set NAME=fenris-%VERSION%-win-x64
set STAGE_DIR=%DIST_DIR%\%NAME%

call "%ROOT%\build.bat"
if errorlevel 1 exit /b 1

echo.
echo Packaging %NAME%...
if exist "%STAGE_DIR%" rmdir /s /q "%STAGE_DIR%"
if exist "%DIST_DIR%\%NAME%.zip" del /q "%DIST_DIR%\%NAME%.zip"
if exist "%DIST_DIR%\%NAME%.zip.sha256" del /q "%DIST_DIR%\%NAME%.zip.sha256"
mkdir "%STAGE_DIR%"
if errorlevel 1 exit /b 1

rem fenris.exe looks for both stubs next to itself, so all three ship together.
for %%f in (
    "%BIN_DIR%\fenris.exe"
    "%BIN_DIR%\fenris-stub.exe"
    "%BIN_DIR%\fenris-stub-noreloc.exe"
    "%ROOT%\README.md"
    "%ROOT%\LICENSE"
) do (
    copy /y "%%~f" "%STAGE_DIR%\" >nul || exit /b 1
)

cd /d "%DIST_DIR%"
if errorlevel 1 exit /b 1
cmake -E tar cf "%NAME%.zip" --format=zip "%NAME%"
if errorlevel 1 exit /b 1
cmake -E sha256sum "%NAME%.zip" > "%NAME%.zip.sha256"
if errorlevel 1 exit /b 1

echo.
echo Package ready: %DIST_DIR%\%NAME%.zip
type "%NAME%.zip.sha256"

endlocal
