param(
    [switch]$Test
)
$ErrorActionPreference = 'Stop'
$dir = $PSScriptRoot
$objDir = Join-Path $dir 'build'
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

$vc = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat'
if (!(Test-Path $vc)) {
    $vsw = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vsw -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $vc = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
}

$libs = 'mfplat.lib mfreadwrite.lib mfuuid.lib d2d1.lib dwrite.lib windowscodecs.lib dwmapi.lib shell32.lib ole32.lib oleaut32.lib oleacc.lib comctl32.lib uuid.lib comdlg32.lib user32.lib gdi32.lib shlwapi.lib advapi32.lib propsys.lib'

if ($Test) {
    $cmd = @"
call "$vc" >nul
cd /d "$dir"
cl /nologo /std:c++20 /O2 /MT /EHsc /W4 /utf-8 /DUNICODE /D_UNICODE /DNDEBUG ^
  "$dir\tests.cpp" "$dir\audio_engine.cpp" ^
  /Fo"$objDir\\" /Fe"$objDir\MiniAudioPlayerTests.exe" ^
  /link /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF $libs
"@
    $bat = Join-Path $objDir 'compile_tests.bat'
    Set-Content -Path $bat -Value $cmd -Encoding ASCII
    & cmd.exe /c "`"$bat`""
    if ($LASTEXITCODE -ne 0) { throw "Test build failed ($LASTEXITCODE)" }
    & (Join-Path $objDir 'MiniAudioPlayerTests.exe')
    if ($LASTEXITCODE -ne 0) { throw "Tests failed ($LASTEXITCODE)" }
    exit 0
}

$cmd = @"
call "$vc" >nul
cd /d "$dir"
rc /nologo /fo "$objDir\app.res" "$dir\app.rc"
if errorlevel 1 exit /b 1
cl /nologo /std:c++20 /O2 /GL /MT /EHsc /W4 /utf-8 /DUNICODE /D_UNICODE /DNDEBUG ^
  "$dir\main.cpp" "$dir\audio_engine.cpp" "$objDir\app.res" ^
  /Fo"$objDir\\" /Fe"$dir\MiniAudioPlayer.exe" ^
  /link /SUBSYSTEM:WINDOWS /LTCG /OPT:REF /OPT:ICF $libs
"@
$bat = Join-Path $objDir 'compile.bat'
Set-Content -Path $bat -Value $cmd -Encoding ASCII
& cmd.exe /c "`"$bat`""
if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)" }

$exe = Get-Item (Join-Path $dir 'MiniAudioPlayer.exe')
Write-Host ("BUILD OK: {0} ({1:N1} KB)" -f $exe.FullName, ($exe.Length / 1KB))
