param(
    [int]$Runs = 3,
    [int]$ProcessRuns = 5,
    [switch]$NoProcess,
    [switch]$Rebuild,
    [switch]$Focus,
    [string]$FixturesDir = '',
    [string]$OutDir = 'build\qa\bench'
)

# DEV-only LightExplorer performance loop:
#  1) synthetic fixtures under build\qa\bench\fixtures or a safe custom root
#     (e.g. <HDD>:\LightExplorerBench\<tree> for HDD runs; never user folders/profile)
#  2) windowless real-platform micro benchmark (LightExplorerBench.exe)
#  3) optional process-level DEV app open/close/reopen timing (backs up/restores DEV settings;
#     skipped when another DEV window is already running; never touches installed app).
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root
$OutDir = Join-Path $Root $OutDir
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

function Ensure-Built {
    if ($Rebuild -or -not (Test-Path 'build\LightExplorerBench.exe') -or -not (Test-Path 'build\LightExplorer-DEV.exe')) {
        cmd /c scripts\build.bat skip-tests
        if ($LASTEXITCODE -ne 0) { throw 'build failed' }
    }
}

if ($FixturesDir) {
    $fixtures = [System.IO.Path]::GetFullPath($FixturesDir)
} else {
    $fixtures = Join-Path $Root 'build\qa\bench\fixtures'
}
$defaultFixtures = ([System.IO.Path]::GetFullPath((Join-Path $Root 'build\qa\bench\fixtures')))
$safeCustom = $fixtures -match '^[A-Za-z]:\\LightExplorerBench\\[^\\]+$'
if (-not (Test-Path (Join-Path $fixtures 'mixed')) -or -not (Test-Path (Join-Path $fixtures 'many-1500'))) {
    if ($fixtures -ne $defaultFixtures -and -not $safeCustom) {
        throw "refusing to generate fixtures outside build\qa\bench\fixtures or <drive>:\LightExplorerBench\<tree>: $fixtures"
    }
    & python (Join-Path $Root 'scripts\bench_fixtures.py') --out $fixtures
    if ($LASTEXITCODE -ne 0) { throw 'fixture generation failed' }
}
Ensure-Built

$benchOut = Join-Path $OutDir 'bench.txt'
$benchArgs = @($fixtures, '--runs', $Runs, '--out', $benchOut)
if ($Focus) { $benchArgs += '--focus' }
& (Join-Path $Root 'build\LightExplorerBench.exe') @benchArgs
if ($LASTEXITCODE -ne 0) { throw 'bench harness failed' }

