@echo off
chcp 65001 >nul
setlocal EnableExtensions EnableDelayedExpansion

set "RESULT_FILE=%~1"
set "MODE=%~2"

if /i "%MODE%"=="upgrade" goto do_upgrade

echo ==================================================
echo  DeepSeek Harness (dsh) 检测与安装引导
echo ==================================================
echo.

:check_dsh
call :find_cmd dsh FOUND_EXE

if defined FOUND_EXE (
    set "VER="
    for /f "delims=" %%V in ('call "!FOUND_EXE!" --version 2^>nul') do (
        if not defined VER set "VER=%%V"
    )
    if not defined VER set "VER=verified"
    echo [OK] 已检测到 DeepSeek Harness / dsh：
    echo   路径: !FOUND_EXE!
    echo   版本: !VER!
    call :write_result "!FOUND_EXE!" "!VER!"
    exit /b 0
)

echo [未安装] 当前未在 PATH 中检测到 dsh。
echo 官方仓库: https://github.com/deepseek-ai/deepseek-harness
echo 请按官方 README 在用户目录构建并配置 dsh 启动入口，然后返回此处复检。
echo.
set "ANSWER="
set /p "ANSWER=输入 Y 重新检测，或直接输入 dsh 可执行文件绝对路径，输入 N 取消: "
if /i "!ANSWER!"=="Y" goto check_dsh
if /i "!ANSWER!"=="YES" goto check_dsh
if /i "!ANSWER!"=="N" goto cancel
if /i "!ANSWER!"=="NO" goto cancel
if "!ANSWER!"=="" goto cancel

if exist "!ANSWER!" (
    set "VER="
    for /f "delims=" %%V in ('call "!ANSWER!" --version 2^>nul') do (
        if not defined VER set "VER=%%V"
    )
    if not defined VER set "VER=verified"
    echo [OK] 已验证指定路径: !ANSWER!
    call :write_result "!ANSWER!" "!VER!"
    exit /b 0
)

echo [错误] 找不到指定文件: !ANSWER!
exit /b 1

:cancel
echo.
echo 已取消检测。
exit /b 1

:do_upgrade
echo ==================================================
echo  DeepSeek Harness (dsh) 更新到最新版本
echo ==================================================
echo.
call :find_cmd dsh CUR_EXE
if defined CUR_EXE (
    set "CUR_VER="
    for /f "delims=" %%V in ('call "!CUR_EXE!" --version 2^>nul') do (
        if not defined CUR_VER set "CUR_VER=%%V"
    )
    if defined CUR_VER echo 当前版本: !CUR_VER!
)
call :find_cmd npm FOUND_NPM
if not defined FOUND_NPM (
    echo [错误] 未检测到 npm，无法通过 npm 自动更新 @deepseek-ai/dsh。
    echo 官方仓库: https://github.com/deepseek-ai/deepseek-harness
    exit /b 1
)
echo 正在执行: npm install -g @deepseek-ai/dsh@latest
call "!FOUND_NPM!" install -g @deepseek-ai/dsh@latest
if errorlevel 1 (
    echo [失败] npm 更新返回非零退出码，请检查网络或权限后重试。
    exit /b 1
)
echo.
echo 更新完成，正在重新检测 DeepSeek Harness (dsh) 版本...
goto check_dsh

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
