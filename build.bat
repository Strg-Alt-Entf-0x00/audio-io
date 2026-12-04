@echo off
REM audio-io-1.0.0 build script
REM Windows-native only, MSVC required

setlocal enabledelayedexpansion
cd /d "%~dp0"
if errorlevel 1 (
    echo [ERROR] Could not switch to the project directory.
    exit /b 1
)

REM Parse arguments
set "BUILD_CONFIG=Release"
set "CLEAN_BUILD=0"

if /I "%~1"=="clean" (
    set "CLEAN_BUILD=1"
    shift
)

if /I "%~1"=="debug" (
    set "BUILD_CONFIG=Debug"
    shift
)

if not "%~1"=="" (
    echo Usage: %~nx0 [clean] [debug]
    exit /b 2
)

REM Clean old build if requested
if "%CLEAN_BUILD%"=="1" (
    echo [audio-io] Cleaning old build...
    for %%D in (build install package) do (
        if exist "%%D" (
            rmdir /s /q "%%D"
            if exist "%%D" (
                echo [ERROR] Could not remove %%D.
                exit /b 1
            )
        )
    )
    echo [audio-io] Clean complete.
    exit /b 0
)

where.exe cmake >nul 2>&1
if errorlevel 1 (
    echo [ERROR] CMake was not found in PATH.
    exit /b 1
)

where.exe cpack >nul 2>&1
if errorlevel 1 (
    echo [ERROR] CPack was not found in PATH.
    exit /b 1
)

echo ========================================
echo audio-io-1.0.0 Build System
echo ========================================
echo Configuration: %BUILD_CONFIG%
echo.

REM Create build and log directories
if not exist "build\" mkdir "build"
if errorlevel 1 (
    echo [ERROR] Could not create the build directory.
    exit /b 1
)
if not exist ".logs\" mkdir ".logs"
if errorlevel 1 (
    echo [ERROR] Could not create the log directory.
    exit /b 1
)

REM Timestamp for log file
for /f %%i in ('powershell -NoProfile -Command "Get-Date -Format yyyy-MM-dd_HH-mm-ss-fff"') do set "TS=%%i"
if not defined TS (
    echo [ERROR] Could not create a timestamp for the build log.
    exit /b 1
)
set "LOG=.logs\%TS%_build.log"

REM Configure CMake
echo [1/5] Configuring CMake...
echo [LOG] %LOG%
cmake -S . -B build -A x64 ^
    -DCMAKE_BUILD_TYPE=%BUILD_CONFIG% ^
    "-DCMAKE_INSTALL_PREFIX=%CD%\install" ^
    -DAUDIO_IO_BUILD_TESTS=ON ^
    -DAUDIO_IO_BUILD_TOOLS=ON ^
    -DAUDIO_IO_BUILD_EXAMPLES=ON > "%LOG%" 2>&1

if errorlevel 1 (
    echo [ERROR] CMake configuration failed. Check %LOG%
    exit /b 1
)

echo [OK] CMake configured

REM Build
echo.
echo [2/5] Building audio-io...
cmake --build build --config %BUILD_CONFIG% --parallel >> "%LOG%" 2>&1

if errorlevel 1 (
    echo [ERROR] Build failed. Check %LOG%
    exit /b 1
)

echo [OK] Build successful

REM Test
echo.
echo [3/5] Running tests...
ctest --test-dir build -C %BUILD_CONFIG% --output-on-failure >> "%LOG%" 2>&1

if errorlevel 1 (
    echo [ERROR] Tests failed. Check %LOG%
    exit /b 1
)

echo [OK] Tests passed

REM Install
echo.
echo [4/5] Installing to install\...
cmake --install build --config %BUILD_CONFIG% >> "%LOG%" 2>&1

if errorlevel 1 (
    echo [ERROR] Installation failed. Check %LOG%
    exit /b 1
)

echo [OK] Installation successful

REM Package
echo.
echo [5/5] Packaging ZIP archive...
if not exist package mkdir package
if errorlevel 1 (
    echo [ERROR] Could not create the package directory.
    exit /b 1
)
cpack --config build\CPackConfig.cmake -C %BUILD_CONFIG% -B "%CD%\package" >> "%LOG%" 2>&1

if errorlevel 1 (
    echo [ERROR] Packaging failed. Check %LOG%
    exit /b 1
)

echo [OK] Packaging successful

echo.
echo ========================================
echo BUILD COMPLETE
echo ========================================
echo Output: %CD%\install\
echo   - bin\audio-io.dll
echo   - lib\audio-io.lib
echo   - include\audio_io\*.h
echo Build Log: %LOG%
echo Package: %CD%\package\
echo ========================================

exit /b 0
