@echo off
setlocal
title Farlink UI Preview - Flutter hot reload
cd /d "%~dp0"
set "FLUTTER_STORAGE_BASE_URL=https://storage.flutter-io.cn"
"%LOCALAPPDATA%\Programs\Python\Python313\python.exe" -X utf8 -u "workspace\apps\flutter\tool\run_windows_preview.py" "%CD%"
if errorlevel 1 pause
