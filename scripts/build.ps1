param(
    [switch]$SkipTests
)

# Incremental build for LightExplorer (invoked by scripts\build.bat).
# Compiles each TU once into build\obj\ (.d dependency files from -MMD) and
# relinks only when an object, resource or library input is newer than its exe.
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root
$Build = Join-Path $Root 'build'
New-Item -ItemType Directory -Force -Path $Build | Out-Null
$objDir = Join-Path $Build 'obj'
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

$cxxflags = @('-std=c++17','-O2','-Wall','-Wextra','-DUNICODE','-D_UNICODE',
    '-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00','-Isrc')
$libs = @('-lgdi32','-lgdiplus','-luser32','-lshell32','-lshlwapi','-lole32','-loleaut32','-luuid',
    '-ladvapi32','-ldwmapi','-lcomctl32','-lwindowscodecs','-ldwrite','-lversion','-lwinhttp','-lbcrypt',
    '-loleacc','-lruntimeobject','-lpsapi','-lpropsys')
$linkCommon = @('-std=c++17','-O2','-municode','-mwindows',
    '-specs=scripts\no-default-manifest.specs','-static')
$specs = 'scripts\no-default-manifest.specs'

function Assert-StaticRuntime([string]$exe) {
    $imports = & objdump -p $exe | Select-String -Pattern 'DLL Name:'
    if ($LASTEXITCODE -ne 0) { throw "objdump failed for $exe" }
    $bad = @($imports | Where-Object { $_.Line -match '(libwinpthread|libgcc|libstdc\+\+)' })
    if ($bad.Count -gt 0) { throw "non-static runtime import in $exe`: $($bad[0].Line.Trim())" }
}

function Assert-ManifestVersion([string]$root) {
    $header = Get-Content (Join-Path $root 'src\app_version.h') -Raw
    if ($header -notmatch 'LIGHTEXPLORER_VERSION_MAJOR\s+(\d+)\s+#define\s+LIGHTEXPLORER_VERSION_MINOR\s+(\d+)\s+#define\s+LIGHTEXPLORER_VERSION_PATCH\s+(\d+)') {
        throw 'Could not parse version macros from src\app_version.h'
    }
    $want = "$($Matches[1]).$($Matches[2]).$($Matches[3]).0"
    foreach ($manifest in @('resources\app.manifest', 'src\setup\setup.manifest')) {
        $text = Get-Content (Join-Path $root $manifest) -Raw
        if ($text -notmatch 'assemblyIdentity[^>]*\bversion="([^"]+)"' -or $Matches[1] -ne $want) {
            throw "$manifest version does not match app_version.h ($want)"
        }
    }
}

Assert-ManifestVersion $Root

