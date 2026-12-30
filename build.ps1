param(
    [switch]$Clean,
    [switch]$RebuildImGui,
    [switch]$CopyToDesktop
)

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

New-Item -ItemType Directory -Path "build\obj\imgui" -Force | Out-Null
New-Item -ItemType Directory -Path "build\obj\src" -Force | Out-Null
New-Item -ItemType Directory -Path "build\obj\vcam" -Force | Out-Null

if ($Clean) {
    Remove-Item "build\obj\*" -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item "build\OBS-Lite.exe" -Force -ErrorAction SilentlyContinue
    Remove-Item "build\OBS-Lite-VCam.*" -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Path "build\obj\imgui" -Force | Out-Null
    New-Item -ItemType Directory -Path "build\obj\src" -Force | Out-Null
    New-Item -ItemType Directory -Path "build\obj\vcam" -Force | Out-Null
}

# 1. Generate app.ico if missing or clean
if (-not (Test-Path "resources\app.ico") -or $Clean) {
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "resources\generate_icon.ps1" -OutPath "resources\app.ico"
}

# 2. Find VS 2022 vcvars64.bat
$vcvarsCandidates = @(
    "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
)
$vcvars = $vcvarsCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $vcvars) { throw "VS 2022 vcvars64.bat not found!" }

# Note: Working directory contains non-ASCII Turkish characters (e.g. Aİ-İDEA\DİZİ).
# We keep all compiler/linker arguments strictly relative inside PSScriptRoot and run via ASCII temp batch.
$imguiSources = @(
    "third_party\imgui\imgui.cpp",
    "third_party\imgui\imgui_draw.cpp",
    "third_party\imgui\imgui_tables.cpp",
    "third_party\imgui\imgui_widgets.cpp",
    "third_party\imgui\backends\imgui_impl_win32.cpp",
    "third_party\imgui\backends\imgui_impl_dx11.cpp"
)

$needImGuiBuild = $RebuildImGui -or $Clean
if (-not $needImGuiBuild) {
    foreach ($s in $imguiSources) {
        $objName = [System.IO.Path]::GetFileNameWithoutExtension($s) + ".obj"
        $objPath = Join-Path "build\obj\imgui" $objName
        if (-not (Test-Path $objPath)) {
            $needImGuiBuild = $true
            break
        }
    }
}

$srcFiles = Get-ChildItem "src" -Recurse -Filter "*.cpp" | ForEach-Object {
    Resolve-Path -Relative $_.FullName
}
if ($srcFiles.Count -eq 0) { throw "No .cpp files found under src\" }

$commonFlags = "/nologo /MP /std:c++20 /utf-8 /O2 /GL /MT /EHsc /W3 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Isrc /Ithird_party /Ithird_party\imgui /Ithird_party\imgui\backends"

$batchLines = [System.Collections.Generic.List[string]]::new()
$batchLines.Add("@echo off")
$batchLines.Add("call `"$vcvars`" >nul")
$batchLines.Add("if errorlevel 1 exit /b 1")
$batchLines.Add("echo [BUILD] Compiling DirectShow Virtual Camera DLL (OBS-Lite-VCam.dll)...")
$batchLines.Add("cl.exe /nologo /std:c++20 /utf-8 /Os /GL /MT /EHsc /W3 /DUNICODE /D_UNICODE /DNOMINMAX /Isrc /Fo`"build\obj\vcam\\`" /c vcam\obs_lite_vcam.cpp")
$batchLines.Add("if errorlevel 1 exit /b 1")
$batchLines.Add("link.exe /NOLOGO /DLL /DEF:vcam\obs_lite_vcam.def /LTCG /OPT:REF /OPT:ICF /OUT:build\OBS-Lite-VCam.dll build\obj\vcam\obs_lite_vcam.obj strmiids.lib ole32.lib oleaut32.lib uuid.lib advapi32.lib winmm.lib")
$batchLines.Add("if errorlevel 1 exit /b 1")
$batchLines.Add("rc.exe /nologo /fo build\app.res resources\app.rc")
$batchLines.Add("if errorlevel 1 exit /b 1")

if ($needImGuiBuild) {
    $imguiList = ($imguiSources -join " ")
    $batchLines.Add("echo [BUILD] Compiling ImGui static objects...")
    $batchLines.Add("cl.exe /c $commonFlags /Fo`"build\obj\imgui\\`" $imguiList")
    $batchLines.Add("if errorlevel 1 exit /b 1")
}

$srcList = ($srcFiles -join " ")
$batchLines.Add("echo [BUILD] Compiling OBS-Lite C++20 sources...")
$batchLines.Add("cl.exe /c $commonFlags /Fo`"build\obj\src\\`" $srcList")
$batchLines.Add("if errorlevel 1 exit /b 1")

$libs = "d3d11.lib dxgi.lib dxguid.lib d3dcompiler.lib mfplat.lib mfreadwrite.lib mfuuid.lib mf.lib ole32.lib uuid.lib windowscodecs.lib avrt.lib dwmapi.lib winmm.lib shell32.lib user32.lib gdi32.lib comdlg32.lib windowsapp.lib psapi.lib shlwapi.lib advapi32.lib strmiids.lib oleaut32.lib"
$batchLines.Add("echo [BUILD] Linking standalone OBS-Lite.exe (/SUBSYSTEM:WINDOWS /LTCG)...")
$batchLines.Add("link.exe /NOLOGO /SUBSYSTEM:WINDOWS /LTCG /OPT:REF /OPT:ICF /OUT:build\OBS-Lite.exe build\obj\imgui\*.obj build\obj\src\*.obj build\app.res $libs")
$batchLines.Add("if errorlevel 1 exit /b 1")

$tempBat = [System.IO.Path]::Combine([System.IO.Path]::GetTempPath(), "obslite_build_" + [System.Guid]::NewGuid().ToString("N") + ".bat")
try {
    [System.IO.File]::WriteAllLines($tempBat, $batchLines, [System.Text.Encoding]::ASCII)
    & cmd.exe /c "`"$tempBat`""
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed with exit code $LASTEXITCODE"
    }
} finally {
    Remove-Item $tempBat -Force -ErrorAction SilentlyContinue
}

$exe = Get-Item "build\OBS-Lite.exe"
$sizeMB = [math]::Round($exe.Length / 1MB, 2)
Write-Host "[OK] Build succeeded: $($exe.FullName) ($sizeMB MB)" -ForegroundColor Green

if ($CopyToDesktop) {
    $desktopExe = Join-Path ([Environment]::GetFolderPath("Desktop")) "OBS-Lite.exe"
    Copy-Item "build\OBS-Lite.exe" $desktopExe -Force
    Write-Host "[OK] Copied to Desktop: $desktopExe" -ForegroundColor Cyan
}
