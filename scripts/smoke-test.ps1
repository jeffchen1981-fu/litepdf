#!/usr/bin/env pwsh
#Requires -Version 5.1
# Smoke test: build artifact checks + cold-start render + timing budget.
# Exits non-zero on any failure; CI uses this as the final gate.
#
# #60: -ExpectDev / -ExpectRelease assert the window title's build marker.
# ci.yml passes -ExpectDev (title must carry "<VERSION>-dev"); release.yml
# passes -ExpectRelease (title must carry no version). With neither, only the
# document name is checked.
[CmdletBinding()]
param(
    [switch]$ExpectDev,
    [switch]$ExpectRelease
)

$ErrorActionPreference = "Stop"
if ($ExpectDev -and $ExpectRelease) { throw "-ExpectDev and -ExpectRelease are mutually exclusive" }
$repoRoot = Split-Path -Parent $PSScriptRoot

# Phase 12: this script force-kills each litepdf instance, which leaves the
# abnormal-exit marker behind, so the next launch would pop the crash-restore
# "restore previous tabs?" modal instead of opening the file we pass. Suppress
# restore for the whole smoke run; child processes inherit this env var.
$env:LITEPDF_NO_RESTORE = "1"

# Row 46 sets LITEPDF_EXTRACT_DELAY_MS for one launch. A value already in the caller's session
# would slow every earlier row, so save it, clear it, and restore it at the very end.
$origExtractDelay = $env:LITEPDF_EXTRACT_DELAY_MS
Remove-Item Env:LITEPDF_EXTRACT_DELAY_MS -ErrorAction SilentlyContinue

$exe     = Join-Path $repoRoot "build/Release/litepdf.exe"
$fixture = Join-Path $repoRoot "tests/fixtures/simple.pdf"

if (-not (Test-Path $exe)) {
    throw "exe not found at $exe - build first"
}
if (-not (Test-Path $fixture)) {
    throw "fixture not found at $fixture"
}

# cjk-system-font-loader: dropped the embedded CJK font (TOFU_CJK); CJK now
# renders from Windows system fonts. Release build ~7.25 MB. 12 MB leaves headroom.
$maxBytes = 12MB
$size = (Get-Item $exe).Length
if ($size -gt $maxBytes) {
    throw "litepdf.exe is $size bytes, exceeds budget of $maxBytes bytes"
}
Write-Host "[OK] exe size: $size bytes"

# #156: litepdf's crash handler writes a minidump to %LOCALAPPDATA%\LitePDF\crashes
# for each unhandled exception. A crash that a step's checks cannot see (#155),
# or one after they pass, would otherwise go unreported, so list the dumps before
# the first launch and fail if a new one appears. Compare by name, not by count:
# every launch that does not forward to a running instance prunes the folder to
# its newest 5 dumps, so older dumps, this run's included, can vanish.
$crashDir = Join-Path $env:LOCALAPPDATA "LitePDF\crashes"
function Get-CrashDumpNames {
    if (-not (Test-Path -LiteralPath $crashDir)) { return }
    Get-ChildItem -LiteralPath $crashDir -File |
        Where-Object { $_.Extension -eq ".dmp" } |
        ForEach-Object { $_.Name }
}
$crashBaseline = @(Get-CrashDumpNames)
$crashDumpsChecked = $false

# Returns the names of the dumps that were not there before the first launch.
# Copies each to build/smoke-crashes, which ci.yml uploads when the job fails,
# with the exe and pdb that produced it, so the dump can be read without
# rebuilding that commit.
function Get-NewCrashDumps {
    $new = @(Get-CrashDumpNames | Where-Object { $crashBaseline -notcontains $_ })
    if ($new.Count -gt 0) {
        $keep = Join-Path $repoRoot "build/smoke-crashes"
        New-Item -ItemType Directory -Force -Path $keep | Out-Null
        foreach ($name in $new) {
            # A later launch may have pruned it since the listing.
            Copy-Item -LiteralPath (Join-Path $crashDir $name) -Destination $keep -Force -ErrorAction SilentlyContinue
        }
        # Best effort: a failed copy must not replace the crash report.
        $pdb = [System.IO.Path]::ChangeExtension($exe, ".pdb")
        foreach ($file in @($exe, $pdb)) {
            Copy-Item -LiteralPath $file -Destination $keep -Force -ErrorAction SilentlyContinue
        }
    }
    return $new
}

function Write-NewCrashDumps {
    param([string[]]$Names)
    Write-Host "litepdf crashed during the smoke run; new crash dump(s) in ${crashDir}:"
    foreach ($name in $Names) { Write-Host "  $name" }
}

# HKCU\SOFTWARE\LitePDF\Settings holds the two layout preferences: ContinuousScroll
# picks the layout every launch opens in (#55 spec 7.2), TwoPageContinuous the one a
# tab gets when Two-Page Spread is turned on (#167). They are the user's own settings,
# so capture both before the first launch; the run puts them back at the end and on
# failure. Unexpanded, so a value of another type goes back as it was.
$stripKey = "HKCU:\SOFTWARE\LitePDF\Settings"
$stripPrefNames = @("ContinuousScroll", "TwoPageContinuous")
$stripHadKey = Test-Path $stripKey
$stripPrior = @{}
if ($stripHadKey) {
    $stripKeyItem = Get-Item $stripKey
    foreach ($prefName in $stripPrefNames) {
        if ($stripKeyItem.GetValueNames() -contains $prefName) {
            $stripPrior[$prefName] = @{
                Value = $stripKeyItem.GetValue($prefName, $null, "DoNotExpandEnvironmentNames")
                Kind  = $stripKeyItem.GetValueKind($prefName).ToString()
            }
        }
    }
}

# A preference's value in the registry, as the menu item's write oracle; $null when
# the value is absent.
function Get-ContinuousPref {
    param([string]$Name = "ContinuousScroll")
    $v = Get-ItemProperty -Path $stripKey -Name $Name -ErrorAction SilentlyContinue
    if ($null -eq $v) { return $null }
    return $v.$Name
}

# Removes both values, so the next launch opens in the default layout. Does nothing
# when the key does not exist (a CI runner has none) or once the user's values have
# been put back: Windows PowerShell runs a finally before the script's trap, and
# the latch keeps the result the same in either order.
$prefRestored = $false
function Set-SmokeDefaultPref {
    if ($script:prefRestored -or -not (Test-Path $stripKey)) { return }
    foreach ($prefName in $stripPrefNames) {
        Remove-ItemProperty -Path $stripKey -Name $prefName -ErrorAction SilentlyContinue
    }
}

# Puts the user's values back as they were before the run (or removes them), and
# removes the key if the run created it and it is empty. A second call does nothing.
function Restore-ContinuousPref {
    if ($script:prefRestored) { return }
    foreach ($prefName in $stripPrefNames) {
        if ($stripPrior.ContainsKey($prefName)) {
            if (-not (Test-Path $stripKey)) { New-Item -Path $stripKey -Force | Out-Null }
            $prior = $stripPrior[$prefName]
            Set-ItemProperty -Path $stripKey -Name $prefName -Value $prior.Value -Type $prior.Kind
        } elseif (Test-Path $stripKey) {
            Remove-ItemProperty -Path $stripKey -Name $prefName -ErrorAction SilentlyContinue
        }
    }
    if (-not $stripHadKey -and (Test-Path $stripKey)) {
        $stripKeyItem = Get-Item $stripKey
        if ($stripKeyItem.ValueCount -eq 0 -and $stripKeyItem.SubKeyCount -eq 0) {
            Remove-Item -Path $stripKey -Force
        }
    }
    $script:prefRestored = $true
}

# A failing step throws, which skips the check at the end of the script, so list
# new dumps here too: a crash is often why the step failed. break rethrows the
# step's error. The layout preferences are put back first.
trap {
    try { Restore-ContinuousPref } catch { }
    if (($null -ne $crashBaseline) -and -not $crashDumpsChecked) {
        try {
            $newDumps = @(Get-NewCrashDumps)
            if ($newDumps.Count -gt 0) { Write-NewCrashDumps -Names $newDumps }
        } catch { }
    }
    break
}

# The rest of the script runs inside one try, whose finally puts the user's
# layout preferences back. The trap restores too, but a stopped pipeline
# (Ctrl+C) runs finally blocks and cuts off the trap's calls. The body is not
# indented, to keep the rows where they were.
try {

# Every row that does not set the preference itself runs in the default layout
# (spec 9.3).
Set-SmokeDefaultPref

# Ends a step by killing its litepdf instance. Stop-Process says nothing when
# the process has already gone, so a crash after the step's checks passed went
# unreported (#156): fail with its exit code instead. Stop-Process also returns
# before the process is gone, and a launch that still finds the dying instance's
# single-instance mutex tries to forward to it and exits 1, so wait for the exit.
function Stop-LitePDF {
    param(
        [System.Diagnostics.Process]$Process,
        [string]$Step
    )
    if ($Process.HasExited) {
        throw "litepdf.exe exited before the end of the $Step step (exit code $($Process.ExitCode))"
    }
    Stop-Process -Id $Process.Id -Force -ErrorAction SilentlyContinue
    if (-not $Process.WaitForExit(5000)) {
        throw "litepdf.exe did not exit within 5 s of being stopped at the end of the $Step step"
    }
}

# Phase 3 smoke: launch with a fixture + --log-timings, confirm the window
# opens (proxy for first-page render), and assert the cold-start timing line
# is within budget. If the window never shows, the renderer never ran, so we
# wouldn't see the timing line either - window-open check from Phase 0 is
# subsumed by this phase.

$errFile = Join-Path $repoRoot "timings.log"
if (Test-Path $errFile) { Remove-Item $errFile -Force }

Write-Host "Launching: $exe $fixture --log-timings"
$proc = Start-Process -FilePath $exe `
    -ArgumentList @($fixture, "--log-timings") `
    -RedirectStandardError $errFile `
    -PassThru -NoNewWindow
# A -NoNewWindow process object keeps no handle unless one is read, and then
# ExitCode reads empty once the process has exited. Read it now, here and after
# every launch below, so a crash reports its exit code.
$null = $proc.Handle

# Poll for MainWindowHandle up to 5 s (slow HDDs / cold-cache CI).
$deadline = (Get-Date).AddSeconds(5)
$hwnd = [IntPtr]::Zero
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 100
    if ($proc.HasExited) {
        if (Test-Path $errFile) {
            Write-Host "stderr:"
            Get-Content $errFile | ForEach-Object { Write-Host "  $_" }
        }
        throw "litepdf.exe exited during startup (exit code $($proc.ExitCode))"
    }
    $proc.Refresh()
    if ($proc.MainWindowHandle -ne [IntPtr]::Zero) {
        $hwnd = $proc.MainWindowHandle
        break
    }
}
if ($hwnd -eq [IntPtr]::Zero) {
    Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
    throw "litepdf.exe did not create a main window within 5 s"
}
Write-Host "[OK] main window handle: $hwnd"

# Let the first-frame render + timing log land.
Start-Sleep -Seconds 2

Stop-LitePDF -Process $proc -Step "cold-start"
Start-Sleep -Milliseconds 500  # allow stderr buffers to flush

if (-not (Test-Path $errFile)) {
    throw "no timings.log produced at $errFile"
}
$lines = Get-Content $errFile
$timingLine = $lines | Where-Object { $_ -match "LitePDF cold-start:" } | Select-Object -First 1
if (-not $timingLine) {
    Write-Host "stderr contents:"
    $lines | ForEach-Object { Write-Host "  $_" }
    throw "no 'LitePDF cold-start:' line found in stderr"
}

Write-Host "[OK] timing line: $timingLine"

if ($timingLine -match "T0->T4=(\d+)\s*ms") {
    $t4 = [int]$Matches[1]
    # ABSOLUTE CEILING, not the regression gate. This is the GUI T0->T4 line
    # (WARP-inclusive: D2D factory + blit run under software rendering in CI),
    # which is too GPU-noisy to gate at +/-10%. The Phase 11 benchmark gate
    # (.github/workflows/benchmark.yml) protects the CPU path via the headless
    # litepdf-cli harness; this check only catches a gross liveness/ceiling
    # blowout. Dev measured ~233 ms; CI runners are typically 3-5x slower.
    $budget = 1500
    if ($t4 -gt $budget) {
        throw "cold-start T0->T4 = $t4 ms exceeds budget $budget ms"
    }
    Write-Host "[OK] cold-start T0->T4 = $t4 ms (budget $budget ms)"
} else {
    throw "could not parse T0->T4 from timing line: $timingLine"
}

Remove-Item $errFile -Force -ErrorAction SilentlyContinue

# Phase 4 smoke: launch with bookmarks.pdf to exercise the outline-pane path.
# Confirms the MainWindow + OutlinePane + MRU stack comes up cleanly on a
# document with bookmark entries. Liveness-only - no timing assertion here,
# since the cold-start budget is already covered by the simple.pdf run above.

$bookmarksFixture = Join-Path $repoRoot "tests/fixtures/bookmarks.pdf"
if (-not (Test-Path $bookmarksFixture)) {
    throw "fixture not found at $bookmarksFixture"
}

Write-Host "Launching: $exe $bookmarksFixture"
$proc2 = Start-Process -FilePath $exe `
    -ArgumentList @($bookmarksFixture) `
    -PassThru -NoNewWindow
$null = $proc2.Handle

$deadline2 = (Get-Date).AddSeconds(5)
$hwnd2 = [IntPtr]::Zero
while ((Get-Date) -lt $deadline2) {
    Start-Sleep -Milliseconds 100
    if ($proc2.HasExited) {
        throw "litepdf.exe exited during bookmarks.pdf startup (exit code $($proc2.ExitCode))"
    }
    $proc2.Refresh()
    if ($proc2.MainWindowHandle -ne [IntPtr]::Zero) {
        $hwnd2 = $proc2.MainWindowHandle
        break
    }
}
if ($hwnd2 -eq [IntPtr]::Zero) {
    Stop-Process -Id $proc2.Id -Force -ErrorAction SilentlyContinue
    throw "litepdf.exe did not create a main window within 5 s for bookmarks.pdf"
}
Write-Host "[OK] bookmarks.pdf main window handle: $hwnd2"

# Title is set in MainWindow WM_USER_OPEN_OK to "LitePDF[ <ver>-dev] <U+2014> <label>",
# so it takes a moment past the bare window creation for the title to update.
# The dash is built from its code point: this file has no BOM, and Windows
# PowerShell 5.1 on a non-UTF-8 code page would misread a literal em dash.
$dash = [string][char]0x2014
if ($ExpectDev) {
    $verTriple = ((Get-Content (Join-Path $repoRoot "VERSION") -Raw).Trim()) -replace '-.*$', ''
    $titlePattern = "^LitePDF " + [regex]::Escape($verTriple) + "-dev " + $dash + " bookmarks"
} elseif ($ExpectRelease) {
    $titlePattern = "^LitePDF " + $dash + " bookmarks"
} else {
    $titlePattern = "bookmarks"
}
# The worker posts WM_USER_OPEN_OK whenever it finishes, which on a slow CI
# runner can be after a fixed sleep has ended (#150), so poll the title until
# it matches or 5 s pass, and report the last title read.
$titleDeadline = (Get-Date).AddSeconds(5)
$title2 = ""
while ((Get-Date) -lt $titleDeadline) {
    Start-Sleep -Milliseconds 100
    if ($proc2.HasExited) {
        throw "litepdf.exe exited while waiting for the bookmarks.pdf title (exit code $($proc2.ExitCode))"
    }
    $proc2.Refresh()
    $title2 = $proc2.MainWindowTitle
    if ($title2 -match $titlePattern) { break }
}
if ($title2 -notmatch $titlePattern) {
    Stop-Process -Id $proc2.Id -Force -ErrorAction SilentlyContinue
    throw "bookmarks.pdf window title '$title2' did not match '$titlePattern'"
}
Write-Host "[OK] bookmarks.pdf window title: $title2"

Stop-LitePDF -Process $proc2 -Step "bookmarks.pdf"
Start-Sleep -Milliseconds 500

# Phase 5 multi-tab + single-instance smoke: launch simple.pdf, then a second
# litepdf.exe with bookmarks.pdf. The second invocation should forward via
# single-instance IPC (WM_COPYDATA) to the first, exit with code 0, and leave
# the first instance with 2 tabs (active = most-recently-forwarded, index 1).

Write-Host "Launching first instance: $exe $fixture (simple.pdf)"
$proc3 = Start-Process -FilePath $exe `
    -ArgumentList @($fixture) `
    -PassThru -NoNewWindow
$null = $proc3.Handle
$deadline3 = (Get-Date).AddSeconds(5)
$hwnd3 = [IntPtr]::Zero
while ((Get-Date) -lt $deadline3) {
    Start-Sleep -Milliseconds 100
    if ($proc3.HasExited) { throw "first instance exited during startup (code $($proc3.ExitCode))" }
    $proc3.Refresh()
    if ($proc3.MainWindowHandle -ne [IntPtr]::Zero) { $hwnd3 = $proc3.MainWindowHandle; break }
}
if ($hwnd3 -eq [IntPtr]::Zero) {
    Stop-Process -Id $proc3.Id -Force -ErrorAction SilentlyContinue
    throw "first instance did not create a main window within 5 s"
}
Write-Host "[OK] first instance main window: $hwnd3"

# Let WM_USER_OPEN_OK land so the first tab is actually registered before the
# forwarder races in with a second WM_COPYDATA.
Start-Sleep -Seconds 1

Write-Host "Launching second instance (forwarder): $exe $bookmarksFixture"
$fwd = Start-Process -FilePath $exe `
    -ArgumentList @($bookmarksFixture) `
    -PassThru -NoNewWindow -Wait
if ($fwd.ExitCode -ne 0) {
    Stop-Process -Id $proc3.Id -Force -ErrorAction SilentlyContinue
    throw "forwarder exited with code $($fwd.ExitCode), expected 0"
}
Write-Host "[OK] forwarder exited with code 0"

# Poll the first instance's tab count via ux-probe tab-enum.
$uxProbe = Join-Path $PSScriptRoot "ux-probe.ps1"
$tabCount = -1
$activeIdx = -1
$tabLabels = @()
$tabEnumError = $null
$pollDeadline = (Get-Date).AddSeconds(5)
while ((Get-Date) -lt $pollDeadline) {
    Start-Sleep -Milliseconds 200
    try {
        $raw = & $uxProbe tab-enum 2>&1 | Out-String
    } catch {
        # tab-enum throws only when it found the tab control but could not
        # read litepdf's memory, which a retry will not fix. Stop polling and
        # let the checks below report it.
        $tabEnumError = $_.Exception.Message
        break
    }
    try {
        $obj = $raw | ConvertFrom-Json -ErrorAction Stop
        $tabCount = [int]$obj.count
        $activeIdx = [int]$obj.active
        $tabLabels = @($obj.labels)
        if ($tabCount -ge 2) { break }
    } catch {
        # ux-probe may still be coming up or emit diagnostic lines; keep polling.
    }
}
# #155: tab-enum once crashed this instance on every run, after the count and
# active index were already read, so check that it is still alive and that the
# labels came back: they are the part a crashed read cannot fake.
if ($proc3.HasExited) {
    throw "first instance exited during tab-enum (exit code $($proc3.ExitCode))"
}
if ($null -ne $tabEnumError) {
    Stop-Process -Id $proc3.Id -Force -ErrorAction SilentlyContinue
    throw "tab-enum failed: $tabEnumError"
}
if ($tabCount -ne 2) {
    Stop-Process -Id $proc3.Id -Force -ErrorAction SilentlyContinue
    throw "expected 2 tabs after forwarder, got $tabCount"
}
if ($activeIdx -ne 1) {
    Stop-Process -Id $proc3.Id -Force -ErrorAction SilentlyContinue
    throw "expected active tab index 1 (most recent forward), got $activeIdx"
}
$expectedLabels = @("simple.pdf", "bookmarks.pdf")
if (($tabLabels -join "|") -ne ($expectedLabels -join "|")) {
    Stop-Process -Id $proc3.Id -Force -ErrorAction SilentlyContinue
    throw "expected tab labels [$($expectedLabels -join ', ')], got [$($tabLabels -join ', ')]"
}
Write-Host "[OK] first instance has 2 tabs, active=1, labels: $($tabLabels -join ', ')"

Stop-LitePDF -Process $proc3 -Step "multi-tab"
Start-Sleep -Milliseconds 500

# Phase 6 Task 10: in-doc find bar smoke. Launch search.pdf, post WM_COMMAND
# IDM_FIND (40042) to show the find bar, then confirm a child window with the
# "LitePDFFindBar" class becomes visible, and that its counter follows Find
# Next, Find Previous and the wrap-around (#274).

$searchFixture = Join-Path $repoRoot "tests/fixtures/search.pdf"
if (-not (Test-Path $searchFixture)) {
    throw "fixture not found at $searchFixture"
}

Write-Host "Launching for find-bar smoke: $exe $searchFixture"
$proc4 = Start-Process -FilePath $exe `
    -ArgumentList @($searchFixture) `
    -PassThru -NoNewWindow
$null = $proc4.Handle
$deadline4 = (Get-Date).AddSeconds(5)
$hwnd4 = [IntPtr]::Zero
while ((Get-Date) -lt $deadline4) {
    Start-Sleep -Milliseconds 100
    if ($proc4.HasExited) {
        throw "litepdf.exe exited during search.pdf startup (code $($proc4.ExitCode))"
    }
    $proc4.Refresh()
    if ($proc4.MainWindowHandle -ne [IntPtr]::Zero) {
        $hwnd4 = $proc4.MainWindowHandle
        break
    }
}
if ($hwnd4 -eq [IntPtr]::Zero) {
    Stop-Process -Id $proc4.Id -Force -ErrorAction SilentlyContinue
    throw "litepdf.exe did not create a main window for search.pdf"
}
# Let first tab finish opening before we fire Ctrl+F.
Start-Sleep -Seconds 1

# A command posted with `ux-probe send-cmd` runs when litepdf's UI thread gets
# to it, which on a slow CI runner can be after a fixed sleep has ended (PR
# #148 saw the results panel still visible 300 ms after F6). Re-read a probe
# every 100 ms until $Until accepts the parsed state or $TimeoutSeconds
# expires, and return the last raw reading for the caller to check and report.
function Wait-UxProbeState {
    param(
        [string]$Probe,
        [scriptblock]$Until,
        [int]$TimeoutSeconds = 5
    )
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    $raw = ""
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 100
        $raw = & $uxProbe $Probe 2>&1 | Out-String
        try {
            $state = $raw | ConvertFrom-Json -ErrorAction Stop
            if (& $Until $state) { break }
        } catch {
            # ux-probe may emit diagnostic lines; keep polling.
        }
    }
    return $raw
}

# Post IDM_FIND (40042) via ux-probe send-cmd.
& $uxProbe send-cmd 40042 | Out-Null

# Confirm a LitePDFFindBar child is present + visible.
$findState = Wait-UxProbeState -Probe find-bar-state -Until { param($s) $s.present -and $s.visible }
if ($proc4.HasExited) {
    throw "litepdf.exe exited after Ctrl+F (exit code $($proc4.ExitCode))"
}
# Parse first and check outside the try, so each check's own message is the one
# reported instead of the catch's generic one (#153).
$fb = $null
try { $fb = $findState | ConvertFrom-Json -ErrorAction Stop } catch { }
if ($null -eq $fb) {
    Stop-Process -Id $proc4.Id -Force -ErrorAction SilentlyContinue
    throw "find-bar-state probe failed: $findState"
}
if (-not $fb.present) {
    Stop-Process -Id $proc4.Id -Force -ErrorAction SilentlyContinue
    throw "find bar child window not found after Ctrl+F: $findState"
}
if (-not $fb.visible) {
    Stop-Process -Id $proc4.Id -Force -ErrorAction SilentlyContinue
    throw "find bar present but not visible after Ctrl+F"
}
Write-Host "[OK] find bar child visible after Ctrl+F"

# Waits for the find bar's counter to read $Expected, or throws after 5 s.
function Wait-FindCounter {
    param([System.Diagnostics.Process]$Process, [string]$Expected, [string]$What)
    $raw = Wait-UxProbeState -Probe find-bar-state -Until { param($s) $s.counter -ceq $Expected }
    if ($Process.HasExited) {
        throw "litepdf.exe exited while waiting for the find counter $What (exit code $($Process.ExitCode))"
    }
    $s = $null
    try { $s = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $s -or $s.counter -cne $Expected) {
        Stop-Process -Id $Process.Id -Force -ErrorAction SilentlyContinue
        throw "find counter $What is not '$Expected' within 5 s: $raw"
    }
}

# search.pdf has 15 "Lorem". 40043 is IDM_FIND_NEXT, 40044 IDM_FIND_PREV.
& $uxProbe find-text Lorem | Out-Null
Wait-FindCounter -Process $proc4 -Expected "15 hits" -What "after typing the query"
& $uxProbe send-cmd 40043 | Out-Null
Wait-FindCounter -Process $proc4 -Expected "1 / 15" -What "after the first Find Next"
& $uxProbe send-cmd 40043 | Out-Null
Wait-FindCounter -Process $proc4 -Expected "2 / 15" -What "after the second Find Next"
& $uxProbe send-cmd 40044 | Out-Null
& $uxProbe send-cmd 40044 | Out-Null
Wait-FindCounter -Process $proc4 -Expected "15 / 15" -What "after Find Previous wraps past the first hit"
& $uxProbe send-cmd 40043 | Out-Null
Wait-FindCounter -Process $proc4 -Expected "1 / 15" -What "after Find Next wraps past the last hit"
Write-Host "[OK] find counter follows Find Next, Find Previous and the wrap-around"

Stop-LitePDF -Process $proc4 -Step "find-bar"
Start-Sleep -Milliseconds 500

# Phase 6 Task 14: cross-tab find smoke. Launch with two fixtures so the
# first instance opens two tabs (search.pdf + bookmarks.pdf — two distinct
# paths because single-instance IPC dedups by path if we passed the same
# file twice). Post WM_COMMAND IDM_CROSS_TAB_FIND (40045) and confirm a
# LitePDFResultsPanel child becomes visible. As with the find-bar smoke
# above, no crash + correct child-window class is evidence that WM_CREATE
# wiring + accelerator + on_cross_tab_find reach the panel. The step then
# searches and checks the row count around a tab close with the panel hidden.
# Row-click navigation and per-hit highlighting are manual-QA territory.

Write-Host "Launching first instance for cross-tab find: $exe $searchFixture"
$proc5 = Start-Process -FilePath $exe `
    -ArgumentList @($searchFixture) `
    -PassThru -NoNewWindow
$null = $proc5.Handle
$deadline5 = (Get-Date).AddSeconds(5)
$hwnd5 = [IntPtr]::Zero
while ((Get-Date) -lt $deadline5) {
    Start-Sleep -Milliseconds 100
    if ($proc5.HasExited) {
        throw "litepdf.exe exited during cross-tab startup (code $($proc5.ExitCode))"
    }
    $proc5.Refresh()
    if ($proc5.MainWindowHandle -ne [IntPtr]::Zero) {
        $hwnd5 = $proc5.MainWindowHandle
        break
    }
}
if ($hwnd5 -eq [IntPtr]::Zero) {
    Stop-Process -Id $proc5.Id -Force -ErrorAction SilentlyContinue
    throw "litepdf.exe did not create a main window for cross-tab smoke"
}
# Files open asynchronously and a tab is added when its open completes, so wait
# for the first tab before forwarding the second: the order matters below.
function Wait-CrossTabLabels {
    param([string]$Labels)
    $raw = Wait-UxProbeState -Probe tab-enum -Until { param($s) ($s.labels -join "|") -eq $Labels }
    if ($proc5.HasExited) {
        throw "litepdf.exe exited while opening tabs for the cross-tab search (exit code $($proc5.ExitCode))"
    }
    $s = $null
    try { $s = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $s -or ($s.labels -join "|") -ne $Labels -or $s.active -ne $s.count - 1) {
        Stop-Process -Id $proc5.Id -Force -ErrorAction SilentlyContinue
        throw "expected tabs $Labels with the last one active before the cross-tab search: $raw"
    }
}
Wait-CrossTabLabels "search.pdf"

# Forward bookmarks.pdf to the first instance so the tab count is 2.
Write-Host "Forwarding second fixture: $exe $bookmarksFixture"
$fwd5 = Start-Process -FilePath $exe `
    -ArgumentList @($bookmarksFixture) `
    -PassThru -NoNewWindow -Wait
if ($fwd5.ExitCode -ne 0) {
    Stop-Process -Id $proc5.Id -Force -ErrorAction SilentlyContinue
    throw "cross-tab forwarder exited with code $($fwd5.ExitCode), expected 0"
}
# The tab close below must close bookmarks.pdf, the active tab: search.pdf has the
# matches for the second search.
Wait-CrossTabLabels "search.pdf|bookmarks.pdf"

# Post IDM_CROSS_TAB_FIND (40045) via ux-probe.
& $uxProbe send-cmd 40045 | Out-Null

# Confirm the ResultsPanel child is present + visible.
$rpState = Wait-UxProbeState -Probe results-panel-state -Until { param($s) $s.present -and $s.visible }
if ($proc5.HasExited) {
    throw "litepdf.exe exited after Ctrl+Shift+F (exit code $($proc5.ExitCode))"
}
$rp = $null
try { $rp = $rpState | ConvertFrom-Json -ErrorAction Stop } catch { }
if ($null -eq $rp) {
    Stop-Process -Id $proc5.Id -Force -ErrorAction SilentlyContinue
    throw "results-panel-state probe failed: $rpState"
}
if (-not $rp.present) {
    Stop-Process -Id $proc5.Id -Force -ErrorAction SilentlyContinue
    throw "results panel child window not found after Ctrl+Shift+F: $rpState"
}
if (-not $rp.visible) {
    Stop-Process -Id $proc5.Id -Force -ErrorAction SilentlyContinue
    throw "results panel present but not visible after Ctrl+Shift+F"
}
Write-Host "[OK] results panel visible after Ctrl+Shift+F"

# Returns the results list's row count once $Until accepts the panel state, or
# throws with $What when it does not within 5 s. Checks the process first: a
# gone window reads rows = $null, which must not pass for 0.
function Wait-ResultsRows {
    param([scriptblock]$Until, [string]$What)
    $raw = Wait-UxProbeState -Probe results-panel-state -Until $Until
    if ($proc5.HasExited) {
        throw "litepdf.exe exited while waiting for $What (exit code $($proc5.ExitCode))"
    }
    $s = $null
    try { $s = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $s -or -not $s.present -or -not (& $Until $s)) {
        Stop-Process -Id $proc5.Id -Force -ErrorAction SilentlyContinue
        throw "$What not seen within 5 s: $raw"
    }
    return [int]$s.rows
}

& $uxProbe results-query Lorem | Out-Null
$rows = Wait-ResultsRows -Until { param($s) $s.rows -gt 0 } -What "rows for 'Lorem'"
Write-Host "[OK] results panel lists $rows rows for 'Lorem'"

# F6 toggles the panel off. on_toggle_results only hides the panel, so it must
# still be present: a gone main window also reads {"present":false,"visible":false},
# and checking only visible would pass when litepdf has crashed (#150).
& $uxProbe send-cmd 40046 | Out-Null
$rpState2 = Wait-UxProbeState -Probe results-panel-state -Until { param($s) -not $s.visible }
if ($proc5.HasExited) {
    throw "litepdf.exe exited after F6 (exit code $($proc5.ExitCode))"
}
# Parse first and check outside the try, so each check's own message is the one
# reported instead of the catch's generic one.
$rp2 = $null
try { $rp2 = $rpState2 | ConvertFrom-Json -ErrorAction Stop } catch { }
if ($null -eq $rp2) {
    Stop-Process -Id $proc5.Id -Force -ErrorAction SilentlyContinue
    throw "results-panel-state post-toggle probe failed: $rpState2"
}
if (-not $rp2.present) {
    Stop-Process -Id $proc5.Id -Force -ErrorAction SilentlyContinue
    throw "results panel child window not found after F6 toggle: $rpState2"
}
if ($rp2.visible) {
    Stop-Process -Id $proc5.Id -Force -ErrorAction SilentlyContinue
    throw "results panel still visible after F6 toggle"
}
Write-Host "[OK] results panel hidden after F6"

# Closing a searched tab with the panel hidden must drop the cross-tab results:
# they hold the closed tab's DocumentView by raw pointer, and the next search
# would write to it. Rows still listed here mean the pointer is still held.
& $uxProbe send-cmd 40030 | Out-Null
$null = Wait-ResultsRows -Until { param($s) $s.rows -eq 0 } `
    -What "an empty results list after closing a tab with the panel hidden"
Write-Host "[OK] closing a tab with the results panel hidden cleared its rows"

# The next search runs on the tab that is left.
& $uxProbe send-cmd 40046 | Out-Null
$null = Wait-ResultsRows -Until { param($s) $s.visible } -What "the results panel after a second F6"
& $uxProbe results-query Lorem | Out-Null
$rows = Wait-ResultsRows -Until { param($s) $s.rows -gt 0 } -What "rows for 'Lorem' after the tab close"
Write-Host "[OK] results panel lists $rows rows after the tab close"

# #274: a click on a row moves the find position there, and Find Next goes on
# from it. The counter is kept up to date while the find bar is hidden.
$null = Wait-ResultsRows -Until { param($s) $s.rows -eq 15 } -What "all 15 rows for 'Lorem'"
& $uxProbe results-click 2 | Out-Null
Wait-FindCounter -Process $proc5 -Expected "3 / 15" -What "after a click on the third row"
& $uxProbe send-cmd 40043 | Out-Null
Wait-FindCounter -Process $proc5 -Expected "4 / 15" -What "after Find Next from the clicked row"
Write-Host "[OK] find counter follows a results-panel row click"

Stop-LitePDF -Process $proc5 -Step "cross-tab find"
Start-Sleep -Milliseconds 500

# Phase 7 Task 9: thumbnail pane open/close smoke. Launch with bookmarks.pdf
# (multi-page so the thumb model has rows to render), post WM_COMMAND
# IDM_VIEW_THUMBS (40060) to show the pane via the F4 path, then post it
# again to hide. Liveness-only — same pattern as the find-bar smoke above:
# the ThumbnailPane is a plain SysListView32 (no bespoke window class), so
# distinguishing it from the cross-tab ResultsPanel ListView via FindWindowEx
# isn't worth the complexity here. No-crash + accelerator+toggle round-trip
# is sufficient evidence that lazy ensure_thumb_pane(), ThumbnailRenderer,
# and ThumbCache wire up cleanly. Per-row paint correctness is covered by
# unit tests + manual QA.
Write-Host "Launching for thumb-pane smoke: $exe $bookmarksFixture"
$proc6 = Start-Process -FilePath $exe `
    -ArgumentList @($bookmarksFixture) `
    -PassThru -NoNewWindow
$null = $proc6.Handle
$deadline6 = (Get-Date).AddSeconds(5)
$hwnd6 = [IntPtr]::Zero
while ((Get-Date) -lt $deadline6) {
    Start-Sleep -Milliseconds 100
    if ($proc6.HasExited) {
        throw "litepdf.exe exited during thumb-pane startup (code $($proc6.ExitCode))"
    }
    $proc6.Refresh()
    if ($proc6.MainWindowHandle -ne [IntPtr]::Zero) {
        $hwnd6 = $proc6.MainWindowHandle
        break
    }
}
if ($hwnd6 -eq [IntPtr]::Zero) {
    Stop-Process -Id $proc6.Id -Force -ErrorAction SilentlyContinue
    throw "litepdf.exe did not create a main window for thumb-pane smoke"
}
# Let the first tab finish opening + Direct2D first frame land before we
# fire F4 — ensures DocumentView is fully constructed.
Start-Sleep -Seconds 1

# #55: the rows outside the strip section run in the default layout, the strip
# (spec 9.3). Check both halves: the value is absent, not a leftover 1, and the
# canvas really shows the strip.
$thumbPref = Get-ContinuousPref
if ($null -ne $thumbPref) {
    Stop-Process -Id $proc6.Id -Force -ErrorAction SilentlyContinue
    throw "precondition: the thumb-pane row must run in the default layout, but ContinuousScroll is '$thumbPref'"
}
$thumbScroll = Wait-UxProbeState -Probe canvas-scroll -Until { param($s) $s.present -and $s.vscroll }
$thumbCs = $null
try { $thumbCs = $thumbScroll | ConvertFrom-Json -ErrorAction Stop } catch { }
if ($null -eq $thumbCs -or -not $thumbCs.vscroll) {
    Stop-Process -Id $proc6.Id -Force -ErrorAction SilentlyContinue
    throw "precondition: the thumb-pane row must run in the strip (the default), but the canvas has no scroll bar: $thumbScroll"
}

# Post IDM_VIEW_THUMBS (40060). First press lazy-creates the ThumbnailPane,
# kicks off ThumbnailRenderer for visible rows, and shows the pane.
& $uxProbe send-cmd 40060 | Out-Null
Start-Sleep -Milliseconds 800
$proc6.Refresh()
if ($proc6.HasExited) {
    throw "litepdf.exe exited after first F4 press (code $($proc6.ExitCode))"
}
Write-Host "[OK] thumb pane shown via F4 (process alive)"

# Second press should hide the pane (mutual-exclusion D10 path: thumb visible
# -> hide thumb). Process still alive == toggle path doesn't crash.
& $uxProbe send-cmd 40060 | Out-Null
Start-Sleep -Milliseconds 400
$proc6.Refresh()
if ($proc6.HasExited) {
    throw "litepdf.exe exited after second F4 press (code $($proc6.ExitCode))"
}
Write-Host "[OK] thumb pane hidden via F4 toggle (process alive)"

Stop-LitePDF -Process $proc6 -Step "thumb-pane"
Start-Sleep -Milliseconds 500

# ------------------------------------------------------- #55 continuous strip ----
# With HKCU\SOFTWARE\LitePDF\Settings\ContinuousScroll = 1 a document opens as one
# vertical strip of pages, and the canvas has a vertical scroll bar whose range is
# the strip's height in DIPs (spec 6.2). The oracles are the scroll bar's range and
# the status-bar page box, read through ux-probe; no pixels. Each row sets the
# preference it needs; finally hands the default back to the rows after it.
$largeFixture = Join-Path $repoRoot "tests/fixtures/large.pdf"
if (-not (Test-Path $largeFixture)) {
    throw "fixture not found at $largeFixture"
}

# One probe reading, parsed; $null when the probe printed something else.
function Read-UxProbeJson {
    param([string]$Probe)
    $raw = & $uxProbe $Probe 2>&1 | Out-String
    try { return ($raw | ConvertFrom-Json -ErrorAction Stop) } catch { return $null }
}

# Re-reads the canvas scroll bar and the page box every 100 ms until $Until
# (param($cs, $pb)) accepts both or $TimeoutSeconds expires. Returns the last
# pair as { cs, pb }; either is $null when its probe printed something else.
function Wait-StripState {
    param(
        [scriptblock]$Until,
        [int]$TimeoutSeconds = 5
    )
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    $last = [pscustomobject]@{ cs = $null; pb = $null }
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 100
        $cs = Read-UxProbeJson -Probe canvas-scroll
        $pb = Read-UxProbeJson -Probe page-box
        $last = [pscustomobject]@{ cs = $cs; pb = $pb }
        if ($null -ne $cs -and $null -ne $pb -and (& $Until $cs $pb)) { break }
    }
    return $last
}

