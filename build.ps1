<#
.SYNOPSIS  Bouwt de mod (launcher + mw2mod.dll) met Ninja en zet het resultaat in dist\.
.PARAMETER Release       Releasebuild (versie zonder -dev+hash).
.PARAMETER WithMinHook   Gebruik third_party\minhook\ (moet aanwezig zijn).
.PARAMETER Config        Release (standaard) of Debug.
#>
param(
    [switch]$Release,
    [switch]$WithMinHook,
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
Write-Host "Klaar: $out"
