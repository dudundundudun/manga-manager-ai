@echo off
chcp 65001 >nul
title Обновление MCP-сервера Manga Manager AI
setlocal

set "DIST=%~dp0"
if exist "%~dp0dist\manga-manager-mcp-new.exe" set "DIST=%~dp0dist\"
if exist "%~dp0dist\manga-manager-mcp.exe" if not exist "%~dp0manga-manager-mcp.exe" if not exist "%~dp0manga-manager-mcp-new.exe" set "DIST=%~dp0dist\"

set "NEW_EXE=%DIST%manga-manager-mcp-new.exe"
set "CUR_EXE=%DIST%manga-manager-mcp.exe"

echo.
echo ============================================================
echo   Обновление MCP-сервера Manga Manager AI (Antigravity/Codex)
echo ============================================================
echo.

if not exist "%NEW_EXE%" (
    echo Файл обновления уже применён — ничего делать не нужно!
    echo.
    if /i not "%~1"=="--no-pause" pause
    exit /b 0
)

:retry
move /Y "%NEW_EXE%" "%CUR_EXE%" >nul 2>&1
if %errorlevel% equ 0 (
    echo [ГОТОВО] Новый MCP-сервер успешно установлен!
    echo.
    echo Теперь можно снова открыть Antigravity, Codex, Claude или Cursor —
    echo они увидят библиотеку, связи и очередь «Сборки» напрямую.
    echo.
    if /i not "%~1"=="--no-pause" pause
    exit /b 0
)

echo Не удалось заменить файл, потому что сейчас открыт Antigravity, Codex, Claude или Cursor.
echo.
echo 1. Закройте окна ИИ-клиента, подключённого к MCP.
echo 2. Нажмите любую клавишу здесь — я попробую снова.
echo.
if /i "%~1"=="--no-pause" exit /b 2
pause
goto retry
