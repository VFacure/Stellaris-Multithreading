@echo off
rem Double-click to record hitches while you play: start Stellaris, play, press Ctrl+Alt+M after each hitch.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0stutter_record.ps1" %*
pause