if (-not $NoProcess) {
    if (-not ('LightExplorerBenchWin' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class LightExplorerBenchWin {
    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")]
    public static extern bool PostMessageW(IntPtr hwnd, uint msg, IntPtr w, IntPtr l);
}
'@
    }
    $devClass = 'LightExplorerDevWindow'
    $existingDev = @(Get-Process -Name 'LightExplorer-DEV' -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne [IntPtr]::Zero })
    if ($existingDev.Count -gt 0) {
        Write-Host 'PROCESS_SKIPPED reason=dev_window_running'
    } else {
        $devExe = Join-Path $Root 'build\LightExplorer-DEV.exe'
        $fixture = Join-Path $fixtures 'mixed'
        $dataDir = Join-Path $env:LOCALAPPDATA 'LightExplorer-DEV'
        $settings = Join-Path $dataDir 'settings.ini'
        $backup = Join-Path $OutDir 'settings.backup.ini'
        $hadSettings = Test-Path $settings
        if ($hadSettings) { Copy-Item -LiteralPath $settings -Destination $backup -Force }
        $results = @()
        try {
            for ($i = 1; $i -le $ProcessRuns; $i++) {
                $runningDev = @(Get-Process -Name 'LightExplorer-DEV' -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne [IntPtr]::Zero })
                if ($runningDev.Count -gt 0) {
                    Write-Host 'PROCESS_SKIPPED reason=dev_window_running'
                    break
                }
                $proc = Start-Process -FilePath $devExe -ArgumentList @('--dev', '--path', $fixture) -PassThru
                $sw = [System.Diagnostics.Stopwatch]::StartNew()
                $idle = $false
                try { $idle = $proc.WaitForInputIdle(15000) } catch { $idle = $false }
                $openMs = $sw.Elapsed.TotalMilliseconds
                $hwnd = [IntPtr]::Zero
                $visibleMs = -1.0
                while ($sw.Elapsed.TotalMilliseconds -lt 5000 -and -not $proc.HasExited) {
                    $proc.Refresh()
                    $hwnd = $proc.MainWindowHandle
                    if ($hwnd -ne [IntPtr]::Zero -and [LightExplorerBenchWin]::IsWindowVisible($hwnd)) {
                        $visibleMs = $sw.Elapsed.TotalMilliseconds
                        break
                    }
                    Start-Sleep -Milliseconds 2
                }
                if ($proc.HasExited) {
                    $results += [pscustomobject]@{ Run = $i; OpenMs = $openMs; VisibleMs = $visibleMs; CloseMs = 0.0; TotalMs = $openMs; Ok = $false }
                    continue
                }
                $swClose = [System.Diagnostics.Stopwatch]::StartNew()
                [void][LightExplorerBenchWin]::PostMessageW($hwnd, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero)
                $exited = $proc.WaitForExit(15000)
                $closeMs = $swClose.Elapsed.TotalMilliseconds
                if (-not $exited) {
                    try { $proc.Kill() } catch {}
                    $closeMs = -1.0
                }
                $results += [pscustomobject]@{
                    Run = $i; OpenMs = $openMs; VisibleMs = $visibleMs; CloseMs = $closeMs
                    TotalMs = $openMs + [Math]::Max(0.0, $closeMs); Ok = ($exited -and $visibleMs -gt 0)
                }
            }
        } finally {
            if ($hadSettings) {
                if (Test-Path $dataDir) { Copy-Item -LiteralPath $backup -Destination $settings -Force }
                Remove-Item -LiteralPath $backup -ErrorAction SilentlyContinue
            } else {
                if (Test-Path $settings) { Remove-Item -LiteralPath $settings -Force -ErrorAction SilentlyContinue }
            }
        }
        foreach ($r in $results) {
            Write-Host ("PROCESS scenario=app_open_mixed run={0} kind={1} ok={2} idle_ms={3:F2} visible_ms={4:F2} close_ms={5:F2} total_ms={6:F2}" -f `
                $r.Run, $(if ($r.Run -eq 1) { 'cold' } else { 'warm' }), $r.Ok, $r.OpenMs, $r.VisibleMs, $r.CloseMs, $r.TotalMs)
        }
        $warm = @($results | Where-Object { $_.Run -gt 1 -and $_.Ok })
        function Get-Percentile([double[]]$values, [double]$p) {
            if (-not $values -or $values.Count -eq 0) { return 0.0 }
            $sorted = $values | Sort-Object
            $idx = [Math]::Min($sorted.Count - 1, [Math]::Max(0, [int][Math]::Ceiling($p * $sorted.Count) - 1))
            return [double]$sorted[$idx]
        }
        if ($results.Count -gt 0 -and $results[0].Ok) {
            $cold = $results[0]
            Write-Host ("PROCESS_SUMMARY scenario=app_open_mixed cold_visible_ms={0:F2} cold_close_ms={1:F2} warm_visible_p50_ms={2:F2} warm_visible_p95_ms={3:F2} warm_idle_p50_ms={4:F2} warm_close_p50_ms={5:F2} warm_close_p95_ms={6:F2}" -f `
                $cold.VisibleMs, $cold.CloseMs, (Get-Percentile @($warm | ForEach-Object { $_.VisibleMs }) 0.50), (Get-Percentile @($warm | ForEach-Object { $_.VisibleMs }) 0.95), (Get-Percentile @($warm | ForEach-Object { $_.OpenMs }) 0.50), (Get-Percentile @($warm | ForEach-Object { $_.CloseMs }) 0.50), (Get-Percentile @($warm | ForEach-Object { $_.CloseMs }) 0.95))
        }
    }
}
Write-Host 'BENCH_OK'
