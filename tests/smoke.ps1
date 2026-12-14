<# Smoke-test zonder game: launcher in testmodus + DLL laden in een minimale testhost.
   Schrijft in een tijdelijke My Games-map (MW2_MYGAMES_DIR), niet in je echte Documenten. #>
$ErrorActionPreference = 'Stop'
$Root     = Split-Path $PSScriptRoot -Parent
$BuildDir = [IO.Path]::GetFullPath((Join-Path $Root '..\work\build'))
$Launcher = Join-Path $Root 'dist\launcher\mw2-launcher.exe'
$Dll      = Join-Path $Root 'dist\launcher\mw2mod.dll'
$Host_    = Join-Path $BuildDir 'tests\mw2-testhost.exe'
foreach ($f in $Launcher, $Dll, $Host_) { if (-not (Test-Path $f)) { throw "Ontbreekt (eerst build.ps1): $f" } }

$My = Join-Path $BuildDir 'smoke-mygames'
if (Test-Path $My) { Remove-Item $My -Recurse -Force }
$env:MW2_MYGAMES_DIR = $My
Remove-Item Env:MW2MOD_FLAGS -ErrorAction SilentlyContinue
$fail = 0
function Check($ok, $msg) { if ($ok) { Write-Host "OK    $msg" } else { Write-Host "FOUT  $msg"; $script:fail++ } }

# 1. Launcher
$fake = Join-Path $BuildDir 'smoke-fakegame'
& $Launcher --test --windowed --mute --no-input-capture --no-update --game-dir $fake
Check ($LASTEXITCODE -eq 0) 'launcher exitcode 0'
foreach ($d in 'config', 'saves', 'logs', 'cache') { Check (Test-Path (Join-Path $My $d)) "map $d aangemaakt" }
$llog = Join-Path $My 'logs\launcher.log'
$ltxt = if (Test-Path $llog) { Get-Content $llog -Raw } else { '' }
Check ($ltxt -match 'mw2-launcher \d+\.\d+\.\d+-dev\+\S+ gestart') 'launcher.log: versieregel'
Check ($ltxt -match 'Opties: test;windowed;mute;no-input-capture;no-update') 'launcher.log: opties'
Check ($ltxt -match '\[loader:placeholder\]') 'launcher.log: placeholder-loader'

# 2. DLL in testhost (leest testflags uit config\testmode.cfg dat de launcher schreef)
& $Host_ $Dll
Check ($LASTEXITCODE -eq 0) 'testhost exitcode 0'
$mlog = Join-Path $My 'logs\mw2mod.log'
$mtxt = if (Test-Path $mlog) { Get-Content $mlog -Raw } else { '' }
Check ($mtxt -match 'mw2mod \d+\.\d+\.\d+-dev\+\S+ geladen') 'mw2mod.log: "geladen"-regel'
Check ($mtxt -match 'testflags \(config\): test;windowed;mute;no-input-capture;no-update') 'mw2mod.log: testflags uit config'
Check ($mtxt -match 'hooklaag: stub') 'mw2mod.log: hooklaag stub'

if ($fail) { Write-Host "$fail controle(s) mislukt"; exit 1 }
Write-Host 'Smoke-test geslaagd'
