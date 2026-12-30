<#
.SYNOPSIS
    Native Windows x64 build & packaging script for Manga Manager AI (C++20 + Qt 6.8.3).
    Zero Python and zero PyInstaller dependencies.
#>
[CmdletBinding()]
param(
    [string]$BuildDir = "",
    [string]$DistDir = "",
    [string]$QtPrefix = "C:\Qt\6.8.3\msvc2022_64",
    [string]$VcVarsBat = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat",
    [switch]$SkipBuild,
    [switch]$SkipSelfTest
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$ProjectDir = $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $ProjectDir "build\release"
}
if ([string]::IsNullOrWhiteSpace($DistDir)) {
    $DistDir = Join-Path $ProjectDir "dist"
}

$WinDeployQt = Join-Path $QtPrefix "bin\windeployqt.exe"
if (-not (Test-Path -LiteralPath $WinDeployQt)) {
    throw "windeployqt.exe not found at: $WinDeployQt"
}

# 1. Configure & build native Release executables (no Python / PyInstaller)
if (-not $SkipBuild) {
    if (-not (Test-Path -LiteralPath $VcVarsBat)) {
        throw "vcvars64.bat not found at: $VcVarsBat"
    }
    Write-Host "[1/6] Configuring and building native C++20 Release targets..."
    $cmdLine = "call `"$VcVarsBat`" >nul && cmake -S `"$ProjectDir`" -B `"$BuildDir`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=`"$QtPrefix`" && cmake --build `"$BuildDir`" --target manga_manager_ai manga_manager_mcp"
    & cmd.exe /c $cmdLine
    if ($LASTEXITCODE -ne 0) {
        throw "CMake/Ninja build failed with exit code $LASTEXITCODE"
    }
} else {
    Write-Host "[1/6] Skipping CMake build (-SkipBuild)."
}

$BuiltGuiExe = Join-Path $BuildDir "Manga Manager AI.exe"
$BuiltMcpExe = Join-Path $BuildDir "manga-manager-mcp.exe"
if (-not (Test-Path -LiteralPath $BuiltGuiExe)) {
    throw "Built GUI executable not found: $BuiltGuiExe"
}
if (-not (Test-Path -LiteralPath $BuiltMcpExe)) {
    throw "Built MCP executable not found: $BuiltMcpExe"
}

# 2. Prepare dist directory and copy executables (with locked-MCP staging)
Write-Host "[2/6] Copying executables into $DistDir..."
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null

$DistGuiExe = Join-Path $DistDir "Manga Manager AI.exe"
$DistMcpExe = Join-Path $DistDir "manga-manager-mcp.exe"
$DistMcpNewExe = Join-Path $DistDir "manga-manager-mcp-new.exe"

Copy-Item -LiteralPath $BuiltGuiExe -Destination $DistGuiExe -Force

$mcpLocked = $false
if (Test-Path -LiteralPath $DistMcpExe) {
    try {
        $fs = [System.IO.File]::Open($DistMcpExe, [System.IO.FileMode]::Open, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None)
        $fs.Close()
        $fs.Dispose()
    } catch {
        $mcpLocked = $true
    }
}

$EffectiveMcpExe = $DistMcpExe
if ($mcpLocked) {
    Copy-Item -LiteralPath $BuiltMcpExe -Destination $DistMcpNewExe -Force
    $EffectiveMcpExe = $DistMcpNewExe
    Write-Host "      manga-manager-mcp.exe is currently in use -> staged as manga-manager-mcp-new.exe"
} else {
    Copy-Item -LiteralPath $BuiltMcpExe -Destination $DistMcpExe -Force
    if (Test-Path -LiteralPath $DistMcpNewExe) {
        Remove-Item -LiteralPath $DistMcpNewExe -Force
    }
}

# 3. Deploy Qt 6 runtime DLLs, plugins, and image codecs via windeployqt
Write-Host "[3/6] Deploying Qt 6.8.3 runtime DLLs and plugins..."
$qtBinDir = Join-Path $QtPrefix "bin"
$prevPath = $env:PATH
try {
    $env:PATH = "$qtBinDir;$prevPath"
    & $WinDeployQt `
        --release `
        --no-translations `
        --no-opengl-sw `
        --no-system-d3d-compiler `
        --no-system-dxc-compiler `
        --no-compiler-runtime `
        --dir $DistDir `
        $DistGuiExe
    if ($LASTEXITCODE -ne 0) {
        throw "windeployqt failed with exit code $LASTEXITCODE"
    }
} finally {
    $env:PATH = $prevPath
}

function Copy-FileIfNeeded {
    param(
        [Parameter(Mandatory=$true)][string]$Source,
        [Parameter(Mandatory=$true)][string]$Destination
    )
    if (Test-Path -LiteralPath $Destination) {
        $srcInfo = Get-Item -LiteralPath $Source
        $dstInfo = Get-Item -LiteralPath $Destination
        if ($srcInfo.Length -eq $dstInfo.Length) {
            $srcHash = (Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash
            $dstHash = (Get-FileHash -LiteralPath $Destination -Algorithm SHA256).Hash
            if ($srcHash -eq $dstHash) {
                return
            }
        }
    }
    Copy-Item -LiteralPath $Source -Destination $Destination -Force
}

# Ensure headless offscreen platform plugin (for --self-test without desktop) and image codecs
$QtPlugins = Join-Path $QtPrefix "plugins"
$extraPlugins = @(
    @{ Sub = "platforms"; File = "qoffscreen.dll" },
    @{ Sub = "platforms"; File = "qwindows.dll" },
    @{ Sub = "sqldrivers"; File = "qsqlite.dll" },
    @{ Sub = "imageformats"; File = "qjpeg.dll" },
    @{ Sub = "imageformats"; File = "qwebp.dll" },
    @{ Sub = "imageformats"; File = "qsvg.dll" },
    @{ Sub = "imageformats"; File = "qgif.dll" },
    @{ Sub = "imageformats"; File = "qico.dll" },
    @{ Sub = "imageformats"; File = "qtiff.dll" },
    @{ Sub = "iconengines"; File = "qsvgicon.dll" },
    @{ Sub = "tls"; File = "qschannelbackend.dll" },
    @{ Sub = "tls"; File = "qcertonlybackend.dll" }
)
foreach ($item in $extraPlugins) {
    $src = Join-Path (Join-Path $QtPlugins $item.Sub) $item.File
    if (Test-Path -LiteralPath $src) {
        $dstSub = Join-Path $DistDir $item.Sub
        New-Item -ItemType Directory -Force -Path $dstSub | Out-Null
        Copy-FileIfNeeded -Source $src -Destination (Join-Path $dstSub $item.File)
    }
}

# Remove unneeded SQL drivers (keep only SQLite), OpenSSL wrapper, and stale DXC/D3D shader compilers
$prunePaths = @(
    "dxcompiler.dll",
    "dxil.dll",
    "d3dcompiler_47.dll",
    "opengl32sw.dll",
    "sqldrivers\qsqlodbc.dll",
    "sqldrivers\qsqlpsql.dll",
    "sqldrivers\qsqlmimer.dll",
    "tls\qopensslbackend.dll"
)
foreach ($rel in $prunePaths) {
    $p = Join-Path $DistDir $rel
    if (Test-Path -LiteralPath $p) {
        Remove-Item -LiteralPath $p -Force
    }
}

# Write explicit qt.conf so the package loads ONLY local plugins and never searches C:\Qt
$qtConfPath = Join-Path $DistDir "qt.conf"
[System.IO.File]::WriteAllText($qtConfPath, "[Paths]`r`nPlugins=.`r`n", (New-Object System.Text.UTF8Encoding($false)))

# 4. Copy MSVC 2022 x64 CRT runtime DLLs for clean Windows x64 portability
Write-Host "[4/6] Copying MSVC 2022 x64 runtime DLLs..."
$vcRedistRoot = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Redist\MSVC"
$crtDir = $null
if (Test-Path -LiteralPath $vcRedistRoot) {
    $candidates = Get-ChildItem -LiteralPath $vcRedistRoot -Directory | Sort-Object Name -Descending
    foreach ($c in $candidates) {
        $tryDir = Join-Path $c.FullName "x64\Microsoft.VC143.CRT"
        if (Test-Path -LiteralPath (Join-Path $tryDir "vcruntime140.dll")) {
            $crtDir = $tryDir
            break
        }
    }
}
$crtDlls = @(
    "concrt140.dll",
    "msvcp140.dll",
    "msvcp140_1.dll",
    "msvcp140_2.dll",
    "msvcp140_atomic_wait.dll",
    "msvcp140_codecvt_ids.dll",
    "vcruntime140.dll",
    "vcruntime140_1.dll",
    "vcruntime140_threads.dll"
)
if ($null -ne $crtDir) {
    foreach ($dll in $crtDlls) {
        $src = Join-Path $crtDir $dll
        if (Test-Path -LiteralPath $src) {
            Copy-FileIfNeeded -Source $src -Destination (Join-Path $DistDir $dll)
        }
    }
} else {
    Write-Warning "MSVC 2022 x64 Redist folder not found under $vcRedistRoot; skipping local CRT copy."
}

# 5. Copy third-party licenses and MCP updater BAT
Write-Host "[5/6] Copying licenses and MCP update helper..."
$licenseSrc = Join-Path $ProjectDir "THIRD_PARTY_LICENSES.txt"
if (Test-Path -LiteralPath $licenseSrc) {
    Copy-Item -LiteralPath $licenseSrc -Destination (Join-Path $DistDir "THIRD_PARTY_LICENSES.txt") -Force
}
$batSrc = Join-Path $ProjectDir "Обновить MCP (запустить 1 раз).bat"
if (Test-Path -LiteralPath $batSrc) {
    Copy-Item -LiteralPath $batSrc -Destination (Join-Path $DistDir "Обновить MCP (запустить 1 раз).bat") -Force
}

# 6. Verify packaged executables in a clean PATH (without Qt SDK / Python / VS)
if (-not $SkipSelfTest) {
    Write-Host "[6/6] Running packaged self-tests with stripped PATH (no Python, no Qt SDK)..."
    $cleanPath = "$env:SystemRoot\System32;$env:SystemRoot"

    $psiGui = New-Object System.Diagnostics.ProcessStartInfo
    $psiGui.FileName = $DistGuiExe
    $psiGui.Arguments = "--self-test"
    $psiGui.UseShellExecute = $false
    $psiGui.EnvironmentVariables["PATH"] = $cleanPath
    $psiGui.EnvironmentVariables["QT_QPA_PLATFORM"] = "offscreen"
    $pGui = [System.Diagnostics.Process]::Start($psiGui)
    if (-not $pGui.WaitForExit(90000) -or $pGui.ExitCode -ne 0) {
        throw "Packaged GUI --self-test failed (exit code: $($pGui.ExitCode))"
    }
    Write-Host "      Manga Manager AI.exe --self-test: OK (exit 0)"

    $psiPrev = New-Object System.Diagnostics.ProcessStartInfo
    $psiPrev.FileName = $DistGuiExe
    $psiPrev.Arguments = "--preview --self-test"
    $psiPrev.UseShellExecute = $false
    $psiPrev.EnvironmentVariables["PATH"] = $cleanPath
    $psiPrev.EnvironmentVariables["QT_QPA_PLATFORM"] = "offscreen"
    $pPrev = [System.Diagnostics.Process]::Start($psiPrev)
    if (-not $pPrev.WaitForExit(90000) -or $pPrev.ExitCode -ne 0) {
        throw "Packaged GUI --preview --self-test failed (exit code: $($pPrev.ExitCode))"
    }
    Write-Host "      Manga Manager AI.exe --preview --self-test: OK (exit 0)"

    $tempDbDir = Join-Path ([System.IO.Path]::GetTempPath()) ("mma-pkg-mcp-" + [Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Force -Path $tempDbDir | Out-Null
    try {
        $tempDb = Join-Path $tempDbDir "library.db"
        $psiMcp = New-Object System.Diagnostics.ProcessStartInfo
        $psiMcp.FileName = $EffectiveMcpExe
        $psiMcp.Arguments = "--db `"$tempDb`""
        $psiMcp.UseShellExecute = $false
        $psiMcp.RedirectStandardInput = $true
        $psiMcp.RedirectStandardOutput = $true
        $psiMcp.RedirectStandardError = $true
        $psiMcp.StandardOutputEncoding = [System.Text.Encoding]::UTF8
        $psiMcp.EnvironmentVariables["PATH"] = $cleanPath
        $pMcp = [System.Diagnostics.Process]::Start($psiMcp)
        $pMcp.StandardInput.WriteLine('{"jsonrpc":"2.0","id":1,"method":"initialize"}')
        $pMcp.StandardInput.WriteLine('{"jsonrpc":"2.0","id":2,"method":"tools/list"}')
        $pMcp.StandardInput.Close()
        $mcpOut = $pMcp.StandardOutput.ReadToEnd()
        $mcpErr = $pMcp.StandardError.ReadToEnd()
        if (-not $pMcp.WaitForExit(30000) -or $pMcp.ExitCode -ne 0) {
            throw "Packaged MCP failed (exit code: $($pMcp.ExitCode), stderr: $mcpErr)"
        }
        if ($mcpOut -notlike '*"manga-manager-ai"*' -or $mcpOut -notlike '*"get_builder_queue"*') {
            throw "Packaged MCP tools/list mismatch: $mcpOut"
        }
        Write-Host "      $(Split-Path -Leaf $EffectiveMcpExe) initialize + tools/list: OK (exit 0)"
    } finally {
        Remove-Item -LiteralPath $tempDbDir -Recurse -Force -ErrorAction SilentlyContinue
    }
} else {
    Write-Host "[6/6] Skipping self-test (-SkipSelfTest)."
}

$files = Get-ChildItem -LiteralPath $DistDir -Recurse -File
$totalBytes = ($files | Measure-Object -Property Length -Sum).Sum
$totalMiB = [Math]::Round($totalBytes / 1MB, 2)
Write-Host ""
Write-Host "Packaging complete: $DistDir ($($files.Count) files, $totalMiB MiB, stagedMcp=$mcpLocked)"
