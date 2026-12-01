# Configure and build with clang-cl from Visual Studio's bundled LLVM.
# usage: .\build.ps1 [-Config Release|Debug] [-Clean]
param(
    [ValidateSet('Release', 'Debug', 'RelWithDebInfo')] [string]$Config = 'RelWithDebInfo',
    [switch]$Clean
)
$ErrorActionPreference = 'Stop'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Llvm.Clang -property installationPath
if (-not $vs) { throw "Visual Studio with the 'C++ Clang Compiler for Windows' component was not found." }

# Load the x64 developer environment into this PowerShell session.
$env:PATH = "$(Split-Path $vswhere);$env:PATH"
& "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null

$src = $PSScriptRoot
$bld = Join-Path $src "build\$Config"
if ($Clean -and (Test-Path $bld)) {
    # Keep the local configuration across clean builds.
    $ini = Join-Path $bld "fireteam.ini"
    $saved = if (Test-Path $ini) { Get-Content -Raw $ini } else { $null }
    Remove-Item -Recurse -Force $bld
    if ($saved) { New-Item -ItemType Directory -Force $bld | Out-Null; Set-Content -NoNewline -Path $ini -Value $saved }
}

# Use Visual Studio's CMake/Ninja explicitly: other cmake.exe builds on PATH
# (MSYS2, devkitPro) mangle Windows paths.
$vsCmake = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake"
$cmake = "$vsCmake\CMake\bin\cmake.exe"
$ninja = "$vsCmake\Ninja\ninja.exe"

& $cmake -S $src -B $bld -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" "-DCMAKE_BUILD_TYPE=$Config" "-DCMAKE_C_COMPILER=clang-cl" "-DCMAKE_CXX_COMPILER=clang-cl"
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& $cmake --build $bld
if ($LASTEXITCODE) { exit $LASTEXITCODE }
Write-Host "built: $bld\fireteam.exe"
