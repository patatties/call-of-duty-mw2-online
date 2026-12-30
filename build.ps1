<#
.SYNOPSIS  Bouwt de mod (launcher + mw2mod.dll) met Ninja en zet het resultaat in dist\.
.PARAMETER Release       Releasebuild (versie zonder -dev+hash).
.PARAMETER WithMinHook   Gebruik third_party\minhook\ (moet aanwezig zijn).
.PARAMETER SignTool      Ondertekent launcher en DLL bij -Release, voor er iets wordt ingepakt; zonder geldige handtekening stopt de build.
.PARAMETER Config        Release (standaard) of Debug.
#>
param(
    [switch]$Release,
    [switch]$WithMinHook,
    [string]$SignTool = 'C:\DEV\GamesDev\twofly\tools\sign.ps1',
    [ValidateSet('Release', 'Debug')][string]$Config = 'Release'
)
$ErrorActionPreference = 'Stop'
$Root     = $PSScriptRoot
$BuildDir = [IO.Path]::GetFullPath((Join-Path $Root '..\work\build'))
$Dist     = Join-Path $Root 'dist'
$VcVars   = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $VcVars)) { throw "vcvars64.bat niet gevonden: $VcVars" }

$rel = if ($Release) { 'ON' } else { 'OFF' }
$mh  = if ($WithMinHook) { 'ON' } else { 'OFF' }
$cfg = "cmake -S `"$Root`" -B `"$BuildDir`" -G Ninja -DCMAKE_BUILD_TYPE=$Config -DMW2_RELEASE=$rel -DMW2_WITH_MINHOOK=$mh"
$bld = "cmake --build `"$BuildDir`""
cmd /c "`"$VcVars`" >nul && $cfg && $bld"
if ($LASTEXITCODE -ne 0) { throw "Build mislukt (exit $LASTEXITCODE)" }

$out = Join-Path $Dist 'launcher'
New-Item -ItemType Directory -Force $out | Out-Null
Copy-Item (Join-Path $BuildDir 'src\launcher\mw2-launcher.exe') $out -Force
Copy-Item (Join-Path $BuildDir 'src\moddll\mw2mod.dll') $out -Force
Copy-Item (Join-Path $Root 'iw4x-pin.txt') $Dist -Force   # de launcher leest de pin uit de map boven launcher\
if ($Release) {
    $own = @((Join-Path $out 'mw2-launcher.exe'), (Join-Path $out 'mw2mod.dll'))
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $SignTool @own
    if ($LASTEXITCODE) { throw "Ondertekenen mislukt (exit $LASTEXITCODE)" }
    foreach ($f in $own) { if ((Get-AuthenticodeSignature -LiteralPath $f).Status -ne 'Valid') { throw "$f heeft geen geldige handtekening: geen release" } }
}
Write-Host "Klaar: $out"

# twofly.json: "version" volgt het projectversienummer uit CMakeLists.txt (semver zonder -dev+hash).
$m = Select-String -Path (Join-Path $Root 'CMakeLists.txt') -Pattern 'project\(call-of-duty-mw2 VERSION (\d+\.\d+\.\d+)' | Select-Object -First 1
if (-not $m) { throw 'Projectversie niet gevonden in CMakeLists.txt' }
$ver = $m.Matches[0].Groups[1].Value
$tf = Join-Path $Root 'twofly.json'
$old = [IO.File]::ReadAllText($tf)
$new = [regex]::Replace($old, '("version"\s*:\s*")[^"]*(")', ('${1}' + $ver + '${2}'), 1)
if ($new -ne $old) { [IO.File]::WriteAllText($tf, $new, (New-Object Text.UTF8Encoding($false))); Write-Host "twofly.json: version -> $ver" }