function Format-StripState {
    param($State)
    return "canvas-scroll $($State.cs | ConvertTo-Json -Compress), page-box $($State.pb | ConvertTo-Json -Compress)"
}

# Launches litepdf on $Fixture (the caller has set ContinuousScroll) and waits until the
# canvas shows a laid-out strip: the scroll bar is there and its page is set, which
# paged mode never does. A document opens at 100%; unless -AtOpenZoom, the tab is then
# put at Fit Width, the zoom every row below was written against (they derive z from
# the viewport width). Returns the process; stops it before throwing.
function Start-StripLaunch {
    param(
        [string]$Fixture,
        [string]$Step,
        # ContinuousScroll is 0: wait for the paged first page instead (no scroll bar,
        # a page box reading 1).
        [switch]$Paged,
        # Leave the tab at the zoom it opened with (100%).
        [switch]$AtOpenZoom
    )
    Write-Host "Launching for continuous strip smoke ($Step): $exe $Fixture"
    $p = Start-Process -FilePath $exe -ArgumentList @($Fixture) -PassThru -NoNewWindow
    $null = $p.Handle
    $deadline = (Get-Date).AddSeconds(5)
    $hwnd = [IntPtr]::Zero
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 100
        if ($p.HasExited) {
            throw "litepdf.exe exited during the $Step startup (code $($p.ExitCode))"
        }
        $p.Refresh()
        if ($p.MainWindowHandle -ne [IntPtr]::Zero) {
            $hwnd = $p.MainWindowHandle
            break
        }
    }
    if ($hwnd -eq [IntPtr]::Zero) {
        Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
        throw "litepdf.exe did not create a main window for the $Step step"
    }
    if ($Paged) {
        $st = Wait-StripState -Until { param($cs, $pb) $cs.present -and -not $cs.vscroll -and $pb.text -eq "1" }
        if ($null -eq $st.cs -or $st.cs.vscroll -or $st.pb.text -ne "1") {
            Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
            throw "the $Step launch shows no paged first page 5 s after opening $Fixture : $(Format-StripState $st)"
        }
    } else {
        $st = Wait-StripState -Until { param($cs, $pb) $cs.present -and $cs.vscroll -and $cs.page -gt 0 }
        if ($null -eq $st.cs -or -not ($st.cs.vscroll -and $st.cs.page -gt 0)) {
            Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
            throw "the $Step launch shows no laid-out strip 5 s after opening $Fixture : $(Format-StripState $st)"
        }
    }
    if (-not $AtOpenZoom) {
        # The check mark is read through WM_INITMENUPOPUP, a sent message the UI thread
        # handles only between messages, so seeing Fit Width checked means the posted
        # command, refit and re-layout included, has run.
        & $uxProbe send-cmd 40012 | Out-Null   # IDM_ZOOM_FIT_WIDTH
        $deadline = (Get-Date).AddSeconds(5)
        $ms = $null
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 100
            $ms = Read-MenuState -Ids @("40012")
            if ($null -ne $ms -and [bool]$ms.items.'40012'.checked) { break }
        }
        if ($null -eq $ms -or -not [bool]$ms.items.'40012'.checked) {
            Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
            throw "the $Step launch: Fit Width (40012) is not checked 5 s after posting it: $($ms | ConvertTo-Json -Compress -Depth 5)"
        }
    }
    return $p
}

# Polls the registry value until it equals $Expected or $TimeoutSeconds expires;
# returns the last reading.
function Wait-ContinuousPref {
    param(
        [int]$Expected,
        [int]$TimeoutSeconds = 5,
        [string]$Name = "ContinuousScroll"
    )
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    $v = Get-ContinuousPref -Name $Name
    while ((Get-Date) -lt $deadline -and $v -ne $Expected) {
        Start-Sleep -Milliseconds 100
        $v = Get-ContinuousPref -Name $Name
    }
    return $v
}

# One menu-state reading for the given command ids, parsed; $null when the probe
# printed something else. Items are read as $ms.items.'<id>'.
function Read-MenuState {
    param([string[]]$Ids)
    $raw = & $uxProbe menu-state @Ids 2>&1 | Out-String
    try { return ($raw | ConvertFrom-Json -ErrorAction Stop) } catch { return $null }
}

# Forwards $Path to the running instance as another tab (single-instance forwarding).
# The forwarder must exit 0 within 10 s; one still running at the deadline is killed,
# so no stray instance outlives the run.
function Send-ForwardedFile {
    param([string]$Path)
    $fwd = Start-Process -FilePath $exe -ArgumentList @($Path) -PassThru -NoNewWindow
    $null = $fwd.Handle
    if (-not $fwd.WaitForExit(10000)) {
        Stop-Process -Id $fwd.Id -Force -ErrorAction SilentlyContinue
        [void]$fwd.WaitForExit(5000)
        throw "the forwarder for $Path did not exit within 10 s (killed)"
    }
    if ($fwd.ExitCode -ne 0) { throw "the forwarder for $Path exited with code $($fwd.ExitCode), expected 0" }
}

# large.pdf is 500 US Letter pages (612 x 792 pt). At zoom z the strip is
# G + 500 x (792 z + G) DIPs tall, G = 8 (spec 4.2), and the scroll bar's
# nMax + 1 is that height rounded (spec 6.2).
function Get-StripExpectedHeight {
    param([double]$Zoom)
    return 8.0 + 500.0 * (792.0 * $Zoom + 8.0)
}

# The same document in two columns (#167): 251 rows, the cover and then 250 pairs.
function Get-TwoColumnExpectedHeight {
    param([double]$Zoom)
    return 8.0 + 251.0 * (792.0 * $Zoom + 8.0)
}

# core/detail/ZoomMath.hpp's kZoomPresets: Zoom In goes to the first one above
# the current zoom (next_preset, with its 1e-4 tolerance).
$stripZoomPresets = @(0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0, 6.0, 8.0)

# The wheel rows derive one notch's step from the system's lines-per-notch setting,
# as the canvas does: 16 DIP per line (ScrollMath.hpp kWheelLineDip), so 48 DIP at
# the default 3 lines. 0 turns the wheel off and 0xFFFFFFFF scrolls a screen per
# notch; neither has a fixed step, so they are refused here, before anything is
# launched or written, rather than failing later with a misleading delta.
$stripProbe = Read-UxProbeJson -Probe canvas-scroll
if ($null -eq $stripProbe -or $null -eq $stripProbe.wheel_lines) {
    throw "canvas-scroll probe reported no wheel_lines: $($stripProbe | ConvertTo-Json -Compress)"
}
$stripWheelLines = [int64]$stripProbe.wheel_lines
if ($stripWheelLines -le 0 -or $stripWheelLines -eq 4294967295) {
    throw "smoke strip rows need a lines-per-notch wheel setting (SPI_GETWHEELSCROLLLINES = $stripWheelLines; 0 is off, 4294967295 is one screen at a time)"
}
$stripNotchDip = [double]($stripWheelLines * 16)
Write-Host "continuous strip: wheel scroll lines $stripWheelLines, $stripNotchDip DIP per notch"

