# Configure + build + test on Windows (MSVC). Usage: scripts\build-windows.ps1
# Exit codes are checked explicitly: in Windows PowerShell 5.1 'Stop' would turn CMake warnings on
# stderr into failures.
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
# Our pinned vcpkg (CC_VCPKG_ROOT overrides). Not $env:VCPKG_ROOT: Visual Studio's developer shell
# points that at its own bundled vcpkg, which has a different baseline.
$vcpkg = if ($env:CC_VCPKG_ROOT) { $env:CC_VCPKG_ROOT } else { "$env:USERPROFILE\dev\vcpkg" }
if (-not $env:QT_ROOT) { $env:QT_ROOT = "$env:USERPROFILE\Qt\6.11.3\msvc2022_64" }

# Enter the MSVC developer environment once per shell.
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
}
$env:VCPKG_ROOT = $vcpkg
$env:PATH = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer;$env:PATH"   # vswhere, for vcpkg

Set-Location $root
cmake --preset windows
if ($LASTEXITCODE) { exit $LASTEXITCODE }
cmake --build --preset windows
if ($LASTEXITCODE) { exit $LASTEXITCODE }
ctest --preset windows
exit $LASTEXITCODE
