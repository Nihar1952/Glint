@echo off
set "EXE=%~dp0build\Release\Glint.exe"
if not exist "%EXE%" set "EXE=%~dp0build\Glint.exe"

if not exist "%EXE%" (
    echo Build Glint.exe first, then run this script again.
    pause
    exit /b 1
)

set "LINK=%APPDATA%\Microsoft\Windows\Start Menu\Programs\Glint.lnk"
powershell -NoProfile -Command "$ws = New-Object -ComObject WScript.Shell; $s = $ws.CreateShortcut($env:LINK); $s.TargetPath = $env:EXE; $s.WorkingDirectory = Split-Path $env:EXE; $s.Hotkey = 'CTRL+ALT+I'; $s.Save()"

echo Done! Press Ctrl + Alt + I anytime to launch or toggle Glint.
pause