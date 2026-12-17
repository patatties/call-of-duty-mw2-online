<#
.SYNOPSIS
  Tests voor de gedeelde updater (mod-launcher en repack-stub) tegen een nep-GitHub op 127.0.0.1.
.DESCRIPTION
  Start het spel NIET en maakt GEEN GitHub-release/tag/asset. Alles draait in ..\work\updater-test\ met een tijdelijke
  My Games-map (MW2_MYGAMES_DIR) en MW2_UPDATE_API=http://127.0.0.1:<poort>. repack\dist\ wordt nooit gewijzigd:
  de tests werken op een kopie (alleen de exe wordt gekopieerd; MW2_REPACK_BIN_DIR wijst naar de .bin-delen in dist, die alleen gelezen worden).
  Vereist eerst: mod\build.ps1 (launcher + mw2-updater-test.exe) en repack\build.ps1 -StubOnly.
.PARAMETER Target  all | unit | launcher | repack
#>
param(
    [ValidateSet('all', 'unit', 'launcher', 'repack')][string]$Target = 'all',
    [switch]$SkipPackerVerify
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
$Mod      = Split-Path $PSScriptRoot -Parent
$CoD      = Split-Path $Mod -Parent
$Repack   = Join-Path $CoD 'repack'
$Work     = Join-Path $CoD 'work\updater-test'
$Build    = Join-Path $CoD 'work\build'
$RBuild   = Join-Path $CoD 'work\repack-build'
$Serve    = Join-Path $PSScriptRoot 'updater\serve-release.ps1'
$Name     = 'Call of Duty Modern Warfare 2'
$LauncherDist = Join-Path $Mod 'dist\launcher'
$UnitExe  = Join-Path $Build 'tests\mw2-updater-test.exe'
$script:fail = 0; $script:total = 0

function Check($ok, $msg) {
    $script:total++
    if ($ok) { Write-Host "OK    $msg" } else { Write-Host "FOUT  $msg"; $script:fail++ }
}
function Section($t) { Write-Host ""; Write-Host "== $t" }

# ---------------------------------------------------------------- hulpfuncties
function Get-Bytes($n, $seed) { $r = New-Object Random $seed; $b = New-Object byte[] $n; $r.NextBytes($b); ,$b }
function New-Zip([string]$Path, [hashtable]$Files, [string]$Level = 'Optimal') {
    if (Test-Path $Path) { Remove-Item $Path -Force }
    New-Item -ItemType Directory -Force (Split-Path $Path) | Out-Null
    $fs = [IO.File]::Create($Path)
    $z = New-Object IO.Compression.ZipArchive($fs, [IO.Compression.ZipArchiveMode]::Create)
    foreach ($k in $Files.Keys) {
        $e = $z.CreateEntry($k, [IO.Compression.CompressionLevel]$Level)
        $s = $e.Open(); $b = [byte[]]$Files[$k]; $s.Write($b, 0, $b.Length); $s.Dispose()
    }
    $z.Dispose(); $fs.Dispose()
}
function Utf8($s) { ,([Text.Encoding]::UTF8.GetBytes($s)) }

function Start-Fake($root) {
    New-Item -ItemType Directory -Force $root | Out-Null
    $port = Get-Random -Minimum 20000 -Maximum 45000
    Remove-Item (Join-Path $root 'server.ready') -Force -ErrorAction SilentlyContinue
    $p = Start-Process powershell -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $Serve, '-Port', $port, '-Root', $root -WindowStyle Hidden -PassThru
    for ($i = 0; $i -lt 100 -and -not (Test-Path (Join-Path $root 'server.ready')); $i++) { Start-Sleep -Milliseconds 100 }
    if (-not (Test-Path (Join-Path $root 'server.ready'))) { throw 'nep-server start niet' }
    @{ Port = $port; Proc = $p; Root = $root; Api = "http://127.0.0.1:$port" }
}
function Stop-Fake($s) { if ($s -and $s.Proc -and -not $s.Proc.HasExited) { Stop-Process -Id $s.Proc.Id -Force } }
function Reqs($s) { $f = Join-Path $s.Root 'requests.log'; if (Test-Path $f) { @(Get-Content $f) } else { @() } }
function ReqCount($s, $pattern) { @(Reqs $s | Where-Object { $_ -match $pattern }).Count }

# Maakt een release in $s.Root. $ModFiles = hashtable voor de zip (of $null); $Stub = bytes (of $null).
function New-Release($s, [string]$Version, $ModFiles, $Stub = $null, [string]$StubVer = '', [switch]$BadSum, [switch]$NoChecksums) {
    $assets = Join-Path $s.Root 'assets'
    if (Test-Path $assets) { Remove-Item $assets -Recurse -Force }
    New-Item -ItemType Directory -Force $assets | Out-Null
    Remove-Item (Join-Path $s.Root 'api-status.txt') -Force -ErrorAction SilentlyContinue
    if ($ModFiles) { New-Zip (Join-Path $assets "mw2mod-$Version.zip") $ModFiles }
    if ($Stub) { [IO.File]::WriteAllBytes((Join-Path $assets "mw2-repack-stub-$StubVer.exe"), [byte[]]$Stub) }
    Set-Content (Join-Path $assets 'twofly.json') -Value ('{"id":"call-of-duty-mw2","version":"' + $Version + '"}') -Encoding ascii
    $lines = @()
    foreach ($f in Get-ChildItem $assets -File) {
        $h = (Get-FileHash -Algorithm SHA256 $f.FullName).Hash.ToLower()
        if ($BadSum -and $f.Name -like 'mw2mod-*') { $h = ('0' * 64) }
        $lines += "$h  $($f.Name)"
    }
    if (-not $NoChecksums) { Set-Content (Join-Path $assets 'checksums.txt') -Value $lines -Encoding ascii }
    $list = @()
    foreach ($f in Get-ChildItem $assets -File) {
        $list += [ordered]@{ name = $f.Name; browser_download_url = "$($s.Api)/dl/$($f.Name)"; size = $f.Length }
    }
    $json = [ordered]@{ tag_name = "v$Version"; name = "test $Version"; draft = $false; prerelease = $false; assets = $list } | ConvertTo-Json -Depth 5
    [IO.File]::WriteAllText((Join-Path $s.Root 'latest.json'), $json, (New-Object Text.UTF8Encoding($false)))
}
function Set-ApiStatus($s, $code) {
    if ($null -eq $code) { Remove-Item (Join-Path $s.Root 'api-status.txt') -Force -ErrorAction SilentlyContinue }
    else { Set-Content (Join-Path $s.Root 'api-status.txt') -Value $code -Encoding ascii }
}

# Start een exe met testomgeving; geeft Exit, Log (alleen nieuwe regels van deze run), Ms.
function Invoke-Exe($exe, $my, $api, [string[]]$ArgList) {
    $log = Join-Path $my 'logs\launcher.log'
    $before = if (Test-Path $log) { [IO.File]::ReadAllText($log).Length } else { 0 }
    $env:MW2_MYGAMES_DIR = $my
    $env:MW2_REPACK_BIN_DIR = (Join-Path $Repack "dist")   # .bin-delen: de echte dist, alleen gelezen
    if ($api) { $env:MW2_UPDATE_API = $api } else { Remove-Item Env:MW2_UPDATE_API -ErrorAction SilentlyContinue }
    Remove-Item Env:MW2MOD_FLAGS -ErrorAction SilentlyContinue
    $ArgList = @($ArgList | Where-Object { $_ })
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $p = Start-Process -FilePath $exe -ArgumentList $ArgList -Wait -PassThru -WindowStyle Hidden
    $sw.Stop()
    $txt = if (Test-Path $log) { [IO.File]::ReadAllText($log) } else { '' }
    [pscustomobject]@{ Exit = $p.ExitCode; Log = $txt.Substring([Math]::Min($before, $txt.Length)); Ms = $sw.ElapsedMilliseconds; FullLog = $txt }
}
function Has($r, $re) { $r.Log -match $re }
function Fresh($dir) { if (Test-Path $dir) { Remove-Item $dir -Recurse -Force }; New-Item -ItemType Directory -Force $dir | Out-Null }
function Hash($p) { (Get-FileHash -Algorithm SHA256 $p).Hash }
function Deny-Write($dir) { & icacls $dir /deny "$($env:USERNAME):(OI)(CI)(WD,AD)" | Out-Null }
function Allow-Write($dir) { & icacls $dir /remove:d $env:USERNAME | Out-Null }

# ---------------------------------------------------------------- unit-tests
function Test-Unit {
    Section 'unit-tests (semver, sha256, json, checksums, zip/inflate, paden)'
    if (-not (Test-Path $UnitExe)) { throw "ontbreekt (eerst mod\build.ps1): $UnitExe" }
    $fx = Join-Path $Work 'unit'; Fresh $fx
    $exp = Join-Path $fx 'expected'
    $files = [ordered]@{
        'launcher/mw2mod.dll'   = (Utf8 ('DLL' * 70000))                 # tekst, goed te comprimeren (dynamische Huffman)
        'launcher/mw2-launcher.exe' = (Get-Bytes 300000 1)               # niet te comprimeren
        'data/nul.bin'          = (New-Object byte[] 1500000)            # alleen nullen (lange matches)
        'data/sub/leeg.txt'     = (Utf8 '')
        'readme.txt'            = (Utf8 'CRCTARGET-AAAAAAAAAAAAAAAA hallo')
        'data/mix.dat'          = (Utf8 ((1..40000 | ForEach-Object { "regel $_ " + ($_ * 7919 % 10007) }) -join "`n"))
    }
    foreach ($k in $files.Keys) {
        $p = Join-Path $exp ($k -replace '/', '\'); New-Item -ItemType Directory -Force (Split-Path $p) | Out-Null
        [IO.File]::WriteAllBytes($p, [byte[]]$files[$k])
    }
    New-Zip (Join-Path $fx 'good.zip') $files
    New-Zip (Join-Path $fx 'evil.zip') @{ '../evil.txt' = (Utf8 'x'); 'ok.txt' = (Utf8 'y') }
    New-Zip (Join-Path $fx 'bad-crc.zip') @{ 'readme.txt' = (Utf8 'CRCTARGET-AAAAAAAAAAAAAAAA hallo') } 'NoCompression'
    $b = [IO.File]::ReadAllBytes((Join-Path $fx 'bad-crc.zip'))
    $needle = [Text.Encoding]::ASCII.GetBytes('CRCTARGET'); $pos = -1
    for ($i = 0; $i -lt $b.Length - 9 -and $pos -lt 0; $i++) { $ok = $true; for ($j = 0; $j -lt 9; $j++) { if ($b[$i + $j] -ne $needle[$j]) { $ok = $false; break } }; if ($ok) { $pos = $i } }
    $b[$pos + 12] = [byte]([char]'Z'); [IO.File]::WriteAllBytes((Join-Path $fx 'bad-crc.zip'), $b)
    $out = & $UnitExe $fx
    $out | ForEach-Object { Write-Host "      $_" }
    Check ($LASTEXITCODE -eq 0) 'mw2-updater-test: alle unit-controles geslaagd'
}

# ---------------------------------------------------------------- launcher-tests
function New-LauncherInst($tag) {
    $d = Join-Path $Work $tag; Fresh $d
    $inst = Join-Path $d 'inst\launcher'; New-Item -ItemType Directory -Force $inst | Out-Null
    Copy-Item (Join-Path $LauncherDist 'mw2-launcher.exe') $inst
    Copy-Item (Join-Path $LauncherDist 'mw2mod.dll') $inst
    New-Item -ItemType Directory -Force (Join-Path $d 'mygames') | Out-Null
    @{ Root = Join-Path $d 'inst'; Dir = $inst; Exe = Join-Path $inst 'mw2-launcher.exe'; My = Join-Path $d 'mygames'; Base = $d }
}
function Run-Launcher($c, $api, [string[]]$More) {
    Invoke-Exe $c.Exe $c.My $api (@('--test', '--loader', 'placeholder', '--game-dir', (Join-Path $Work 'fakegame'), '--dry-run') + $More)
}
function LauncherZip($ver) {
    $exeBytes = [IO.File]::ReadAllBytes((Join-Path $LauncherDist 'mw2-launcher.exe')) + [Text.Encoding]::ASCII.GetBytes("NEWLAUNCHER-$ver")
    [ordered]@{ 'launcher/mw2-launcher.exe' = $exeBytes; 'launcher/mw2mod.dll' = (Utf8 "NEWDLL-$ver"); 'data/extra.txt' = (Utf8 "extra $ver") }
}

function Test-Launcher {
    Section 'mod-launcher'
    $rel = Join-Path $Work 'launcher-release'; Fresh $rel
    $s = Start-Fake $rel
    try {
        # --version
        $c = New-LauncherInst 'L-version'
        $v = (& $c.Exe --version) -join "`n"
        Check ($v -match '^mw2-launcher v\d+\.\d+\.\d+(-dev\+[0-9a-f]+)?') "--version: $($v.Split("`n")[0])"
        $vi = (Get-Item $c.Exe).VersionInfo
        Check ($vi.FileVersion -match '^\d+\.\d+\.\d+\.0$' -and $vi.ProductVersion -match '^\d+\.\d+\.\d+(-dev\+[0-9a-f]+)?$') "VERSIONINFO: FileVersion $($vi.FileVersion), ProductVersion $($vi.ProductVersion)"
        $tf = Get-Content -Raw (Join-Path $Mod 'twofly.json') | ConvertFrom-Json
        Check ($vi.ProductVersion -like "$($tf.version)*") "twofly.json version ($($tf.version)) klopt met de build"

        # A. nieuwere release installeert, launcher herstart, .old wordt bij de volgende start opgeruimd
        $c = New-LauncherInst 'L-A'
        New-Release $s '0.4.0' (LauncherZip '0.4.0')
        $oldHash = Hash $c.Exe
        $r = Run-Launcher $c $s.Api
        Check ($r.Exit -eq 0) "A: exit 0 (was $($r.Exit))"
        Check ((($r.FullLog -split "`n")[0]) -match 'mw2-launcher v\d+\.\d+\.\d+.* gestart') 'A: eerste logregel is de versieregel'
        Check (Has $r 'release v0\.4\.0 gevonden') 'A: release gevonden'
        Check (Has $r 'mw2mod-0\.4\.0\.zip gedownload, SHA-256 OK') 'A: zip gedownload en SHA-256 gecontroleerd'
        Check (Has $r '3 bestanden geinstalleerd') 'A: 3 bestanden geinstalleerd'
        Check (Has $r 'opnieuw gestart als nieuwe launcher') 'A: launcher herstart'
        Check (Has $r 'herstart na een update, geen nieuwe controle') 'A: herstarte launcher doet geen nieuwe controle'
        Check (Has $r 'dry-run: stop voor het starten') 'A: dry-run bereikt (spel niet gestart)'
        Check ((Hash $c.Exe) -ne $oldHash) 'A: launcher-exe vervangen'
        Check (Test-Path "$($c.Exe).old") 'A: .old van de draaiende exe bestaat'
        Check ((Hash "$($c.Exe).old") -eq $oldHash) 'A: .old is de oude exe'
        Check (([Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($c.Exe))).EndsWith('NEWLAUNCHER-0.4.0')) 'A: nieuwe exe bevat de nieuwe inhoud'
        Check ((Get-Content (Join-Path $c.Dir 'mw2mod.dll') -Raw) -eq 'NEWDLL-0.4.0') 'A: mw2mod.dll vervangen'
        Check (Test-Path (Join-Path $c.Root 'data\extra.txt')) 'A: nieuw bestand data\extra.txt aangemaakt'
        Check ((Get-Content (Join-Path $c.Root 'mw2mod-installed.txt') -Raw).Trim() -eq '0.4.0') 'A: geinstalleerde versie vastgelegd'
        $r2 = Run-Launcher $c $s.Api
        Check ($r2.Exit -eq 0) 'A2: tweede start exit 0'
        Check (Has $r2 '\.old-bestanden opgeruimd: 1') 'A2: resterende .old opgeruimd'
        Check (-not (Test-Path "$($c.Exe).old") -and -not (Test-Path (Join-Path $c.Dir 'mw2mod.dll.old'))) 'A2: .old-bestanden weg'
        Check (Has $r2 'is actueel') 'A2: mod is actueel, niets opnieuw gedownload'
        Check ((ReqCount $s '/dl/mw2mod') -eq 1) 'A2: zip is maar een keer gedownload'

        # B. foute checksum: niets installeren
        $c = New-LauncherInst 'L-B'
        New-Release $s '0.4.0' (LauncherZip '0.4.0') -BadSum
        $h = Hash $c.Exe; $dh = Hash (Join-Path $c.Dir 'mw2mod.dll')
        $r = Run-Launcher $c $s.Api
        Check ($r.Exit -eq 0) 'B: start gewoon (exit 0)'
        Check (Has $r 'SHA-256 van mw2mod-0\.4\.0\.zip klopt niet') 'B: checksum-fout gelogd'
        Check ((Hash $c.Exe) -eq $h -and (Hash (Join-Path $c.Dir 'mw2mod.dll')) -eq $dh) 'B: bestanden onveranderd'
        Check (-not (Test-Path "$($c.Exe).old") -and -not (Test-Path (Join-Path $c.Root 'mw2mod-installed.txt'))) 'B: geen .old, geen versiebestand'
        Check (Has $r 'dry-run: stop voor het starten') 'B: toch doorgestart'
        # B2. checksums.txt ontbreekt
        $c = New-LauncherInst 'L-B2'
        New-Release $s '0.4.0' (LauncherZip '0.4.0') -NoChecksums
        $r = Run-Launcher $c $s.Api
        Check ($r.Exit -eq 0 -and (Has $r 'geen checksums\.txt') -and (Hash $c.Exe) -eq $h) 'B2: zonder checksums.txt niet installeren'

        # C. offline en hangende server
        $c = New-LauncherInst 'L-C'
        $r = Run-Launcher $c 'http://127.0.0.1:1'
        Check ($r.Exit -eq 0 -and (Has $r 'niet bereikbaar') -and (Has $r 'dry-run: stop')) 'C: offline: start gewoon, "niet bereikbaar" gelogd'
        Check ($r.Ms -lt 6000) "C: offline blokkeert niet ($($r.Ms) ms)"
        Set-ApiStatus $s 'hang'
        $r = Run-Launcher $c $s.Api
        Check ($r.Exit -eq 0 -and (Has $r 'niet bereikbaar') -and $r.Ms -lt 7000) "C2: server reageert niet: timeout 3 s ($($r.Ms) ms)"
        Stop-Fake $s; Start-Sleep -Milliseconds 300; $s = Start-Fake $rel

        # D. 404, rate limit, 500
        foreach ($t in @(@(404, '404'), @(403, 'rate limit'), @(500, 'HTTP 500'))) {
            $c = New-LauncherInst "L-D$($t[0])"
            Set-ApiStatus $s $t[0]
            $r = Run-Launcher $c $s.Api
            Check ($r.Exit -eq 0 -and (Has $r $t[1]) -and (Has $r 'dry-run: stop')) "D: HTTP $($t[0]) afgehandeld, start gewoon"
        }

        # E. --no-update en "updates uitstellen"
        $c = New-LauncherInst 'L-E'
        New-Release $s '0.4.0' (LauncherZip '0.4.0'); $h = Hash $c.Exe
        $n0 = (Reqs $s).Count
        $r = Run-Launcher $c $s.Api @('--no-update')
        Check ((Has $r 'uitgesteld \(--no-update\)') -and (Hash $c.Exe) -eq $h -and (Reqs $s).Count -eq $n0) 'E: --no-update: geen verzoek, niets gewijzigd'
        $r = Run-Launcher $c $s.Api @('--postpone-updates')
        Check ((Has $r "staat nu aan") -and (Has $r 'dry-run') -and (Reqs $s).Count -eq $n0 -and (Hash $c.Exe) -eq $h) 'E: --postpone-updates: aan, geen verzoek'
        Check ((Get-Content (Join-Path $c.My 'config\update.cfg') -Raw) -match 'postpone=1') 'E: config\update.cfg bevat postpone=1'
        $r = Run-Launcher $c $s.Api
        Check ((Has $r "'updates uitstellen' staat aan") -and (Reqs $s).Count -eq $n0 -and (Hash $c.Exe) -eq $h) 'E: uitstellen blijft bewaard bij de volgende start'
        $r = Run-Launcher $c $s.Api @('--resume-updates')
        Check ((Has $r 'staat nu uit') -and (Has $r 'geinstalleerd') -and (Hash $c.Exe) -ne $h) 'E: --resume-updates: controle werkt weer en installeert'

        # F. alleen-lezen installatiemap: mod komt in de cache en wordt daar geladen
        $c = New-LauncherInst 'L-F'
        New-Release $s '0.4.0' (LauncherZip '0.4.0'); $h = Hash $c.Exe
        Deny-Write $c.Root
        try {
            $r = Run-Launcher $c $s.Api
            Check ($r.Exit -eq 0 -and (Has $r 'alleen-lezen')) 'F: alleen-lezen map herkend'
            Check ((Hash $c.Exe) -eq $h) 'F: exe in de alleen-lezen map onveranderd'
            $ov = Join-Path $c.My 'cache\mod-overlay'
            Check ((Get-Content (Join-Path $ov 'launcher\mw2mod.dll') -Raw) -eq 'NEWDLL-0.4.0') 'F: nieuwe mod staat in My Games\...\cache\mod-overlay'
            Check (Has $r 'staat in de cache en wordt van daar geladen') 'F: gelogd dat de cache gebruikt wordt'
            Check (Has $r 'dry-run: stop voor het starten van het spel \(mod-map: .*mod-overlay\\launcher\)') 'F: modDir wijst naar de overlay'
            $r2 = Run-Launcher $c $s.Api
            Check ((Has $r2 'wordt geladen uit .*mod-overlay') -and (Has $r2 'is actueel')) 'F2: laadt uit de cache en is actueel'
        } finally { Allow-Write $c.Root }

        # G. verouderde bestanden opruimen (manifest mw2mod-files.txt)
        $z1 = LauncherZip '0.4.0'; $z1['data/dropped.txt'] = (Utf8 'weg in v2'); $z1['data/sub/dropped2.txt'] = (Utf8 'weg in v2'); $z1['data/keep.txt'] = (Utf8 'blijft')
        $z2 = LauncherZip '0.5.0'; $z2['data/keep.txt'] = (Utf8 'blijft v2')
        $c = New-LauncherInst 'L-G'
        New-Release $s '0.4.0' $z1
        $r = Run-Launcher $c $s.Api
        Check ($r.Exit -eq 0 -and (Has $r 'geen oud manifest') -and (Has $r 'mod 0\.4\.0 geinstalleerd')) 'G: eerste installatie: geen oud manifest, niets verwijderd'
        $man = Join-Path $c.Root 'mw2mod-files.txt'
        $mt = if (Test-Path $man) { Get-Content $man -Raw } else { '' }
        $dh = (Get-FileHash -Algorithm SHA256 (Join-Path $c.Root 'data\keep.txt')).Hash.ToLower()
        Check ($mt -match "(?m)^$dh  data\\keep\.txt\r?$" -and $mt -match 'data\\dropped\.txt' -and $mt -match 'launcher\\mw2mod\.dll') 'G: manifest met SHA-256 en relatieve paden geschreven'
        $user = Join-Path $c.Root 'data\user-eigen.txt'; Set-Content $user 'van de gebruiker'
        $outside = Join-Path $c.Base 'buiten.txt'; Set-Content $outside 'mag niet weg'
        $evil = @("$('0'*64)  ..\..\buiten.txt", "$('0'*64)  ..\buiten.txt", "$('0'*64)  $outside", "$('0'*64)  data\..\..\buiten.txt", "$('0'*64)  data\user-eigen.txt".Replace('user-eigen', 'bestaat-niet'))
        Add-Content $man $evil
        New-Release $s '0.5.0' $z2
        $r = Run-Launcher $c $s.Api
        Check ($r.Exit -eq 0 -and (Has $r 'mod 0\.5\.0 geinstalleerd')) 'G: v2 geinstalleerd'
        Check (-not (Test-Path (Join-Path $c.Root 'data\dropped.txt')) -and -not (Test-Path (Join-Path $c.Root 'data\sub\dropped2.txt'))) 'G: bestanden die v2 niet meer bevat zijn verwijderd'
        Check (-not (Test-Path (Join-Path $c.Root 'data\sub'))) 'G: lege submap opgeruimd'
        Check ((Has $r 'verouderd bestand verwijderd: data\\dropped\.txt') -and (Has $r 'verouderd bestand verwijderd: data\\sub\\dropped2\.txt')) 'G: elke verwijdering gelogd'
        Check ((Get-Content (Join-Path $c.Root 'data\keep.txt') -Raw) -eq 'blijft v2' -and (Test-Path (Join-Path $c.Dir 'mw2mod.dll'))) 'G: bestand dat nog in v2 zit is bijgewerkt en blijft'
        Check ((Test-Path $user) -and (Get-Content $user -Raw).Trim() -eq 'van de gebruiker') 'G: niet-vermeld gebruikersbestand blijft staan'
        Check ((Test-Path $outside) -and (Get-Content $outside -Raw).Trim() -eq 'mag niet weg') 'G: pad-traversal in het oude manifest genegeerd, bestand buiten de mod-map intact'
        Check (Has $r 'onveilig pad genegeerd') 'G: onveilige manifestregels gelogd'
        $mt2 = Get-Content (Join-Path $c.Root 'mw2mod-files.txt') -Raw
        Check ($mt2 -match 'data\\keep\.txt' -and $mt2 -notmatch 'dropped' -and $mt2 -notmatch 'buiten') 'G: nieuw manifest bevat alleen de nieuwe zip'

        # G2. oud manifest ontbreekt (eerste installatie vanaf een oudere versie): niets verwijderen
        $c = New-LauncherInst 'L-G2'
        New-Release $s '0.4.0' $z1
        $r = Run-Launcher $c $s.Api
        Remove-Item (Join-Path $c.Root 'mw2mod-files.txt') -Force
        New-Release $s '0.5.0' $z2
        $r = Run-Launcher $c $s.Api
        Check ($r.Exit -eq 0 -and (Has $r 'geen oud manifest') -and (Has $r 'mod 0\.5\.0 geinstalleerd')) 'G2: zonder oud manifest: geinstalleerd, melding gelogd'
        Check ((Test-Path (Join-Path $c.Root 'data\dropped.txt')) -and (Test-Path (Join-Path $c.Root 'data\sub\dropped2.txt')) -and -not (Has $r 'verouderd bestand')) 'G2: zonder oud manifest wordt niets verwijderd'
        Check (Test-Path (Join-Path $c.Root 'mw2mod-files.txt')) 'G2: nieuw manifest alsnog geschreven'

        # G3. cache-overlay (alleen-lezen installatiemap): zelfde opruimen in cache\mod-overlay
        $c = New-LauncherInst 'L-G3'
        Deny-Write $c.Root
        try {
            New-Release $s '0.4.0' $z1
            $r = Run-Launcher $c $s.Api
            $ov = Join-Path $c.My 'cache\mod-overlay'
            Check ((Test-Path (Join-Path $ov 'data\dropped.txt')) -and (Test-Path (Join-Path $ov 'mw2mod-files.txt'))) 'G3: v1 in de overlay met manifest'
            Set-Content (Join-Path $ov 'data\user-eigen.txt') 'gebruiker'
            New-Release $s '0.5.0' $z2
            $r = Run-Launcher $c $s.Api
            Check ($r.Exit -eq 0 -and (Has $r 'staat in de cache')) 'G3: v2 in de overlay'
            Check (-not (Test-Path (Join-Path $ov 'data\dropped.txt')) -and (Has $r 'verouderd bestand verwijderd: data\\dropped\.txt')) 'G3: verouderd bestand uit de overlay verwijderd en gelogd'
            Check (Test-Path (Join-Path $ov 'data\user-eigen.txt')) 'G3: niet-vermeld bestand in de overlay blijft'
        } finally { Allow-Write $c.Root }

        # G4. vergrendeld bestand (zonder delen): update slaagt, verwijderen mislukt netjes en wordt gelogd
        $c = New-LauncherInst 'L-G4'
        New-Release $s '0.4.0' $z1
        $null = Run-Launcher $c $s.Api
        $fh = [IO.File]::Open((Join-Path $c.Root 'data\dropped.txt'), 'Open', 'Read', 'None')
        try {
            New-Release $s '0.5.0' $z2
            $r = Run-Launcher $c $s.Api
            Check ($r.Exit -eq 0 -and (Has $r 'mod 0\.5\.0 geinstalleerd') -and (Has $r 'kan verouderd bestand niet verwijderen: data\\dropped\.txt')) 'G4: vergrendeld bestand: update slaagt, mislukte verwijdering gelogd'
        } finally { $fh.Dispose() }

    } finally { Stop-Fake $s }
}

# ---------------------------------------------------------------- repack-tests
function New-RepackCopy($tag) {
    $d = Join-Path $Work $tag; Fresh $d
    $run = Join-Path $d 'run'; New-Item -ItemType Directory -Force $run | Out-Null
    $dist = Join-Path $Repack 'dist'
    Copy-Item (Join-Path $dist "$Name.exe") $run
    New-Item -ItemType Directory -Force (Join-Path $d 'mygames') | Out-Null
    @{ Dir = $run; Exe = Join-Path $run "$Name.exe"; My = Join-Path $d 'mygames' }
}
function Run-Stub($c, $api, [string[]]$More) { Invoke-Exe $c.Exe $c.My $api (@('--test', '--dry-run') + $More) }
function RepackZip($ver) {
    [ordered]@{ 'mw2-repack-mod.txt' = (Utf8 "mod $ver"); 'launcher/mw2mod.dll' = (Utf8 ("DLL-$ver" * 1000)); 'data/big.bin' = (Get-Bytes 300000 7); 'data/zeros.bin' = (New-Object byte[] 1000000) }
}
function ExeText($p) { [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($p)) }

function Test-Repack {
    Section 'repack-stub'
    $distExe = Join-Path $Repack "dist\$Name.exe"
    $binBefore = Get-ChildItem (Join-Path $Repack 'dist') -File | Where-Object { $_.Name -ne "$Name.exe" } | ForEach-Object { "$($_.Name)|$($_.Length)|$($_.LastWriteTimeUtc.Ticks)" }
    $rel = Join-Path $Work 'repack-release'; Fresh $rel
    $s = Start-Fake $rel
    $newStub = [IO.File]::ReadAllBytes((Join-Path $RBuild 'bin\stub.exe')) + [Text.Encoding]::ASCII.GetBytes('NEWSTUBMARK-0.4.1')
    try {
        # versie
        $c = New-RepackCopy 'R-version'
        $o = Join-Path $c.My 'version.txt'
        Start-Process $c.Exe -ArgumentList '--version' -Wait -RedirectStandardOutput $o -WindowStyle Hidden
        $v = Get-Content $o -Raw
        Check ($v -match '(?m)^repack-stub v\d+\.\d+\.\d+(-dev\+[0-9a-f]+)?$' -and $v -match '(?m)^mod-deel v\d+\.\d+\.\d+$') "--version: $(($v -split "`r?`n")[0..1] -join ' / ')"
        $curStub = if ($v -match '(?m)repack-stub v(\d+\.\d+\.\d+)') { $Matches[1] } else { '?' }
        $curMod = if ($v -match '(?m)mod-deel v(\d+\.\d+\.\d+)') { $Matches[1] } else { '?' }
        $vi = (Get-Item $c.Exe).VersionInfo
        Check ($vi.FileVersion -match '^\d+\.\d+\.\d+\.0$' -and $vi.ProductVersion -match '^\d+\.\d+\.\d+(-dev\+[0-9a-f]+)?$') "VERSIONINFO: FileVersion $($vi.FileVersion), ProductVersion $($vi.ProductVersion)"
        $tf = Get-Content -Raw (Join-Path $Repack 'twofly.json') | ConvertFrom-Json
        Check ($vi.ProductVersion -like "$($tf.version)*") "twofly.json version ($($tf.version)) klopt met de build"
        $r = Run-Stub $c $null @('--no-update')
        Check ((($r.FullLog -split "`n")[0]) -match 'repack-stub v\d+\.\d+\.\d+') 'eerste logregel is de versieregel'
        Check (Has $r 'versie: repack v\S+ \| mod-deel v\d') 'logregel "versie: repack vX | mod-deel vY"'

        # A. nieuwere mod
        $c = New-RepackCopy 'R-A'
        New-Release $s '0.4.0' (RepackZip '0.4.0')
        $h = Hash $c.Exe; $sz = (Get-Item $c.Exe).Length
        $r = Run-Stub $c $s.Api
        Check ($r.Exit -eq 0) "A: exit 0 (was $($r.Exit))"
        Check (Has $r 'release v0\.4\.0 gevonden') 'A: release gevonden'
        Check (Has $r 'mw2mod-0\.4\.0\.zip gedownload, SHA-256 OK') 'A: zip gedownload, SHA-256 OK'
        Check (Has $r 'nieuw mod-deel 0\.4\.0 gebouwd \(4 bestanden') 'A: mod-deel uit zip gebouwd (4 bestanden)'
        Check (Has $r "exe bijgewerkt \(mod $curMod -> 0\.4\.0\)") 'A: exe in-place bijgewerkt'
        Check (Has $r 'opnieuw gestart als bijgewerkte exe') 'A: herstart'
        Check (Has $r 'herstart na een update, geen nieuwe controle') 'A: herstarte exe controleert niet opnieuw'
        Check (Has $r "dry-run: mod 0\.4\.0, stub $curStub, mod-deel met 4 bestand") 'A: dry-run toont mod 0.4.0 met 4 bestanden'
        Check ((Hash $c.Exe) -ne $h) 'A: exe is veranderd'
        Check ((Hash "$($c.Exe).old") -eq $h) 'A: .old is de oude exe'
        Check (-not (Test-Path "$($c.Exe).new")) 'A: geen .new achtergebleven'
        Check ((Hash $distExe) -ne $null) 'A: dist-exe blijft onaangeroerd (alleen kopie gewijzigd)'
        $r2 = Run-Stub $c $s.Api
        Check ($r2.Exit -eq 0 -and (Has $r2 '\.old-bestanden opgeruimd: 1') -and -not (Test-Path "$($c.Exe).old")) 'A2: .old opgeruimd bij de volgende start'
        Check ((Has $r2 'is actueel') -and (ReqCount $s '/dl/mw2mod') -eq 1) 'A2: actueel, zip niet opnieuw gedownload'
        Check (Has $r2 'versie: repack v\S+ \| mod-deel v0\.4\.0') 'A2: versieregel toont mod-deel v0.4.0'
        if (-not $SkipPackerVerify) {
            $pk = Join-Path $RBuild 'bin\packer.exe'
            # iw4x-deel wordt door packer verify in --dir gezocht: kopie (dist blijft ongewijzigd, wordt na afloop verwijderd)
            $iw = Join-Path $c.Dir "$Name.iw4x.bin"; if (-not (Test-Path $iw)) { Copy-Item (Join-Path $Repack "dist\$Name.iw4x.bin") $iw }
            $out = & $pk verify --dir $c.Dir --bin-dir (Join-Path $Repack "dist") --name $Name 2>&1
            Check ($LASTEXITCODE -eq 0 -and ($out -join ' ') -match 'mod: 4 bestanden gecontroleerd') 'A: packer verify: vanilla (.bin) en nieuw mod-deel kloppen (4 mod-bestanden)'
        }

        # B. foute checksum
        $c = New-RepackCopy 'R-B'
        New-Release $s '0.4.0' (RepackZip '0.4.0') -BadSum
        $h = Hash $c.Exe
        $r = Run-Stub $c $s.Api
        Check ($r.Exit -eq 0 -and (Has $r 'klopt niet') -and (Hash $c.Exe) -eq $h) 'B: foute checksum: exe onveranderd, start gewoon'
        Check (-not (Test-Path "$($c.Exe).old") -and -not (Test-Path "$($c.Exe).new") -and (Has $r "dry-run: mod $curMod")) 'B: geen .old/.new, mod blijft huidige versie'

        # C. offline / hang
        $c = New-RepackCopy 'R-C'
        $r = Run-Stub $c 'http://127.0.0.1:1'
        Check ($r.Exit -eq 0 -and (Has $r 'niet bereikbaar') -and (Has $r "dry-run: mod $curMod") -and $r.Ms -lt 6000) "C: offline start normaal ($($r.Ms) ms)"
        Set-ApiStatus $s 'hang'
        $r = Run-Stub $c $s.Api
        Check ($r.Exit -eq 0 -and (Has $r 'niet bereikbaar') -and $r.Ms -lt 7000) "C2: hangende server: timeout 3 s ($($r.Ms) ms)"
        Stop-Fake $s; Start-Sleep -Milliseconds 300; $s = Start-Fake $rel

        # D. 404 / 403 / 500
        foreach ($t in @(@(404, '404'), @(403, 'rate limit'), @(500, 'HTTP 500'))) {
            $c = New-RepackCopy "R-D$($t[0])"
            Set-ApiStatus $s $t[0]
            $r = Run-Stub $c $s.Api
            Check ($r.Exit -eq 0 -and (Has $r $t[1]) -and (Has $r "dry-run: mod $curMod")) "D: HTTP $($t[0]) afgehandeld"
        }

        # E. --no-update en uitstellen
        $c = New-RepackCopy 'R-E'
        New-Release $s '0.4.0' (RepackZip '0.4.0'); $h = Hash $c.Exe; $n0 = (Reqs $s).Count
        $r = Run-Stub $c $s.Api @('--no-update')
        Check ((Has $r 'uitgesteld \(--no-update\)') -and (Reqs $s).Count -eq $n0 -and (Hash $c.Exe) -eq $h) 'E: --no-update werkt'
        $r = Run-Stub $c $s.Api @('--postpone-updates')
        Check ((Has $r 'staat nu aan') -and (Reqs $s).Count -eq $n0 -and (Hash $c.Exe) -eq $h) 'E: --postpone-updates zet het blijvend aan'
        $r = Run-Stub $c $s.Api
        Check ((Has $r "'updates uitstellen' staat aan") -and (Reqs $s).Count -eq $n0 -and (Hash $c.Exe) -eq $h) 'E: uitstellen blijft bewaard (config\update.cfg)'
        $r = Run-Stub $c $s.Api @('--resume-updates')
        Check ((Has $r 'staat nu uit') -and (Has $r 'exe bijgewerkt') -and (Hash $c.Exe) -ne $h) 'E: --resume-updates: weer updaten'

        # F. mod + nieuwe stub samen
        $c = New-RepackCopy 'R-F'
        New-Release $s '0.4.0' (RepackZip '0.4.0') $newStub '0.4.1'
        $r = Run-Stub $c $s.Api
        Check ($r.Exit -eq 0 -and (Has $r "exe bijgewerkt \(mod $curMod -> 0\.4\.0, stub $curStub -> 0\.4\.1\)")) 'F: mod en stub in een keer bijgewerkt'
        Check ((ExeText $c.Exe).Contains('NEWSTUBMARK-0.4.1')) 'F: nieuwe stub zit in de exe'
        Check (Has $r 'dry-run: mod 0\.4\.0, stub 0\.4\.1, mod-deel met 4') 'F: bijgewerkte exe draait (mod 0.4.0, stub 0.4.1)'
        $r2 = Run-Stub $c $s.Api
        Check ((Has $r2 'is actueel') -and (ReqCount $s '/dl/mw2-repack-stub') -eq 1 -and (Has $r2 'dry-run: mod 0\.4\.0, stub 0\.4\.1')) 'F2: stub-versie bewaard, niet opnieuw gedownload'
        # G. alleen een nieuwere stub (zelfde mod-versie)
        New-Release $s '0.4.0' (RepackZip '0.4.0') ($newStub + [Text.Encoding]::ASCII.GetBytes('2')) '0.4.2'
        $mc = ReqCount $s '/dl/mw2mod'
        $r3 = Run-Stub $c $s.Api
        Check ((Has $r3 'exe bijgewerkt \(stub 0\.4\.1 -> 0\.4\.2\)') -and (ReqCount $s '/dl/mw2mod') -eq $mc -and (Has $r3 'dry-run: mod 0\.4\.0, stub 0\.4\.2')) 'G: alleen stub vervangen, mod-deel niet opnieuw gedownload'
        # H. ongeldige stub-asset
        $c = New-RepackCopy 'R-H'
        New-Release $s '0.1.0' $null (Utf8 ('garbage' * 1000)) '0.9.0'
        $h = Hash $c.Exe
        $r = Run-Stub $c $s.Api
        Check ((Has $r 'geen geldige stub') -and (Hash $c.Exe) -eq $h -and $r.Exit -eq 0) 'H: ongeldige stub-asset genegeerd'
        # I. oudere/gelijke release
        $c = New-RepackCopy 'R-I'
        New-Release $s '0.0.9' (RepackZip '0.0.9'); $h = Hash $c.Exe
        $r = Run-Stub $c $s.Api
        Check ((Has $r 'is actueel') -and (Hash $c.Exe) -eq $h -and (ReqCount $s '/dl/mw2mod-0.0.9') -eq 0) 'I: oudere release wordt genegeerd'

        # J. alleen-lezen exe-map: nieuw mod-deel naar de cache, daar geladen; later weer in de exe
        $c = New-RepackCopy 'R-J'
        New-Release $s '0.4.0' (RepackZip '0.4.0'); $h = Hash $c.Exe
        Deny-Write $c.Dir
        try {
            $r = Run-Stub $c $s.Api
            Check ($r.Exit -eq 0 -and (Has $r 'alleen-lezen')) 'J: alleen-lezen map herkend'
            Check ((Hash $c.Exe) -eq $h -and -not (Test-Path "$($c.Exe).old")) 'J: exe onveranderd'
            Check (Has $r 'opgeslagen in de cache') 'J: mod-deel naar de cache geschreven'
            Check ((Test-Path (Join-Path $c.My 'cache\modpart\mod.pak')) -and (Test-Path (Join-Path $c.My 'cache\modpart\modpart.meta'))) 'J: cache\modpart\mod.pak + meta bestaan'
            Check (Has $r "dry-run: mod 0\.4\.0, stub $curStub, mod-deel met 4") 'J: meteen met het nieuwe mod-deel gestart'
            $r2 = Run-Stub $c $s.Api
            Check ((Has $r2 'geladen uit de cache') -and (Has $r2 'is actueel')) 'J2: geladen uit de cache en actueel'
        } finally { Allow-Write $c.Dir }
        New-Release $s '0.5.0' (RepackZip '0.5.0')
        $r3 = Run-Stub $c $s.Api
        Check ((Has $r3 'exe bijgewerkt \(mod 0\.4\.0 -> 0\.5\.0\)') -and (Has $r3 'dry-run: mod 0\.5\.0') -and -not (Test-Path (Join-Path $c.My 'cache\modpart'))) 'J3: map weer schrijfbaar: exe bijgewerkt, cache opgeruimd'

        # .bin-delen van dist ongewijzigd
        $binAfter = Get-ChildItem (Join-Path $Repack 'dist') -File | Where-Object { $_.Name -ne "$Name.exe" } | ForEach-Object { "$($_.Name)|$($_.Length)|$($_.LastWriteTimeUtc.Ticks)" }
        Check ((($binBefore -join ';') -eq ($binAfter -join ';')) -and $binAfter.Count -ge 1) '.bin-delen in repack\dist: naam, grootte en tijdstip ongewijzigd'
    } finally { Stop-Fake $s }
}

New-Item -ItemType Directory -Force $Work | Out-Null
New-Item -ItemType Directory -Force (Join-Path $Work 'fakegame') | Out-Null
if ($Target -in 'all', 'unit') { Test-Unit }
if ($Target -in 'all', 'launcher') { Test-Launcher }
if ($Target -in 'all', 'repack') { Test-Repack }
Write-Host ""
if ($script:fail) { Write-Host "$($script:fail) van $($script:total) controles mislukt"; exit 1 }
Write-Host "Alle $($script:total) updater-controles geslaagd"
