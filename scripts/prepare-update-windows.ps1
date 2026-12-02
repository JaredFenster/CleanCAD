# Used only by the background updater, in its separate checkout and build cache.
param([Parameter(Mandatory=$true)][string]$Request)
$ErrorActionPreference = 'Stop'
$job = Get-Content -LiteralPath $Request -Raw | ConvertFrom-Json
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Install the Visual Studio C++ build tools before updating this source installation.' }
Import-Module "$vs\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
$ErrorActionPreference = 'Continue'
$configure = @($job.configure | Select-Object -Skip 1)
& $job.cmake @configure
if ($LASTEXITCODE) { exit $LASTEXITCODE }
& $job.cmake --build $job.build --target cleancad _cleancad --parallel 2
exit $LASTEXITCODE