$stripErr = Join-Path $repoRoot "timings-strip.log"
if (Test-Path $stripErr) { Remove-Item $stripErr -Force }
$procStrip = $null
try {
    if (-not $stripHadKey) { New-Item -Path $stripKey -Force | Out-Null }

    # Row 0: the default (spec 7.2: a missing value means on from PR 4). With no
    # value a document opens as the strip and View > Continuous Scroll is checked;
    # with 0 it opens paged and the item is unchecked.
    Remove-ItemProperty -Path $stripKey -Name ContinuousScroll -ErrorAction SilentlyContinue
    $procStrip = Start-StripLaunch -Fixture $largeFixture -Step "default layout"
    $ms = Read-MenuState -Ids @("40066")
    if ($null -eq $ms -or -not $ms.items.'40066'.found -or $ms.items.'40066'.grayed -or -not $ms.items.'40066'.checked) {
        throw "default layout: expected Continuous Scroll enabled and checked with no registry value: $($ms | ConvertTo-Json -Compress -Depth 5)"
    }
    Stop-LitePDF -Process $procStrip -Step "default layout"
    Set-ItemProperty -Path $stripKey -Name ContinuousScroll -Value 0 -Type DWord
    $procStrip = Start-StripLaunch -Fixture $largeFixture -Step "default layout, preference off" -Paged
    $ms = Read-MenuState -Ids @("40066")
    if ($null -eq $ms -or -not $ms.items.'40066'.found -or $ms.items.'40066'.checked) {
        throw "default layout, preference off: expected Continuous Scroll unchecked with the value 0: $($ms | ConvertTo-Json -Compress -Depth 5)"
    }
    Stop-LitePDF -Process $procStrip -Step "default layout, preference off"
    Write-Host "[OK] continuous strip: no value opens the strip with the item checked; 0 opens paged with it unchecked"

    Set-ItemProperty -Path $stripKey -Name ContinuousScroll -Value 1 -Type DWord

    # Row 0b: an FB2 book opens in the strip, with View > Continuous Scroll
    # enabled and checked (#169: FB2 passed the page-sizing gate of spec 4.4).
    # Start-StripLaunch fails unless the strip is laid out.
    $fb2Fixture = Join-Path $repoRoot "tests/fixtures/strip-chapters.fb2"
    if (-not (Test-Path $fb2Fixture)) { throw "fixture not found at $fb2Fixture" }
    $procStrip = Start-StripLaunch -Fixture $fb2Fixture -Step "FB2 in the strip"
    $ms = Read-MenuState -Ids @("40066")
    if ($null -eq $ms -or -not $ms.items.'40066'.found -or $ms.items.'40066'.grayed -or -not $ms.items.'40066'.checked) {
        throw "FB2 in the strip: expected Continuous Scroll enabled and checked: $($ms | ConvertTo-Json -Compress -Depth 5)"
    }
    Stop-LitePDF -Process $procStrip -Step "FB2 in the strip"
    Write-Host "[OK] continuous strip: an FB2 book opens in the strip with the item enabled"

    # Row 0c: an XPS document opens in the strip, with View > Continuous Scroll
    # enabled and checked (#227: XPS passed the page-sizing gate of spec 4.4).
    $xpsFixture = Join-Path $repoRoot "tests/fixtures/xps-sizing.xps"
    if (-not (Test-Path $xpsFixture)) { throw "fixture not found at $xpsFixture" }
    $procStrip = Start-StripLaunch -Fixture $xpsFixture -Step "XPS in the strip"
    $ms = Read-MenuState -Ids @("40066")
    if ($null -eq $ms -or -not $ms.items.'40066'.found -or $ms.items.'40066'.grayed -or -not $ms.items.'40066'.checked) {
        throw "XPS in the strip: expected Continuous Scroll enabled and checked: $($ms | ConvertTo-Json -Compress -Depth 5)"
    }
    Stop-LitePDF -Process $procStrip -Step "XPS in the strip"
    Write-Host "[OK] continuous strip: an XPS document opens in the strip with the item enabled"

    # Row 0d: an OpenXPS document (#246) opens in the strip with all three of its
    # pages. Before #246 an .oxps was refused, and the same bytes renamed .xps
    # opened (on MuPDF 1.27.2) as a one-page CBZ of the JPG thumbnail, whose
    # strip keeps the page box at 1 after End (row 9).
    $oxpsFixture = Join-Path $repoRoot "tests/fixtures/oxps-sizing.oxps"
    if (-not (Test-Path $oxpsFixture)) { throw "fixture not found at $oxpsFixture" }
    $procStrip = Start-StripLaunch -Fixture $oxpsFixture -Step "OpenXPS in the strip"
    $ms = Read-MenuState -Ids @("40066")
    if ($null -eq $ms -or -not $ms.items.'40066'.found -or $ms.items.'40066'.grayed -or -not $ms.items.'40066'.checked) {
        throw "OpenXPS in the strip: expected Continuous Scroll enabled and checked: $($ms | ConvertTo-Json -Compress -Depth 5)"
    }
    & $uxProbe canvas-key 0x23 | Out-Null   # VK_END
    $st = Wait-StripState -Until { param($cs, $pb) $pb.text -eq "3" }
    if ($null -eq $st.pb -or $st.pb.text -ne "3") {
        Stop-Process -Id $procStrip.Id -Force -ErrorAction SilentlyContinue
        throw "OpenXPS in the strip: expected page box 3 after End: $(Format-StripState $st)"
    }
    Stop-LitePDF -Process $procStrip -Step "OpenXPS in the strip"
    Write-Host "[OK] continuous strip: an OpenXPS document opens in the strip with all three pages"

    # Row 1: cold start in continuous mode. The scroll bar appears only while the
    # canvas shows the strip, so polling for it proves this run really is the strip.
    Write-Host "Launching for continuous strip smoke: $exe $largeFixture --log-timings"
    $procStrip = Start-Process -FilePath $exe `
        -ArgumentList @($largeFixture, "--log-timings") `
        -RedirectStandardError $stripErr `
        -PassThru -NoNewWindow
    $null = $procStrip.Handle
    $deadlineStrip = (Get-Date).AddSeconds(5)
    $hwndStrip = [IntPtr]::Zero
    while ((Get-Date) -lt $deadlineStrip) {
        Start-Sleep -Milliseconds 100
        if ($procStrip.HasExited) {
            throw "litepdf.exe exited during continuous strip startup (code $($procStrip.ExitCode))"
        }
        $procStrip.Refresh()
        if ($procStrip.MainWindowHandle -ne [IntPtr]::Zero) {
            $hwndStrip = $procStrip.MainWindowHandle
            break
        }
    }
    if ($hwndStrip -eq [IntPtr]::Zero) {
        throw "litepdf.exe did not create a main window for the continuous strip smoke"
    }
    $csRaw = Wait-UxProbeState -Probe canvas-scroll -Until { param($s) $s.present -and $s.vscroll }
    $cs = $null
    try { $cs = $csRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $cs) { throw "canvas-scroll probe failed: $csRaw" }
    if (-not $cs.vscroll) {
        throw "the canvas has no vertical scroll bar 5 s after opening large.pdf with ContinuousScroll = 1: $csRaw"
    }
    Write-Host "[OK] continuous strip: canvas scroll bar shown"

    # Row 2: the scroll bar shows the strip's real range (spec 9.3's probe
    # self-check). A document opens at 100%, so z = 1.0 whatever the window size.
    # The reading is polled until it matches, since the range is set by the open's
    # render kick, which may run after the scroll bar style appears.
    $stripZoom = 1.0
    $stripExpected = Get-StripExpectedHeight -Zoom $stripZoom
    $csRaw = Wait-UxProbeState -Probe canvas-scroll -Until {
        param($s)
        if (-not ($s.present -and $s.vscroll -and $s.dpi -gt 0)) { return $false }
        return [Math]::Abs(($s.max + 1) - $stripExpected) -le 2
    }
    $cs = $null
    try { $cs = $csRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $cs -or $cs.dpi -le 0) { throw "canvas-scroll probe failed: $csRaw" }
    $stripExpected = Get-StripExpectedHeight -Zoom $stripZoom
    if ([Math]::Abs(($cs.max + 1) - $stripExpected) -gt 2) {
        throw "strip scroll range: max + 1 = $($cs.max + 1), expected $stripExpected (+/- 2) at zoom $stripZoom : $csRaw"
    }
    $vpH = [Math]::Round($cs.client_h * 96.0 / $cs.dpi)
    if ([Math]::Abs($cs.page - $vpH) -gt 1) {
        throw "strip scroll page: $($cs.page), expected the viewport height $vpH (+/- 1) DIPs: $csRaw"
    }
    Write-Host "[OK] continuous strip: scroll range $($cs.max + 1) DIPs (expected $stripExpected), page $($cs.page)"

    # Row 3: Zoom In re-lays out the strip at the next preset.
    $maxBefore = $cs.max
    & $uxProbe send-cmd 40010 | Out-Null   # IDM_ZOOM_IN
    $csRaw = Wait-UxProbeState -Probe canvas-scroll -Until { param($s) $s.present -and $s.max -ne $maxBefore }
    $cs = $null
    try { $cs = $csRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $cs) { throw "canvas-scroll probe failed after Zoom In: $csRaw" }
    if ($cs.max -eq $maxBefore) { throw "the strip's scroll range did not change after Zoom In: $csRaw" }
    $stripZoom2 = $null
    foreach ($preset in $stripZoomPresets) {
        if ($preset -gt $stripZoom + 1e-4) { $stripZoom2 = $preset; break }
    }
    if ($null -eq $stripZoom2) { throw "no zoom preset above $stripZoom" }
    $stripExpected2 = Get-StripExpectedHeight -Zoom $stripZoom2
    if ([Math]::Abs(($cs.max + 1) - $stripExpected2) -gt 2) {
        throw "strip scroll range after Zoom In: max + 1 = $($cs.max + 1), expected $stripExpected2 (+/- 2) at zoom $stripZoom2 : $csRaw"
    }
    Write-Host "[OK] continuous strip: Zoom In re-laid out to $($cs.max + 1) DIPs (zoom $stripZoom2)"

    # Row 4: Invert Colors, twice, keeps the strip. A liveness row: no probe reads
    # the polarity, and two toggles end where they started, so there is no state to
    # poll for. Give the posted commands time to run, then check that the process
    # is alive and the strip's scroll bar is still there.
    & $uxProbe send-cmd 40061 2 | Out-Null   # IDM_VIEW_INVERT x2
    Start-Sleep -Milliseconds 500
    $procStrip.Refresh()
    if ($procStrip.HasExited) {
        throw "litepdf.exe exited after Invert Colors in the strip (exit code $($procStrip.ExitCode))"
    }
    $cs = Read-UxProbeJson -Probe canvas-scroll
    if ($null -eq $cs -or -not $cs.vscroll) {
        throw "the canvas lost its scroll bar after Invert Colors twice"
    }
    Write-Host "[OK] continuous strip: Invert Colors twice keeps the strip"

    # Row 5: closing the last tab removes the scroll bar. Precondition first: no
    # scroll bar is also the paged state, so the bar must be there before the close.
    $cs = Read-UxProbeJson -Probe canvas-scroll
    if ($null -eq $cs -or -not ($cs.present -and $cs.vscroll)) {
        throw "precondition: the strip's scroll bar is not shown before the tab close"
    }
    & $uxProbe send-cmd 40030 | Out-Null   # IDM_TAB_CLOSE
    $csRaw = Wait-UxProbeState -Probe canvas-scroll -Until { param($s) $s.present -and -not $s.vscroll }
    $cs = $null
    try { $cs = $csRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $cs -or -not $cs.present) { throw "canvas-scroll probe failed after closing the last tab: $csRaw" }
    if ($cs.vscroll) { throw "the canvas still has a scroll bar after closing the last tab: $csRaw" }
    $pbRaw = Wait-UxProbeState -Probe page-box -Until { param($s) $s.present -and $s.text -eq "" }
    $pb = $null
    try { $pb = $pbRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $pb -or -not $pb.present) { throw "page-box probe failed after closing the last tab: $pbRaw" }
    if ($pb.text -ne "") { throw "the page box still reads '$($pb.text)' after closing the last tab" }
    $procStrip.Refresh()
    if ($procStrip.HasExited) {
        throw "litepdf.exe exited after closing the last strip tab (exit code $($procStrip.ExitCode))"
    }
    Write-Host "[OK] continuous strip: closing the last tab removes the scroll bar"

    Stop-LitePDF -Process $procStrip -Step "continuous strip"
    Start-Sleep -Milliseconds 500  # allow stderr buffers to flush

    # Row 1, continued: the strip marks the cold-start timer's bitmap points too.
    if (-not (Test-Path $stripErr)) { throw "no stderr log produced at $stripErr" }
    $stripLines = Get-Content $stripErr
    $stripTiming = $stripLines | Where-Object { $_ -match "LitePDF cold-start:" } | Select-Object -First 1
    if (-not $stripTiming) {
        Write-Host "stderr contents:"
        $stripLines | ForEach-Object { Write-Host "  $_" }
        throw "no 'LitePDF cold-start:' line found in the continuous strip run's stderr"
    }
    Write-Host "[OK] continuous strip: timing line: $stripTiming"

    # Rows 6-9: input in the strip (spec 6.1, 6.2, 4.6). Each fixture gets a fresh
    # launch; the wheel and the keys are posted to the canvas by ux-probe.

    # Row 6: wheel to the bottom (spec 9.3). 272 notches per message is about
    # 13,000 DIPs at the default 3 lines, so 200 messages cover large.pdf's strip
    # at any window width; a smaller lines setting sends proportionally more. At the
    # bottom the scroll position is the largest one Win32 allows and the derived
    # current page is the last (spec 4.6 rule 1).
    $procStrip = Start-StripLaunch -Fixture $largeFixture -Step "strip input"
    $bottomMessages = [int][Math]::Ceiling(200 * 48.0 / $stripNotchDip)
    & $uxProbe canvas-wheel -32640 $bottomMessages | Out-Null
    $st = Wait-StripState -TimeoutSeconds 10 -Until {
        param($cs, $pb)
        $cs.pos -eq ($cs.max - $cs.page + 1) -and $pb.text -eq "500"
    }
    if ($null -eq $st.cs -or $st.cs.pos -ne ($st.cs.max - $st.cs.page + 1)) {
        throw "wheel to the bottom: the scroll position is not max - page + 1: $(Format-StripState $st)"
    }
    if ($st.pb.text -ne "500") {
        throw "wheel to the bottom: the page box reads '$($st.pb.text)', expected 500: $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: wheel to the bottom: pos $($st.cs.pos) = max - page + 1, page box 500"

    # Row 7: Home, then PgDn. Precondition first: in paged mode pos and page are both
    # 0, so the checks below would pass there too.
    $cs = Read-UxProbeJson -Probe canvas-scroll
    if ($null -eq $cs -or -not ($cs.present -and $cs.vscroll -and $cs.page -gt 0)) {
        throw "precondition: the strip is not shown before Home: $($cs | ConvertTo-Json -Compress)"
    }
    & $uxProbe canvas-key 0x24 | Out-Null   # VK_HOME
    $st = Wait-StripState -Until { param($cs, $pb) $cs.pos -eq 0 -and $pb.text -eq "1" }
    if ($null -eq $st.cs -or $st.cs.pos -ne 0 -or $st.pb.text -ne "1") {
        throw "Home in the strip: expected pos 0 and page box 1: $(Format-StripState $st)"
    }
    & $uxProbe canvas-key 0x22 | Out-Null   # VK_NEXT (PgDn)
    $st = Wait-StripState -Until {
        param($cs, $pb)
        [Math]::Abs($cs.pos - [Math]::Round(0.9 * $cs.page)) -le 1
    }
    if ($null -eq $st.cs -or [Math]::Abs($st.cs.pos - [Math]::Round(0.9 * $st.cs.page)) -gt 1) {
        throw "PgDn in the strip: expected pos = 0.9 x page (+/- 1): $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: Home -> pos 0, page box 1; PgDn -> pos $($st.cs.pos) (page $($st.cs.page))"
    Stop-LitePDF -Process $procStrip -Step "strip input"
    Start-Sleep -Milliseconds 500

    # Row 8: a fling through 1000 pages, 400 wheel messages back to back from one
    # process at the default 3 lines; like Row 6, a smaller lines setting sends
    # proportionally more. This checks the model, not the pixels: no pixel-free
    # signal says a page's bitmap was accepted, so the final pages' paint is a
    # manual check.
    $strip1000 = Join-Path $repoRoot "tests/fixtures/strip-1000.pdf"
    if (-not (Test-Path $strip1000)) { throw "fixture not found at $strip1000" }
    $procStrip = Start-StripLaunch -Fixture $strip1000 -Step "strip fling"
    $flingMessages = [int][Math]::Ceiling(400 * 48.0 / $stripNotchDip)
    & $uxProbe canvas-wheel -32640 $flingMessages | Out-Null
    $st = Wait-StripState -TimeoutSeconds 10 -Until {
        param($cs, $pb)
        $pb.text -eq "1000" -and $cs.pos -eq ($cs.max - $cs.page + 1)
    }
    if ($null -eq $st.cs -or $st.pb.text -ne "1000" -or $st.cs.pos -ne ($st.cs.max - $st.cs.page + 1)) {
        throw "fling through strip-1000.pdf: expected page box 1000 and pos = max - page + 1 within 10 s: $(Format-StripState $st)"
    }
    $procStrip.Refresh()
    if ($procStrip.HasExited) {
        throw "litepdf.exe exited after the fling (exit code $($procStrip.ExitCode))"
    }
    Write-Host "[OK] continuous strip: fling through 1000 pages: page box 1000, pos $($st.cs.pos) = max - page + 1"
    Stop-LitePDF -Process $procStrip -Step "strip fling"
    Start-Sleep -Milliseconds 500

    # Row 9: a one-page document. sample.svg is 200 x 100 pt, so at FitWidth the
    # strip is vp_w / 2 + 16 DIPs tall, shorter than the canvas: the bar stays with a
    # disabled range (Windows stores page clamped to max + 1), and neither the wheel
    # nor End may move anything.
    $svgFixture = Join-Path $repoRoot "tests/fixtures/sample.svg"
    if (-not (Test-Path $svgFixture)) { throw "fixture not found at $svgFixture" }
    $procStrip = Start-StripLaunch -Fixture $svgFixture -Step "strip one page"
    $st = Wait-StripState -Until { param($cs, $pb) $pb.text -eq "1" }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.cs.page -le $st.cs.max -or $st.pb.text -ne "1") {
        throw "one-page strip: expected vscroll, page > max and page box 1: $(Format-StripState $st)"
    }
    & $uxProbe canvas-wheel -120 3 | Out-Null
    & $uxProbe canvas-key 0x23 | Out-Null   # VK_END
    # Nothing is expected to change, so there is no state to poll for: give the
    # posted messages time to run, then read.
    Start-Sleep -Milliseconds 500
    $cs = Read-UxProbeJson -Probe canvas-scroll
    $pb = Read-UxProbeJson -Probe page-box
    $st = [pscustomobject]@{ cs = $cs; pb = $pb }
    if ($null -eq $cs -or $null -eq $pb -or $cs.pos -ne 0 -or $pb.text -ne "1") {
        throw "one-page strip after the wheel and End: expected pos 0 and page box 1: $(Format-StripState $st)"
    }
    $procStrip.Refresh()
    if ($procStrip.HasExited) {
        throw "litepdf.exe exited after input on a one-page strip (exit code $($procStrip.ExitCode))"
    }
    Write-Host "[OK] continuous strip: one-page document: page $($cs.page) > max $($cs.max), wheel and End keep pos 0 and page box 1"
    Stop-LitePDF -Process $procStrip -Step "strip one page"
    Start-Sleep -Milliseconds 500

    # Rows 10-12: navigation in strip coordinates (spec 6.3, 4.5). A fresh large.pdf
    # launch at FitWidth, so z = viewport width in DIPs / 612, every page is
    # h = 792 z DIPs tall and page i's scroll anchor is i x (h + 8) (spec 4.2).
    $procStrip = Start-StripLaunch -Fixture $largeFixture -Step "strip navigation"
    $stripZoomOf = { param($s) ($s.client_w * 96.0 / $s.dpi) / 612.0 }
    $stripAnchor = { param($i, $z) $i * (792.0 * $z + 8.0) }

    # Row 10: Ctrl+G 30 (spec 9.3). The page box is the Ctrl+G target, and both run
    # navigate_click. The strip scrolls to page index 29's anchor at once.
    & $uxProbe page-box-go 30 | Out-Null
    $st = Wait-StripState -Until {
        param($cs, $pb)
        $pb.text -eq "30" -and
            [Math]::Abs($cs.pos - [Math]::Round((& $stripAnchor 29 (& $stripZoomOf $cs)))) -le 1
    }
    if ($null -eq $st.cs -or $null -eq $st.pb) { throw "Ctrl+G 30 in the strip: probe failed: $(Format-StripState $st)" }
    $navAnchor = [Math]::Round((& $stripAnchor 29 (& $stripZoomOf $st.cs)))
    if ($st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $navAnchor) -gt 1) {
        throw "Ctrl+G 30 in the strip: expected page box 30 and pos $navAnchor (+/- 1): $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: Ctrl+G 30 -> page box 30, pos $($st.cs.pos) = anchor(29) $navAnchor"

    # Row 11: Ctrl+G to the current page while mid-page (spec 9.3, 3.4). Two wheel
    # notches move 2 x $stripNotchDip DIPs (96 at the default 3 lines) and leave
    # page 30 current; going to page 30 again must scroll back to its anchor, which a
    # paged-style "same page, nothing to do" early return would not.
    $posBefore = $st.cs.pos
    & $uxProbe canvas-wheel -120 2 | Out-Null
    $twoNotchPos = $posBefore + 2 * $stripNotchDip
    $st = Wait-StripState -Until { param($cs, $pb) [Math]::Abs($cs.pos - $twoNotchPos) -le 1 }
    if ($null -eq $st.cs -or [Math]::Abs($st.cs.pos - $twoNotchPos) -gt 1 -or $st.pb.text -ne "30") {
        throw "two wheel notches from anchor(29): expected pos $twoNotchPos (+/- 1) and page box 30: $(Format-StripState $st)"
    }
    & $uxProbe page-box-go 30 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) [Math]::Abs($cs.pos - $navAnchor) -le 1 -and $pb.text -eq "30" }
    if ($null -eq $st.cs -or [Math]::Abs($st.cs.pos - $navAnchor) -gt 1 -or $st.pb.text -ne "30") {
        throw "Ctrl+G to the current page mid-page: expected pos $navAnchor (+/- 1) and page box 30: $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: Ctrl+G 30 again from mid-page -> pos $($st.cs.pos) = anchor(29)"

    # Row 12: a resize keeps the viewport-top point (spec 4.5). Two more notches put
    # the viewport top mid-page, d0 DIPs below page 29's top, which no anchor is: a
    # "re-navigate to the current page" implementation would also pass from an
    # anchor. After a narrower window refits FitWidth to z1, the same point of
    # page 29 is at the top: pos = anchor1(29) + 8 + d0 x z1 / z0.
    $posBefore = $st.cs.pos
    & $uxProbe canvas-wheel -120 2 | Out-Null
    $twoNotchPos = $posBefore + 2 * $stripNotchDip
    $st = Wait-StripState -Until { param($cs, $pb) [Math]::Abs($cs.pos - $twoNotchPos) -le 1 }
    if ($null -eq $st.cs -or [Math]::Abs($st.cs.pos - $twoNotchPos) -gt 1 -or $st.pb.text -ne "30") {
        throw "two more wheel notches: expected pos $twoNotchPos (+/- 1) and page box 30: $(Format-StripState $st)"
    }
    $pos0 = [double]$st.cs.pos
    $z0 = & $stripZoomOf $st.cs
    $cw0 = $st.cs.client_w
    $d0 = $pos0 - ((& $stripAnchor 29 $z0) + 8.0)
    & $uxProbe resize -100 0 | Out-Null
    $resizeExpected = { param($s) $z1 = & $stripZoomOf $s; (& $stripAnchor 29 $z1) + 8.0 + $d0 * $z1 / $z0 }
    $st = Wait-StripState -Until {
        param($cs, $pb)
        $cs.client_w -ne $cw0 -and $pb.text -eq "30" -and
            [Math]::Abs($cs.pos - [Math]::Round((& $resizeExpected $cs))) -le 2
    }
    if ($null -eq $st.cs -or $st.cs.client_w -eq $cw0) {
        throw "resize -100 0: the canvas width did not change: $(Format-StripState $st)"
    }
    $posExpected = [Math]::Round((& $resizeExpected $st.cs))
    if ($st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $posExpected) -gt 2) {
        throw "resize keeps the viewport-top point: expected page box 30 and pos $posExpected (+/- 2) (pos0 $pos0, z0 $z0, d0 $d0): $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: resize keeps the viewport-top point: pos $pos0 -> $($st.cs.pos) (expected $posExpected), page box 30"
    Stop-LitePDF -Process $procStrip -Step "strip navigation"
    Start-Sleep -Milliseconds 500

    # Rows 13-17: layout transitions and per-tab strip state (spec 7.3, 7.4, 9.3).
    # One fresh large.pdf launch; the rows run in order, each starting from the
    # state the previous one left. IDM_VIEW_DUAL_PAGE = 40062, IDM_ZOOM_IN = 40010,
    # IDM_TAB_GOTO_1 = 40033, IDM_TAB_GOTO_2 = 40034.
    $procStrip = Start-StripLaunch -Fixture $largeFixture -Step "strip transitions"

    # Row 13: two-page on, then off, from mid-page (spec 9.3, deviation 6). At a
    # Custom zoom two presets above FitWidth the spread overflows the viewport, so
    # the in-page offset has somewhere to go; page 30 (index 29) is a spread's left
    # page. Three wheel notches (3 x $stripNotchDip DIPs, 144 at the default 3
    # lines) put the viewport top mid-page.
    $cs = Read-UxProbeJson -Probe canvas-scroll
    if ($null -eq $cs) { throw "precondition: canvas-scroll probe failed before Zoom In" }
    $zFit = ($cs.client_w * 96.0 / $cs.dpi) / 612.0
    $zCustom = $null
    $above = 0
    foreach ($preset in $stripZoomPresets) {
        if ($preset -gt $zFit + 1e-4) {
            $above++
            if ($above -eq 2) { $zCustom = $preset; break }
        }
    }
    if ($null -eq $zCustom) { throw "no second zoom preset above $zFit" }
    & $uxProbe send-cmd 40010 2 | Out-Null
    $zoomedMax = Get-StripExpectedHeight -Zoom $zCustom
    $st = Wait-StripState -Until { param($cs, $pb) [Math]::Abs(($cs.max + 1) - $zoomedMax) -le 2 }
    if ($null -eq $st.cs -or [Math]::Abs(($st.cs.max + 1) - $zoomedMax) -gt 2) {
        throw "Zoom In twice: expected max + 1 = $zoomedMax (+/- 2) at zoom $zCustom : $(Format-StripState $st)"
    }
    $customAnchor = [Math]::Round(29 * (792.0 * $zCustom + 8.0))
    & $uxProbe page-box-go 30 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $pb.text -eq "30" -and [Math]::Abs($cs.pos - $customAnchor) -le 1 }
    if ($null -eq $st.cs -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $customAnchor) -gt 1) {
        throw "Ctrl+G 30 at zoom $zCustom : expected page box 30 and pos $customAnchor (+/- 1): $(Format-StripState $st)"
    }
    & $uxProbe canvas-wheel -120 3 | Out-Null
    $threeNotchPos = $customAnchor + 3 * $stripNotchDip
    $st = Wait-StripState -Until { param($cs, $pb) [Math]::Abs($cs.pos - $threeNotchPos) -le 1 }
    if ($null -eq $st.cs -or [Math]::Abs($st.cs.pos - $threeNotchPos) -gt 1 -or $st.pb.text -ne "30") {
        throw "three wheel notches from anchor(29): expected pos $threeNotchPos (+/- 1) and page box 30: $(Format-StripState $st)"
    }
    $midPos = $st.cs.pos
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll }
    if ($null -eq $st.cs -or $st.cs.vscroll) { throw "two-page on: the scroll bar stayed: $(Format-StripState $st)" }
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "30" -and [Math]::Abs($cs.pos - $midPos) -le 1 }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $midPos) -gt 1) {
        throw "two-page on, then off, from mid-page: expected the strip, page box 30 and pos $midPos (+/- 1): $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: two-page on, then off, from mid-page: page box 30, pos $midPos -> $($st.cs.pos)"

    # Row 14: rapid toggling (Review Focus 1). From the spread, an odd burst of
    # toggles posted back to back from one process must end in the strip -- the
    # opposite of where it starts, so a burst that was never processed cannot pass.
    # A wheel notch posted after the burst is a FIFO marker: posted messages to one
    # thread are dequeued in order, so once the strip has moved by one notch
    # ($stripNotchDip DIPs, 48 at the default 3 lines) from the carried position,
    # the whole burst has run. Then nothing late -- a strip completion, a paged
    # completion, a reschedule -- may flip the state or the range. One more toggle
    # leaves the strip, and nothing may bring the bar back.
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll }
    if ($null -eq $st.cs -or $st.cs.vscroll) { throw "precondition: two-page on did not leave the strip: $(Format-StripState $st)" }
    $toggleBurst = 11
    & $uxProbe send-cmd 40062 $toggleBurst | Out-Null
    & $uxProbe canvas-wheel -120 1 | Out-Null
    $markerPos = $midPos + $stripNotchDip
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and [Math]::Abs($cs.pos - $markerPos) -le 1 }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or [Math]::Abs($st.cs.pos - $markerPos) -gt 1 -or $st.pb.text -ne "30") {
        throw "$toggleBurst two-page toggles from the spread, then a wheel notch: expected the strip, page box 30 and pos $markerPos (+/- 1) within 5 s: $(Format-StripState $st)"
    }
    $toggleMax = $st.cs.max
    for ($i = 0; $i -lt 5; $i++) {
        Start-Sleep -Milliseconds 100
        $cs = Read-UxProbeJson -Probe canvas-scroll
        if ($null -eq $cs -or -not $cs.vscroll -or $cs.max -ne $toggleMax) {
            throw "after $toggleBurst two-page toggles the strip changed (reading $($i + 1) of 5, max was $toggleMax): $($cs | ConvertTo-Json -Compress)"
        }
    }
    $procStrip.Refresh()
    if ($procStrip.HasExited) { throw "litepdf.exe exited after $toggleBurst two-page toggles (exit code $($procStrip.ExitCode))" }
    $toggleDumps = @(Get-NewCrashDumps)
    if ($toggleDumps.Count -gt 0) { throw "$toggleBurst two-page toggles left $($toggleDumps.Count) new crash dump(s)" }
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll }
    if ($null -eq $st.cs -or $st.cs.vscroll) { throw "one more toggle did not leave the strip: $(Format-StripState $st)" }
    for ($i = 0; $i -lt 5; $i++) {
        Start-Sleep -Milliseconds 100
        $cs = Read-UxProbeJson -Probe canvas-scroll
        if ($null -eq $cs -or $cs.vscroll) {
            throw "the scroll bar came back after leaving the strip (reading $($i + 1) of 5): $($cs | ConvertTo-Json -Compress)"
        }
    }
    Write-Host "[OK] continuous strip: $toggleBurst rapid two-page toggles from the spread end in the strip (marker pos $markerPos, max $toggleMax, stable); one more leaves it for good"

    # Row 15: a tab with two-page on has no scroll bar (spec 9.3). Tab 1 is in the
    # spread now: back to the strip first. Then bookmarks.pdf is forwarded to the
    # running instance as a second tab, which must enter the strip -- without that
    # the row would pass in paged mode -- and two-page on removes the bar.
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll }
    if ($null -eq $st.cs -or -not $st.cs.vscroll) { throw "precondition: tab 1 did not return to the strip: $(Format-StripState $st)" }
    $bookmarksStrip = Join-Path $repoRoot "tests/fixtures/bookmarks.pdf"
    # The forwarder must exit 0, as the earlier forwarding steps check. Start-Process
    # -Wait has no timeout, so the wait is bounded here instead, and a forwarder
    # still running at the deadline is killed: no stray instance may outlive the
    # run (the .Handle read makes ExitCode readable under -NoNewWindow).
    $fwd = Start-Process -FilePath $exe -ArgumentList @($bookmarksStrip) -PassThru -NoNewWindow
    $null = $fwd.Handle
    if (-not $fwd.WaitForExit(10000)) {
        Stop-Process -Id $fwd.Id -Force -ErrorAction SilentlyContinue
        [void]$fwd.WaitForExit(5000)
        throw "the forwarder for bookmarks.pdf did not exit within 10 s (killed)"
    }
    if ($fwd.ExitCode -ne 0) { throw "the forwarder for bookmarks.pdf exited with code $($fwd.ExitCode), expected 0" }
    $deadline = (Get-Date).AddSeconds(5)
    $tabs = $null
    $cs = $null
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 100
        $tabs = Read-UxProbeJson -Probe tab-enum
        $cs = Read-UxProbeJson -Probe canvas-scroll
        if ($null -ne $tabs -and $tabs.count -eq 2 -and $tabs.active -eq 1 -and $null -ne $cs -and $cs.vscroll) { break }
    }
    if ($null -eq $tabs -or $tabs.count -ne 2 -or $tabs.active -ne 1 -or $null -eq $cs -or -not $cs.vscroll) {
        throw "forwarded bookmarks.pdf: expected 2 tabs, the second active, and the strip within 5 s: tab-enum $($tabs | ConvertTo-Json -Compress), canvas-scroll $($cs | ConvertTo-Json -Compress)"
    }
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll }
    if ($null -eq $st.cs -or $st.cs.vscroll) { throw "two-page on in the second tab: the scroll bar stayed: $(Format-StripState $st)" }
    Write-Host "[OK] continuous strip: the forwarded tab is active and entered the strip; two-page on removes the scroll bar"

    # Row 16: switching back to a strip tab restores the scroll bar (spec 9.3), and
    # tab 1's own position: row 14's marker position on page 30, which every carry
    # since kept at the unchanged Custom zoom.
    & $uxProbe send-cmd 40033 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "30" -and [Math]::Abs($cs.pos - $markerPos) -le 1 }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $markerPos) -gt 1) {
        throw "switch back to the strip tab: expected the scroll bar, page box 30 and pos $markerPos (+/- 1): $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: switching back to the strip tab: scroll bar, page box 30, pos $($st.cs.pos)"

    # Row 17: strip tab A at page 20, strip tab B keeps its own page (spec 9.3). Tab
    # 2 is still in the spread: back to the strip, go to page 3 and record the
    # position. Tab 1 goes to page 20; back on tab 2 without scrolling, both the
    # page box and the position are tab 2's own. The page box alone follows
    # DocumentView::current_page, which survives a lost scroll position.
    & $uxProbe send-cmd 40034 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll }
    if ($null -eq $st.cs -or $st.cs.vscroll) { throw "precondition: tab 2 is not in the spread: $(Format-StripState $st)" }
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll }
    if ($null -eq $st.cs -or -not $st.cs.vscroll) { throw "precondition: tab 2 did not enter the strip: $(Format-StripState $st)" }
    & $uxProbe page-box-go 3 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $pb.text -eq "3" }
    if ($null -eq $st.cs -or $st.pb.text -ne "3") { throw "Ctrl+G 3 in tab 2: expected page box 3: $(Format-StripState $st)" }
    $tab2Pos = $st.cs.pos
    & $uxProbe send-cmd 40033 | Out-Null
    # Tab 2 showed page 3 in the strip too: the switch has landed once the page box
    # shows something else.
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -ne "3" }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -eq "3") {
        throw "precondition: tab 1 is not shown in the strip: $(Format-StripState $st)"
    }
    & $uxProbe page-box-go 20 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $pb.text -eq "20" }
    if ($null -eq $st.cs -or $st.pb.text -ne "20") { throw "Ctrl+G 20 in tab 1: expected page box 20: $(Format-StripState $st)" }
    & $uxProbe send-cmd 40034 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "3" -and [Math]::Abs($cs.pos - $tab2Pos) -le 1 }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -ne "3" -or [Math]::Abs($st.cs.pos - $tab2Pos) -gt 1) {
        throw "strip tab B after tab A went to page 20: expected page box 3 (not 20) and pos $tab2Pos (+/- 1): $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: tab A at page 20, tab B keeps page 3 and pos $($st.cs.pos) (recorded $tab2Pos)"

    # A spread tab keeps its place across a tab of another layout (#171). A spread's
    # pan has no readout, but leaving the spread carries it into the strip (row 13):
    # tab 1 returns to row 13's mid-page position and turns two-page on, and after
    # tab 2 and back, two-page off must land on that position. Entering the spread
    # zeroes the pan (set_dual_page), so a pan restored before that lands on page
    # 29's top, three notches away.
    & $uxProbe send-cmd 40033 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "20" }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -ne "20") {
        throw "precondition: tab 1 is not shown in the strip at page 20: $(Format-StripState $st)"
    }
    & $uxProbe page-box-go 30 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $pb.text -eq "30" -and [Math]::Abs($cs.pos - $customAnchor) -le 1 }
    if ($null -eq $st.cs -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $customAnchor) -gt 1) {
        throw "Ctrl+G 30 in tab 1: expected page box 30 and pos $customAnchor (+/- 1): $(Format-StripState $st)"
    }
    & $uxProbe canvas-wheel -120 3 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) [Math]::Abs($cs.pos - $threeNotchPos) -le 1 }
    if ($null -eq $st.cs -or [Math]::Abs($st.cs.pos - $threeNotchPos) -gt 1 -or $st.pb.text -ne "30") {
        throw "three wheel notches in tab 1: expected pos $threeNotchPos (+/- 1) and page box 30: $(Format-StripState $st)"
    }
    $tabPanPos = $st.cs.pos
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll }
    if ($null -eq $st.cs -or $st.cs.vscroll) { throw "precondition: tab 1 did not enter the spread: $(Format-StripState $st)" }
    & $uxProbe send-cmd 40034 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "3" }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -ne "3") {
        throw "precondition: tab 2 is not shown in the strip at page 3: $(Format-StripState $st)"
    }
    & $uxProbe send-cmd 40033 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll -and $pb.text -eq "30" }
    if ($null -eq $st.cs -or $st.cs.vscroll -or $st.pb.text -ne "30") {
        throw "switch back to the spread tab: expected no scroll bar and page box 30: $(Format-StripState $st)"
    }
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "30" -and [Math]::Abs($cs.pos - $tabPanPos) -le 1 }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $tabPanPos) -gt 1) {
        throw "two-page off after a tab switch: expected the strip, page box 30 and pos $tabPanPos (+/- 1): $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: a spread tab keeps its place across a strip tab: pos $tabPanPos -> $($st.cs.pos)"
    Stop-LitePDF -Process $procStrip -Step "strip transitions"
    Start-Sleep -Milliseconds 500

    # Row 18: the carry is scaled by the zoom ratio (spec 7.3, deviation 1). At
    # FitWidth the strip fits the full width (z0) and the spread a half-width slot
    # (z1), so a toggle changes the zoom. From mid-page 30 (three notches below
    # anchor(29)), the offset below page 29's top scales by z1 / z0 into the spread,
    # where the pan clamps it to the page's overflow (h1 - vp_h), and scales back by
    # z2 / z1 into the strip. Everything is derived from the probe's client sizes:
    # the spread's FitWidth is ((client_w DIPs - 8) / 2) / 612 (PdfCanvas::
    # apply_viewport's 8 DIP gutter). Unscaled carries land elsewhere.
    #
    # Two round trips from that place. The first moves nothing in the spread, and
    # comes back to the place itself (#217): the spread holds the place the strip
    # carried in, which its clamped pan cannot give back. The second ends the hold
    # with a switch to another tab and back, which restores the spread tab's pan, so
    # its carry out comes from the pan. That one tells a scaled carry from an
    # unscaled one only because the spread's pan clamps the offset: unclamped, the
    # two scalings cancel and an unscaled build lands on the same pos. Whether the
    # spread's page overflows at all depends on the window's aspect (a 1024x768
    # window at 100 % fits it with 5 DIPs to spare), so the row sets the window
    # height first: the spread's overflow becomes about 0.35 of the offset the carry
    # brings into it (the spread is a scroll bar wider than the strip, which only
    # adds a few DIPs), and the clamp is asserted once the spread is shown. The
    # clamp is also what lets the first round trip tell the held place from the pan.
    # The second tab is opened before anything is measured.
    $procStrip = Start-StripLaunch -Fixture $largeFixture -Step "strip carry at FitWidth"
    Send-ForwardedFile -Path $bookmarksFixture
    $tabsRaw = Wait-UxProbeState -Probe tab-enum -Until { param($s) $s.count -eq 2 -and $s.active -eq 1 }
    $tabs = $null
    try { $tabs = $tabsRaw | ConvertFrom-Json -ErrorAction Stop } catch {}
    if ($null -eq $tabs -or $tabs.count -ne 2 -or $tabs.active -ne 1) {
        throw "precondition: forwarded bookmarks.pdf: expected 2 tabs, the second active: $tabsRaw"
    }
    & $uxProbe send-cmd 40033 | Out-Null
    $tabsRaw = Wait-UxProbeState -Probe tab-enum -Until { param($s) $s.count -eq 2 -and $s.active -eq 0 }
    $tabs = $null
    try { $tabs = $tabsRaw | ConvertFrom-Json -ErrorAction Stop } catch {}
    if ($null -eq $tabs -or $tabs.count -ne 2 -or $tabs.active -ne 0) {
        throw "precondition: back to tab 1: expected 2 tabs, the first active: $tabsRaw"
    }
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "1" }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -ne "1") {
        throw "precondition: tab 1 is not shown in the strip at page 1: $(Format-StripState $st)"
    }
    $dipOf = { param($px, $s) $px * 96.0 / $s.dpi }
    $cs = $st.cs
    $estZ0 = (& $dipOf $cs.client_w $cs) / 612.0
    $estZ1 = (((& $dipOf $cs.client_w $cs) - 8.0) / 2.0) / 612.0
    $estSpreadOffset = (3 * $stripNotchDip - 8.0) * $estZ1 / $estZ0
    $targetH = 792.0 * $estZ1 - 0.35 * $estSpreadOffset
    $deltaPx = [int][Math]::Round(($targetH - (& $dipOf $cs.client_h $cs)) * $cs.dpi / 96.0)
    if ([Math]::Abs($deltaPx) -ge 2) {
        # A unique name: Wait-StripState's own $cs would shadow $cs in the block.
        $preResizeClientH = $cs.client_h
        & $uxProbe resize 0 $deltaPx | Out-Null
        $st = Wait-StripState -Until { param($c, $pb) $c.vscroll -and $c.client_h -ne $preResizeClientH }
        if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.cs.client_h -eq $preResizeClientH) {
            throw "precondition: resizing the window by $deltaPx px did not change the canvas height: $(Format-StripState $st)"
        }
        $cs = $st.cs
    }
    $z0 = (& $dipOf $cs.client_w $cs) / 612.0
    $fitAnchor0 = 29 * (792.0 * $z0 + 8.0)
    & $uxProbe page-box-go 30 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $pb.text -eq "30" -and [Math]::Abs($cs.pos - [Math]::Round($fitAnchor0)) -le 1 }
    if ($null -eq $st.cs -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - [Math]::Round($fitAnchor0)) -gt 1) {
        throw "Ctrl+G 30 at FitWidth: expected page box 30 and pos $([Math]::Round($fitAnchor0)) (+/- 1): $(Format-StripState $st)"
    }
    & $uxProbe canvas-wheel -120 3 | Out-Null
    $fitNotchPos = [Math]::Round($fitAnchor0) + 3 * $stripNotchDip
    $st = Wait-StripState -Until { param($cs, $pb) [Math]::Abs($cs.pos - $fitNotchPos) -le 1 }
    if ($null -eq $st.cs -or [Math]::Abs($st.cs.pos - $fitNotchPos) -gt 1 -or $st.pb.text -ne "30") {
        throw "three wheel notches at FitWidth: expected pos $fitNotchPos (+/- 1) and page box 30: $(Format-StripState $st)"
    }
    $fitPos0 = [double]$st.cs.pos
    $offset0 = $fitPos0 - ($fitAnchor0 + 8.0)
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll }
    if ($null -eq $st.cs -or $st.cs.vscroll) { throw "two-page on at FitWidth: the scroll bar stayed: $(Format-StripState $st)" }
    $z1 = (((& $dipOf $st.cs.client_w $st.cs) - 8.0) / 2.0) / 612.0
    $vpH = & $dipOf $st.cs.client_h $st.cs
    $h1 = 792.0 * $z1
    if ($h1 -le $vpH) { throw "precondition: the spread's page ($h1 DIPs at zoom $z1) fits the $vpH DIP viewport, so the carry has no offset to scale" }
    if ($offset0 * $z1 / $z0 -le ($h1 - $vpH) + 2.0) {
        throw "precondition: the carried offset ($($offset0 * $z1 / $z0) DIPs) does not clamp at the spread's overflow ($($h1 - $vpH) DIPs), so an unscaled carry would land on the same pos"
    }
    $offsetSpread = [Math]::Min($offset0 * $z1 / $z0, $h1 - $vpH)
    # Where a carry out from the spread's pan lands: the clamped offset, scaled back.
    $fitExpected = { param($s)
        $z2 = (& $dipOf $s.client_w $s) / 612.0
        29 * (792.0 * $z2 + 8.0) + 8.0 + $offsetSpread * $z2 / $z1
    }

    # The first round trip: two-page off straight away comes back to the place.
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll }
    if ($null -eq $st.cs -or -not $st.cs.vscroll) { throw "two-page off at FitWidth: the strip did not return: $(Format-StripState $st)" }
    $heldExpected = { param($s)
        $z2 = (& $dipOf $s.client_w $s) / 612.0
        29 * (792.0 * $z2 + 8.0) + 8.0 + $offset0 * $z2 / $z0
    }
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "30" -and [Math]::Abs($cs.pos - [Math]::Round((& $heldExpected $cs))) -le 1 }
    if ($null -eq $st.cs) { throw "two-page on, then off, at FitWidth with no move: canvas-scroll probe failed: $(Format-StripState $st)" }
    $heldPredicted = [Math]::Round((& $heldExpected $st.cs))
    if ($null -eq $st.cs -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $heldPredicted) -gt 1) {
        throw "two-page on, then off, at FitWidth with no move: expected page box 30 and pos $heldPredicted (+/- 1), the place the strip carried in, not $([Math]::Round((& $fitExpected $st.cs))) from the clamped pan (pos0 $fitPos0): $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: FitWidth two-page round trip keeps the place in the page: pos $fitPos0 -> $($st.cs.pos) (predicted $heldPredicted)"

    # The second round trip: a switch to tab 2 and back ends the hold, so the carry
    # out takes the spread tab's restored pan, clamped and scaled.
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll }
    if ($null -eq $st.cs -or $st.cs.vscroll) { throw "two-page on again at FitWidth: the scroll bar stayed: $(Format-StripState $st)" }
    & $uxProbe send-cmd 40034 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -ne "30" }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -eq "30") {
        throw "precondition: tab 2 is not shown in the strip: $(Format-StripState $st)"
    }
    & $uxProbe send-cmd 40033 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll -and $pb.text -eq "30" }
    if ($null -eq $st.cs -or $st.cs.vscroll -or $st.pb.text -ne "30") {
        throw "precondition: tab 1 is not back in the spread at page box 30: $(Format-StripState $st)"
    }
    & $uxProbe send-cmd 40062 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll }
    if ($null -eq $st.cs -or -not $st.cs.vscroll) { throw "two-page off after a tab switch at FitWidth: the strip did not return: $(Format-StripState $st)" }
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "30" -and [Math]::Abs($cs.pos - [Math]::Round((& $fitExpected $cs))) -le 1 }
    if ($null -eq $st.cs) { throw "two-page on, a tab switch, then off, at FitWidth: canvas-scroll probe failed: $(Format-StripState $st)" }
    $fitPredicted = [Math]::Round((& $fitExpected $st.cs))
    if ($null -eq $st.cs -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $fitPredicted) -gt 1) {
        throw "two-page on, a tab switch, then off, at FitWidth: expected page box 30 and pos $fitPredicted (+/- 1) (pos0 $fitPos0, z0 $z0, z1 $z1, offset in the spread $offsetSpread): $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: FitWidth two-page round trip scales the carry: pos $fitPos0 -> $($st.cs.pos) (predicted $fitPredicted; zoom $z0 -> $z1 -> back)"
    Stop-LitePDF -Process $procStrip -Step "strip carry at FitWidth"
    Start-Sleep -Milliseconds 500

    # Rows 19, 20 and 46: Select All and Copy in the strip (#258, spec 5.4). IDM_EDIT_COPY =
    # 40071, IDM_EDIT_SELECT_ALL = 40072, IDM_VIEW_STATUS_BAR = 40064, IDM_TAB_NEXT = 40031,
    # IDM_TAB_GOTO_1 = 40033. All go through the clipboard, which is the user's: its text is
    # saved first and put back in finally.
    # A clipboard another process holds throws; treat it as empty rather than abort.

    # Polls the clipboard every 100 ms until it differs from $Marker or $TimeoutSeconds
    # expires; returns the last reading ($null when the clipboard could not be read or read
    # empty). An empty read is not a change: litepdf never writes an empty string, but
    # Windows PowerShell 5.1's Get-Clipboard -Raw returns "" when the clipboard reports text
    # while litepdf still holds it open mid-write.
    function Wait-ClipboardChange {
        param(
            [string]$Marker,
            [int]$TimeoutSeconds = 60
        )
        $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
        $clip = $null
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 100
            $clip = $null
            try { $clip = Get-Clipboard -Raw } catch { $clip = $null }
            if ([string]::IsNullOrEmpty($clip)) { $clip = $null; continue }
            if ($clip -ne $Marker) { break }
        }
        return $clip
    }

    # Throws unless $Text is strip-1000.pdf's whole text: 1,000 lines split on CRLF (join_text
    # puts one CRLF between pages and none at the end; Get-Clipboard -Raw keeps CRLF on
    # PowerShell 5.1, probed), the first 'Strip page 1 of 1000.', the last
    # 'Strip page 1000 of 1000.', and the page numbers increase. Only the ends are printed: the
    # text is about 25 KB.
    function Assert-StripWholeText {
        param(
            [string]$Text,
            [string]$What
        )
        $lines = @($Text -split "`r`n")
        if ($lines.Count -ne 1000) {
            throw "$($What): expected 1000 lines split on CRLF, got $($lines.Count): first '$($lines[0])', last '$($lines[-1])'"
        }
        if ($lines[0] -ne 'Strip page 1 of 1000.') { throw "$($What): line 1 is '$($lines[0])', expected 'Strip page 1 of 1000.'" }
        if ($lines[999] -ne 'Strip page 1000 of 1000.') { throw "$($What): line 1000 is '$($lines[999])', expected 'Strip page 1000 of 1000.'" }
        $prev = 0
        for ($i = 0; $i -lt 1000; $i++) {
            if ($lines[$i] -notmatch '^Strip page (\d+) of 1000\.$') { throw "$($What): line $($i + 1) is '$($lines[$i])'" }
            $n = [int]$Matches[1]
            if ($n -le $prev) { throw "$($What): the page numbers do not increase at line $($i + 1): $prev, then $n" }
            $prev = $n
        }
    }

    $stripClipSaved = $null
    try { $stripClipSaved = Get-Clipboard -Raw } catch { $stripClipSaved = $null }
    try {
        # Row 19 (#258): Select All in the strip selects the whole document, not the current
        # page, and Copy copies all of it. strip-1000.pdf's page n holds "Strip page n of
        # 1000.", and Select All runs on page 30, so a copy of that page alone, or one that
        # starts there, fails. The clipboard is written once, so its first change is the whole
        # text. The row does not claim to exercise the progress window.
        $procStrip = Start-StripLaunch -Fixture $strip1000 -Step "strip select all"
        $clipMarker = "litepdf-smoke-marker-$([guid]::NewGuid().ToString('N'))"
        Set-Clipboard -Value $clipMarker
        & $uxProbe page-box-go 30 | Out-Null
        $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "30" }
        if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -ne "30") {
            throw "Ctrl+G 30 in strip-1000.pdf: expected the strip and page box 30: $(Format-StripState $st)"
        }
        & $uxProbe send-cmd 40072 | Out-Null
        & $uxProbe send-cmd 40071 | Out-Null
        $copyAt = Get-Date
        $clip = Wait-ClipboardChange -Marker $clipMarker -TimeoutSeconds 60
        $copySeconds = ((Get-Date) - $copyAt).TotalSeconds
        if ($null -eq $clip -or $clip -eq $clipMarker) {
            throw "Select All + Copy on strip page 30: the clipboard did not change within 60 s"
        }
        Assert-StripWholeText -Text $clip -What "Select All + Copy on strip page 30"
        Write-Host ("[OK] continuous strip: Select All + Copy on page 30 copies all 1,000 pages in order ({0:N1} s from Copy to the clipboard)" -f $copySeconds)
        Stop-LitePDF -Process $procStrip -Step "strip select all"
        Start-Sleep -Milliseconds 500

        # Row 20 (#258, re-sequenced): Select All in a document with no text. page-size.pdf
        # (#165's fixture) has 2 pages and no text on either. In the strip, Select All builds
        # the selection even on a text-less page (spec R8) and clears it when the extraction
        # completes with no text, so Copy is enabled for a moment, then grayed, and a Copy then
        # leaves the clipboard alone. menu-state reads through a cross-thread SendMessage,
        # which is serviced ahead of posted commands, so a FIFO barrier (Status Bar, 40064: the
        # canvas height changes) shows Select All has run before Copy's state is polled, and a
        # second one shows the posted Copy has run before the clipboard is read.
        $noTextFixture = Join-Path $repoRoot "tests/fixtures/page-size.pdf"
        if (-not (Test-Path $noTextFixture)) { throw "fixture not found at $noTextFixture" }
        $procStrip = Start-StripLaunch -Fixture $noTextFixture -Step "strip select all, no text"
        $clipMarker = "litepdf-smoke-marker-$([guid]::NewGuid().ToString('N'))"
        Set-Clipboard -Value $clipMarker
        $cs = Read-UxProbeJson -Probe canvas-scroll
        if ($null -eq $cs -or -not $cs.vscroll) { throw "precondition: page-size.pdf is not in the strip: $($cs | ConvertTo-Json -Compress)" }
        $barrierH = $cs.client_h
        & $uxProbe send-cmd 40072 | Out-Null
        & $uxProbe send-cmd 40064 | Out-Null
        $st = Wait-StripState -Until { param($c, $pb) $c.client_h -ne $barrierH }
        if ($null -eq $st.cs -or $st.cs.client_h -eq $barrierH) {
            throw "FIFO barrier: the canvas height did not change after Status Bar: $(Format-StripState $st)"
        }
        $deadline = (Get-Date).AddSeconds(5)
        $msObj = $null
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 100
            $msObj = Read-MenuState -Ids @("40071")
            if ($null -ne $msObj -and [bool]$msObj.items.'40071'.found -and [bool]$msObj.items.'40071'.grayed) { break }
        }
        if ($null -eq $msObj -or -not $msObj.items.'40071'.found -or -not $msObj.items.'40071'.grayed) {
            throw "Select All in a document with no text: Copy is not grayed 5 s after Select All (the selection was not cleared when the extraction completed): $($msObj | ConvertTo-Json -Compress -Depth 5)"
        }
        & $uxProbe send-cmd 40071 | Out-Null
        & $uxProbe send-cmd 40064 | Out-Null
        $st = Wait-StripState -Until { param($c, $pb) $c.client_h -eq $barrierH }
        if ($null -eq $st.cs -or $st.cs.client_h -ne $barrierH) {
            throw "FIFO barrier: the status bar did not come back: $(Format-StripState $st)"
        }
        $clip = $null
        try { $clip = Get-Clipboard -Raw } catch { $clip = $null }
        if ($clip -ne $clipMarker) {
            throw "Select All + Copy in a document with no text changed the clipboard: '$clip'"
        }
        Write-Host "[OK] continuous strip: Select All in a document with no text: Copy grayed once the extraction completes, clipboard unchanged"
        Stop-LitePDF -Process $procStrip -Step "strip select all, no text"
        Start-Sleep -Milliseconds 500

        # Row 46 (#258, spec 5.4): a Copy cancelled while it waits. LITEPDF_EXTRACT_DELAY_MS
        # (D16, read once at startup) sleeps 10 ms before each page's text build, so
        # strip-1000.pdf's extraction takes at least 10 s and the Copy waits behind the
        # progress window, shown 400 ms after it (plan ruling 9). $env: is inherited by every
        # later launch, so the variable is removed right after this one (and in finally).
        $env:LITEPDF_EXTRACT_DELAY_MS = '10'
        $procStrip = Start-StripLaunch -Fixture $strip1000 -Step "copy cancelled while pending"
        Remove-Item Env:LITEPDF_EXTRACT_DELAY_MS -ErrorAction SilentlyContinue

        # Step 2: the second tab is opened first, because a tab's open now cancels a copy.
        Send-ForwardedFile -Path $strip1000
        $raw = Wait-UxProbeState -Probe tab-enum -Until { param($s) $s.count -eq 2 }
        $tabs = $null
        try { $tabs = $raw | ConvertFrom-Json -ErrorAction Stop } catch { $tabs = $null }
        if ($null -eq $tabs -or $tabs.count -ne 2) { throw "precondition: a forwarded strip-1000.pdf did not open a second tab: $raw" }
        & $uxProbe send-cmd 40033 | Out-Null
        $raw = Wait-UxProbeState -Probe tab-enum -Until { param($s) $s.count -eq 2 -and $s.active -eq 0 }
        try { $tabs = $raw | ConvertFrom-Json -ErrorAction Stop } catch { $tabs = $null }
        if ($null -eq $tabs -or $tabs.active -ne 0) { throw "precondition: IDM_TAB_GOTO_1 did not activate the first tab: $raw" }

        # Step 3: Select All, Copy; the progress window appears, and is still there 3 s
        # after the Copy: with the hook the copy cannot end before 10 s, and without it the
        # extraction has ended by then on a developer machine (ruling 9; a slow CI runner may
        # still be extracting at 3 s without the hook, so a survivor there is not a failure).
        $clipMarker = "litepdf-smoke-marker-$([guid]::NewGuid().ToString('N'))"
        Set-Clipboard -Value $clipMarker
        & $uxProbe send-cmd 40072 | Out-Null
        & $uxProbe send-cmd 40071 | Out-Null
        $copyAt = Get-Date
        $raw = Wait-UxProbeState -Probe copy-dialog-state -Until { param($s) $s.present }
        $ds = $null
        try { $ds = $raw | ConvertFrom-Json -ErrorAction Stop } catch { $ds = $null }
        if ($null -eq $ds -or -not $ds.present) {
            throw "the copy dialog did not appear: the D16 hook or the 400 ms timer is broken: $raw"
        }
        $untilThree = 3000 - [int]((Get-Date) - $copyAt).TotalMilliseconds
        if ($untilThree -gt 0) { Start-Sleep -Milliseconds $untilThree }
        $ds = Read-UxProbeJson -Probe copy-dialog-state
        if ($null -eq $ds -or -not $ds.present) {
            throw "the copy ended within 3 s: LITEPDF_EXTRACT_DELAY_MS was ignored: $($ds | ConvertTo-Json -Compress)"
        }

        # Step 4: a tab switch, then Esc, both posted while the copy waits. The main window
        # is disabled, but a posted WM_COMMAND still reaches it: only the WM_COMMAND guard
        # drops it. The Esc goes through the message loop, so it ends the copy only if
        # IsDialogMessageW runs before the accelerators (the accelerator pair was probed
        # killable here: with both halves mutated the window stayed disabled).
        & $uxProbe send-cmd 40031 | Out-Null
        try { & $uxProbe copy-dialog-esc | Out-Null } catch { throw "copy-dialog-esc failed: $_" }
        if ($LASTEXITCODE -ne 0) { throw "copy-dialog-esc exited $LASTEXITCODE (2: no copy dialog, 3: a lost post)" }

        # Step 5: one thread's posted messages are dequeued in order, so once the owner is
        # enabled again the tab switch has been handled too.
        $raw = Wait-UxProbeState -Probe copy-dialog-state -Until { param($s) $s.owner_enabled -and -not $s.present }
        try { $ds = $raw | ConvertFrom-Json -ErrorAction Stop } catch { $ds = $null }
        if ($null -eq $ds -or -not $ds.owner_enabled -or $ds.present) {
            throw "Esc in the copy dialog did not end the copy within 5 s (IsDialogMessageW must run before the accelerators): $raw"
        }

        # Step 6: the tab switch was dropped, and the cancelled copy wrote nothing.
        $tabs = Read-UxProbeJson -Probe tab-enum
        if ($null -eq $tabs -or $tabs.count -ne 2 -or $tabs.active -ne 0) {
            throw "a tab switch posted while the copy waited was not dropped (the WM_COMMAND guard): $($tabs | ConvertTo-Json -Compress)"
        }
        $clip = $null
        try { $clip = Get-Clipboard -Raw } catch { $clip = $null }
        if ($clip -ne $clipMarker) { throw "the cancelled copy changed the clipboard: '$clip'" }

        # Step 7: Copy again; the selection survived the cancel, so this copy holds the
        # whole text once the extraction ends.
        & $uxProbe send-cmd 40071 | Out-Null
        $clip = Wait-ClipboardChange -Marker $clipMarker -TimeoutSeconds 60
        if ($null -eq $clip -or $clip -eq $clipMarker) { throw "Copy again after a cancelled copy: the clipboard did not change within 60 s" }
        Assert-StripWholeText -Text $clip -What "Copy again after a cancelled copy"
        $raw = Wait-UxProbeState -Probe copy-dialog-state -Until { param($s) $s.owner_enabled -and -not $s.present }
        try { $ds = $raw | ConvertFrom-Json -ErrorAction Stop } catch { $ds = $null }
        if ($null -eq $ds -or -not $ds.owner_enabled -or $ds.present) { throw "the finished copy left the main window disabled or the copy dialog shown: $raw" }

        # Step 8: a second instance's open cancels a waiting copy (through WM_USER_OPEN_OK).
        # Tab 2 holds the same text as tab 1, so step 7's text cannot tell a cancelled copy
        # from a finished one: a fresh marker goes on the clipboard first. If the open does not
        # cancel, either the wait times out or the copy finishes and overwrites the marker.
        & $uxProbe send-cmd 40031 | Out-Null
        $raw = Wait-UxProbeState -Probe tab-enum -Until { param($s) $s.count -eq 2 -and $s.active -eq 1 }
        try { $tabs = $raw | ConvertFrom-Json -ErrorAction Stop } catch { $tabs = $null }
        if ($null -eq $tabs -or $tabs.active -ne 1) { throw "precondition: IDM_TAB_NEXT did not activate the second tab: $raw" }
        $clipMarker = "litepdf-smoke-marker-$([guid]::NewGuid().ToString('N'))"
        Set-Clipboard -Value $clipMarker
        & $uxProbe send-cmd 40072 | Out-Null
        & $uxProbe send-cmd 40071 | Out-Null
        $raw = Wait-UxProbeState -Probe copy-dialog-state -Until { param($s) $s.present }
        try { $ds = $raw | ConvertFrom-Json -ErrorAction Stop } catch { $ds = $null }
        if ($null -eq $ds -or -not $ds.present) { throw "on the second tab: the copy dialog did not appear: $raw" }
        Send-ForwardedFile -Path $searchFixture
        $raw = Wait-UxProbeState -Probe copy-dialog-state -Until { param($s) $s.owner_enabled -and -not $s.present } -TimeoutSeconds 10
        try { $ds = $raw | ConvertFrom-Json -ErrorAction Stop } catch { $ds = $null }
        if ($null -eq $ds -or -not $ds.owner_enabled -or $ds.present) {
            throw "a second instance's open did not cancel the waiting copy within 10 s (WM_USER_OPEN_OK): $raw"
        }
        $clip = $null
        try { $clip = Get-Clipboard -Raw } catch { $clip = $null }
        if ($clip -ne $clipMarker) { throw "a second instance's open did not cancel the waiting copy: it finished and wrote the clipboard: '$(if ($null -ne $clip -and $clip.Length -gt 80) { $clip.Substring(0, 80) + '...' } else { $clip })'" }
        $tabs = Read-UxProbeJson -Probe tab-enum
        if ($null -eq $tabs -or $tabs.count -ne 3) { throw "the forwarded search.pdf did not open a third tab: $($tabs | ConvertTo-Json -Compress)" }
        Write-Host "[OK] continuous strip: a Copy waiting behind the progress window: Esc cancels it (tab switch dropped, clipboard unchanged), Copy again copies all 1,000 pages, and a second instance's open cancels it"
        Stop-LitePDF -Process $procStrip -Step "copy cancelled while pending"
    } finally {
        # Stop first: on a failure path a copy may still be waiting, and it would overwrite
        # the restored clipboard when it ends. A stop that fails must not skip the rest.
        if ($null -ne $procStrip -and -not $procStrip.HasExited) {
            try { Stop-LitePDF -Process $procStrip -Step "strip select all and copy" } catch { Write-Host "[WARN] $_" }
        }
        Remove-Item Env:LITEPDF_EXTRACT_DELAY_MS -ErrorAction SilentlyContinue
        if ($null -ne $stripClipSaved) { Set-Clipboard -Value $stripClipSaved } else { Set-Clipboard -Value $null }
    }
    Start-Sleep -Milliseconds 500

    # Rows 21-23: the View > Continuous Scroll menu item (spec 7.2, 7.3, 9.3).
    # IDM_VIEW_CONTINUOUS = 40066, IDM_VIEW_DUAL_PAGE = 40062, IDM_ZOOM_IN = 40010,
    # IDM_TAB_CLOSE = 40030. One large.pdf launch with ContinuousScroll = 1; each row
    # starts from the state the previous one left. The registry value is the oracle
    # for the preference write, read with Get-ItemProperty.
    Set-ItemProperty -Path $stripKey -Name ContinuousScroll -Value 1 -Type DWord
    $procStrip = Start-StripLaunch -Fixture $largeFixture -Step "continuous menu item"

    # Row 21: the transition through the menu item (spec 9.3). Zoom In twice puts the
    # zoom two presets above FitWidth, so the page overflows the viewport and the
    # in-page offset has somewhere to go (as in row 13); three wheel notches put the
    # viewport top mid-page 30. The item turns the preference off (the paged layout)
    # and on again (the strip), and the position comes back.
    $cs = Read-UxProbeJson -Probe canvas-scroll
    if ($null -eq $cs) { throw "precondition: canvas-scroll probe failed before Zoom In" }
    $zFit = ($cs.client_w * 96.0 / $cs.dpi) / 612.0
    $zMenu = $null
    $above = 0
    foreach ($preset in $stripZoomPresets) {
        if ($preset -gt $zFit + 1e-4) {
            $above++
            if ($above -eq 2) { $zMenu = $preset; break }
        }
    }
    if ($null -eq $zMenu) { throw "no second zoom preset above $zFit" }
    & $uxProbe send-cmd 40010 2 | Out-Null
    $menuMax = Get-StripExpectedHeight -Zoom $zMenu
    $st = Wait-StripState -Until { param($cs, $pb) [Math]::Abs(($cs.max + 1) - $menuMax) -le 2 }
    if ($null -eq $st.cs -or [Math]::Abs(($st.cs.max + 1) - $menuMax) -gt 2) {
        throw "Zoom In twice: expected max + 1 = $menuMax (+/- 2) at zoom $zMenu : $(Format-StripState $st)"
    }
    $menuAnchor = [Math]::Round(29 * (792.0 * $zMenu + 8.0))
    & $uxProbe page-box-go 30 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $pb.text -eq "30" -and [Math]::Abs($cs.pos - $menuAnchor) -le 1 }
    if ($null -eq $st.cs -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $menuAnchor) -gt 1) {
        throw "Ctrl+G 30 at zoom $zMenu : expected page box 30 and pos $menuAnchor (+/- 1): $(Format-StripState $st)"
    }
    & $uxProbe canvas-wheel -120 3 | Out-Null
    $menuNotchPos = $menuAnchor + 3 * $stripNotchDip
    $st = Wait-StripState -Until { param($cs, $pb) [Math]::Abs($cs.pos - $menuNotchPos) -le 1 }
    if ($null -eq $st.cs -or [Math]::Abs($st.cs.pos - $menuNotchPos) -gt 1 -or $st.pb.text -ne "30") {
        throw "three wheel notches from anchor(29): expected pos $menuNotchPos (+/- 1) and page box 30: $(Format-StripState $st)"
    }
    $menuPos = $st.cs.pos
    & $uxProbe send-cmd 40066 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll }
    if ($null -eq $st.cs -or $st.cs.vscroll) { throw "Continuous Scroll off: the scroll bar stayed: $(Format-StripState $st)" }
    $pref = Wait-ContinuousPref -Expected 0
    if ($pref -ne 0) { throw "Continuous Scroll off: the registry value is '$pref', expected 0" }
    $ms = Read-MenuState -Ids @("40066")
    if ($null -eq $ms -or -not $ms.items.'40066'.found -or $ms.items.'40066'.checked) {
        throw "Continuous Scroll off: expected the item present and not checked: $($ms | ConvertTo-Json -Compress -Depth 5)"
    }
    & $uxProbe send-cmd 40066 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "30" -and [Math]::Abs($cs.pos - $menuPos) -le 1 }
    if ($null -eq $st.cs -or -not $st.cs.vscroll -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $menuPos) -gt 1) {
        throw "Continuous Scroll off, then on, from mid-page: expected the strip, page box 30 and pos $menuPos (+/- 1): $(Format-StripState $st)"
    }
    $pref = Wait-ContinuousPref -Expected 1
    if ($pref -ne 1) { throw "Continuous Scroll on: the registry value is '$pref', expected 1" }
    Write-Host "[OK] continuous strip: the menu item off, then on, from mid-page: registry 0 then 1, page box 30, pos $menuPos -> $($st.cs.pos)"

    # Row 22: continuous scroll in two-page view (#167). Two-Page Spread (40062) and
    # Continuous Scroll (40066) are independent, each view with its own preference. The
    # scroll bar's range tells one column from two; its presence alone does not. A
    # second tab is a copy of large.pdf, a distinct file, so plainly another tab.

    # Polls until the canvas shows what is asked (-Max -1: no scroll bar; -Pos -1: any)
    # and throws with the last reading if it never does.
    function Assert-LayoutState {
        param([string]$What, [double]$Max, [string]$Page, [double]$Pos = -1)
        $ok = {
            param($cs, $pb)
            if ($pb.text -ne $Page) { return $false }
            if ($Max -lt 0) { return (-not $cs.vscroll) }
            return ($cs.vscroll -and [Math]::Abs(($cs.max + 1) - $Max) -le 2 -and
                    ($Pos -lt 0 -or [Math]::Abs($cs.pos - $Pos) -le 1))
        }
        $st = Wait-StripState -Until $ok
        if ($null -eq $st.cs -or $null -eq $st.pb -or -not (& $ok $st.cs $st.pb)) {
            throw "row 22 ${What}: expected max + 1 = $Max (+/- 2; -1 is no scroll bar), page box $Page, pos $Pos (+/- 1; -1 is any): $(Format-StripState $st)"
        }
    }
    function Assert-LayoutChecks {
        param([string]$What, [bool]$TwoPage, [bool]$Continuous)
        $ms = Read-MenuState -Ids @("40062", "40066")
        if ($null -eq $ms -or -not $ms.items.'40062'.found -or -not $ms.items.'40066'.found -or
            $ms.items.'40066'.grayed -or [bool]$ms.items.'40062'.checked -ne $TwoPage -or
            [bool]$ms.items.'40066'.checked -ne $Continuous) {
            throw "row 22 ${What}: expected Two-Page Spread checked=$TwoPage and Continuous Scroll enabled, checked=${Continuous}: $($ms | ConvertTo-Json -Compress -Depth 5)"
        }
    }
    function Assert-LayoutPref {
        param([string]$What, [string]$Name, [int]$Expected)
        $pref = Wait-ContinuousPref -Name $Name -Expected $Expected
        if ($pref -ne $Expected) { throw "row 22 ${What}: the registry's $Name is '$pref', expected $Expected" }
    }
    # Right to Left (40073, #276): greyed outside two-page view, and the tab's own.
    # Polled: reading the menu is a sent message, which runs before a posted command.
    function Assert-RightToLeftItem {
        param([string]$What, [bool]$Enabled, [bool]$Checked)
        $deadline = (Get-Date).AddSeconds(5)
        do {
            Start-Sleep -Milliseconds 100
            $ms = Read-MenuState -Ids @("40073")
            $seen = $null -ne $ms -and $ms.items.'40073'.found -and
                [bool]$ms.items.'40073'.grayed -ne $Enabled -and
                [bool]$ms.items.'40073'.checked -eq $Checked
        } while (-not $seen -and (Get-Date) -lt $deadline)
        if (-not $seen) {
            throw "row 22 ${What}: expected Right to Left enabled=$Enabled, checked=${Checked}: $($ms | ConvertTo-Json -Compress -Depth 5)"
        }
    }
    function Assert-ActiveTab {
        param([string]$What, [int]$Count, [int]$Active)
        $raw = Wait-UxProbeState -Probe tab-enum -Until { param($s) $s.count -eq $Count -and $s.active -eq $Active }
        $t = $null
        try { $t = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
        if ($null -eq $t -or $t.count -ne $Count -or $t.active -ne $Active) {
            throw "row 22 ${What}: expected $Count tab(s), index $Active active: $raw"
        }
    }

    $oneMax = Get-StripExpectedHeight -Zoom $zMenu
    $twoMax = Get-TwoColumnExpectedHeight -Zoom $zMenu
    $rowStep = 792.0 * $zMenu + 8.0
    # Page 31 is the right page of row 15, and the 31st row of one column.
    $twoPos = [Math]::Round(15 * $rowStep)
    $onePos = [Math]::Round(30 * $rowStep)
    $copyOneMax = Get-StripExpectedHeight -Zoom 1.0
    $copyTwoMax = Get-TwoColumnExpectedHeight -Zoom 1.0
    $colDir = Join-Path ([System.IO.Path]::GetTempPath()) "litepdf-smoke-columns-$([Guid]::NewGuid().ToString('N'))"
    $colCopy = Join-Path $colDir "large-columns.pdf"
    New-Item -ItemType Directory -Path $colDir | Out-Null
    try {
        # a. The two-page preference starts off, so the paged spread shows. Right to
        # Left does nothing in the single-page view before it, a posted command included.
        Assert-RightToLeftItem -What "a, one page" -Enabled $false -Checked $false
        & $uxProbe send-cmd 40073 | Out-Null
        Assert-RightToLeftItem -What "a, one page, after the command" -Enabled $false -Checked $false
        & $uxProbe send-cmd 40062 | Out-Null
        Assert-LayoutState -What "a, two-page on" -Max -1 -Page "30"
        Assert-LayoutChecks -What "a, two-page on" -TwoPage $true -Continuous $false
        Assert-RightToLeftItem -What "a, two-page on" -Enabled $true -Checked $false
        & $uxProbe send-cmd 40073 | Out-Null
        Assert-RightToLeftItem -What "a, right to left on" -Enabled $true -Checked $true
        Assert-LayoutState -What "a, right to left on" -Max -1 -Page "30"

        # b. The item turns on two columns, and only the two-page preference.
        & $uxProbe send-cmd 40066 | Out-Null
        Assert-LayoutState -What "b, continuous on in two-page view" -Max $twoMax -Page "30"
        # Two columns keep the direction; turning it off moves neither page nor scroll.
        Assert-RightToLeftItem -What "b, two columns" -Enabled $true -Checked $true
        & $uxProbe send-cmd 40073 | Out-Null
        Assert-RightToLeftItem -What "b, right to left off" -Enabled $true -Checked $false
        Assert-LayoutState -What "b, right to left off" -Max $twoMax -Page "30"
        Assert-LayoutPref -What "b" -Name TwoPageContinuous -Expected 1
        Assert-LayoutPref -What "b" -Name ContinuousScroll -Expected 1
        Assert-LayoutChecks -What "b, continuous on in two-page view" -TwoPage $true -Continuous $true

        # c. A right page is kept through one column and back.
        & $uxProbe page-box-go 31 | Out-Null
        Assert-LayoutState -What "c, go to page 31" -Max $twoMax -Page "31" -Pos $twoPos
        & $uxProbe send-cmd 40062 | Out-Null
        Assert-LayoutState -What "c, two columns to one" -Max $oneMax -Page "31" -Pos $onePos
        Assert-LayoutChecks -What "c, two columns to one" -TwoPage $false -Continuous $true
        & $uxProbe send-cmd 40062 | Out-Null
        Assert-LayoutState -What "c, one column to two" -Max $twoMax -Page "31" -Pos $twoPos

        # d. Tabs keep their own layout and place.
        Copy-Item -LiteralPath $largeFixture -Destination $colCopy
        Send-ForwardedFile -Path $colCopy
        Assert-ActiveTab -What "d, forward a second file" -Count 2 -Active 1
        Assert-LayoutState -What "d, second tab" -Max $copyOneMax -Page "1"
        Assert-LayoutChecks -What "d, second tab" -TwoPage $false -Continuous $true
        & $uxProbe send-cmd 40033 | Out-Null   # IDM_TAB_GOTO_1
        Assert-ActiveTab -What "d, back to tab 1" -Count 2 -Active 0
        Assert-LayoutState -What "d, back to tab 1" -Max $twoMax -Page "31" -Pos $twoPos

        # e. Ten toggles posted at once. The Status Bar toggle posted after them changes
        # the canvas height, so once it shows all ten have run.
        $cs = Read-UxProbeJson -Probe canvas-scroll
        if ($null -eq $cs) { throw "row 22 e: precondition: canvas-scroll probe failed" }
        $barrierH = $cs.client_h
        & $uxProbe send-cmd 40062 10 | Out-Null
        & $uxProbe send-cmd 40064 | Out-Null
        $st = Wait-StripState -TimeoutSeconds 15 -Until { param($c, $pb) $c.client_h -ne $barrierH }
        if ($null -eq $st.cs -or $st.cs.client_h -eq $barrierH) {
            throw "row 22 e: the canvas height did not change after ten toggles and Status Bar: $(Format-StripState $st)"
        }
        & $uxProbe send-cmd 40064 | Out-Null
        $st = Wait-StripState -Until { param($c, $pb) $c.client_h -eq $barrierH }
        if ($null -eq $st.cs -or $st.cs.client_h -ne $barrierH) {
            throw "row 22 e: the status bar did not come back: $(Format-StripState $st)"
        }
        for ($i = 0; $i -lt 5; $i++) {
            Start-Sleep -Milliseconds 100
            $cs = Read-UxProbeJson -Probe canvas-scroll
            $pb = Read-UxProbeJson -Probe page-box
            if ($null -eq $cs -or $null -eq $pb -or -not $cs.vscroll -or $pb.text -ne "31" -or
                [Math]::Abs(($cs.max + 1) - $twoMax) -gt 2 -or [Math]::Abs($cs.pos - $twoPos) -gt 1) {
                throw "row 22 e, ten toggles, reading ${i}: expected max + 1 = $twoMax (+/- 2), page box 31, pos $twoPos (+/- 1): $(Format-StripState ([pscustomobject]@{ cs = $cs; pb = $pb }))"
            }
        }
        $procStrip.Refresh()
        if ($procStrip.HasExited) { throw "row 22 e: litepdf.exe exited during ten toggles (exit code $($procStrip.ExitCode))" }

        # f. The preference is shared: tab 2 goes straight to two columns, and turning it
        # off there leaves tab 1 in the paged spread, on the pair's left page.
        & $uxProbe send-cmd 40034 | Out-Null   # IDM_TAB_GOTO_2
        Assert-ActiveTab -What "f, tab 2" -Count 2 -Active 1
        & $uxProbe send-cmd 40062 | Out-Null
        Assert-LayoutState -What "f, two-page on in tab 2" -Max $copyTwoMax -Page "1"
        Assert-LayoutChecks -What "f, two-page on in tab 2" -TwoPage $true -Continuous $true

        # Going to the tab already shown keeps the fit. A fit in two columns is half the
        # canvas wide; a re-seed at the full width would redraw the pages at twice their
        # layout size. Invert Colors is the FIFO barrier here: Status Bar would resize the
        # canvas, whose refit hides the fault.
        & $uxProbe send-cmd 40012 | Out-Null   # IDM_ZOOM_FIT_WIDTH
        $fitRaw = Wait-UxProbeState -Probe zoom-readout -Until { param($s) $s.present -and $s.text -ne "100%" }
        $fitText = $null
        try { $fitText = ($fitRaw | ConvertFrom-Json -ErrorAction Stop).text } catch { }
        if (-not $fitText -or $fitText -eq "100%") { throw "row 22 f: Fit Width in two columns left the zoom at 100%: $fitRaw" }
        & $uxProbe send-cmd 40034 | Out-Null   # the tab already shown
        foreach ($invertOn in @($true, $false)) {
            & $uxProbe send-cmd 40061 | Out-Null   # IDM_VIEW_INVERT
            $deadline = (Get-Date).AddSeconds(5)
            do {
                Start-Sleep -Milliseconds 100
                $ms = Read-MenuState -Ids @("40061")
                $invertSeen = $null -ne $ms -and [bool]$ms.items.'40061'.checked -eq $invertOn
            } while (-not $invertSeen -and (Get-Date) -lt $deadline)
            if (-not $invertSeen) { throw "row 22 f: Invert Colors did not become checked=${invertOn}: $($ms | ConvertTo-Json -Compress -Depth 5)" }
        }
        for ($i = 0; $i -lt 10; $i++) {
            Start-Sleep -Milliseconds 100
            $zr = Read-UxProbeJson -Probe zoom-readout
            if ($null -eq $zr -or $zr.text -ne $fitText) {
                throw "row 22 f: going to the tab already shown changed the Fit Width zoom from $fitText, reading ${i}: $($zr | ConvertTo-Json -Compress)"
            }
        }
        & $uxProbe zoom-box-set 100 | Out-Null
        Assert-LayoutState -What "f, back to 100%" -Max $copyTwoMax -Page "1"
        & $uxProbe send-cmd 40066 | Out-Null
        Assert-LayoutState -What "f, continuous off in two-page view" -Max -1 -Page "1"
        Assert-LayoutPref -What "f" -Name TwoPageContinuous -Expected 0
        Assert-LayoutChecks -What "f, continuous off in two-page view" -TwoPage $true -Continuous $false
        & $uxProbe send-cmd 40033 | Out-Null
        Assert-ActiveTab -What "f, tab 1" -Count 2 -Active 0
        Assert-LayoutState -What "f, tab 1 after tab 2 turned it off" -Max -1 -Page "30"

        # g. Tab 2 back in one column, the other preference untouched; then close it.
        & $uxProbe send-cmd 40034 | Out-Null
        Assert-ActiveTab -What "g, tab 2" -Count 2 -Active 1
        & $uxProbe send-cmd 40062 | Out-Null
        Assert-LayoutState -What "g, two-page off in tab 2" -Max $copyOneMax -Page "1"
        Assert-LayoutPref -What "g" -Name ContinuousScroll -Expected 1
        & $uxProbe send-cmd 40030 | Out-Null   # IDM_TAB_CLOSE
        Assert-ActiveTab -What "g, close tab 2" -Count 1 -Active 0
    } catch {
        # The process holds the copy open; end it so the finally can delete the copy.
        if (-not $procStrip.HasExited) {
            Stop-Process -Id $procStrip.Id -Force -ErrorAction SilentlyContinue
            [void]$procStrip.WaitForExit(5000)
        }
        throw
    } finally {
        Remove-Item -LiteralPath $colCopy -Force -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $colDir -Force -ErrorAction SilentlyContinue
    }
    Write-Host "[OK] continuous strip: two-page view scrolls in two columns with its own preference; page 31 is kept through one column and back, ten toggles and a tab switch"

    # Row 23: no document greys the item and the handler refuses (the one enable
    # predicate). The format half of the predicate has no fixture and is covered by
    # the unit tests. A refused command changes nothing, so a FIFO barrier (Status
    # Bar, 40064: the canvas height changes) shows that it ran before the oracle is
    # read.
    & $uxProbe send-cmd 40030 | Out-Null   # IDM_TAB_CLOSE
    $pbRaw = Wait-UxProbeState -Probe page-box -Until { param($s) $s.present -and $s.text -eq "" }
    $pb = $null
    try { $pb = $pbRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $pb -or -not $pb.present -or $pb.text -ne "") { throw "closing the last tab: the page box did not empty: $pbRaw" }
    $ms = Read-MenuState -Ids @("40066")
    if ($null -eq $ms -or -not $ms.items.'40066'.found -or -not $ms.items.'40066'.grayed) {
        throw "no document: expected Continuous Scroll present and grayed: $($ms | ConvertTo-Json -Compress -Depth 5)"
    }
    $cs = Read-UxProbeJson -Probe canvas-scroll
    if ($null -eq $cs) { throw "precondition: canvas-scroll probe failed with no document" }
    $barrierH = $cs.client_h
    & $uxProbe send-cmd 40066 | Out-Null
    & $uxProbe send-cmd 40064 | Out-Null
    $st = Wait-StripState -Until { param($c, $pb) $c.client_h -ne $barrierH }
    if ($null -eq $st.cs -or $st.cs.client_h -eq $barrierH) {
        throw "FIFO barrier: the canvas height did not change after Status Bar: $(Format-StripState $st)"
    }
    $pref = Get-ContinuousPref
    if ($pref -ne 1) { throw "no document: the refused command changed the registry value to '$pref', expected 1" }
    & $uxProbe send-cmd 40064 | Out-Null
    $st = Wait-StripState -Until { param($c, $pb) $c.client_h -eq $barrierH }
    if ($null -eq $st.cs -or $st.cs.client_h -ne $barrierH) {
        throw "FIFO barrier: the status bar did not come back: $(Format-StripState $st)"
    }
    $procStrip.Refresh()
    if ($procStrip.HasExited) { throw "litepdf.exe exited after the refused Continuous Scroll command (exit code $($procStrip.ExitCode))" }
    Write-Host "[OK] continuous strip: with no document the item is grayed and the command changes nothing (registry 1)"
    Stop-LitePDF -Process $procStrip -Step "continuous menu item"
    Start-Sleep -Milliseconds 500

    # Row 24: a background paged tab keeps its page when the preference turns on
    # (Review Focus 3). A fresh launch with ContinuousScroll = 0: tab 1 is large.pdf
    # at page 30, and simple.pdf is forwarded as tab 2 (the active one). The item
    # turns the preference on: tab 2, the shown tab, enters the strip. Switching to
    # tab 1, which has been paged and in the background, builds its strip at its
    # current page 30: the scroll position is anchor(29) at FitWidth, not the top.
    # Turning the preference off again and switching to tab 2 (last shown in the
    # strip) lands in the paged layout on its page 1.
    Set-ItemProperty -Path $stripKey -Name ContinuousScroll -Value 0 -Type DWord
    $procStrip = Start-StripLaunch -Fixture $largeFixture -Step "continuous menu item, background tab" -Paged
    & $uxProbe page-box-go 30 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $pb.text -eq "30" }
    if ($null -eq $st.cs -or $st.pb.text -ne "30") { throw "Ctrl+G 30 in the paged tab: expected page box 30: $(Format-StripState $st)" }
    $bgSimple = Join-Path $repoRoot "tests/fixtures/simple.pdf"
    Send-ForwardedFile -Path $bgSimple
    $deadline = (Get-Date).AddSeconds(5)
    $tabs = $null
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 100
        $tabs = Read-UxProbeJson -Probe tab-enum
        if ($null -ne $tabs -and $tabs.count -eq 2 -and $tabs.active -eq 1) { break }
    }
    if ($null -eq $tabs -or $tabs.count -ne 2 -or $tabs.active -ne 1) {
        throw "forwarded simple.pdf: expected 2 tabs and the second active within 5 s: tab-enum $($tabs | ConvertTo-Json -Compress)"
    }
    & $uxProbe send-cmd 40066 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll }
    if ($null -eq $st.cs -or -not $st.cs.vscroll) { throw "Continuous Scroll on: tab 2 did not enter the strip: $(Format-StripState $st)" }
    $pref = Wait-ContinuousPref -Expected 1
    if ($pref -ne 1) { throw "Continuous Scroll on: the registry value is '$pref', expected 1" }
    & $uxProbe send-cmd 40033 | Out-Null
    $bgExpected = { param($s)
        $z = ($s.client_w * 96.0 / $s.dpi) / 612.0
        29 * (792.0 * $z + 8.0)
    }
    $st = Wait-StripState -Until { param($cs, $pb) $cs.vscroll -and $pb.text -eq "30" -and [Math]::Abs($cs.pos - [Math]::Round((& $bgExpected $cs))) -le 1 }
    if ($null -eq $st.cs) { throw "switch to the background tab: canvas-scroll probe failed: $(Format-StripState $st)" }
    $bgPredicted = [Math]::Round((& $bgExpected $st.cs))
    if (-not $st.cs.vscroll -or $st.pb.text -ne "30" -or [Math]::Abs($st.cs.pos - $bgPredicted) -gt 1) {
        throw "the background paged tab entering the strip: expected the strip, page box 30 and pos $bgPredicted (+/- 1; anchor(29) at FitWidth): $(Format-StripState $st)"
    }
    Write-Host "[OK] continuous strip: the background paged tab entered the strip at its page: page box 30, pos $($st.cs.pos) (anchor(29) $bgPredicted)"
    & $uxProbe send-cmd 40066 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll }
    if ($null -eq $st.cs -or $st.cs.vscroll) { throw "Continuous Scroll off: tab 1 stayed in the strip: $(Format-StripState $st)" }
    $pref = Wait-ContinuousPref -Expected 0
    if ($pref -ne 0) { throw "Continuous Scroll off: the registry value is '$pref', expected 0" }
    & $uxProbe send-cmd 40034 | Out-Null
    $st = Wait-StripState -Until { param($cs, $pb) -not $cs.vscroll -and $pb.text -eq "1" }
    if ($null -eq $st.cs -or $st.cs.vscroll -or $st.pb.text -ne "1") {
        throw "tab 2, last shown in the strip, after the preference turned off: expected paged and page box 1: $(Format-StripState $st)"
    }
    $procStrip.Refresh()
    if ($procStrip.HasExited) { throw "litepdf.exe exited during the background-tab row (exit code $($procStrip.ExitCode))" }
    Write-Host "[OK] continuous strip: preference off, then tab 2 (last shown in the strip): paged, page box 1, process alive"
    Stop-LitePDF -Process $procStrip -Step "continuous menu item, background tab"
    Start-Sleep -Milliseconds 500

    # Rows 25-28: View > Rotate Clockwise / Counterclockwise (#53, spec 5.5).
    # MainWindow is not in the unit-test binary, so these rows are what proves the
    # command binding. rotation-marker.pdf is four A4 portrait pages (595.276 x
    # 841.89 pt). In the strip at FitWidth the range is 8 + 4 x (h z + 8) DIPs, where
    # h is the page height in the view frame and z = the viewport width in DIPs / the
    # page width in the view frame; a quarter turn swaps the two, so each reading
    # predicts its own range.
    $rotFixture = Join-Path $repoRoot "tests/fixtures/rotation-marker.pdf"
    if (-not (Test-Path $rotFixture)) { throw "fixture not found at $rotFixture" }
    $rotW = 595.276
    $rotH = 841.89
    $rotUnturned = { param($s)
        $z = ($s.client_w * 96.0 / $s.dpi) / $rotW
        8.0 + 4.0 * ($rotH * $z + 8.0)
    }
    $rotTurned = { param($s)
        $z = ($s.client_w * 96.0 / $s.dpi) / $rotH
        8.0 + 4.0 * ($rotW * $z + 8.0)
    }
    # Waits until canvas-scroll's range matches $Expected (one of the two blocks
    # above) and returns the parsed reading; throws "$What" with the last reading.
    function Wait-RotationRange {
        param([scriptblock]$Expected, [string]$What)
        $raw = Wait-UxProbeState -Probe canvas-scroll -Until {
            param($s)
            if (-not ($s.present -and $s.vscroll -and $s.dpi -gt 0)) { return $false }
            return [Math]::Abs(($s.max + 1) - (& $Expected $s)) -le 2
        }
        $s = $null
        try { $s = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
        if ($null -eq $s -or $s.dpi -le 0) { throw "${What}: canvas-scroll probe failed: $raw" }
        $want = & $Expected $s
        if (-not $s.vscroll -or [Math]::Abs(($s.max + 1) - $want) -gt 2) {
            throw "${What}: the strip range is max + 1 = $($s.max + 1), expected $want (+/- 2): $raw"
        }
        return $s
    }
    Set-ItemProperty -Path $stripKey -Name ContinuousScroll -Value 1 -Type DWord
    $procStrip = Start-StripLaunch -Fixture $rotFixture -Step "view rotation"

    # Row 25: Rotate Clockwise turns every page, so the strip's range becomes the
    # turned one; three more turns restore the unturned range. Each turn waits for its
    # own range, so no turn is still queued when the next row starts.
    $null = Wait-RotationRange -Expected $rotUnturned -What "precondition: rotation-marker.pdf unturned"
    & $uxProbe send-cmd 40067 | Out-Null   # IDM_VIEW_ROTATE_CW
    $cs = Wait-RotationRange -Expected $rotTurned -What "Rotate Clockwise (a turned A4 page at FitWidth)"
    $rotRangeTurned = $cs.max + 1
    & $uxProbe send-cmd 40067 | Out-Null
    $null = Wait-RotationRange -Expected $rotUnturned -What "Rotate Clockwise, second turn"
    & $uxProbe send-cmd 40067 | Out-Null
    $null = Wait-RotationRange -Expected $rotTurned -What "Rotate Clockwise, third turn"
    & $uxProbe send-cmd 40067 | Out-Null
    $cs = Wait-RotationRange -Expected $rotUnturned -What "Rotate Clockwise, fourth turn (back upright)"
    Write-Host "[OK] view rotation: Rotate Clockwise turns the strip's range to $rotRangeTurned DIPs; four turns restore $($cs.max + 1)"

    # Row 26: the command turns clockwise, not counter-clockwise. Page index 2 holds
    # the document's one ZENITH, right of the page's centre line. Turned clockwise, a
    # page's x runs down the view, so the hit's centre sits x z below the page's top;
    # counter-clockwise, (W - x) z. Find Next scrolls the strip to centre the hit, so
    # the two directions predict positions a few hundred DIPs apart.
    # Equal to kMarkWordCentreXPt, measured by the unit test "PdfCanvas rotation: the
    # fixture's word sits where the smoke row expects" (tests/unit/test_canvas_rotation.cpp).
    $markCentreXPt = 491.7
    & $uxProbe send-cmd 40067 | Out-Null   # IDM_VIEW_ROTATE_CW
    $cs = Wait-RotationRange -Expected $rotTurned -What "direction row: Rotate Clockwise"
    $csJson = $cs | ConvertTo-Json -Compress
    $rotZ = ($cs.client_w * 96.0 / $cs.dpi) / $rotH
    $rotVp = $cs.client_h * 96.0 / $cs.dpi
    $rotTop2 = 8.0 + 2.0 * ($rotW * $rotZ + 8.0)
    $rotPosMax = ($cs.max + 1) - $cs.page
    $rotPredCw = $rotTop2 + $markCentreXPt * $rotZ - $rotVp / 2.0
    $rotPredCcw = $rotTop2 + ($rotW - $markCentreXPt) * $rotZ - $rotVp / 2.0
    $rotGap = [Math]::Abs(2.0 * $markCentreXPt - $rotW) * $rotZ
    if ($cs.pos -ne 0) { throw "precondition: the turned strip is not at the top (pos $($cs.pos)): $csJson" }
    if ($rotTop2 -le $rotVp) {
        throw "precondition: page 3 starts at $rotTop2 DIPs, inside the $rotVp DIP viewport, so Find Next may not scroll: $csJson"
    }
    foreach ($pred in @($rotPredCw, $rotPredCcw)) {
        if ($pred -lt 0 -or $pred -gt $rotPosMax) {
            throw "precondition: a prediction ($pred) is clamped, outside [0, $rotPosMax] (clockwise $rotPredCw, counter-clockwise $rotPredCcw): $csJson"
        }
    }
    if ($rotGap -le 32) { throw "the two directions' positions are only $rotGap DIPs apart (needs > 32): $csJson" }
    & $uxProbe send-cmd 40042 | Out-Null   # IDM_FIND
    # The find bar must be shown first: show_or_focus sets the edit's text, and a
    # sent WM_SETTEXT runs before a posted command.
    $fbRaw = Wait-UxProbeState -Probe find-bar-state -Until { param($s) $s.present -and $s.visible }
    $fb = $null
    try { $fb = $fbRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $fb -or -not $fb.visible) { throw "direction row: the find bar is not shown after IDM_FIND: $fbRaw" }
    & $uxProbe find-text ZENITH | Out-Null
    # WM_SETTEXT only arms the find bar's 120 ms debounce, the scan then has to reach
    # page index 2, and Find Next with no hit yet returns and is never re-fired. So
    # Find Next (40043) is posted again on every poll until the position moves; with
    # one hit in the document, next wraps to it.
    $csRaw = Wait-UxProbeState -Probe canvas-scroll -TimeoutSeconds 10 -Until {
        param($s)
        if ($s.pos -ne 0) { return $true }
        & $uxProbe send-cmd 40043 6>$null | Out-Null   # IDM_FIND_NEXT
        return $false
    }
    $cs = $null
    try { $cs = $csRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $cs) { throw "direction row: canvas-scroll probe failed after Find Next: $csRaw" }
    if ($cs.pos -eq 0) { throw "direction row: Find Next did not move the strip within 10 s (clockwise predicts $rotPredCw): $csRaw" }
    if ([Math]::Abs($cs.pos - $rotPredCw) -gt $rotGap / 4.0) {
        throw "direction row: Find Next put the strip at pos $($cs.pos), expected the clockwise $rotPredCw (+/- $($rotGap / 4.0)); counter-clockwise would be $rotPredCcw : $csRaw"
    }
    Write-Host "[OK] view rotation: Rotate Clockwise turns clockwise: Find Next ZENITH -> pos $($cs.pos) (clockwise $rotPredCw, counter-clockwise $rotPredCcw)"

    # Row 27: both items are enabled with a document and grayed without one (the
    # handler returns early then too).
    $ms = Read-MenuState -Ids @("40067", "40068")
    if ($null -eq $ms -or -not $ms.items.'40067'.found -or -not $ms.items.'40068'.found -or
        $ms.items.'40067'.grayed -or $ms.items.'40068'.grayed) {
        throw "with a document: expected Rotate Clockwise and Rotate Counterclockwise present and enabled: $($ms | ConvertTo-Json -Compress -Depth 5)"
    }
    & $uxProbe send-cmd 40030 | Out-Null   # IDM_TAB_CLOSE
    $pbRaw = Wait-UxProbeState -Probe page-box -Until { param($s) $s.present -and $s.text -eq "" }
    $pb = $null
    try { $pb = $pbRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $pb -or -not $pb.present -or $pb.text -ne "") { throw "closing the last tab: the page box did not empty: $pbRaw" }
    $ms = Read-MenuState -Ids @("40067", "40068")
    if ($null -eq $ms -or -not $ms.items.'40067'.found -or -not $ms.items.'40068'.found -or
        -not $ms.items.'40067'.grayed -or -not $ms.items.'40068'.grayed) {
        throw "no document: expected Rotate Clockwise and Rotate Counterclockwise present and grayed: $($ms | ConvertTo-Json -Compress -Depth 5)"
    }
    $procStrip.Refresh()
    if ($procStrip.HasExited) { throw "litepdf.exe exited during the view rotation rows (exit code $($procStrip.ExitCode))" }
    Write-Host "[OK] view rotation: both items enabled with a document, grayed with none"
    Stop-LitePDF -Process $procStrip -Step "view rotation"
    Start-Sleep -Milliseconds 500

    # Row 28: Ctrl+Shift+= reaches Rotate Clockwise. Only real input goes through
    # TranslateAccelerator, and SendInput types into the foreground window, so
    # send-chord refuses (exit 2) when litepdf is not in front; the row is then skipped.
    $procStrip = Start-StripLaunch -Fixture $rotFixture -Step "rotate accelerator"
    $null = Wait-RotationRange -Expected $rotUnturned -What "precondition: rotation-marker.pdf unturned (accelerator row)"
    # The probe runs in this process, so its exit code is the global one; clear it first.
    $global:LASTEXITCODE = 0
    $chordOut = & $uxProbe send-chord 0x11 0x10 0xBB 2>&1 | Out-String   # Ctrl, Shift, VK_OEM_PLUS
    $chordExit = $global:LASTEXITCODE
    if ($chordExit -eq 2) {
        Write-Host "[SKIP] accelerator row: litepdf is not the foreground window"
    } elseif ($chordExit -ne 0) {
        throw "send-chord failed (exit $chordExit): $chordOut"
    } else {
        $cs = Wait-RotationRange -Expected $rotTurned -What "Ctrl+Shift+= (Rotate Clockwise)"
        Write-Host "[OK] view rotation: Ctrl+Shift+= turns the strip's range to $($cs.max + 1) DIPs"
    }
    Stop-LitePDF -Process $procStrip -Step "rotate accelerator"
    Start-Sleep -Milliseconds 500

    # Rows 39-45: View > Fit Page (40070, Ctrl+\) and Fit Width (40012, Ctrl+0) (#254,
    # spec 5.2). One launch: large.pdf (500 US Letter pages, 612 x 792 pt) in the strip.
    # cw and ch are the canvas client size in DIPs, re-read after every layout change and
    # resize: the strip canvas has a scroll bar and the paged one does not. Every read
    # after a posted command polls. The rows need a height-bound window with a margin,
    # cw/612 - ch/792 >= 0.03, or Fit Page and Fit Width read the same.
    $procStrip = Start-StripLaunch -Fixture $largeFixture -Step "fit modes" -AtOpenZoom
    $fmDir = Join-Path $env:TEMP ("litepdf-smoke-254-" + [guid]::NewGuid())
    New-Item -ItemType Directory -Path $fmDir | Out-Null   # Copy-Item does not create the parent
    try {
        $fmSession = Join-Path $env:LOCALAPPDATA 'LitePDF\session.json'
        # One canvas-scroll reading as { cw, ch, dpi, raw } in DIPs; throws on a bad read.
        function Get-FitGeometry {
            param([string]$What)
            $raw = Wait-UxProbeState -Probe canvas-scroll -Until { param($s) $s.present -and $s.dpi -gt 0 -and $s.client_w -gt 0 }
            $s = $null
            try { $s = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
            if ($null -eq $s -or -not $s.present -or $s.dpi -le 0) { throw "${What}: canvas-scroll probe failed: $raw" }
            return [pscustomobject]@{
                cw = $s.client_w * 96.0 / $s.dpi; ch = $s.client_h * 96.0 / $s.dpi
                dpi = [int]$s.dpi; cwPx = [int]$s.client_w; chPx = [int]$s.client_h; raw = $raw
            }
        }
        # Polls canvas-scroll until the client size differs from $Before's (a resize landed),
        # then until two readings 200 ms apart agree; returns the settled geometry.
        function Wait-FitResized {
            param($Before, [string]$What)
            $fmBeforeW = $Before.cwPx; $fmBeforeH = $Before.chPx
            $raw = Wait-UxProbeState -Probe canvas-scroll -Until {
                param($s) $s.present -and ($s.client_w -ne $fmBeforeW -or $s.client_h -ne $fmBeforeH)
            }
            $g = Get-FitGeometry -What $What
            if ($g.cwPx -eq $fmBeforeW -and $g.chPx -eq $fmBeforeH) { throw "${What}: the canvas size did not change: $raw" }
            return (Wait-FitSettled -What $What)
        }
        # Two equal canvas sizes 200 ms apart (5 s); returns the geometry.
        function Wait-FitSettled {
            param([string]$What)
            $deadline = (Get-Date).AddSeconds(5)
            $g = Get-FitGeometry -What $What
            while ((Get-Date) -lt $deadline) {
                Start-Sleep -Milliseconds 200
                $g2 = Get-FitGeometry -What $What
                if ($g2.cwPx -eq $g.cwPx -and $g2.chPx -eq $g.chPx) { return $g2 }
                $g = $g2
            }
            throw "${What}: the canvas size did not settle: $($g.raw)"
        }
        # Polls menu-state until Fit Width (40012) and Fit Page (40070) are both found, not
        # grayed, and checked as given; throws with the last reading.
        function Wait-FitMenu {
            param([bool]$Width, [bool]$Page, [string]$What)
            $deadline = (Get-Date).AddSeconds(5)
            $ms = $null
            while ((Get-Date) -lt $deadline) {
                Start-Sleep -Milliseconds 100
                $ms = Read-MenuState -Ids @("40012", "40070")
                if ($null -ne $ms -and $ms.items.'40012'.found -and $ms.items.'40070'.found -and
                    -not $ms.items.'40012'.grayed -and -not $ms.items.'40070'.grayed -and
                    [bool]$ms.items.'40012'.checked -eq $Width -and [bool]$ms.items.'40070'.checked -eq $Page) {
                    return
                }
            }
            throw "${What}: expected Fit Width (40012) checked=$Width and Fit Page (40070) checked=$Page, both present and enabled: $($ms | ConvertTo-Json -Compress -Depth 5)"
        }
        # Polls the status bar's zoom readout until it is within 1 point of $Pct %.
        function Wait-FitReadout {
            param([int]$Pct, [string]$What)
            $fmPct = $Pct
            $raw = Wait-UxProbeState -Probe zoom-readout -Until {
                param($s) $s.present -and $s.text -match '^\d+%$' -and [Math]::Abs([int]$s.text.TrimEnd('%') - $fmPct) -le 1
            }
            $s = $null
            try { $s = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
            if ($null -eq $s -or -not $s.present -or $s.text -notmatch '^\d+%$' -or
                [Math]::Abs([int]$s.text.TrimEnd('%') - $Pct) -gt 1) {
                throw "${What}: expected the zoom readout at $Pct% (+/- 1): $raw"
            }
            return [int]$s.text.TrimEnd('%')
        }
        # Polls canvas-scroll until the strip's range is the one at zoom $Zoom (+/- 2 DIPs).
        function Wait-FitStrip {
            param([double]$Zoom, [string]$What)
            $fmExpected = Get-StripExpectedHeight -Zoom $Zoom
            $raw = Wait-UxProbeState -Probe canvas-scroll -Until {
                param($s) $s.present -and $s.vscroll -and [Math]::Abs(($s.max + 1) - $fmExpected) -le 2
            }
            $s = $null
            try { $s = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
            if ($null -eq $s -or -not $s.vscroll -or [Math]::Abs(($s.max + 1) - $fmExpected) -gt 2) {
                throw "${What}: expected the strip range $fmExpected (+/- 2) at zoom $Zoom : $raw"
            }
        }
        # session.json's active tab zoom_mode, $null when unreadable.
        function Read-FitSessionZoom {
            try {
                $j = (Get-Content -LiteralPath $fmSession -Raw -ErrorAction Stop) | ConvertFrom-Json -ErrorAction Stop
                return $j.tabs[$j.active].zoom_mode
            } catch { return $null }
        }
        # session.json's last write time in ticks, 0 when absent.
        function Get-FitSessionStamp {
            try { return (Get-Item -LiteralPath $fmSession -ErrorAction Stop).LastWriteTimeUtc.Ticks } catch { return 0 }
        }
        function Wait-FitSessionZoom {
            param([string]$Mode, [string]$What)
            $deadline = (Get-Date).AddSeconds(5)
            $z = Read-FitSessionZoom
            while ((Get-Date) -lt $deadline -and $z -ne $Mode) {
                Start-Sleep -Milliseconds 100
                $z = Read-FitSessionZoom
            }
            if ($z -ne $Mode) { throw "${What}: session.json's active tab zoom_mode is '$z', expected '$Mode'" }
        }
        # Ctrl+\ through real input; falls back to the posted command when litepdf is not
        # in front (send-chord exit 2). Returns $true when the real key was sent.
        function Send-FitPageKey {
            param([string]$What)
            $global:LASTEXITCODE = 0
            $out = & $uxProbe send-chord 0x11 0xDC 2>&1 | Out-String   # Ctrl, VK_OEM_5
            $code = $global:LASTEXITCODE
            if ($code -eq 2) {
                Write-Host "[SKIP] ${What}: litepdf is not the foreground window; posting 40070 instead"
                & $uxProbe send-cmd 40070 | Out-Null
                return $false
            }
            if ($code -ne 0) { throw "${What}: send-chord failed (exit $code): $out" }
            return $true
        }

        # Row 38: a document opens at 100%, a Custom zoom, so neither fit item is checked
        # and the strip is laid out at zoom 1.0.
        Wait-FitMenu -Width $false -Page $false -What "fit modes row 38 (open)"
        [void](Wait-FitReadout -Pct 100 -What "fit modes row 38 (open)")
        Wait-FitStrip -Zoom 1.0 -What "fit modes row 38 (open)"
        Write-Host "[OK] fit modes row 38: a document opens at 100%, neither fit mode checked"

        # Row 38a: a percentage typed into the zoom box and committed with Enter sets the
        # zoom; one past 800% lands on 800%, and text that is not a number changes nothing
        # (the next typed value then still applies).
        & $uxProbe zoom-box-set 200 | Out-Null
        [void](Wait-FitReadout -Pct 200 -What "fit modes row 38a (200)")
        Wait-FitStrip -Zoom 2.0 -What "fit modes row 38a (200)"
        Wait-FitMenu -Width $false -Page $false -What "fit modes row 38a (200)"
        & $uxProbe zoom-box-set "5000%" | Out-Null
        [void](Wait-FitReadout -Pct 800 -What "fit modes row 38a (5000% clamps)")
        Wait-FitStrip -Zoom 8.0 -What "fit modes row 38a (5000% clamps)"
        # Text that is not a number changes nothing. The settle gives a wrong commit time
        # to land before the zoom is read again (the strip has no state to wait for).
        & $uxProbe zoom-box-set abc | Out-Null
        Start-Sleep -Milliseconds 500
        [void](Wait-FitReadout -Pct 800 -What "fit modes row 38a (abc changes nothing)")
        Wait-FitStrip -Zoom 8.0 -What "fit modes row 38a (abc changes nothing)"
        Wait-FitMenu -Width $false -Page $false -What "fit modes row 38a (abc changes nothing)"
        & $uxProbe zoom-box-set "137.5" | Out-Null
        [void](Wait-FitReadout -Pct 138 -What "fit modes row 38a (137.5 after abc)")
        Wait-FitStrip -Zoom 1.375 -What "fit modes row 38a (137.5 after abc)"
        Write-Host "[OK] fit modes row 38a: the zoom box sets 200%, clamps 5000% to 800%, ignores abc, takes 137.5"

        # Row 39: Fit Width from a Custom zoom; both items are there, Fit Width checked.
        & $uxProbe send-cmd 40012 | Out-Null   # IDM_ZOOM_FIT_WIDTH
        Wait-FitMenu -Width $true -Page $false -What "fit modes row 39 (Fit Width)"
        $g = Get-FitGeometry -What "fit modes row 39"
        if ($g.cw / 612.0 - $g.ch / 792.0 -lt 0.03) {
            # Shrink the window's height until it is height-bound with the margin (a negative
            # delta: CI can only shrink the window).
            $needCh = 792.0 * ($g.cw / 612.0 - 0.03)
            $dhPx = [int][Math]::Ceiling(($g.ch - $needCh) * $g.dpi / 96.0) + 2
            & $uxProbe resize 0 (-$dhPx) | Out-Null
            $g = Wait-FitResized -Before $g -What "fit modes row 39 resize"
            if ($g.cw / 612.0 - $g.ch / 792.0 -lt 0.03) {
                throw "precondition: fit modes need cw/612 - ch/792 >= 0.03 after a resize: $($g.raw)"
            }
        }
        Wait-FitMenu -Width $true -Page $false -What "fit modes row 39 (Fit Width)"
        Write-Host "[OK] fit modes row 39: Fit Width checked after Fit Width, Fit Page present and unchecked"

        # Row 39a: Enter on the zoom box's own text is not a zoom request, so Fit Width
        # stays (committing the rounded percentage would select a Custom zoom). The
        # settle gives a wrong commit time to land before the check mark is read.
        $fmShown = (Read-UxProbeJson -Probe zoom-readout).text
        if ($fmShown -notmatch '^\d+%$') { throw "fit modes row 39a: the zoom readout is '$fmShown'" }
        & $uxProbe zoom-box-set $fmShown | Out-Null
        Start-Sleep -Milliseconds 500
        Wait-FitMenu -Width $true -Page $false -What "fit modes row 39a (Enter on $fmShown)"
        Write-Host "[OK] fit modes row 39a: Enter on the shown $fmShown keeps Fit Width"

        # Row 40: Ctrl+\ selects Fit Page; the strip re-lays out at min(cw/612, ch/792).
        $fitW = $g.cw / 612.0
        $fitP = [Math]::Min($g.cw / 612.0, $g.ch / 792.0)
        if ([Math]::Abs((Get-StripExpectedHeight -Zoom $fitP) - (Get-StripExpectedHeight -Zoom $fitW)) -le 2) {
            throw "precondition: the Fit Page and Fit Width strip ranges are within 2 DIPs: $($g.raw)"
        }
        $realKey = Send-FitPageKey -What "fit modes row 40"
        Wait-FitStrip -Zoom $fitP -What "fit modes row 40 (Fit Page)"
        Wait-FitMenu -Width $false -Page $true -What "fit modes row 40 (Fit Page)"
        if ($realKey) { Write-Host "[OK] fit modes row 40: Ctrl+\ fits the page in the strip (zoom $fitP)" }
        else { Write-Host "[OK] fit modes row 40 (command, not the key): Fit Page fits the page in the strip (zoom $fitP)" }

        # Row 41: Zoom In and Zoom Out each leave the fit modes (Custom checks neither);
        # Fit Width and Fit Page come back.
        if ($fitW -ge 8.0) { throw "precondition: Fit Width zoom $fitW is at the top preset" }
        if ($fitP -le 0.25) { throw "precondition: Fit Page zoom $fitP is at the bottom preset" }
        & $uxProbe send-cmd 40010 | Out-Null   # IDM_ZOOM_IN
        Wait-FitMenu -Width $false -Page $false -What "fit modes row 41 (Zoom In)"
        & $uxProbe send-cmd 40012 | Out-Null   # Fit Width
        Wait-FitStrip -Zoom $fitW -What "fit modes row 41 (Fit Width)"
        Wait-FitMenu -Width $true -Page $false -What "fit modes row 41 (Fit Width)"
        & $uxProbe send-cmd 40070 | Out-Null   # Fit Page
        Wait-FitMenu -Width $false -Page $true -What "fit modes row 41 (Fit Page before Zoom Out)"
        & $uxProbe send-cmd 40011 | Out-Null   # IDM_ZOOM_OUT
        Wait-FitMenu -Width $false -Page $false -What "fit modes row 41 (Zoom Out)"
        & $uxProbe send-cmd 40070 | Out-Null
        Wait-FitStrip -Zoom $fitP -What "fit modes row 41 (Fit Page after Zoom Out)"
        Wait-FitMenu -Width $false -Page $true -What "fit modes row 41 (Fit Page after Zoom Out)"
        & $uxProbe send-cmd 40012 | Out-Null
        Wait-FitStrip -Zoom $fitW -What "fit modes row 41 (back to Fit Width)"
        Wait-FitMenu -Width $true -Page $false -What "fit modes row 41 (back to Fit Width)"
        Write-Host "[OK] fit modes row 41: Zoom In and Zoom Out uncheck both; Fit Width and Fit Page return"

        # Row 42: paged single page. Fit Page reads min(cw/612, ch/792), Fit Width cw/612.
        & $uxProbe send-cmd 40066 | Out-Null   # IDM_VIEW_CONTINUOUS: off
        $raw = Wait-UxProbeState -Probe canvas-scroll -Until { param($s) $s.present -and -not $s.vscroll }
        $s = $null
        try { $s = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
        if ($null -eq $s -or $s.vscroll) { throw "fit modes row 42: Continuous Scroll off left the scroll bar: $raw" }
        $g = Wait-FitSettled -What "fit modes row 42"
        if ($g.cw / 612.0 - $g.ch / 792.0 -lt 0.03) { throw "precondition: the paged canvas is not height-bound by 0.03: $($g.raw)" }
        $pagePct = [int][Math]::Round(100.0 * [Math]::Min($g.cw / 612.0, $g.ch / 792.0))
        $widthPct = [int][Math]::Round(100.0 * $g.cw / 612.0)
        & $uxProbe send-cmd 40070 | Out-Null
        $null = Wait-FitReadout -Pct $pagePct -What "fit modes row 42 (Fit Page, paged)"
        & $uxProbe send-cmd 40012 | Out-Null
        $null = Wait-FitReadout -Pct $widthPct -What "fit modes row 42 (Fit Width, paged)"
        & $uxProbe send-cmd 40070 | Out-Null
        $null = Wait-FitReadout -Pct $pagePct -What "fit modes row 42 (Fit Page again)"
        Write-Host "[OK] fit modes row 42: paged Fit Page reads $pagePct%, Fit Width $widthPct%"

        # Row 43: two-page spread. Fit Page fits the half slot (cw - 8)/2; the window is made
        # narrow enough that the slot binds by 0.03. At least one resize always runs: the
        # mode must stay Fit Page through it (the check mark: slot-bound, Fit Page and Fit
        # Width read the same number) and refit to the new size.
        & $uxProbe send-cmd 40062 | Out-Null   # IDM_VIEW_DUAL_PAGE: on
        $wsRaw = & $uxProbe window-state 2>&1 | Out-String
        $P = $null
        try { $P = $wsRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
        if ($null -eq $P -or -not $P.present) { throw "fit modes row 43: window-state probe failed: $wsRaw" }
        $g = Wait-FitSettled -What "fit modes row 43"
        $beforePct = Wait-FitReadout -Pct ([int][Math]::Round(100.0 * [Math]::Min((($g.cw - 8.0) / 2.0) / 612.0, $g.ch / 792.0))) -What "fit modes row 43 (spread on, before the resize)"
        $resized = $false
        for ($try = 0; $try -lt 3; $try++) {
            $target = 8.0 + 1224.0 * ($g.ch / 792.0 - 0.03)
            if ($resized -and $g.cw -le $target) { break }
            # 40 DIPs narrower moves the slot fit by about 3 points (20 / 612).
            if ($g.cw -le $target) { $dwPx = [int][Math]::Ceiling(40.0 * $g.dpi / 96.0) }
            else { $dwPx = [int][Math]::Ceiling(($g.cw - $target) * $g.dpi / 96.0) + 2 }
            & $uxProbe resize (-$dwPx) 0 | Out-Null
            $g = Wait-FitResized -Before $g -What "fit modes row 43 resize"
            $resized = $true
        }
        if (-not $resized -or $g.cw -gt 8.0 + 1224.0 * ($g.ch / 792.0 - 0.03)) {
            throw "precondition: the spread slot is not narrower than the height fit by 0.03 after 3 resizes: $($g.raw)"
        }
        $slotPct = [int][Math]::Round(100.0 * (($g.cw - 8.0) / 2.0) / 612.0)
        if ([Math]::Abs($slotPct - $beforePct) -le 1) {
            throw "precondition: the resize moved the spread fit by at most 1 point ($beforePct% -> $slotPct%): $($g.raw)"
        }
        $null = Wait-FitReadout -Pct $slotPct -What "fit modes row 43 (Fit Page refit after the resize)"
        Wait-FitMenu -Width $false -Page $true -What "fit modes row 43 (Fit Page kept through the resize)"
        # Fit Page in the spread must move the view: leave the mode first, or the readout
        # is already $slotPct and the command could do nothing. Two Zoom In steps land at
        # least two presets up, 25 points or more above the fit (the presets climb by 0.25
        # or more); one step could land within a point of it.
        if ($slotPct -ge 600) { throw "precondition: the spread fit $slotPct% leaves no two Zoom In presets above it" }
        & $uxProbe send-cmd 40010 | Out-Null   # IDM_ZOOM_IN
        & $uxProbe send-cmd 40010 | Out-Null
        Wait-FitMenu -Width $false -Page $false -What "fit modes row 43 (Zoom In, spread)"
        $fmAway = $slotPct
        $raw = Wait-UxProbeState -Probe zoom-readout -Until {
            param($s) $s.present -and $s.text -match '^\d+%$' -and [int]$s.text.TrimEnd('%') -ge $fmAway + 20
        }
        $s = $null
        try { $s = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
        if ($null -eq $s -or -not $s.present -or $s.text -notmatch '^\d+%$' -or [int]$s.text.TrimEnd('%') -lt $slotPct + 20) {
            throw "fit modes row 43 (Zoom In, spread): expected the zoom readout 20 or more points above $slotPct%: $raw"
        }
        & $uxProbe send-cmd 40070 | Out-Null
        $null = Wait-FitReadout -Pct $slotPct -What "fit modes row 43 (Fit Page, spread)"
        Wait-FitMenu -Width $false -Page $true -What "fit modes row 43 (Fit Page, spread)"
        & $uxProbe send-cmd 40062 | Out-Null   # spread off
        & $uxProbe place $P.normal.l $P.normal.t ($P.normal.r - $P.normal.l) ($P.normal.b - $P.normal.t) | Out-Null
        Write-Host "[OK] fit modes row 43: spread Fit Page fits the half slot ($slotPct%) and survives a resize"

        # Row 44: a quarter turn refits Fit Page to the turned page (792 x 612).
        $g = Wait-FitSettled -What "fit modes row 44"
        $turned = [Math]::Min($g.cw / 792.0, $g.ch / 612.0)
        $unturned = [Math]::Min($g.cw / 612.0, $g.ch / 792.0)
        if ([Math]::Abs($turned - $unturned) -lt 0.03) {
            throw "precondition: turned and unturned Fit Page differ by less than 0.03 ($turned, $unturned): $($g.raw)"
        }
        $null = Wait-FitReadout -Pct ([int][Math]::Round(100.0 * $unturned)) -What "fit modes row 44 (unturned, after the restore)"
        & $uxProbe send-cmd 40067 | Out-Null   # IDM_VIEW_ROTATE_CW
        $null = Wait-FitReadout -Pct ([int][Math]::Round(100.0 * $turned)) -What "fit modes row 44 (turned)"
        & $uxProbe send-cmd 40068 | Out-Null   # IDM_VIEW_ROTATE_CCW
        $null = Wait-FitReadout -Pct ([int][Math]::Round(100.0 * $unturned)) -What "fit modes row 44 (turned back)"
        Write-Host "[OK] fit modes row 44: a quarter turn refits Fit Page"

        # Row 45: the mode is saved. Wait for fit_page, then for no save to be pending (2 s
        # of quiet outlast the 1500 ms debounce), then Fit Width must save on its own.
        Wait-FitSessionZoom -Mode 'fit_page' -What "fit modes row 45"
        $deadline = (Get-Date).AddSeconds(10)
        $stamp = Get-FitSessionStamp
        $quietSince = Get-Date
        while ((Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 100
            $now = Get-FitSessionStamp
            if ($now -ne $stamp) { $stamp = $now; $quietSince = Get-Date }
            elseif (((Get-Date) - $quietSince).TotalSeconds -ge 2) { break }
        }
        if (((Get-Date) - $quietSince).TotalSeconds -lt 2) { throw "fit modes row 45: session.json kept changing for 10 s" }
        & $uxProbe send-cmd 40012 | Out-Null
        Wait-FitSessionZoom -Mode 'fit_width' -What "fit modes row 45 (Fit Width saved)"
        # Continuous Scroll back on while a tab is open (the handler refuses with none).
        & $uxProbe send-cmd 40066 | Out-Null
        $raw = Wait-UxProbeState -Probe canvas-scroll -Until { param($s) $s.present -and $s.vscroll }
        $s = $null
        try { $s = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
        if ($null -eq $s -or -not $s.vscroll) { throw "fit modes row 45: Continuous Scroll back on showed no scroll bar: $raw" }
        Write-Host "[OK] fit modes row 45: session.json saves fit_page, then fit_width"

        # Row 45 tail (Review Focus 4): each tab keeps its own mode and check mark. A copy
        # of large.pdf is a distinct file, so the second tab is plainly the second.
        $fmCopy = Join-Path $fmDir "large-copy.pdf"
        Copy-Item -LiteralPath $largeFixture -Destination $fmCopy
        Send-ForwardedFile -Path $fmCopy
        $raw = Wait-UxProbeState -Probe tab-enum -Until { param($s) $s.count -eq 2 -and $s.active -eq 1 }
        $t = $null
        try { $t = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
        if ($null -eq $t -or $t.count -ne 2 -or $t.active -ne 1) { throw "fit modes row 45 tail: expected 2 tabs, the second active: $raw" }
        # A forwarded file opens at 100% too, whatever the first tab's mode.
        Wait-FitMenu -Width $false -Page $false -What "fit modes row 45 tail (new tab opens at 100%)"
        [void](Wait-FitReadout -Pct 100 -What "fit modes row 45 tail (new tab opens at 100%)")
        & $uxProbe send-cmd 40070 | Out-Null
        Wait-FitMenu -Width $false -Page $true -What "fit modes row 45 tail (tab 2 Fit Page)"
        & $uxProbe send-cmd 40031 | Out-Null   # IDM_TAB_NEXT: wraps to tab 1
        Wait-FitMenu -Width $true -Page $false -What "fit modes row 45 tail (tab 1 kept Fit Width)"
        & $uxProbe send-cmd 40031 | Out-Null
        Wait-FitMenu -Width $false -Page $true -What "fit modes row 45 tail (tab 2 kept Fit Page)"
        Write-Host "[OK] fit modes row 45 tail: each tab keeps its own fit mode"

        # Row 45 tail (Review Focus 1): with no document both commands do nothing, the
        # process lives, and both items stay enabled (a grayed item eats its key, D8).
        & $uxProbe send-cmd 40030 2 | Out-Null   # IDM_TAB_CLOSE twice
        $raw = Wait-UxProbeState -Probe tab-enum -Until { param($s) $s.count -eq 0 }
        $procStrip.Refresh()
        if ($procStrip.HasExited) { throw "fit modes row 45 tail: litepdf.exe exited closing the tabs (exit code $($procStrip.ExitCode))" }
        $t = $null
        try { $t = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
        if ($null -eq $t -or $t.count -ne 0) { throw "fit modes row 45 tail: expected no tabs: $raw" }
        $null = Send-FitPageKey -What "fit modes row 45 tail (no document)"
        & $uxProbe send-cmd 40012 | Out-Null
        Wait-FitMenu -Width $false -Page $false -What "fit modes row 45 tail (no document)"
        $procStrip.Refresh()
        if ($procStrip.HasExited) { throw "fit modes row 45 tail: litepdf.exe exited after the fit commands with no document (exit code $($procStrip.ExitCode))" }
        Write-Host "[OK] fit modes row 45 tail: with no document both items stay enabled and unchecked"
        Stop-LitePDF -Process $procStrip -Step "fit modes"
    } finally {
        # The process first: it holds the copy open (the #54 block's order). Nothing
        # here may throw over a failing row's message.
        if ($null -ne $procStrip -and -not $procStrip.HasExited) {
            Stop-Process -Id $procStrip.Id -Force -ErrorAction SilentlyContinue
            [void]$procStrip.WaitForExit(5000)
        }
        Remove-Item -LiteralPath $fmDir -Recurse -Force -ErrorAction SilentlyContinue
    }
} finally {
    if ($null -ne $procStrip -and -not $procStrip.HasExited) {
        Stop-Process -Id $procStrip.Id -Force -ErrorAction SilentlyContinue
        [void]$procStrip.WaitForExit(5000)
    }
    # Back to the default for the rows after this section (Row 24 leaves 0 behind);
    # the user's own value is put back at the end of the run.
    Set-SmokeDefaultPref
    Remove-Item $stripErr -Force -ErrorAction SilentlyContinue
}
Start-Sleep -Milliseconds 500

# ---------------------------------------------------------------- Phase 8 ----
# Open-path liveness for the Tier 3 formats: ePub, CBZ, encrypted PDF.
# The encrypted launch leaves the password modal blocking on user input —
# we just assert the process is still alive 1 s post-launch (a crashed-on-
# encrypted regression would exit early). ePub and CBZ should reach the
# main-window state the same way simple.pdf does.

function Start-LitePDFSmokeLaunch {
    param(
        [string]$exe,
        [string]$fixture,
        [int]$timeoutSeconds = 5
    )
    Write-Host "----"
    Write-Host "Launching: $exe $fixture"
    $proc = Start-Process -FilePath $exe -ArgumentList @($fixture) -PassThru -NoNewWindow
    $null = $proc.Handle
    $deadline = (Get-Date).AddSeconds($timeoutSeconds)
    while ((Get-Date) -lt $deadline -and $proc.MainWindowHandle -eq [IntPtr]::Zero) {
        Start-Sleep -Milliseconds 100
        if ($proc.HasExited) {
            throw "$fixture launch crashed (exit code $($proc.ExitCode))"
        }
        $proc.Refresh()
    }
    if ($proc.MainWindowHandle -eq [IntPtr]::Zero) {
        Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        throw "$fixture never showed a window in $timeoutSeconds s"
    }
    Write-Host "[OK] $fixture window shown"
    # #55: these rows run in the default layout, the strip; Row 24 leaves 0 behind,
    # so check that the strip section handed the default back (spec 9.3).
    $launchPref = Get-ContinuousPref
    if ($null -ne $launchPref) {
        Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        throw "precondition: $fixture must open in the default layout, but ContinuousScroll is '$launchPref'"
    }
    $launchScroll = Wait-UxProbeState -Probe canvas-scroll -Until { param($s) $s.present -and $s.vscroll }
    $launchCs = $null
    try { $launchCs = $launchScroll | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $launchCs -or -not $launchCs.vscroll) {
        Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        throw "precondition: $fixture must open in the strip (the default), but the canvas has no scroll bar: $launchScroll"
    }
    Write-Host "[OK] $fixture opened in the strip (the default layout)"
    Stop-LitePDF -Process $proc -Step (Split-Path -Leaf $fixture)
    Start-Sleep -Milliseconds 300
}

$epubFixture = Join-Path $repoRoot "tests/fixtures/sample.epub"
if (Test-Path $epubFixture) {
    Start-LitePDFSmokeLaunch -exe $exe -fixture $epubFixture
} else {
    Write-Host "[SKIP] sample.epub not found at $epubFixture"
}

$cbzFixture = Join-Path $repoRoot "tests/fixtures/sample.cbz"
if (Test-Path $cbzFixture) {
    Start-LitePDFSmokeLaunch -exe $exe -fixture $cbzFixture
} else {
    Write-Host "[SKIP] sample.cbz not found at $cbzFixture"
}

# Encrypted PDF: cannot drive the modal headlessly. Just verify the
# process is alive 1 s post-launch — a crashed-on-encrypted regression
# would exit early. The modal is dismissed by Stop-LitePDF below.
$encryptedFixture = Join-Path $repoRoot "tests/fixtures/encrypted.pdf"
if (Test-Path $encryptedFixture) {
    Write-Host "----"
    Write-Host "Launching encrypted PDF (modal expected): $exe $encryptedFixture"
    $procEnc = Start-Process -FilePath $exe -ArgumentList @($encryptedFixture) -PassThru -NoNewWindow
    $null = $procEnc.Handle
    Start-Sleep -Seconds 1
    $procEnc.Refresh()
    if ($procEnc.HasExited) {
        throw "encrypted.pdf launch crashed (exit code $($procEnc.ExitCode))"
    }
    Write-Host "[OK] encrypted.pdf process alive after 1 s (modal blocking on user input)"
    Stop-LitePDF -Process $procEnc -Step "encrypted.pdf"
    Start-Sleep -Milliseconds 300
} else {
    Write-Host "[SKIP] encrypted.pdf not found at $encryptedFixture"
}

# Rows 29-38: full screen (#54, spec 5.3).
# One launch, two tabs: bookmarks.pdf (the only fixture with /Outlines) and a copy of
# it, since single-instance forwarding dedups by path and the same path twice is one
# tab. Every row starts windowed at the baseline B (read in row 29) and ends there:
# it enters and leaves full screen itself (IDM_VIEW_FULL_SCREEN, 40069), and each exit
# waits for the caption, the menu and the window rect saved at that row's entry, so a
# broken exit fails the row that exited. Rows 29 and 30 are one unit. Real input only
# in row 29 (F11), with the command as its [SKIP] fallback; every other step posts a
# command (memory rule 5), and every oracle waits. Rect comparisons are in screen
# coordinates (window, monitor, canvas, a probe's rect); only window-state's normal
# and session.json are work-area coordinates.
$fsDir = Join-Path $env:TEMP ("litepdf-smoke-54-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $fsDir | Out-Null   # Copy-Item does not create the parent
$procFs = $null
try {
    $fsCopy = Join-Path $fsDir "bookmarks-copy.pdf"
    Copy-Item -LiteralPath $bookmarksFixture -Destination $fsCopy
    $fsSession = Join-Path $env:LOCALAPPDATA 'LitePDF\session.json'

    function Test-FsRect {
        param($A, $Z)
        return ($null -ne $A -and $null -ne $Z -and $A.l -eq $Z.l -and $A.t -eq $Z.t -and
                $A.r -eq $Z.r -and $A.b -eq $Z.b)
    }
    function Format-FsRect {
        param($R)
        return "$($R.l),$($R.t),$($R.r),$($R.b)"
    }
    # Waits until window-state satisfies $Until (every one starts with $s.present) and
    # returns the parsed reading; throws "${What}: <last reading>" otherwise. A process
    # that exits ends the wait at once with its own message.
    function Wait-WindowState {
        param([scriptblock]$Until, [string]$What)
        if ($procFs.HasExited) { throw "${What}: litepdf.exe exited (exit code $($procFs.ExitCode))" }
        # A distinct name: the guard runs inside Wait-UxProbeState, whose own $Until
        # would shadow this one.
        $fsInnerUntil = $Until
        $raw = Wait-UxProbeState -Probe window-state -Until {
            param($s)
            if ($procFs.HasExited) { return $true }
            return (& $fsInnerUntil $s)
        }
        if ($procFs.HasExited) { throw "${What}: litepdf.exe exited (exit code $($procFs.ExitCode)); last window-state: $raw" }
        $parsed = $null
        try { $parsed = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
        if ($null -eq $parsed) { throw "${What}: window-state probe failed: $raw" }
        if (-not (& $Until $parsed)) { throw "${What}: $raw" }
        return $parsed
    }
    # Full screen: no caption, no menu, window == monitor, tab strip and status bar
    # hidden; plus $Also when given.
    function Wait-FullScreenEntered {
        param([string]$What, [scriptblock]$Also = $null)
        $fsEnterAlso = $Also
        return Wait-WindowState -What "$What, expected full screen (no caption, no menu, window == monitor, tab strip and status bar hidden)" -Until {
            param($s)
            $s.present -and -not $s.has_caption -and -not $s.has_menu -and
                (Test-FsRect $s.window $s.monitor) -and -not $s.tab_strip_visible -and
                -not $s.status_bar_visible -and ($null -eq $fsEnterAlso -or (& $fsEnterAlso $s))
        }
    }
    # Windowed again at $Window (the rect saved at this row's entry), with the status bar
    # and the tab strip as given; plus $Also when given.
    function Wait-FullScreenLeft {
        param($Window, [string]$What, [bool]$StatusBar = $true, [bool]$TabStrip = $true,
              [scriptblock]$Also = $null)
        $fsLeftWindow = $Window
        $fsLeftBar = $StatusBar
        $fsLeftStrip = $TabStrip
        $fsLeftAlso = $Also
        return Wait-WindowState -What "$What, expected windowed (caption, menu, window $(Format-FsRect $Window), status bar $StatusBar, tab strip $TabStrip)" -Until {
            param($s)
            $s.present -and $s.has_caption -and $s.has_menu -and
                (Test-FsRect $s.window $fsLeftWindow) -and
                ($s.status_bar_visible -eq $fsLeftBar) -and ($s.tab_strip_visible -eq $fsLeftStrip) -and
                ($null -eq $fsLeftAlso -or (& $fsLeftAlso $s))
        }
    }
    # Waits for tab-enum's count (and active index, unless -2); throws "${What}: ...".
    function Wait-FsTabs {
        param([int]$Count, [int]$Active = -2, [string]$What)
        $fsTabCount = $Count
        $fsTabActive = $Active
        $raw = Wait-UxProbeState -Probe tab-enum -Until {
            param($s)
            $s.count -eq $fsTabCount -and ($fsTabActive -eq -2 -or $s.active -eq $fsTabActive)
        }
        if ($procFs.HasExited) { throw "${What}: litepdf.exe exited (exit code $($procFs.ExitCode))" }
        $t = $null
        try { $t = $raw | ConvertFrom-Json -ErrorAction Stop } catch { }
        if ($null -eq $t -or $t.count -ne $Count -or ($Active -ne -2 -and $t.active -ne $Active)) {
            throw "${What}: expected $Count tab(s), active index $Active (-2: any): $raw"
        }
    }
    # session.json's window block (work-area coordinates), or $null when unreadable.
    function Read-FsSessionWindow {
        try {
            return ((Get-Content -LiteralPath $fsSession -Raw -ErrorAction Stop) | ConvertFrom-Json -ErrorAction Stop).window
        } catch { return $null }
    }
    # session.json's last write time in ticks, 0 when absent.
    function Get-FsSessionStamp {
        try { return (Get-Item -LiteralPath $fsSession -ErrorAction Stop).LastWriteTimeUtc.Ticks } catch { return 0 }
    }
    # True when a session window block holds the normal rect $N and show = 1.
    function Test-FsSessionNormal {
        param($W, $N)
        return ($null -ne $W -and $W.x -eq $N.l -and $W.y -eq $N.t -and
                $W.w -eq ($N.r - $N.l) -and $W.h -eq ($N.b - $N.t) -and $W.show -eq 1)
    }
    # MulDiv(a, dpi, 96) for positive values (round half up, as MulDiv does).
    function Get-FsPx {
        param([int]$Dip, [int]$Dpi)
        return [int][Math]::Floor(($Dip * $Dpi + 48) / 96)
    }

    $procFs = Start-StripLaunch -Fixture $bookmarksFixture -Step "full screen"
    Send-ForwardedFile -Path $fsCopy
    Wait-FsTabs -Count 2 -What "full screen setup: bookmarks.pdf and its copy"

    # Row 29: F11 enters full screen. Real input proves the accelerator; send-chord
    # exits 2 when litepdf is not in front, and the row then enters by command, so row 30
    # still starts in full screen (a skipped binding row is not a pass, spec 5.6).
    $fsPre = Wait-WindowState -What "row 29 precondition: two tabs, windowed, normal, status bar and tab strip shown" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.has_menu -and $s.show -eq 1 -and
            $s.status_bar_visible -and $s.tab_strip_visible
    }
    # Shrink, never grow: CI starts the window at 1024x768 on a screen about that size,
    # and SetWindowPos caps a framed window at the max track size (screen + frame), so
    # a +40/+30 grow lands short there. An in-process & call binds a negative first
    # argument as a number (row 12's resize -100 0); only powershell -File misreads it.
    & $uxProbe resize -40 -30 | Out-Null
    $fsBase = Wait-WindowState -What "row 29: resize -40 -30 (the baseline B)" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.show -eq 1 -and
            ($s.window.r - $s.window.l) -eq ($fsPre.window.r - $fsPre.window.l - 40) -and
            ($s.window.b - $s.window.t) -eq ($fsPre.window.b - $fsPre.window.t - 30)
    }
    # Let the resize's debounced session save (1.5 s) land, so the next save row 30 sees
    # is one made in full screen.
    Start-Sleep -Milliseconds 2000
    $fsStamp = Get-FsSessionStamp
    $global:LASTEXITCODE = 0
    $chordOut = & $uxProbe send-chord 0x7A 2>&1 | Out-String   # VK_F11
    $chordExit = $global:LASTEXITCODE
    $fsHow = "F11"
    if ($chordExit -eq 2) {
        Write-Host "[SKIP] full screen row 29: litepdf is not the foreground window; F11 not tested, entering by command"
        & $uxProbe send-cmd 40069 | Out-Null   # IDM_VIEW_FULL_SCREEN
        $fsHow = "IDM_VIEW_FULL_SCREEN"
    } elseif ($chordExit -ne 0) {
        throw "row 29: send-chord F11 failed (exit $chordExit): $chordOut"
    }
    $null = Wait-FullScreenEntered -What "row 29: after $fsHow" -Also {
        param($s)
        Test-FsRect $s.canvas $s.window
    }
    Write-Host "[OK] full screen row 29: $fsHow leaves the caption and the menu, window == monitor, canvas == window, no tab strip, no status bar (B: window $(Format-FsRect $fsBase.window), normal $(Format-FsRect $fsBase.normal))"

    # Row 30: a session save in full screen records the pre-full-screen placement (D3),
    # not the monitor rect. Wait for a save made after the entry (the entry's WM_SIZE arms
    # the 1.5 s debounce), then read it; then exit.
    $fsDeadline = (Get-Date).AddSeconds(5)
    while ((Get-Date) -lt $fsDeadline -and (Get-FsSessionStamp) -eq $fsStamp) { Start-Sleep -Milliseconds 100 }
    if ((Get-FsSessionStamp) -eq $fsStamp) { throw "row 30: no session save within 5 s of entering full screen ($fsSession)" }
    Start-Sleep -Milliseconds 200   # the file is replaced by a rename; let it settle
    $fsSw = Read-FsSessionWindow
    if (-not (Test-FsSessionNormal $fsSw $fsBase.normal)) {
        throw "row 30: session.json saved in full screen holds window $($fsSw | ConvertTo-Json -Compress), expected B.normal $(Format-FsRect $fsBase.normal) as x/y/w/h and show 1"
    }
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenLeft -Window $fsBase.window -What "row 30: exit"
    Write-Host "[OK] full screen row 30: the full-screen save holds B.normal (x $($fsSw.x), y $($fsSw.y), $($fsSw.w) x $($fsSw.h), show 1); exit restores window $(Format-FsRect $fsBase.window), status bar and tab strip"

    # Row 31: ESC closes the find bar first, then leaves full screen (D8: the full-screen
    # branch is last in the IDM_FIND_CLOSE arm). Each ESC is real input (ESC reaches only
    # that arm through the accelerator); send-chord exit 2 prints [SKIP] and the row posts
    # IDM_FIND_CLOSE (40047) instead, so the state after the row is the same either way.
    $fsEscReal = $true
    function Send-FsEscape {
        param([string]$Step)
        $global:LASTEXITCODE = 0
        $out = & $uxProbe send-chord 0x1B 2>&1 | Out-String   # VK_ESCAPE
        $code = $global:LASTEXITCODE
        if ($code -eq 2) {
            Write-Host "[SKIP] full screen row 31: litepdf is not the foreground window; ESC not tested at $Step, sending IDM_FIND_CLOSE"
            $script:fsEscReal = $false
            & $uxProbe send-cmd 40047 | Out-Null   # IDM_FIND_CLOSE
        } elseif ($code -ne 0) {
            throw "row 31: send-chord ESC failed at $Step (exit $code): $out"
        }
    }
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenEntered -What "row 31: enter"
    & $uxProbe find-open | Out-Null
    $fsFb = $null
    $fsFbRaw = Wait-UxProbeState -Probe find-bar-state -Until { param($s) $s.present -and $s.visible }
    try { $fsFb = $fsFbRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    $fsWin = (Wait-WindowState -What "row 31: window-state with the find bar open" -Until { param($s) $s.present }).window
    if ($null -eq $fsFb -or -not $fsFb.present -or -not $fsFb.visible) {
        throw "row 31: the find bar is not visible after find-open in full screen: $fsFbRaw"
    }
    if ($fsFb.rect.left -lt $fsWin.l -or $fsFb.rect.top -lt $fsWin.t -or
        $fsFb.rect.right -gt $fsWin.r -or $fsFb.rect.bottom -gt $fsWin.b) {
        throw "row 31: the find bar rect $($fsFb.rect | ConvertTo-Json -Compress) is not inside the window $(Format-FsRect $fsWin) in full screen"
    }
    Send-FsEscape -Step "the first ESC"
    $fsFbRaw = Wait-UxProbeState -Probe find-bar-state -Until { param($s) -not $s.visible }
    try { $fsFb = $fsFbRaw | ConvertFrom-Json -ErrorAction Stop } catch { $fsFb = $null }
    if ($null -eq $fsFb -or $fsFb.visible) { throw "row 31: the first ESC did not close the find bar: $fsFbRaw" }
    $null = Wait-FullScreenEntered -What "row 31: after the first ESC, still full screen (the find bar took it)"
    Send-FsEscape -Step "the second ESC"
    $null = Wait-FullScreenLeft -Window $fsBase.window -What "row 31: after the second ESC" -Also {
        param($s)
        Test-FsRect $s.normal $fsBase.normal
    }
    $fsHow31 = "real ESC"
    if (-not $fsEscReal) { $fsHow31 = "IDM_FIND_CLOSE (ESC skipped)" }
    Write-Host "[OK] full screen row 31: $fsHow31 closes the find bar (rect inside the full-screen window) and stays full screen; the second leaves it, restoring B (window $(Format-FsRect $fsBase.window), normal $(Format-FsRect $fsBase.normal), status bar, tab strip)"

    # Row 35: Ctrl+G in full screen leaves full screen first (D6, H4), so the page box
    # is focused in a windowed window with the status bar shown. IDM_VIEW_GOTO_PAGE = 40065.
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenEntered -What "row 35: enter"
    & $uxProbe send-cmd 40065 | Out-Null
    $null = Wait-FullScreenLeft -Window $fsBase.window -What "row 35: after Ctrl+G's command"
    $fsPbRaw = Wait-UxProbeState -Probe page-box -Until { param($s) $s.present -and $s.focused }
    $fsPb = $null
    try { $fsPb = $fsPbRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $fsPb -or -not $fsPb.present -or -not $fsPb.focused) {
        throw "row 35: the page box is not focused after Ctrl+G's command in full screen: $fsPbRaw"
    }
    Write-Host "[OK] full screen row 35: Ctrl+G's command in full screen exits to windowed B (caption, menu, status bar shown) and focuses the page box"

    # Row 32: a maximized window is un-maximized on entry (D2) and maximized again on
    # exit. Control: the maximized window stops at the work area, so it differs from the
    # monitor; where the work area is the whole monitor the row cannot tell them apart.
    & $uxProbe maximize | Out-Null
    $fsMax = Wait-WindowState -What "row 32: maximize" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.show -eq 3
    }
    if (Test-FsRect $fsMax.window $fsMax.monitor) {
        Write-Host "[SKIP] full screen row 32: the maximized window equals the monitor (work area == monitor, e.g. an auto-hide taskbar)"
    } else {
        & $uxProbe send-cmd 40069 | Out-Null
        $null = Wait-FullScreenEntered -What "row 32: enter from maximized" -Also {
            param($s)
            $s.show -eq 1
        }
        & $uxProbe send-cmd 40069 | Out-Null
        $null = Wait-FullScreenLeft -Window $fsMax.window -What "row 32: exit to maximized" -Also {
            param($s)
            $s.show -eq 3
        }
        Write-Host "[OK] full screen row 32: entry from maximized shows 1 at the monitor; exit is maximized again at $(Format-FsRect $fsMax.window)"
    }
    $fsN = $fsBase.normal
    & $uxProbe place $fsN.l $fsN.t ($fsN.r - $fsN.l) ($fsN.b - $fsN.t) | Out-Null
    $null = Wait-WindowState -What "row 32: place B.normal" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.show -eq 1 -and
            (Test-FsRect $s.normal $fsBase.normal) -and (Test-FsRect $s.window $fsBase.window)
    }

    # Row 33: a status bar hidden before entry stays hidden after exit (D5). Row 30's exit
    # is the control: there it was on and came back.
    & $uxProbe send-cmd 40064 | Out-Null   # IDM_VIEW_STATUS_BAR
    $null = Wait-WindowState -What "row 33: Status Bar off, windowed" -Until {
        param($s)
        $s.present -and $s.has_caption -and -not $s.status_bar_visible
    }
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenEntered -What "row 33: enter with the status bar off"
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenLeft -Window $fsBase.window -StatusBar $false -What "row 33: exit with the status bar off before entry"
    & $uxProbe send-cmd 40064 | Out-Null
    $null = Wait-WindowState -What "row 33: Status Bar back on" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.status_bar_visible
    }
    Write-Host "[OK] full screen row 33: a status bar hidden before entry is still hidden after exit"

    # Row 34: the side panes are per tab and full screen leaves them alone (H2): the
    # outline on tab 1 (F5), the thumbnails on tab 2 (F4; the two are exclusive per tab).
    & $uxProbe send-cmd 40033 | Out-Null   # IDM_TAB_GOTO_1
    Wait-FsTabs -Count 2 -Active 0 -What "row 34: tab 1 active"
    & $uxProbe send-cmd 40013 | Out-Null   # IDM_VIEW_OUTLINE (F5)
    $null = Wait-WindowState -What "row 34: F5 on tab 1" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.outline_visible -and -not $s.thumbs_visible
    }
    & $uxProbe send-cmd 40031 | Out-Null   # IDM_TAB_NEXT (Ctrl+Tab)
    Wait-FsTabs -Count 2 -Active 1 -What "row 34: tab 2 active"
    $null = Wait-WindowState -What "row 34: tab 2 before F4 shows no pane" -Until {
        param($s)
        $s.present -and $s.has_caption -and -not $s.outline_visible -and -not $s.thumbs_visible
    }
    & $uxProbe send-cmd 40060 | Out-Null   # IDM_VIEW_THUMBS (F4)
    $null = Wait-WindowState -What "row 34: F4 on tab 2" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.thumbs_visible -and -not $s.outline_visible
    }
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenEntered -What "row 34: enter on tab 2" -Also {
        param($s)
        $s.thumbs_visible -and -not $s.outline_visible
    }
    & $uxProbe send-cmd 40031 | Out-Null
    Wait-FsTabs -Count 2 -Active 0 -What "row 34: Ctrl+Tab in full screen to tab 1"
    $null = Wait-FullScreenEntered -What "row 34: tab 1 in full screen" -Also {
        param($s)
        $s.outline_visible -and -not $s.thumbs_visible
    }
    & $uxProbe send-cmd 40031 | Out-Null
    Wait-FsTabs -Count 2 -Active 1 -What "row 34: Ctrl+Tab in full screen to tab 2"
    $null = Wait-FullScreenEntered -What "row 34: tab 2 in full screen" -Also {
        param($s)
        $s.thumbs_visible -and -not $s.outline_visible
    }
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenLeft -Window $fsBase.window -What "row 34: exit on tab 2" -Also {
        param($s)
        $s.thumbs_visible -and -not $s.outline_visible
    }
    # Entry with the outline already showing: the entries above start on tab 2, where
    # a hide of the shared outline at entry is undone by the next tab switch.
    & $uxProbe send-cmd 40031 | Out-Null
    Wait-FsTabs -Count 2 -Active 0 -What "row 34: Ctrl+Tab to tab 1, windowed"
    $null = Wait-WindowState -What "row 34: tab 1 windowed shows its outline" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.outline_visible -and -not $s.thumbs_visible
    }
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenEntered -What "row 34: enter on tab 1 keeps its outline" -Also {
        param($s)
        $s.outline_visible -and -not $s.thumbs_visible
    }
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenLeft -Window $fsBase.window -What "row 34: exit on tab 1 keeps its outline" -Also {
        param($s)
        $s.outline_visible -and -not $s.thumbs_visible
    }
    & $uxProbe send-cmd 40031 | Out-Null
    Wait-FsTabs -Count 2 -Active 1 -What "row 34: Ctrl+Tab back to tab 2"
    $null = Wait-WindowState -What "row 34: tab 2 windowed shows its thumbnails" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.thumbs_visible -and -not $s.outline_visible
    }
    Write-Host "[OK] full screen row 34: each tab keeps its own pane through full screen (tab 1 outline, tab 2 thumbnails), no tab strip in full screen, strip back after"

    # Row 34 tail (Review Focus 1-2): a file forwarded from a second instance opens as a
    # tab and stays in full screen with no strip (D11); closing every tab leaves a blank
    # full-screen window; the exit restores B. Then the two bookmark tabs are reopened for
    # the rows after it.
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenEntered -What "row 34 tail: enter"
    Send-ForwardedFile -Path $fixture
    Wait-FsTabs -Count 3 -What "row 34 tail: simple.pdf forwarded in full screen"
    $null = Wait-FullScreenEntered -What "row 34 tail: after the forwarded open"
    foreach ($fsLeftTabs in @(2, 1, 0)) {
        & $uxProbe send-cmd 40030 | Out-Null   # IDM_TAB_CLOSE (Ctrl+W)
        Wait-FsTabs -Count $fsLeftTabs -What "row 34 tail: Ctrl+W in full screen"
    }
    $null = Wait-FullScreenEntered -What "row 34 tail: every tab closed"
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenLeft -Window $fsBase.window -TabStrip $false -What "row 34 tail: exit with no tab"
    Write-Host "[OK] full screen row 34 tail: a forwarded file opens in full screen (3 tabs, no strip); closing every tab stays in full screen; exit restores B"
    Send-ForwardedFile -Path $bookmarksFixture
    Wait-FsTabs -Count 1 -What "row 34 tail: bookmarks.pdf reopened"
    Send-ForwardedFile -Path $fsCopy
    Wait-FsTabs -Count 2 -What "row 34 tail: the copy reopened"

    # Row 36: dragged to the top in full screen, the results panel stops 100 DIP of canvas
    # plus the splitter below the client top, which is the window top here; its bottom is
    # the client bottom. One tab strip lower means clamp_results_panel_height still
    # subtracts the hidden strip (D4).
    & $uxProbe send-cmd 40069 | Out-Null
    $fsEntered = Wait-FullScreenEntered -What "row 36: enter"
    & $uxProbe send-cmd 40046 | Out-Null   # IDM_TOGGLE_RESULTS (F6)
    $rpRaw = Wait-UxProbeState -Probe results-panel-state -Until { param($s) $s.present -and $s.visible }
    $rp = $null
    try { $rp = $rpRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $rp -or -not $rp.visible) { throw "row 36: the results panel is not shown after F6 in full screen: $rpRaw" }
    $fsCs = Read-UxProbeJson -Probe canvas-scroll
    if ($null -eq $fsCs -or $fsCs.dpi -le 0) { throw "row 36: canvas-scroll reported no dpi: $($fsCs | ConvertTo-Json -Compress)" }
    $fsWantTop = $fsEntered.window.t + (Get-FsPx -Dip 100 -Dpi $fsCs.dpi) + (Get-FsPx -Dip 4 -Dpi $fsCs.dpi)
    $fsWantBottom = $fsEntered.window.b
    & $uxProbe splitter-drag 0 | Out-Null
    $rpRaw = Wait-UxProbeState -Probe results-panel-state -Until {
        param($s)
        $s.present -and $s.visible -and $s.rect.top -eq $fsWantTop -and $s.rect.bottom -eq $fsWantBottom
    }
    $rp = $null
    try { $rp = $rpRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $rp -or -not $rp.visible -or $rp.rect.top -ne $fsWantTop -or $rp.rect.bottom -ne $fsWantBottom) {
        throw "row 36: after splitter-drag 0 in full screen the results panel should span top $fsWantTop (window top $($fsEntered.window.t) + 100 DIP + splitter at dpi $($fsCs.dpi)) to bottom $fsWantBottom (screen): $rpRaw"
    }
    $null = Wait-FullScreenEntered -What "row 36: after the drag"
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenLeft -Window $fsBase.window -What "row 36: exit with the results panel shown"
    & $uxProbe send-cmd 40046 | Out-Null
    $rpRaw = Wait-UxProbeState -Probe results-panel-state -Until { param($s) $s.present -and -not $s.visible }
    $rp = $null
    try { $rp = $rpRaw | ConvertFrom-Json -ErrorAction Stop } catch { }
    if ($null -eq $rp -or $rp.visible) { throw "row 36: F6 did not hide the results panel after the exit: $rpRaw" }
    Write-Host "[OK] full screen row 36: the results panel dragged to the top stops at $fsWantTop (window top + 100 DIP + splitter), bottom $fsWantBottom; exit restores B"

    # Row 37: a pure move in full screen is re-fitted to the monitor (D10 on WM_MOVE: a
    # move sends no WM_SIZE and no WM_DPICHANGED). Control first, windowed: the same move
    # shifts the window by 100, so the probe's move does take effect. The exit returns to
    # P, the placement saved at this entry, not B.
    & $uxProbe move 100 0 | Out-Null   # positive deltas only (memory rule 19)
    $fsP = Wait-WindowState -What "row 37 control: move 100 0, windowed" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.show -eq 1 -and
            $s.window.l -eq ($fsBase.window.l + 100) -and $s.window.t -eq $fsBase.window.t -and
            $s.window.r -eq ($fsBase.window.r + 100) -and $s.window.b -eq $fsBase.window.b
    }
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenEntered -What "row 37: enter at P"
    & $uxProbe move 100 0 | Out-Null
    $null = Wait-FullScreenEntered -What "row 37: move 100 0 in full screen, expected re-fitted to the monitor (D10 WM_MOVE)"
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenLeft -Window $fsP.window -What "row 37: exit to P"
    & $uxProbe place $fsN.l $fsN.t ($fsN.r - $fsN.l) ($fsN.b - $fsN.t) | Out-Null
    $null = Wait-WindowState -What "row 37: place B.normal" -Until {
        param($s)
        $s.present -and $s.has_caption -and $s.show -eq 1 -and
            (Test-FsRect $s.normal $fsBase.normal) -and (Test-FsRect $s.window $fsBase.window)
    }
    Write-Host "[OK] full screen row 37: a windowed move 100 0 shifts the window to $(Format-FsRect $fsP.window); in full screen the same move is re-fitted to the monitor; exit returns to P; place restores B"

    # Row 38: the full-screen command is ignored while minimized (spec 3.3 step 1). The
    # posts run in order, so 40069 is handled while the window is still iconic and the
    # restore comes after it. Entering there would leave a borderless window without a
    # menu after the restore.
    & $uxProbe sys-command F020 | Out-Null   # SC_MINIMIZE
    $null = Wait-WindowState -What "row 38: minimized" -Until {
        param($s)
        $s.present -and $s.show -eq 2
    }
    & $uxProbe send-cmd 40069 | Out-Null
    & $uxProbe sys-command F120 | Out-Null   # SC_RESTORE
    $null = Wait-FullScreenLeft -Window $fsBase.window -What "row 38: restored after the full-screen command while minimized" -Also {
        param($s)
        $s.show -eq 1
    }
    Write-Host "[OK] full screen row 38: the full-screen command while minimized is ignored; the restore shows the caption and the menu at B"

    # Row 30b (last: it closes the app). WM_CLOSE in full screen: on_clean_exit's save
    # still sees full screen and writes the pre-full-screen placement (D3, D12).
    & $uxProbe send-cmd 40069 | Out-Null
    $null = Wait-FullScreenEntered -What "row 30b: enter"
    $fsStamp = Get-FsSessionStamp
    & $uxProbe close | Out-Null
    if (-not $procFs.WaitForExit(5000)) { throw "row 30b: litepdf.exe did not exit within 5 s of WM_CLOSE in full screen" }
    if ($procFs.ExitCode -ne 0) { throw "row 30b: litepdf.exe exited with code $($procFs.ExitCode) after WM_CLOSE in full screen, expected 0" }
    if ((Get-FsSessionStamp) -eq $fsStamp) { throw "row 30b: session.json was not saved after entering full screen ($fsSession)" }
    $fsSw = Read-FsSessionWindow
    if (-not (Test-FsSessionNormal $fsSw $fsBase.normal)) {
        throw "row 30b: session.json saved on WM_CLOSE in full screen holds window $($fsSw | ConvertTo-Json -Compress), expected B.normal $(Format-FsRect $fsBase.normal) as x/y/w/h and show 1"
    }
    Write-Host "[OK] full screen row 30b: WM_CLOSE in full screen exits 0 and saves B.normal (x $($fsSw.x), y $($fsSw.y), $($fsSw.w) x $($fsSw.h), show 1)"
} finally {
    # The process first: it holds the copy open. Nothing here may throw over a
    # failing row's message.
    if ($null -ne $procFs -and -not $procFs.HasExited) {
        Stop-Process -Id $procFs.Id -Force -ErrorAction SilentlyContinue
        [void]$procFs.WaitForExit(5000)
    }
    Remove-Item -Recurse -Force $fsDir -ErrorAction SilentlyContinue
}

# #156: fail if any litepdf instance crashed during the run, including one that
# crashed after its step's checks had passed.
$crashDumpsChecked = $true
$newDumps = @(Get-NewCrashDumps)
if ($newDumps.Count -gt 0) {
    Write-NewCrashDumps -Names $newDumps
    throw "litepdf crashed during the smoke run: $($newDumps.Count) new crash dump(s), listed above"
}
Write-Host "[OK] no new crash dumps in $crashDir"

Write-Host "[OK] smoke test passed."

} finally {
    Restore-ContinuousPref
    if ($null -ne $origExtractDelay) { $env:LITEPDF_EXTRACT_DELAY_MS = $origExtractDelay }
}
