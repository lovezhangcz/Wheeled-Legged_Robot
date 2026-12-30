@echo off
cd /d "%~dp0"
if not exist ".venv\Scripts\python.exe" (
    py -m venv .venv || goto failed
)
.venv\Scripts\python.exe -c "import PySide6.QtWidgets, miniaudio" 2>nul
if errorlevel 1 (
    .venv\Scripts\python.exe -m pip install -r brain\requirements.txt || goto failed
)
start "" ".venv\Scripts\pythonw.exe" -m brain.desktop
exit /b
:failed
echo WheelRobot setup failed. Please check Python and the network.
pause
exit /b 1
