@echo off
rem T3 clean rebuild: build/ and managed_components/ removed before this run
set "IDF_PATH=C:\esp\v6.1\esp-idf"
set "IDF_PYTHON_ENV_PATH=C:\Espressif\tools\python\v6.1\venv"
set "ESP_IDF_VERSION=6.1"
set "PATH=C:\Espressif\tools\riscv32-esp-elf\esp-15.2.0_20251204\riscv32-esp-elf\bin;C:\Espressif\tools\cmake\3.30.2\bin;C:\Espressif\tools\ninja\1.12.1;%PATH%"
cd /d "D:\desktop\Graduation\MultimediaPlayer\firmware\player"
C:\Espressif\tools\python\v6.1\venv\Scripts\python.exe C:\esp\v6.1\esp-idf\tools\idf.py -B build build
echo IDF_EXIT=%ERRORLEVEL%
