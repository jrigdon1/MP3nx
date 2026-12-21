@echo off
setlocal
rem Drag your Metroid Prime 3: Corruption disc image onto this file, or double-click it and pick the image.
cd /d "%~dp0"
set "ISO=%~1"
if "%ISO%"=="" if not exist "SD\switch\prime3\disc\sys\main.dol" (
  for /f "usebackq delims=" %%F in (`powershell -NoProfile -Command "Add-Type -AssemblyName System.Windows.Forms; $d=New-Object System.Windows.Forms.OpenFileDialog; $d.Title='Your Metroid Prime 3: Corruption (USA) disc image'; $d.Filter='Wii disc images|*.iso;*.wbfs;*.rvz;*.wia;*.ciso;*.gcz|All files|*.*'; if($d.ShowDialog() -eq 'OK'){$d.FileName}"`) do set "ISO=%%F"
)
"%~dp0tools\python\bin\python3.exe" -I "%~dp0kit\build.py" "%ISO%"
echo.
pause
