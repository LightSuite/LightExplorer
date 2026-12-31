param(
    [string]$OutDir = ""
)

# Local packaging for LightExplorer: full build + tests, portable zip, setup.exe, sha256.
# Installation/relaunch is reserved for the parent delivery flow.
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$VersionHeader = Get-Content (Join-Path $Root 'src\app_version.h') -Raw
if ($VersionHeader -notmatch 'LIGHTEXPLORER_VERSION_ANSI\s+"([^"]+)"') {
    throw 'Could not read LIGHTEXPLORER_VERSION_ANSI from src\app_version.h'
}
$Version = $Matches[1]
Write-Output "LightExplorer ${Version}: build + test + package"

function Log-Step([string]$Message) {
    Write-Host "[release $(Get-Date -Format HH:mm:ss)] $Message"
}

$BuildLog = Join-Path $env:TEMP "LightExplorer-release-$Version-build.log"
Log-Step "Building and testing (full log: $BuildLog)"
& (Join-Path $Root 'scripts\build.bat') 2>&1 | Tee-Object -FilePath $BuildLog
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE (see $BuildLog)" }
Log-Step 'Build OK'

Log-Step 'Staging portable package'
$Stage = Join-Path $env:TEMP "LightExplorer-release-$Version"
if (Test-Path $Stage) { Remove-Item $Stage -Recurse -Force }
foreach ($Dir in @('docs\screenshots')) {
    New-Item -ItemType Directory -Force -Path (Join-Path $Stage $Dir) | Out-Null
}
Copy-Item (Join-Path $Root 'build\LightExplorer.exe') $Stage
Copy-Item (Join-Path $Root 'resources\LightExplorer.ico') (Join-Path $Stage 'LightExplorer.ico')
foreach ($HookFile in @('LightExplorerFileHook.dll', 'LightExplorerHook.dll', 'LightExplorerHookHost.exe')) {
    $src = Join-Path $Root (Join-Path 'build' $HookFile)
    if (Test-Path $src) { Copy-Item $src $Stage }
}
if (Test-Path (Join-Path $Root 'docs\screenshots')) {
    Copy-Item (Join-Path $Root 'docs\screenshots\*') (Join-Path $Stage 'docs\screenshots')
}
Copy-Item (Join-Path $Root 'README.md'), (Join-Path $Root 'SECURITY.md'), (Join-Path $Root 'LICENSE') $Stage

if (-not $OutDir) { $OutDir = Join-Path $Root 'dist' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$Zip = Join-Path $OutDir "LightExplorer-v$Version-win64.zip"
if (Test-Path $Zip) { Remove-Item $Zip -Force }
Log-Step 'Creating zip'
Compress-Archive -Path (Join-Path $Stage '*') -DestinationPath $Zip -CompressionLevel Optimal
$Hash = (Get-FileHash $Zip -Algorithm SHA256).Hash.ToLowerInvariant()
Set-Content -Path "$Zip.sha256" -Value "$Hash  LightExplorer-v$Version-win64.zip" -Encoding ascii
Remove-Item $Stage -Recurse -Force

Log-Step 'Packaging setup.exe'
$SetupExe = Join-Path $OutDir "LightExplorer-v$Version-win64-setup.exe"
Copy-Item (Join-Path $Root 'build\LightExplorerSetup.exe') $SetupExe -Force
$SetupHash = (Get-FileHash $SetupExe -Algorithm SHA256).Hash.ToLowerInvariant()
Set-Content -Path "$SetupExe.sha256" -Value "$SetupHash  LightExplorer-v$Version-win64-setup.exe" -Encoding ascii

Write-Output "packaged $Zip ($([math]::Round((Get-Item $Zip).Length / 1MB, 2)) MB)"
Write-Output "sha256 $Hash"
Write-Output "packaged $SetupExe ($([math]::Round((Get-Item $SetupExe).Length / 1MB, 2)) MB)"
Write-Output "setup sha256 $SetupHash"
