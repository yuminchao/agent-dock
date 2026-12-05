@echo off
chcp 65001 >nul
setlocal EnableExtensions EnableDelayedExpansion

set "RESULT_FILE=%~1"

echo ==================================================
echo  DeepSeek Harness (dsh) 检测与安装引导
echo ==================================================
echo.

:check_dsh
set "FOUND_EXE="
for /f "delims=" %%I in ('where dsh 2^>nul') do (
    if not defined FOUND_EXE set "FOUND_EXE=%%~fI"
)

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
