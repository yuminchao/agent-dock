@echo off
chcp 65001 >nul
setlocal EnableExtensions EnableDelayedExpansion

set "RESULT_FILE=%~1"
set "MODE=%~2"

if /i "%MODE%"=="upgrade" goto do_upgrade

echo ==================================================
echo  Antigravity CLI (agy) 检测与安装引导
echo ==================================================
echo.

:check_agy
call :find_cmd agy FOUND_EXE
if not defined FOUND_EXE (
    if exist "%LOCALAPPDATA%\agy\bin\agy.exe" set "FOUND_EXE=%LOCALAPPDATA%\agy\bin\agy.exe"
)

if defined FOUND_EXE (
    set "VER="
    for /f "delims=" %%V in ('call "!FOUND_EXE!" --version 2^>nul') do (
        if not defined VER set "VER=%%V"
    )
    if not defined VER set "VER=verified"
    echo [OK] 已检测到 Antigravity CLI / agy：
    echo   路径: !FOUND_EXE!
    echo   版本: !VER!
    call :write_result "!FOUND_EXE!" "!VER!"
    exit /b 0
)

echo [未安装] 当前未检测到 Antigravity CLI (agy)。
echo 官方安装指引: https://antigravity.google/docs/cli-getting-started
echo 请按 Google 官方指引完成安装（安装后可在新终端测试 agy --version）。
echo.
set "ANSWER="
set /p "ANSWER=安装完成后输入 Y 重新检测，或输入 N 取消 (Y/N): "
if /i "!ANSWER!"=="Y" goto check_agy
if /i "!ANSWER!"=="YES" goto check_agy

echo.
echo 已取消检测。
exit /b 1

:do_upgrade
echo ==================================================
echo  Antigravity CLI (agy) 更新到最新版本
echo ==================================================
echo.
call :find_cmd agy FOUND_EXE
if not defined FOUND_EXE (
    if exist "%LOCALAPPDATA%\agy\bin\agy.exe" set "FOUND_EXE=%LOCALAPPDATA%\agy\bin\agy.exe"
)
if not defined FOUND_EXE (
    echo [未安装] 当前未检测到 Antigravity CLI / agy，无法执行更新。
    echo 官方安装指引: https://antigravity.google/docs/cli-getting-started
    exit /b 1
)
set "CUR_VER="
for /f "delims=" %%V in ('call "!FOUND_EXE!" --version 2^>nul') do (
    if not defined CUR_VER set "CUR_VER=%%V"
)
if defined CUR_VER echo 当前版本: !CUR_VER!
echo 正在执行: "!FOUND_EXE!" update
call "!FOUND_EXE!" update
if errorlevel 1 (
    echo [失败] agy update 返回非零退出码，请检查网络或权限后重试。
    exit /b 1
)
echo.
echo 更新完成，正在重新检测 Antigravity CLI (agy) 版本...
goto check_agy

:find_cmd
set "%~2="
set "_FC_EXE="
set "_FC_CMD="
set "_FC_BAT="
for /f "delims=" %%I in ('where %~1 2^>nul') do (
    if /i "%%~xI"==".exe" if not defined _FC_EXE set "_FC_EXE=%%~fI"
    if /i "%%~xI"==".cmd" if not defined _FC_CMD set "_FC_CMD=%%~fI"
    if /i "%%~xI"==".bat" if not defined _FC_BAT set "_FC_BAT=%%~fI"
)
if defined _FC_EXE (
    set "%~2=!_FC_EXE!"
) else if defined _FC_CMD (
    set "%~2=!_FC_CMD!"
) else if defined _FC_BAT (
    set "%~2=!_FC_BAT!"
)
exit /b 0

:write_result
if "%RESULT_FILE%"=="" exit /b 0
set "RAW_EXE=%~1"
set "RAW_VER=%~2"
set "ESC_EXE=!RAW_EXE:\=\\!"
set "ESC_EXE=!ESC_EXE:"=\"!"
set "ESC_VER=!RAW_VER:\=\\!"
set "ESC_VER=!ESC_VER:"=\"!"
> "%RESULT_FILE%" echo {"ok":true,"executable":"!ESC_EXE!","version":"!ESC_VER!"}
exit /b 0
