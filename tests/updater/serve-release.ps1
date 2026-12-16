<# Kleine nep-GitHub voor de updater-tests: luistert alleen op 127.0.0.1.
   -Root bevat: latest.json (antwoord van releases/latest), assets\<naam> (downloads) en optioneel api-status.txt
   (HTTP-statuscode voor releases/latest, bv. 404 of 403). Elk verzoek wordt in requests.log gezet. #>
param([Parameter(Mandatory)][int]$Port, [Parameter(Mandatory)][string]$Root)
$ErrorActionPreference = 'Continue'
$l = New-Object System.Net.HttpListener
$l.Prefixes.Add("http://127.0.0.1:$Port/")
$l.Start()
Set-Content -Path (Join-Path $Root 'server.ready') -Value $PID
$log = Join-Path $Root 'requests.log'
while ($l.IsListening) {
    $c = $l.GetContext()
    $path = $c.Request.Url.AbsolutePath
    for ($i = 0; $i -lt 20; $i++) { try { [IO.File]::AppendAllText($log, ("{0} {1}`r`n" -f $c.Request.HttpMethod, $path)); break } catch { Start-Sleep -Milliseconds 25 } }
    $status = 200; $bytes = $null; $type = 'application/octet-stream'
    if ($path -eq '/repos/patatties/call-of-duty-mw2-online/releases/latest') {
        $sf = Join-Path $Root 'api-status.txt'
        if (Test-Path $sf) {
            $t = (Get-Content $sf -Raw).Trim()
            if ($t -eq 'hang') { Start-Sleep -Seconds 8; $t = '200' }   # reageert niet binnen de timeout
            $status = [int]$t; $bytes = [Text.Encoding]::UTF8.GetBytes('{"message":"test"}')
        }
        else { $bytes = [IO.File]::ReadAllBytes((Join-Path $Root 'latest.json')); $type = 'application/json' }
    } elseif ($path -like '/dl/*') {
        $f = Join-Path (Join-Path $Root 'assets') ([IO.Path]::GetFileName($path))
        if (Test-Path $f) { $bytes = [IO.File]::ReadAllBytes($f) } else { $status = 404; $bytes = [byte[]]@() }
    } elseif ($path -match '^/iw4x/(iw4x-client|iw4x-rawfiles)/releases/download/([\w.+-]+)/([\w.+-]+)$') {   # gepinde IW4x-assets: iw4x\<naam>
        $f = Join-Path (Join-Path $Root "iw4x") $Matches[3]
        if (Test-Path $f) { $bytes = [IO.File]::ReadAllBytes($f) } else { $status = 404; $bytes = [byte[]]@() }
    } else { $status = 404; $bytes = [byte[]]@() }
    try {
        $c.Response.StatusCode = $status
        $c.Response.ContentType = $type
        $c.Response.ContentLength64 = $bytes.Length
        $c.Response.OutputStream.Write($bytes, 0, $bytes.Length)
        $c.Response.OutputStream.Close()
    } catch {}
}
