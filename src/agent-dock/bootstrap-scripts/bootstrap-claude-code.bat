@echo off
chcp 65001 >nul
setlocal EnableExtensions EnableDelayedExpansion

set "RESULT_FILE=%~1"
set "MODE=%~2"

if /i "%MODE%"=="upgrade" goto do_upgrade

echo ==================================================
echo  Claude Code CLI 检测与安装引导
echo ==================================================
echo.

:check_claude
set "FOUND_EXE="
for /f "delims=" %%I in ('where claude 2^>nul') do (
    if not defined FOUND_EXE set "FOUND_EXE=%%~fI"
)

if defined FOUND_EXE (
    set "VER="
    for /f "delims=" %%V in ('call "!FOUND_EXE!" --version 2^>nul') do (
        if not defined VER set "VER=%%V"
    )
    if not defined VER set "VER=verified"
    echo [OK] 已检测到 Claude Code CLI：
    echo   路径: !FOUND_EXE!
    echo   版本: !VER!
    call :write_result "!FOUND_EXE!" "!VER!"
    exit /b 0
)

echo [未安装] 当前未在 PATH 中检测到 Claude Code CLI。
echo 官方来源: https://docs.anthropic.com/en/docs/claude-code
echo 推荐安装命令: npm install -g @anthropic-ai/claude-code
echo.
set "ANSWER="
set /p "ANSWER=是否立即运行 npm install -g @anthropic-ai/claude-code 进行安装？(Y/N): "
if /i "!ANSWER!"=="Y" goto do_install
if /i "!ANSWER!"=="YES" goto do_install

echo.
echo 已取消安装。
exit /b 1

:do_install
set "FOUND_NPM="
for /f "delims=" %%N in ('where npm 2^>nul') do (
    if not defined FOUND_NPM set "FOUND_NPM=%%~fN"
)
if not defined FOUND_NPM (
    echo [错误] 未检测到 npm，请先安装 Node.js 与 npm 后点击「重新检测」。
    exit /b 1
)
echo.
echo 正在执行: npm install -g @anthropic-ai/claude-code
call "!FOUND_NPM!" install -g @anthropic-ai/claude-code
if errorlevel 1 (
    echo [失败] npm 安装返回非零退出码，请检查网络或权限后重试。
    exit /b 1
)
echo.
echo 安装完成，正在重新检测 Claude Code CLI...
goto check_claude

:do_upgrade
echo ==================================================
echo  Claude Code CLI 更新到最新版本
echo ==================================================
echo.
set "CUR_EXE="
for /f "delims=" %%I in ('where claude 2^>nul') do (
    if not defined CUR_EXE set "CUR_EXE=%%~fI"
)
if defined CUR_EXE (
    set "CUR_VER="
    for /f "delims=" %%V in ('call "!CUR_EXE!" --version 2^>nul') do (
        if not defined CUR_VER set "CUR_VER=%%V"
    )
    if defined CUR_VER echo 当前版本: !CUR_VER!
)
set "FOUND_NPM="
for /f "delims=" %%N in ('where npm 2^>nul') do (
    if not defined FOUND_NPM set "FOUND_NPM=%%~fN"
)
if not defined FOUND_NPM (
    echo [错误] 未检测到 npm，请先安装 Node.js 与 npm 后重试。
    exit /b 1
)
echo 正在执行: npm install -g @anthropic-ai/claude-code@latest
call "!FOUND_NPM!" install -g @anthropic-ai/claude-code@latest
if errorlevel 1 (
    echo [失败] npm 更新返回非零退出码，请检查网络或权限后重试。
    exit /b 1
)
echo.
echo 更新完成，正在重新检测 Claude Code CLI 版本...
goto check_claude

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
