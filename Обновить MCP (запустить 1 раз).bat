@echo off
chcp 65001 >nul
title Обновление MCP-сервера Manga Manager AI
setlocal

set "DIST=%~dp0dist"
set "NEW_EXE=%DIST%\manga-manager-mcp-new.exe"
set "CUR_EXE=%DIST%\manga-manager-mcp.exe"

echo.
echo ============================================================
echo   Обновление MCP-сервера Manga Manager AI (Antigravity/Codex)
echo ============================================================
echo.

if not exist "%NEW_EXE%" (
    echo Файл обновления уже применён — ничего делать не нужно!
    echo.
    pause
    exit /b 0
)

:retry
move /Y "%NEW_EXE%" "%CUR_EXE%" >nul 2>&1
if %errorlevel% equ 0 (
    echo [ГОТОВО] Новый MCP-сервер успешно установлен!
    echo.
    echo Теперь можно снова открыть Antigravity или Codex —
    echo они увидят очередь «Сборки» и смогут присылать порядок прямо туда.
    echo.
    pause
    exit /b 0
)

echo Не удалось заменить файл, потому что сейчас открыт Antigravity или Codex.
echo.
echo 1. Закройте окна Antigravity и Codex.
echo 2. Нажмите любую клавишу здесь — я попробую снова.
echo.
pause
goto retry
