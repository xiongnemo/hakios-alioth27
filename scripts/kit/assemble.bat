@echo off
chcp 65001 > nul
setlocal
rem Makes the folder that starts iOS 27 on a Redmi K40 / POCO F3 / Mi 11X, from this kit, in WSL (Windows Subsystem for
rem Linux): assemble.sh does the work, see README.md. The folder appears beside this one, as ios27-alioth.
where wsl > nul 2>&1
if errorlevel 1 goto nowsl
wsl -e true > nul 2>&1
if errorlevel 1 goto nodistro
set "WKIT="
for /f "usebackq delims=" %%p in (`wsl -e wslpath -a "%~dp0."`) do set "WKIT=%%p"
if not defined WKIT goto nodistro
wsl -e bash "%WKIT%/assemble.sh" %*
set "RC=%ERRORLEVEL%"
echo.
pause
exit /b %RC%

:nowsl
echo 需要 WSL：在「管理员」PowerShell 里运行 wsl --install，重启电脑后再运行这个文件。
echo WSL is needed: run "wsl --install" in an administrator PowerShell, restart, then run this file again.
pause
exit /b 1

:nodistro
echo WSL 里还没有 Linux：在 PowerShell 里运行 wsl --install -d Ubuntu，设好用户名和密码后再运行这个文件。
echo WSL has no Linux yet: run "wsl --install -d Ubuntu", set up its user, then run this file again.
pause
exit /b 1
