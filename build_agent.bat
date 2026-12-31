@echo off
REM ---------------------------------------------------------------------------
REM xiaozhi-agent build script (Windows / ESP-IDF v6.0.x)
REM
REM Some ESP-IDF installer setups register a toolchain version that does not
REM match what IDF expects, so export.bat does not add xtensa to PATH.
REM We add it explicitly here. Adjust IDF_PATH / XTENSA_BIN if yours differ.
REM ---------------------------------------------------------------------------

set IDF_TOOLS_PATH=C:\Espressif
set IDF_PYTHON_ENV_PATH=C:\Espressif\python_env\idf6.0_py3.11_env
set IDF_PATH=C:\Espressif\frameworks\esp-idf-v6.0.2
set XTENSA_BIN=C:\Espressif\tools\xtensa-esp-elf\esp-15.2.0_20251204\xtensa-esp-elf\bin

cd /d %~dp0
if not exist "%IDF_PATH%\export.bat" (
    echo [ERROR] IDF not found: %IDF_PATH%
    exit /b 1
)

call "%IDF_PATH%\export.bat" >nul 2>&1
set PATH=%XTENSA_BIN%;%PATH%

where idf.py >nul 2>&1
if errorlevel 1 (
    echo [ERROR] idf.py not in PATH after export.bat
    exit /b 1
)

if "%1"=="" (
    echo usage: build_agent.bat [target]   e.g. build_agent.bat esp32s3
    exit /b 1
)

if exist build (
    echo [INFO] removing previous build directory
    rmdir /s /q build
)

idf.py set-target %1 || exit /b 1
idf.py build || exit /b 1
echo [OK] build finished
