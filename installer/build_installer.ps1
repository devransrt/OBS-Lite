param(
    [switch]$Clean
)

$ErrorActionPreference = "Stop"
$installerDir = $PSScriptRoot
$projectRoot = Split-Path -Parent $installerDir
Set-Location $projectRoot

# 1. Gracefully close running OBS-Lite if open
Get-Process -Name "*OBS-Lite*" -ErrorAction SilentlyContinue | ForEach-Object {
    if ($_.MainWindowHandle -ne 0) {
        [void]$_.CloseMainWindow()
        Start-Sleep -Milliseconds 600
    }
    if (!$_.HasExited) {
        Stop-Process -Id $_.Id -Force
    }
}

# 2. Build OBS-Lite.exe
if ($Clean) {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "build.ps1" -Clean
} else {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "build.ps1"
}
if ($LASTEXITCODE -ne 0) {
    throw "OBS-Lite.exe build failed!"
}

# 3. Locate VS 2022 vcvars64.bat
$vcvarsCandidates = @(
    "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
)
$vcvars = $vcvarsCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $vcvars) { throw "VS 2022 vcvars64.bat not found!" }

New-Item -ItemType Directory -Path "build\obj\installer" -Force | Out-Null

# Keep paths strictly relative inside projectRoot (ASCII safe inside TEMP batch)
$batchLines = [System.Collections.Generic.List[string]]::new()
$batchLines.Add("@echo off")
$batchLines.Add("call `"$vcvars`" >nul")
$batchLines.Add("if errorlevel 1 exit /b 1")

# A. Build Uninstall.exe
$batchLines.Add("echo [INSTALLER] Compiling Uninstall.exe...")
$batchLines.Add("rc.exe /nologo /fo build\obj\installer\uninstall.res installer\uninstall.rc")
$batchLines.Add("if errorlevel 1 exit /b 1")
$batchLines.Add("cl.exe /nologo /std:c++20 /utf-8 /Os /GL /MT /EHsc /W3 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Iinstaller /Fo`"build\obj\installer\\`" /c installer\uninstall_main.cpp")
$batchLines.Add("if errorlevel 1 exit /b 1")
$uninstLibs = "user32.lib gdi32.lib comctl32.lib dwmapi.lib shell32.lib ole32.lib uuid.lib advapi32.lib"
$batchLines.Add("link.exe /NOLOGO /SUBSYSTEM:WINDOWS /LTCG /OPT:REF /OPT:ICF /OUT:build\Uninstall.exe build\obj\installer\uninstall_main.obj build\obj\installer\uninstall.res $uninstLibs")
$batchLines.Add("if errorlevel 1 exit /b 1")

# B. Build pack_payload.exe and compress OBS-Lite.exe + Uninstall.exe -> installer\payload.lzms
$batchLines.Add("echo [INSTALLER] Building LZMS Packer...")
$batchLines.Add("cl.exe /nologo /std:c++20 /utf-8 /O2 /MT /EHsc /W3 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Iinstaller /Fo`"build\obj\installer\\`" /Fe:build\pack_payload.exe installer\packer_main.cpp Cabinet.lib")
$batchLines.Add("if errorlevel 1 exit /b 1")
$batchLines.Add("build\pack_payload.exe build\OBS-Lite.exe OBS-Lite.exe build\Uninstall.exe Uninstall.exe installer\payload.lzms")
$batchLines.Add("if errorlevel 1 exit /b 1")

# C. Build OBS-Lite-Setup.exe (with embedded payload.lzms)
$batchLines.Add("echo [INSTALLER] Compiling OBS-Lite-Setup.exe...")
$batchLines.Add("rc.exe /nologo /Iinstaller /fo build\obj\installer\setup.res installer\setup.rc")
$batchLines.Add("if errorlevel 1 exit /b 1")
$batchLines.Add("cl.exe /nologo /std:c++20 /utf-8 /Os /GL /MT /EHsc /W3 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Iinstaller /Fo`"build\obj\installer\\`" /c installer\setup_main.cpp")
$batchLines.Add("if errorlevel 1 exit /b 1")
$setupLibs = "Cabinet.lib user32.lib gdi32.lib comctl32.lib dwmapi.lib shell32.lib ole32.lib uuid.lib windowscodecs.lib advapi32.lib"
$batchLines.Add("link.exe /NOLOGO /SUBSYSTEM:WINDOWS /LTCG /OPT:REF /OPT:ICF /OUT:build\OBS-Lite-Setup.exe build\obj\installer\setup_main.obj build\obj\installer\setup.res $setupLibs")
$batchLines.Add("if errorlevel 1 exit /b 1")

$tempBat = [System.IO.Path]::Combine([System.IO.Path]::GetTempPath(), "obslite_inst_" + [System.Guid]::NewGuid().ToString("N") + ".bat")
try {
    [System.IO.File]::WriteAllLines($tempBat, $batchLines, [System.Text.Encoding]::ASCII)
    & cmd.exe /c "`"$tempBat`""
    if ($LASTEXITCODE -ne 0) {
        throw "Installer build failed with exit code $LASTEXITCODE"
    }
} finally {
    Remove-Item $tempBat -Force -ErrorAction SilentlyContinue
}

$files = @("build\OBS-Lite.exe", "build\Uninstall.exe", "installer\payload.lzms", "build\OBS-Lite-Setup.exe")
foreach ($f in $files) {
    $it = Get-Item $f
    $kb = [math]::Round($it.Length / 1KB, 1)
    $mb = [math]::Round($it.Length / 1MB, 3)
    Write-Host "[SIZE] $f -> $kb KB ($mb MB)" -ForegroundColor Cyan
}
