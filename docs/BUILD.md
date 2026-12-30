# Среда сборки C++20 + Qt 6 (Windows x64)

Подтверждено пробной сборкой на шаге **A01** (`Manga Manager AI (C++)\build\probe\`).

## Установленные и проверенные инструменты

| Компонент | Версия | Путь |
| --- | --- | --- |
| Visual Studio Build Tools 2022 | `17.14.47` | `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools` |
| Инициализация окружения x64 | — | `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat` |
| MSVC x64 (`cl.exe`) | `19.44.35230` (toolset `14.44.35207`, `_MSVC_LANG=202002`) | `...\2022\BuildTools\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\cl.exe` |
| Windows SDK | `10.0.26100.0` (также `10.0.19041.0`) | `C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0` |
| CMake / CTest | `3.31.6-msvc6` | `...\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe` |
| Ninja | `1.12.1` | `...\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe` |
| Qt 6 C++ SDK (`msvc2022_64`) | `6.8.3` | `C:\Qt\6.8.3\msvc2022_64` |
| `windeployqt.exe` | `6.8.3` | `C:\Qt\6.8.3\msvc2022_64\bin\windeployqt.exe` |
| Проверенные модули и плагины Qt 6 | `Core`, `Gui`, `Widgets`, `Test`, `Svg`, `Network`, `Sql` (`QSQLITE`), `qtimageformats` (`png`, `jpg`, `webp`) | `C:\Qt\6.8.3\msvc2022_64\lib\cmake\Qt6` |

*(На ПК также сохранена прежняя VS 2019 Build Tools `16.11.58`, для сборки Qt 6.8.3 используется исключительно VS 2022 Build Tools `vcvars64.bat`.)*

## Команды настройки, сборки и тестов основного проекта (A02+)

Все команды выполняются из корня общего проекта (`Manga Manager AI`). В `CMakeLists.txt` уже прописаны `PATH=path_list_prepend:C:/Qt/6.8.3/msvc2022_64/bin` и `QT_QPA_PLATFORM=offscreen` для GUI-тестов, поэтому `ctest` работает без ручного задания переменных.

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

cmake -S "Manga Manager AI (C++)" -B "Manga Manager AI (C++)\build\release" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="C:\Qt\6.8.3\msvc2022_64"
cmake --build "Manga Manager AI (C++)\build\release"
ctest --test-dir "Manga Manager AI (C++)\build\release" --output-on-failure
```

Цели проекта:
- `mma_core` — статическая библиотека ядра без зависимости от `Qt6::Widgets` (переиспользуется консольным `manga-manager-mcp.exe`).
- `mma_ui` — статическая библиотека интерфейса (`Qt6::Widgets`, `Qt6::Svg`, `Qt6::Gui`).
- `manga_manager_ai` (`Manga Manager AI.exe`) — главное оконное приложение Windows x64 (со встроенным значком `src/app/manga.ico` и `VS_VERSION_INFO`).
- `manga_manager_mcp` (`manga-manager-mcp.exe`) — консольный MCP-сервер (без `Qt6Widgets.dll` и `Qt6Gui.dll`).
- `test_*` — цели CTest.

## Сборка автономной поставки `dist/` для Windows x64 (H04, без Python и PyInstaller)

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "Manga Manager AI (C++)\package_windows.ps1"
```

Скрипт собирает Release-версии `Manga Manager AI.exe` и `manga-manager-mcp.exe`, копирует их в `Manga Manager AI (C++)\dist\` (при занятом `manga-manager-mcp.exe` откладывает обновление в `manga-manager-mcp-new.exe`), разворачивает минимальный набор DLL/плагинов Qt 6.8.3 (`windeployqt --no-system-dxc-compiler` + `platforms/qoffscreen.dll` + `qt.conf`), MSVC 2022 x64 CRT, `THIRD_PARTY_LICENSES.txt` и `Обновить MCP (запустить 1 раз).bat`, после чего проверяет оба EXE в очищенном `PATH` (`C:\Windows\System32;C:\Windows`).

## Команды пробного проекта (A01)

```bat
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set "PATH=C:\Qt\6.8.3\msvc2022_64\bin;%PATH%"

cmake -S "Manga Manager AI (C++)\build\probe" -B "Manga Manager AI (C++)\build\probe\out" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="C:\Qt\6.8.3\msvc2022_64"
cmake --build "Manga Manager AI (C++)\build\probe\out"
ctest --test-dir "Manga Manager AI (C++)\build\probe\out" --output-on-failure
```

## Результат проверки A01

- Проект: `Manga Manager AI (C++)\build\probe\` (`CMakeLists.txt`, `main.cpp`, `probe_qt_test.cpp`) — путь с пробелами и скобками.
- Конфигурация CMake + Ninja + MSVC `19.44.35230` + Qt `6.8.3`: **успешно** (`4.7s`).
- Сборка `cpp20_probe.exe` и `qt6_widgets_probe.exe`: **успешно** (`8/8`).
- `ctest --output-on-failure`: **2 / 2 Passed (`0.27s`)**:
  - `cpp20_probe_runs` — `C++20 probe OK | _MSVC_LANG=202002 | _MSC_FULL_VER=194435230` (`0.03s`).
  - `qt6_widgets_probe_runs` (`QT_QPA_PLATFORM=offscreen`) — окно `QWidget`, `QSvgRenderer`, форматы `png`/`jpg`/`webp` и драйвер `QSQLITE` (`0.23s`).
