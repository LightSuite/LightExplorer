param(
    [string]$Fixture = ""
)

# Dev-only cold-vs-warm shell context-menu parity probe. Read-only (never invokes commands).
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
if (-not $Fixture) {
    $candidates = Get-ChildItem (Join-Path $Root 'build\qa\fixtures') -Recurse -File -Include *.mp3,*.flac,*.wav -ErrorAction SilentlyContinue
    if ($candidates) { $Fixture = $candidates[0].FullName }
}
if (-not $Fixture -or -not (Test-Path -LiteralPath $Fixture)) {
    throw "Shell menu probe needs a fixture audio file (run scripts\make-fixtures.py or pass -Fixture)."
}
$Fixture = (Resolve-Path -LiteralPath $Fixture).Path
$obj = Join-Path $Root 'build\obj'
$exe = Join-Path $Root 'build\qa\shell_menu_probe.exe'
New-Item -ItemType Directory -Force -Path (Split-Path $exe -Parent) | Out-Null
$argsList = @(
    '-std=c++17','-O2','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00',
    "-I$(Join-Path $Root 'src')",'-municode',(Join-Path $PSScriptRoot 'shell_menu_probe.cpp'),
    (Join-Path $obj 'src_platform_shell_menu_host_cpp.o'),
    (Join-Path $obj 'src_core_shell_menu_protocol_cpp.o'),
    (Join-Path $obj 'src_core_model_cpp.o'),
    '-lole32','-loleaut32','-luuid','-luser32','-lgdi32','-lshell32','-lshlwapi','-ladvapi32',
    '-o',$exe
)
& g++ @argsList
if ($LASTEXITCODE -ne 0) { throw 'shell_menu_probe compile failed' }
& $exe $Fixture
exit $LASTEXITCODE