function Get-ObjPath([string]$src) {
    $rel = $src.Replace($Root + '\', '')
    $name = ($rel -replace '[\\/:\.]', '_')
    return Join-Path $objDir ($name + '.o')
}

function Test-NeedsRebuild([string]$src, [string]$obj) {
    if (-not (Test-Path $obj)) { return $true }
    $objTime = (Get-Item $obj).LastWriteTime
    if ((Get-Item $src).LastWriteTime -gt $objTime) { return $true }
    $dep = $obj -replace '\.o$', '.d'
    if (-not (Test-Path $dep)) { return $true }
    $text = (Get-Content $dep -Raw) -replace '\\\r?\n', ' '
    $colon = $text.IndexOf(':')
    if ($colon -lt 0) { return $true }
    foreach ($token in ($text.Substring($colon + 1) -split '\s+' | Where-Object { $_ })) {
        $depPath = $token.Trim('"')
        if ((Test-Path $depPath) -and ((Get-Item $depPath).LastWriteTime -gt $objTime)) { return $true }
    }
    return $false
}

function Build-Objects([string[]]$sources, [string]$label, [string[]]$extraFlags = @()) {
    $objects = @()
    $cores = [Environment]::ProcessorCount
    $jobCount = [Math]::Min(8, [Math]::Max(1, $cores))
    $running = @()
    $failed = $null
    $rebuilt = 0
    foreach ($src in $sources) {
        $full = Join-Path $Root $src
        $obj = Get-ObjPath $full
        $objects += $obj
        if (-not (Test-NeedsRebuild $full $obj)) { continue }
        while ($running.Count -ge $jobCount) {
            $running = @($running | Where-Object { -not $_.Process.HasExited })
            if ($running.Count -ge $jobCount) { Start-Sleep -Milliseconds 20 }
        }
        Write-Host "  CXX $src"
        $dep = $obj -replace '\.o$', '.d'
        $argsList = @($cxxflags) + $extraFlags + @('-MMD','-MP','-MF',$dep,'-c',$full,'-o',$obj)
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = 'g++'
        $psi.Arguments = (($argsList | ForEach-Object { if ($_ -match '[\s"]') { '"' + ($_ -replace '"','\"') + '"' } else { $_ } }) -join ' ')
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $false
        $proc = [System.Diagnostics.Process]::Start($psi)
        $running += [PSCustomObject]@{ Process = $proc; Source = $src }
        $rebuilt++
    }
    foreach ($job in $running) {
        $job.Process.WaitForExit()
        if ($job.Process.ExitCode -ne 0 -and -not $failed) { $failed = $job.Source }
    }
    if ($failed) { throw "compile failed: $failed" }
    Write-Host "$label`: $rebuilt recompiled, $($sources.Count) total"
    return ,$objects
}

function Test-NeedsLink([string]$exe, [string[]]$inputs) {
    if (-not (Test-Path $exe)) { return $true }
    $exeTime = (Get-Item $exe).LastWriteTime
    foreach ($i in $inputs) {
        if ((Test-Path $i) -and ((Get-Item $i).LastWriteTime -gt $exeTime)) { return $true }
    }
    return $false
}

function Needs-Resource([string]$out, [string[]]$inputs) {
    if (-not (Test-Path $out)) { return $true }
    $t = (Get-Item $out).LastWriteTime
    foreach ($i in $inputs) {
        if ((Test-Path $i) -and ((Get-Item $i).LastWriteTime -ge $t)) { return $true }
    }
    return $false
}

# ---- 1. Resources ----
$res = Join-Path $Build 'lightexplorer.res'
if (Needs-Resource $res @('resources\LightExplorer.rc', 'resources\LightExplorer.ico', 'src\app_version.h', 'resources\app.manifest')) {
    Write-Host '  RC resources\LightExplorer.rc'
    & windres -I src -I resources resources\LightExplorer.rc -O coff -o $res
    if ($LASTEXITCODE -ne 0) { throw 'resource compile failed' }
}

# ---- 2. Sources ----
$coreSources = @(Get-ChildItem 'src\core' -Filter '*.cpp' | Sort-Object Name | ForEach-Object { 'src\core\' + $_.Name })
$platformSources = @(Get-ChildItem 'src\platform' -Filter '*.cpp' | Sort-Object Name | ForEach-Object { 'src\platform\' + $_.Name })
$uiSources = @(Get-ChildItem 'src\ui' -Filter '*.cpp' | Sort-Object Name | ForEach-Object { 'src\ui\' + $_.Name })
$coreObjs = Build-Objects $coreSources 'core'
$platformObjs = Build-Objects $platformSources 'platform'
$uiObjs = Build-Objects $uiSources 'ui'
$mainObjs = Build-Objects @('src\main.cpp') 'main'

# ---- 3. Pure core tests (also links the fake platform seam) ----
if (-not $SkipTests) {
    $fakeObjs = Build-Objects @('src\tests\fake_platform.cpp') 'fake_platform'
    $testObjs = Build-Objects @('src\tests\test_main.cpp') 'test_main'
    $testExe = Join-Path $Build 'LightExplorer-tests.exe'
    $testInputs = @($coreObjs) + @($fakeObjs) + @($testObjs)
    if (Test-NeedsLink $testExe $testInputs) {
        Write-Host '  LINK build\LightExplorer-tests.exe'
        & g++ -std=c++17 -O2 -municode -static "-specs=$specs" @testInputs -o $testExe
        if ($LASTEXITCODE -ne 0) { throw 'tests link failed' }
        Assert-StaticRuntime $testExe
    }
    & $testExe
    if ($LASTEXITCODE -ne 0) { throw 'tests failed' }
}

# ---- 4. Application + DEV copy ----
$appExe = Join-Path $Build 'LightExplorer.exe'
$appInputs = @($mainObjs) + @($coreObjs) + @($platformObjs) + @($uiObjs) + @($res)
if (Test-NeedsLink $appExe $appInputs) {
    Write-Host '  LINK build\LightExplorer.exe'
    & g++ @linkCommon @appInputs -o $appExe @libs
    if ($LASTEXITCODE -ne 0) { throw 'app link failed' }
    Assert-StaticRuntime $appExe
} else {
    Write-Host 'app up to date'
}

# ---- 4b. IFileDialog COM hook DLL ----
$fdlgSrc    = 'src\shell_hook\file_dialog_hook.cpp'
$fdlgDll    = Join-Path $Build 'LightExplorerFileHook.dll'
$dllFlags   = @('-std=c++17','-O2','-shared','-municode','-static',"-specs=$specs",'-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00')
$dllLibs    = @('-lshell32','-lshlwapi','-lole32','-loleaut32','-luuid','-lcomctl32')
if ((Test-Path $fdlgSrc) -and (!(Test-Path $fdlgDll) -or ((Get-Item $fdlgSrc).LastWriteTime -gt (Get-Item $fdlgDll).LastWriteTime))) {
    Write-Host '  LINK build\LightExplorerFileHook.dll'
    & g++ @dllFlags $fdlgSrc -o $fdlgDll @dllLibs
    if ($LASTEXITCODE -ne 0) { throw 'file dialog hook DLL link failed' }
} else { Write-Host 'LightExplorerFileHook.dll up to date' }

# ---- 4c. Global user hook DLL + hidden hook host (legacy comdlg32 + desktop menu) ----
$ghookSrc  = 'src\shell_hook\hook_dll.cpp'
$ghookDll  = Join-Path $Build 'LightExplorerHook.dll'
$ghookRes  = Join-Path $Build 'lightexplorer_hook.res'
$hostSrc   = 'src\hook_host\main.cpp'
$hostExe   = Join-Path $Build 'LightExplorerHookHost.exe'
$hostRes   = Join-Path $Build 'lightexplorer_hookhost.res'
$ghookFlags = @('-std=c++17','-O2','-shared','-municode','-static',"-specs=$specs",'-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00')
$ghookLibs  = @('-lshell32','-lshlwapi','-lole32','-loleaut32','-luuid','-lpsapi','-lcomctl32','-luser32','-lgdi32','-lgdiplus')
$ghookIconInputs = @(Get-ChildItem 'resources\hook_icons' -Recurse -File -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
if (Needs-Resource $ghookRes (@('resources\LightExplorerHook.rc') + $ghookIconInputs)) {
    Write-Host '  RC resources\LightExplorerHook.rc'
    & windres -I src -I resources resources\LightExplorerHook.rc -O coff -o $ghookRes
    if ($LASTEXITCODE -ne 0) { throw 'global hook resource compile failed' }
}
if ((Test-Path $ghookSrc) -and (Test-NeedsLink $ghookDll @($ghookSrc, $ghookRes))) {
    Write-Host '  LINK build\LightExplorerHook.dll'
    & g++ @ghookFlags $ghookSrc $ghookRes -o $ghookDll @ghookLibs
    if ($LASTEXITCODE -ne 0) { throw 'global hook DLL link failed' }
} else { Write-Host 'LightExplorerHook.dll up to date' }
if (Needs-Resource $hostRes @('resources\LightExplorerHookHost.rc', 'resources\LightExplorer.ico', 'src\app_version.h')) {
    Write-Host '  RC resources\LightExplorerHookHost.rc'
    & windres -I src -I resources resources\LightExplorerHookHost.rc -O coff -o $hostRes
    if ($LASTEXITCODE -ne 0) { throw 'hook host resource compile failed' }
}
if ((Test-Path $hostSrc) -and (Test-NeedsLink $hostExe @($hostSrc, $hostRes))) {
    Write-Host '  LINK build\LightExplorerHookHost.exe'
    & g++ -std=c++17 -O2 -municode -mwindows -static "-specs=$specs" $hostSrc $hostRes -o $hostExe -luser32 -lkernel32
    if ($LASTEXITCODE -ne 0) { throw 'hook host link failed' }
    Assert-StaticRuntime $hostExe
} else { Write-Host 'LightExplorerHookHost.exe up to date' }

# Publish content-hashed copies of hook binaries so setup updates never overwrite DLLs/EXEs
# still locked by running apps or explorer.exe.
function Publish-Versioned([string]$path) {
    if (-not (Test-Path $path)) { return }
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $bytes = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $path).Path)
        $hash = -join ($sha.ComputeHash($bytes) | ForEach-Object { $_.ToString('x2') })
        $hash = $hash.Substring(0, 8)
    } finally { $sha.Dispose() }
    $dir = Split-Path -Parent $path
    $base = [IO.Path]::GetFileNameWithoutExtension($path)
    $ext = [IO.Path]::GetExtension($path)
    $dst = Join-Path $dir "$base-$hash$ext"
    if (-not (Test-Path $dst)) { Copy-Item -LiteralPath $path -Destination $dst -Force }
}
Publish-Versioned $fdlgDll
Publish-Versioned $ghookDll
Publish-Versioned $hostExe

$devExe = Join-Path $Build 'LightExplorer-DEV.exe'
try {
    Copy-Item -LiteralPath $appExe -Destination $devExe -Force -ErrorAction Stop
} catch {
    Write-Warning "Could not update $devExe (locked by a running DEV instance?): $($_.Exception.Message)"
}

# ---- 5. Setup / uninstaller (embeds build\LightExplorer.exe as RCDATA 501) ----
$setupRes = Join-Path $Build 'lightexplorer_setup.res'
if (Needs-Resource $setupRes @('resources\LightExplorerSetup.rc', 'resources\LightExplorer.ico', 'src\setup\setup.manifest', 'src\app_version.h', $appExe, $fdlgDll, $ghookDll, $hostExe)) {
    Write-Host '  RC resources\LightExplorerSetup.rc'
    & windres -I src -I resources resources\LightExplorerSetup.rc -O coff -o $setupRes
    if ($LASTEXITCODE -ne 0) { throw 'setup resource compile failed' }
}
$setupObjs = Build-Objects @('src\setup\setup.cpp', 'src\platform\taskbar_pin.cpp', 'src\ui\gfx.cpp', 'src\ui\text.cpp', 'src\ui\theme.cpp') 'setup'
$setupExe = Join-Path $Build 'LightExplorerSetup.exe'
if (Test-NeedsLink $setupExe ($setupObjs + @($setupRes) + $coreObjs)) {
    Write-Host '  LINK build\LightExplorerSetup.exe'
    & g++ @linkCommon @setupObjs $setupRes @coreObjs -o $setupExe @libs
    if ($LASTEXITCODE -ne 0) { throw 'setup link failed' }
    Assert-StaticRuntime $setupExe
}

$uiWithoutHost = @()
for ($i = 0; $i -lt $uiSources.Count; $i++) {
    if ($uiSources[$i] -ne 'src\ui\main_window.cpp') { $uiWithoutHost += $uiObjs[$i] }
}

# ---- 6. Windowless render/flow harness (fake platform + real UI code) ----
if (-not $SkipTests) {
    $renderObjs = Build-Objects @('src\tests\render_main.cpp') 'render_main'
    $renderExe = Join-Path $Build 'LightExplorerRender.exe'
    $renderInputs = @($renderObjs) + @($fakeObjs) + @($coreObjs) + @($uiWithoutHost)
    if (Test-NeedsLink $renderExe $renderInputs) {
        Write-Host '  LINK build\LightExplorerRender.exe'
        & g++ -std=c++17 -O2 -municode -static "-specs=$specs" @renderInputs -o $renderExe @libs
        if ($LASTEXITCODE -ne 0) { throw 'render link failed' }
        Assert-StaticRuntime $renderExe
    }
}

# ---- 6b. Real-fixture preview harness (dev-only: actual decode pipeline + pane captures) ----
if (-not $SkipTests) {
    $previewPlatformObjs = Build-Objects @('src\platform\preview_decode.cpp', 'src\platform\shell_image.cpp') 'preview_platform'
    $previewObjs = Build-Objects @('src\tests\preview_main.cpp') 'preview_main'
    $previewExe = Join-Path $Build 'LightExplorerPreview.exe'
    $previewInputs = @($previewObjs) + @($fakeObjs) + @($coreObjs) + @($uiWithoutHost) + @($previewPlatformObjs)
    if (Test-NeedsLink $previewExe $previewInputs) {
        Write-Host '  LINK build\LightExplorerPreview.exe'
        & g++ -std=c++17 -O2 -municode -static "-specs=$specs" @previewInputs -o $previewExe @libs
        if ($LASTEXITCODE -ne 0) { throw 'preview harness link failed' }
        Assert-StaticRuntime $previewExe
    }
}

# ---- 7. Windowless micro benchmark harness (real platform + fixture tree; built in all modes) ----
$benchObjs = Build-Objects @('src\tests\bench_main.cpp') 'bench_main'
$benchExe = Join-Path $Build 'LightExplorerBench.exe'
$benchInputs = @($benchObjs) + @($coreObjs) + @($platformObjs) + @($uiWithoutHost)
if (Test-NeedsLink $benchExe ($benchInputs + @($res))) {
    Write-Host '  LINK build\LightExplorerBench.exe'
    & g++ -std=c++17 -O2 -municode -static "-specs=$specs" @benchInputs $res -o $benchExe @libs
    if ($LASTEXITCODE -ne 0) { throw 'bench link failed' }
    Assert-StaticRuntime $benchExe
}

Write-Host 'BUILD_OK'
