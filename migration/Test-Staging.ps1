# Runs on a disposable VM; TLS certificate is only for localhost, NOT an updater signing key.
param(
    [ValidateSet('1.0.5','2.0.0','2.0.1','2.0.2')][string]$CurrentVersion = '1.0.5',
    [string]$ProbePath = 'builds/native/Release/WatchmanUpdateProtocolProbe.exe',
    [string]$UpgradeScript = 'migration/Test-Upgrade.ps1',
    [ValidateSet('2.0.0','2.0.1','2.0.2','2.0.3-rc.1')][string]$UpgradeBaselineVersion
)
trap { Write-Host "::error::$($_.Exception.Message) at line $($_.InvocationInfo.ScriptLineNumber)"; exit 1 }
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted') { throw 'Use a disposable GitHub-hosted Windows runner for signed installation tests.' }
$version = (Get-Content src-tauri/native-package.json -Raw | ConvertFrom-Json).version
$dir = New-Item "$env:RUNNER_TEMP/watchman-staging" -ItemType Directory
$latest = New-Item "$dir/releases/latest/download" -ItemType Directory -Force
$versionDir = New-Item "$dir/releases/download/v$version" -ItemType Directory -Force
$name = "Watchman_${version}_x64-setup.exe"
$original = "builds/staged/$name"
$asset = "$versionDir/$name"
$file = "$latest/latest.json"
Copy-Item $original $asset
$feed = Get-Content builds/staged/latest.json -Raw | ConvertFrom-Json
$entry = $feed.platforms.'windows-x86_64'
if($entry.url -cne "https://github.com/rayhan138/Watchman/releases/download/v$version/$name"){throw 'Wrong production URL'}
$entry.url = "https://localhost:45443/releases/download/v$version/$name"
function Save-Feed { $feed | ConvertTo-Json -Depth 8 | Set-Content $file -Encoding utf8NoBOM }
Save-Feed
$cert = "$env:RUNNER_TEMP/localhost.pem"
$key = "$env:RUNNER_TEMP/localhost.key"
openssl req -x509 -newkey rsa:2048 -nodes -keyout $key -out $cert -days 1 -subj '/CN=localhost' -addext 'subjectAltName=DNS:localhost' *> $null
# CurrentUser Root import can open an unattended trust-confirmation dialog.
# This VM is disposable; use the local-machine store and remove this certificate in finally.
certutil -f -addstore Root $cert
$server = Start-Process python -WindowStyle Hidden -ArgumentList @('migration/staging_server.py', $dir, $cert, $key) -PassThru
try {
    $probe = $ProbePath
    if ($UpgradeBaselineVersion -eq '2.0.3-rc.1') {
        if ($CurrentVersion -ne '2.0.2') { throw 'RC1 uses the 2.0.2 stable comparison baseline' }
        $verifier = "$env:ProgramFiles/Watchman/watchman-verify-release.exe"
        if ((Get-FileHash $verifier).Hash -cne 'ACA056E3061B3D22F7FE21CA770CAE6E81B7710E2E9C465774C2D136E0543389') {
            throw 'Expected the original RC1 verifier'
        }
    } else {
        $verifier = 'migration/verify/target/release/watchman-verify-release.exe'
    }
    Copy-Item $verifier (Split-Path $probe) -Force
    function Probe($expected){
        $PSNativeCommandUseErrorActionPreference = $false
        $result = & $probe 2>&1
        if($LASTEXITCODE -ne $expected){throw "Probe returned $LASTEXITCODE instead of ${expected}: $result"}
    }
    Start-Sleep 2
    Probe 0
    Write-Host 'The updater accepted the signed candidate from the temporary HTTPS feed.'
    New-Item "$dir/redirect-test" -ItemType File | Out-Null
    Probe 2
    Remove-Item "$dir/redirect-test"
    $feed.platforms.PSObject.Properties.Remove('windows-x86_64'); Save-Feed; Probe 2
    $feed.platforms | Add-Member -NotePropertyName 'windows-x86_64' -NotePropertyValue $entry
    $feed.version = $CurrentVersion; Save-Feed; Probe 3
    $feed.version = $version
    $url = $entry.url; $entry.url = 'http://localhost/unsigned'; Save-Feed; Probe 2
    $entry.url = $url; $signature = $entry.signature; $entry.signature = 'AA=='; Save-Feed; Probe 2
    $entry.signature = $signature; Save-Feed
    $stream = [IO.File]::OpenWrite($asset); try { $stream.WriteByte(0) } finally { $stream.Dispose() }
    Probe 2
    Copy-Item $original $asset -Force
    Write-Host 'Rejected unsafe redirect, missing platform, insecure URL, bad signature and changed installer. Equal version ignored.'
    # Real installed baseline; the staging probe launches the locked, verified candidate.
    if ($UpgradeBaselineVersion) {
        & $UpgradeScript -ProtocolProbe $probe -BaselineVersion $UpgradeBaselineVersion
    } else {
        & $UpgradeScript -ProtocolProbe $probe
    }
} finally {
    Stop-Process -Id $server.Id -ErrorAction SilentlyContinue
    $thumb = [Security.Cryptography.X509Certificates.X509Certificate2]::new($cert).Thumbprint
    Remove-Item "Cert:\LocalMachine\Root\$thumb" -ErrorAction SilentlyContinue
    Remove-Item $key -ErrorAction SilentlyContinue
}
