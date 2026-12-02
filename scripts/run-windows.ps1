# Run CleanCAD on Windows. Extra args go to cleancad (e.g. --api d3d11, --bench 600).
$root = Split-Path -Parent $PSScriptRoot
if (-not $env:QT_ROOT) { $env:QT_ROOT = "$env:USERPROFILE\Qt\6.11.3\msvc2022_64" }
$env:PATH = "$env:QT_ROOT\bin;$env:PATH"
& "$root\build\windows\cleancad.exe" @args
exit $LASTEXITCODE
