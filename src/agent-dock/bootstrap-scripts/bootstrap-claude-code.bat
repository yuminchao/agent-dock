@echo off
chcp 65001 >nul
setlocal EnableExtensions EnableDelayedExpansion

set "RESULT_FILE=%~1"
set "MODE=%~2"
set "APP_PROXY=%~3"

if /i "%MODE%"=="upgrade" goto do_upgrade

echo ==================================================
echo  Claude Code CLI 检测与安装引导
echo ==================================================
echo.

:check_claude
call :find_cmd claude FOUND_EXE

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
call :find_cmd npm FOUND_NPM
if not defined FOUND_NPM (
    echo [错误] 未检测到 npm，请先安装 Node.js 与 npm 后点击「重新检测」。
    exit /b 1
)
echo.
echo 正在执行: npm install -g @anthropic-ai/claude-code
call :run_with_proxy_retry "!FOUND_NPM!" install -g @anthropic-ai/claude-code
if errorlevel 1 (
    echo [失败] npm 安装返回非零退出码，请检查网络或代理设置后重试。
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
call :find_cmd claude CUR_EXE
if defined CUR_EXE (
    set "CUR_VER="
    for /f "delims=" %%V in ('call "!CUR_EXE!" --version 2^>nul') do (
        if not defined CUR_VER set "CUR_VER=%%V"
    )
    if defined CUR_VER echo 当前版本: !CUR_VER!
)
call :find_cmd npm FOUND_NPM
if not defined FOUND_NPM (
    echo [错误] 未检测到 npm，请先安装 Node.js 与 npm 后重试。
    exit /b 1
)
echo 正在执行: npm install -g @anthropic-ai/claude-code@latest
call :run_with_proxy_retry "!FOUND_NPM!" install -g @anthropic-ai/claude-code@latest
if errorlevel 1 (
    echo [失败] npm 更新返回非零退出码，请检查网络或代理设置后重试。
    exit /b 1
)
echo.
echo 更新完成，正在重新检测 Claude Code CLI 版本...
goto check_claude

:resolve_proxy
set "%~1="
if defined APP_PROXY (
    set "%~1=!APP_PROXY!"
    exit /b 0
)
if defined HTTPS_PROXY (
    set "%~1=!HTTPS_PROXY!"
    exit /b 0
)
if defined HTTP_PROXY (
    set "%~1=!HTTP_PROXY!"
    exit /b 0
)
set "_RP_EN="
set "_RP_SRV="
for /f "tokens=3" %%A in ('reg query "HKCU\Software\Microsoft\Windows\CurrentVersion\Internet Settings" /v ProxyEnable 2^>nul ^| find /i "ProxyEnable"') do set "_RP_EN=%%A"
if /i "!_RP_EN!"=="0x1" (
    for /f "tokens=2,*" %%A in ('reg query "HKCU\Software\Microsoft\Windows\CurrentVersion\Internet Settings" /v ProxyServer 2^>nul ^| find /i "ProxyServer"') do set "_RP_SRV=%%B"
    if defined _RP_SRV (
        echo !_RP_SRV! | findstr /i "^http:// ^https://" >nul
        if errorlevel 1 set "_RP_SRV=http://!_RP_SRV!"
        set "%~1=!_RP_SRV!"
    )
)
exit /b 0

:run_with_proxy_retry
call %*
if not errorlevel 1 exit /b 0
call :resolve_proxy _RETRY_PROXY
if not defined _RETRY_PROXY exit /b 1
echo.
echo [提示] 首次执行失败，检测到代理 !_RETRY_PROXY!，正在通过代理重试...
setlocal
set "HTTP_PROXY=!_RETRY_PROXY!"
set "HTTPS_PROXY=!_RETRY_PROXY!"
set "ALL_PROXY=!_RETRY_PROXY!"
set "npm_config_proxy=!_RETRY_PROXY!"
set "npm_config_https_proxy=!_RETRY_PROXY!"
call %*
set "_RETRY_RC=!errorlevel!"
endlocal & exit /b %_RETRY_RC%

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
