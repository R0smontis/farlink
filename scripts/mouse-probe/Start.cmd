@echo off
setlocal
chcp 65001 >nul
pushd "%~dp0" || exit /b 1
echo Farlink 鼠标状态采集  ^|  仅本地记录  ^|  无需管理员权限
echo 1 桌面    2 播放器隐藏    3 第一人称游戏    4 普通游戏
echo 5 Alt 释放    6 切换窗口    7 多显示器    8 远控
choice /c 12345678 /n /m "选择场景 [1-8] "
set "scene=%errorlevel%"
choice /c 123 /n /m "时长 [1] 15 秒  [2] 30 秒  [3] 60 秒 "
set "seconds=15"
if errorlevel 2 set "seconds=30"
if errorlevel 3 set "seconds=60"
echo 请在 5 秒内切到测试窗口，完成后返回这里。
timeout /t 5 /nobreak >nul
powershell.exe -NoProfile -NonInteractive -Command "$ErrorActionPreference='Stop'; $before=@(Get-ChildItem -Directory -Filter 'Mouse-*').Name; & '.\MouseProbe.exe' $env:scene $env:seconds 250; if ($LASTEXITCODE) { exit $LASTEXITCODE }; $dir=@(Get-ChildItem -Directory -Filter 'Mouse-*' | Where-Object { $_.Name -notin $before }); if ($dir.Count -ne 1) { exit 9 }; $d=$dir[0].FullName; if ((Get-Content -Raw -LiteralPath ($d+'\summary.json') | ConvertFrom-Json).valid_cursor_samples -eq 0) { Write-Host '无法访问光标，请直接在已解锁的 Windows 桌面上双击运行。'; exit 10 }; Compress-Archive -LiteralPath ($d+'\summary.json'),($d+'\samples.csv') -DestinationPath ($d+'.zip'); Write-Host ($d+'.zip')"
if errorlevel 1 echo 采集或压缩失败，请检查当前目录写权限和剩余空间。已写入的记录保留在 Mouse- 开头的目录中。
popd
pause
