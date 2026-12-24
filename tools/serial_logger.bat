@echo off
set "PY=C:\Espressif\tools\python\v6.1\venv\Scripts\python.exe"
"%PY%" "%~dp0serial_logger.py" %*
