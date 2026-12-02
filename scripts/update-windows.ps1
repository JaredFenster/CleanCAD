# Update CleanCAD on this PC: pull main, build it beside the running app, and restart the app on the new build.
# Usage: scripts\update-windows.ps1 [-Jobs 2] [-Force] [-NoRestart] [-NoPause]
#   -Jobs       compile jobs at once (default 2: a 16 GB laptop swaps with more)
#   -Force      build even if nothing changed since the last build
#   -NoRestart  build only; the running CleanCAD keeps going on the old build
#   -NoPause    don't wait for Enter at the end (when run from a terminal or a script)
# Local edits to tracked files (an agent's findings notes) are put aside for the pull and put back. Where both sides
# only added to a Markdown file, both are kept; a conflict anywhere else stops before building (the edits stay in
# `git stash list`). CleanCAD stays open while it builds (a running exe is renamed aside, not overwritten) and is
# restarted only if the build and its tests pass; unsaved work comes back from its journal as after any restart.
param([int]$Jobs = 2, [switch]$Force, [switch]$NoRestart, [switch]$NoPause)

$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $root 'build\windows'
$stamp = Join-Path $bin '.built-commit'
$log = Join-Path $env:TEMP 'cleancad-update.log'

function Say([string]$text, [string]$color = 'Gray') { Write-Host $text -ForegroundColor $color }
function Finish([int]$code) {
    if (-not $NoPause) { Write-Host ''; Read-Host 'Press Enter to close' | Out-Null }
    exit $code
}
function Invoke-Git { & git.exe -C $root @args 2>&1 }

Say "Updating CleanCAD in $root" 'Cyan'

# 1. Pull, keeping local edits.
$before = (Invoke-Git rev-parse HEAD) | Select-Object -Last 1
Invoke-Git fetch -q origin | Out-Null
if ($LASTEXITCODE) { Say 'Could not reach GitHub (git fetch failed). Check the internet connection.' 'Red'; Finish 1 }
$dirty = Invoke-Git status --porcelain --untracked-files=no
$stashed = $false
if ($dirty) {
    Invoke-Git stash push -q -m ("update-windows: local edits " + (Get-Date -Format 'yyyy-MM-dd HH:mm')) | Out-Null
    $stashed = ($LASTEXITCODE -eq 0)
    if ($stashed) { Say 'Local edits put aside for the pull.' }
}
Invoke-Git pull -q --ff-only origin main | Out-Null
if ($LASTEXITCODE) {
    # Commits made here and not yet pushed: put them on top of what's new.
    Invoke-Git pull -q --rebase origin main | Out-Null
    if ($LASTEXITCODE) {
        Invoke-Git rebase --abort | Out-Null
        if ($stashed) { Invoke-Git stash pop -q | Out-Null }
        Say 'The pull needs a hand: commits here and on GitHub change the same lines. Nothing was built.' 'Red'
        Finish 1
    }
}
if ($stashed) {
    Invoke-Git stash pop -q | Out-Null
    if ($LASTEXITCODE) {
        $conflicted = @(Invoke-Git diff --name-only --diff-filter=U)
        $other = @($conflicted | Where-Object { $_ -notmatch '\.md$' })
        if ($other.Count) {
            Say ("Your local edits conflict with the update in: " + ($other -join ', ')) 'Red'
            Say 'They are kept in `git stash list`. Nothing was built.' 'Red'
            Finish 1
        }
        foreach ($f in $conflicted) {   # Markdown notes: keep both sides (what came in first, then the local lines)
            $path = Join-Path $root $f
            $out = New-Object System.Collections.Generic.List[string]
            $inside = $false
            foreach ($line in [IO.File]::ReadAllLines($path)) {
                if ($line -match '^<<<<<<< ') { $inside = $true; continue }
                if ($inside -and $line -eq '=======') { continue }
                if ($inside -and $line -match '^>>>>>>> ') { $inside = $false; continue }
                $out.Add($line)
            }
            [IO.File]::WriteAllLines($path, $out, (New-Object System.Text.UTF8Encoding($false)))
            Invoke-Git add -- $f | Out-Null
            Invoke-Git reset -q -- $f | Out-Null
            Say "Kept both sides of $f (your version is also in git stash list)." 'Yellow'
        }
    }
}
$after = (Invoke-Git rev-parse HEAD) | Select-Object -Last 1
$new = @(Invoke-Git log --format='  %h %s' "$before..$after")
if ($new.Count) { Say ("{0} new commit(s):" -f $new.Count) 'Cyan'; $new | Select-Object -First 25 | ForEach-Object { Say $_ } }
else { Say 'No new commits.' }

$built = if (Test-Path $stamp) { (Get-Content $stamp -Raw).Trim() } else { '' }
if (-not $Force -and $built -eq $after -and (Test-Path (Join-Path $bin 'cleancad.exe'))) {
    Say 'Already built at this version: nothing to do (use -Force to build anyway).' 'Green'
    Finish 0
}

# 2. Build beside the running app: running exes can't be overwritten but can be renamed.
Get-ChildItem $bin -Recurse -Filter '*.running-*' -ErrorAction SilentlyContinue | ForEach-Object { try { Remove-Item $_.FullName -Force -ErrorAction Stop } catch {} }
foreach ($name in @('cleancad.exe', 'cleancad-guard.exe', 'core\kernel\cleancad-guard.exe')) {
    $f = Join-Path $bin $name
    if (Test-Path $f) {
        try { [IO.File]::Open($f, 'Open', 'ReadWrite', 'None').Close() }
        catch { Rename-Item $f ((Split-Path $f -Leaf) + '.running-' + (Get-Date -Format 'HHmmss')) -ErrorAction SilentlyContinue }
    }
}
Say "Building with $Jobs jobs (log: $log). This takes from a minute to half an hour, depending on what changed..." 'Cyan'
$env:CMAKE_BUILD_PARALLEL_LEVEL = "$Jobs"
$t0 = Get-Date
powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-windows.ps1') *> $log
$code = $LASTEXITCODE
$minutes = [math]::Round(((Get-Date) - $t0).TotalMinutes, 1)
$tests = Select-String -Path $log -Pattern 'tests passed' | Select-Object -Last 1
if ($code) {
    Say "The build failed after $minutes min (exit $code). Your CleanCAD was left as it was." 'Red'
    Select-String -Path $log -Pattern 'error C\d|error LNK|FAILED|CMake Error|tests failed' | Select-Object -First 15 | ForEach-Object { Say ('  ' + $_.Line.Trim()) 'Red' }
    Say "Full log: $log" 'Red'
    Finish 1
}
Set-Content -Path $stamp -Value $after -Encoding ascii
Say ("Built in $minutes min. " + $(if ($tests) { $tests.Line.Trim() } else { '' })) 'Green'

# 3. Restart on the new build.
if ($NoRestart) { Say 'Not restarted (-NoRestart): close and reopen CleanCAD to use the new build.' 'Yellow'; Finish 0 }
$running = Get-Process cleancad -ErrorAction SilentlyContinue
if ($running) { $running | Stop-Process -Force; Start-Sleep 2 }
Start-Process (Join-Path $bin 'cleancad.exe')
Say ($(if ($running) { 'CleanCAD restarted on the new build.' } else { 'CleanCAD started.' })) 'Green'
Finish 0
