@echo off
REM Build for Zhengchen AI Camera board (320x240 LCD + CAM). Separate build dir and sdkconfig.
set IDF_TOOLS_PATH=C:\Espressif
set IDF_PYTHON_ENV_PATH=C:\Espressif\python_env\idf6.0_py3.11_env
set IDF_PATH=C:\Espressif\frameworks\esp-idf-v6.0.2
set XTENSA_BIN=C:\Espressif\tools\xtensa-esp-elf\esp-15.2.0_20251204\xtensa-esp-elf\bin

cd /d %~dp0
call "%IDF_PATH%\export.bat" >nul 2>&1
set PATH=%XTENSA_BIN%;%PATH%
idf.py -B build_cam -D SDKCONFIG=sdkconfig.cam build
