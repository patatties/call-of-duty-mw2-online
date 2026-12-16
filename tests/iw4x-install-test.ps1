<#
.SYNOPSIS
  Tests voor het zelf ophalen van IW4x door mw2-launcher (src\launcher\iw4x_install.cpp) tegen een nep-GitHub op 127.0.0.1.
.DESCRIPTION
  Kleine nep-assets, een nep-Steam-map en een tijdelijke My Games-map onder ..\work\iw4x-install-test\.
  Start het spel niet (--prepare-only --test) en opent geen vensters. Eerst bouwen met .\build.ps1.
#>
param([string]$Launcher = (Join-Path $PSScriptRoot '..\dist\launcher\mw2-launcher.exe'), [int]$Port = 8767)
$ErrorActionPreference = 'Stop'
$T = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\work\iw4x-install-test'))
if (Test-Path $T) { Remove-Item $T -Recurse -Force }
$Mod = "$T\mod"; $My = "$T\mygames"; $Srv = "$T\srv"; $A = "$Srv\iw4x"; $Game = "$T\game"; $Dir = "$My\cache\iw4x"
New-Item -ItemType Directory -Force "$Mod\launcher", $A, "$Game\main", $My | Out-Null
Copy-Item $Launcher "$Mod\launcher\"
'x' | Set-Content "$Game\iw4mp.exe"; 'x' | Set-Content "$Game\bink2w64.dll"
Set-Content "$Srv\api-status.txt" '404'
$script:fail = 0; $script:n = 0
function Check($ok, $what) { $script:n++; if ($ok) { Write-Host "  OK   $what" } else { Write-Host "  FOUT $what"; $script:fail++ } }
function Sha($f) { (Get-FileHash $f -Algorithm SHA256).Hash.ToLower() }

# Bouwt release.zip + losse assets + pin. $V = inhoud-variant, $Extra = extra bestand in de zip.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
function New-Set([string]$V, [string]$Extra = '', [string]$Evil = '') {
    $s = "$T\set"; if (Test-Path $s) { Remove-Item $s -Recurse -Force }
    New-Item -ItemType Directory -Force "$s\iw4x\sub" | Out-Null
    [IO.File]::WriteAllText("$s\iw4x.exe", "exe $V " + ('a' * 5000))
    [IO.File]::WriteAllText("$s\iw4x\sub\data.iwd", "data " + ('b' * 9000))
    if ($Extra) { [IO.File]::WriteAllText("$s\$Extra", 'extra') }
    Remove-Item "$A\*" -Force
    $z = [IO.Compression.ZipFile]::Open("$A\release.zip", 'Create')
    foreach ($f in Get-ChildItem $s -Recurse -File) { [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($z, $f.FullName, $f.FullName.Substring($s.Length + 1).Replace('\', '/')) }
    $w = New-Object IO.StreamWriter ($z.CreateEntry('linux/skip.bin').Open()); $w.Write('nee'); $w.Dispose()
    if ($Evil) { $w = New-Object IO.StreamWriter ($z.CreateEntry($Evil).Open()); $w.Write('kwaad'); $w.Dispose() }
    $z.Dispose()
    # iw4x.dll met de Discord-pijpnaam (UTF-16) die de launcher omzet
    [IO.File]::WriteAllBytes("$A\iw4x.dll", [Text.Encoding]::ASCII.GetBytes("dll $V ") + [Text.Encoding]::Unicode.GetBytes('\\?\pipe\discord-ipc-0') + [byte[]](1..200))
    Copy-Item "$A\iw4x.dll" $s
    $p = @("version`ttest-$V", "skip`tlinux\")
    foreach ($x in @(@('iw4x-client', 'iw4x.dll', 'file'), @('iw4x-rawfiles', 'release.zip', 'zip'))) { $p += "asset`tiw4x/$($x[0])`tv1`t$($x[1])`t$($x[2])`t$((Get-Item "$A\$($x[1])").Length)`t$(Sha "$A\$($x[1])")" }
    foreach ($f in Get-ChildItem $s -Recurse -File) { $p += "file`t$($f.Length)`t$(Sha $f.FullName)`t$($f.FullName.Substring($s.Length + 1))" }
    [IO.File]::WriteAllText("$Mod\iw4x-pin.txt", ($p -join "`n") + "`n")
}
function Run([string[]]$More = @()) {
    Remove-Item "$My\logs\launcher.log", "$Srv\requests.log" -ErrorAction SilentlyContinue
    $o = & cmd /c "`"$Mod\launcher\mw2-launcher.exe`" --test --prepare-only --game-dir `"$Game`" $($More -join ' ') 2>&1"
    $script:code = $LASTEXITCODE; $script:out = $o -join "`n"
    $script:log = [IO.File]::ReadAllText("$My\logs\launcher.log")
    $script:req = if (Test-Path "$Srv\requests.log") { @(Get-Content "$Srv\requests.log" | Where-Object { $_ -match '/iw4x/' } | ForEach-Object { ($_ -split '/')[-1] }) } else { @() }
}
function Good { foreach ($l in Get-Content "$Mod\iw4x-pin.txt") { $c = $l -split "`t"; if ($c[0] -eq 'file' -and $c[3] -ne 'iw4x.dll' -and (-not (Test-Path "$Dir\$($c[3])") -or (Sha "$Dir\$($c[3])") -ne $c[2])) { return $false } }; return (Test-Path "$Dir\iw4x.dll") }

$srvP = Start-Process powershell -WindowStyle Hidden -PassThru -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSScriptRoot\updater\serve-release.ps1`" -Port $Port -Root `"$Srv`""
$env:MW2_MYGAMES_DIR = $My; $env:MW2_UPDATE_API = "http://127.0.0.1:$Port"
try {
    for ($i = 0; $i -lt 100 -and -not (Test-Path "$Srv\server.ready"); $i++) { Start-Sleep -Milliseconds 100 }
    Write-Host '1. Schone start zonder netwerktoegang tot IW4x'
    New-Set 'a' 'oud.txt'
    Run '--no-update'; Check ($code -eq 5 -and $out -match '--no-update' -and $req.Count -eq 0) '--no-update: exit 5, melding, geen download'
    Rename-Item $A 'weg'; Run; Check ($code -eq 5 -and $out -match 'GitHub') 'download 404: exit 5 met melding'
    Check (-not (Test-Path "$Dir\iw4x.exe")) 'niets geinstalleerd'; Rename-Item "$Srv\weg" 'iw4x'
    $env:MW2_UPDATE_API = 'http://127.0.0.1:1'; Run; Check ($code -eq 5 -and $out -match 'internetverbinding') 'offline: exit 5 met melding'
    $env:MW2_UPDATE_API = "http://127.0.0.1:$Port"
    Write-Host '2. Geen Steam-game'
    Rename-Item "$Game\iw4mp.exe" 'x.exe'; Run; Check ($code -eq 4 -and $out -match 'Steam' -and $req.Count -eq 0) 'exit 4, melding, niets gedownload'; Rename-Item "$Game\x.exe" 'iw4mp.exe'
    Write-Host '3. Verkeerde download'
    $zip = [IO.File]::ReadAllBytes("$A\release.zip"); $b = $zip.Clone(); $b[60] = $b[60] -bxor 1; [IO.File]::WriteAllBytes("$A\release.zip", $b)
    Run; Check ($code -eq 5 -and $log -match 'SHA-256/grootte klopt niet' -and -not (Test-Path "$Dir\iw4x.exe")) 'foute SHA-256: geweigerd, niets geplaatst'
    [IO.File]::WriteAllBytes("$A\release.zip", $zip + [byte[]](1, 2, 3)); Run; Check ($code -eq 5 -and $log -match 'groter dan de pin') 'te grote download: geweigerd'
    [IO.File]::WriteAllBytes("$A\release.zip", $zip)
    Write-Host '4. Eerste installatie'
    Run; Check ($code -eq 0 -and (Good)) 'gedownload en geinstalleerd, elk bestand klopt'
    Check (-not (Test-Path "$Dir\linux")) 'skip-map niet uitgepakt'
    Check (-not (Get-ChildItem "$My\cache\update" -Directory -ErrorAction SilentlyContinue)) 'downloadmap opgeruimd'
    Check ([Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes("$Dir\iw4x.dll")) -match 'discord-off-') 'Discord staat uit in iw4x.dll'
    Run; Check ($code -eq 0 -and $req.Count -eq 0 -and $log -match 'staat klaar') 'tweede start: geen download, snelle controle'
    Run '--no-update'; Check ($code -eq 0 -and $req.Count -eq 0) '--no-update met set: start gewoon'
    Write-Host '5. Herstel'
    Remove-Item "$Dir\iw4x.dll"; Run; Check ($code -eq 0 -and "$req" -eq 'iw4x.dll') 'iw4x.dll weg: alleen dat bestand opnieuw opgehaald'
    Set-Content "$Dir\iw4x\sub\data.iwd" 'kapot'; Run; Check ($code -eq 0 -and "$req" -eq 'release.zip' -and (Good)) 'beschadigd bestand: hersteld uit de zip'
    Remove-Item "$My\cache\iw4x.manifest"; Run; Check ($code -eq 0 -and $req.Count -eq 0 -and (Test-Path "$My\cache\iw4x.manifest")) 'manifest weg: nagekeken, niets gedownload'
    Set-Content "$Dir\iw4x\zelfgemaakt.txt" 'spel'
    Write-Host '6. Andere pin'
    New-Set 'b'; Set-Content "$My\config\update.cfg" 'postpone=1'
    Run; Check ($code -eq 0 -and $req.Count -eq 0) 'updates uitstellen: oude set blijft'
    Remove-Item "$My\config\update.cfg"; Rename-Item $A 'weg'
    Run; Check ($code -eq 0 -and $log -match 'blijft in gebruik') 'download mislukt: oude set blijft'
    Rename-Item "$Srv\weg" 'iw4x'; $zip = [IO.File]::ReadAllBytes("$A\release.zip"); $b = $zip.Clone(); $b[60] = $b[60] -bxor 1; [IO.File]::WriteAllBytes("$A\release.zip", $b)
    Run; Check ($code -eq 0 -and $log -match 'klopt niet') 'foute update: oude set blijft'
    [IO.File]::WriteAllBytes("$A\release.zip", $zip); Run; Check ($code -eq 0 -and $req.Count -eq 0) 'foute update: niet bij elke start opnieuw'
    Remove-Item "$My\cache\update\iw4x-pin-failed.txt"; Run
    Check ($code -eq 0 -and (Good) -and -not (Test-Path "$Dir\oud.txt")) 'update geplaatst, verouderd bestand weg'
    Check (Test-Path "$Dir\iw4x\zelfgemaakt.txt") 'bestand van het spel zelf blijft staan'
    Write-Host '7. Onveilige invoer'
    New-Set 'c' '' '../../buiten.txt'; Remove-Item $Dir -Recurse -Force
    Run; Check ($code -eq 5 -and $log -match 'onveilig pad' -and -not (Get-ChildItem $T -Recurse -Filter buiten.txt)) 'pad buiten de map in de zip: geweigerd'
    $p = [IO.File]::ReadAllText("$Mod\iw4x-pin.txt")
    [IO.File]::WriteAllText("$Mod\iw4x-pin.txt", $p.Replace('iw4x/iw4x-client', 'iemand/anders')); Run; Check ($code -eq 5 -and $req.Count -eq 0) 'andere repo in de pin: geweigerd'
    Remove-Item "$Mod\iw4x-pin.txt"; Run; Check ($code -eq 5 -and $out -match 'iw4x-pin.txt') 'pin ontbreekt: exit 5 met melding'
} finally {
    Stop-Process -Id $srvP.Id -Force -ErrorAction SilentlyContinue
    Remove-Item Env:MW2_MYGAMES_DIR, Env:MW2_UPDATE_API -ErrorAction SilentlyContinue
}
Write-Host "$($n - $fail) van $n OK"
if ($fail) { exit 1 }
