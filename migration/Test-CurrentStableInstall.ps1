# Disposable Windows runner only. Install a pinned public baseline.
param([switch]$NonDefaultPath, [ValidateSet('2.0.1','2.0.2')][string]$Version='2.0.1')
trap { Write-Host "::error::$($_.Exception.Message) at line $($_.InvocationInfo.ScriptLineNumber)"; exit 1 }
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$dir = New-Item -ItemType Directory (Join-Path $env:RUNNER_TEMP ('watchman-v' + $version.Replace('.', '') + '-baseline'))
$name = "Watchman_${version}_x64-setup.exe"
$setup = Join-Path $dir $name
$repo = 'rayhan138/Watchman'
gh release download "v$version" --repo $repo --dir $dir -p $name -p "${name}.sig" -p latest.json
if ($LASTEXITCODE) { throw 'Could not acquire the immutable stable baseline' }

# Pin the current public stable assets as well as verifying the updater signature.
$signatureName = "${name}.sig"
$expected = @{}
if ($version -eq '2.0.2') {
    $expected[$name] = '423d9a6d47b5cd4678d75e5a7eff892f3e53a180393a3070a236e19e557ac587'
    $expected[$signatureName] = 'bfd89305a4a3179dacabc944447300d5897c735a9e5363a9c23c73ff43ace495'
    $expected['latest.json'] = '42607779a51317f6123191c476412766d72efa70c4095ef59f2ba92c0171f74a'
} else {
    $expected[$name] = 'fcaa5d43f179443e904a0193e2a0f20faefd0d9a5c04bf315666ea81f39380cc'
    $expected[$signatureName] = '6e5768a4357cecbffeb062377f3cec8d6e90978615eadab5b584c4978ce20ff1'
    $expected['latest.json'] = 'f0fa7cf26774c5c4b62e8fdb44a6211bd6a89fbbee10160cc9f9b828a6a6bac4'
}
foreach ($asset in $expected.Keys) {
    $actual = (Get-FileHash (Join-Path $dir $asset) -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -cne $expected[$asset]) { throw "Public stable asset hash mismatch: $asset ($actual)" }
}
$feed = Get-Content -Raw (Join-Path $dir latest.json) | ConvertFrom-Json
$entry = $feed.platforms.'windows-x86_64'
$sig = (Get-Content -Raw "${setup}.sig").Trim()
if ($feed.version -cne $version -or $entry.signature -cne $sig -or
    $entry.url -cne "https://github.com/$repo/releases/download/v$version/$name") {
    throw 'Released stable manifest does not match its detached signature and expected asset'
}
[IO.File]::WriteAllBytes("${setup}.minisig", [Convert]::FromBase64String($sig))
$crate = Join-Path $PSScriptRoot 'verify'
cargo build --locked --release --manifest-path "$crate/Cargo.toml"
if ($LASTEXITCODE) { throw 'Failed to build offline verifier' }
$verify = Join-Path $crate 'target/release/watchman-verify-release.exe'
& $verify $setup "${setup}.minisig"
if ($LASTEXITCODE) { throw 'Released stable installer is not trusted by the pinned v1.x key' }
$pe = [Diagnostics.FileVersionInfo]::GetVersionInfo($setup)
if ($pe.ProductVersion -cne $version) { throw 'Released stable installer PE version mismatch' }
$installPath = if ($NonDefaultPath) { "$env:ProgramFiles\Watchman Acceptance" } else { "$env:ProgramFiles\Watchman" }
$argsLine = if ($NonDefaultPath) { "/S /D=$installPath" } else { '/S' }
$p = Start-Process $setup -WindowStyle Hidden -ArgumentList $argsLine -Wait -PassThru
if ($p.ExitCode -ne 0) { throw "stable install failed: $($p.ExitCode)" }
$entries = @(Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*',
    'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*' |
    Where-Object { $_.DisplayName -eq 'Watchman' })
if ($entries.Count -ne 1 -or $entries[0].DisplayVersion -ne $version -or $entries[0].Publisher -cne 'Noman Dhoni') {
    throw 'Unexpected stable Watchman machine uninstall registration or publisher'
}
if ($entries[0].InstallLocation.Trim('"') -ne $installPath) { throw 'Custom stable path was not used' }
$app = Join-Path (Split-Path $entries[0].UninstallString.Trim('"')) 'watchman.exe'
if (!(Test-Path $app)) { throw 'Released stable executable is missing from its install path' }
$key = Get-Item 'HKLM:\SOFTWARE\Noman Dhoni\Watchman'
try { if ($key.GetValue('') -ne $installPath) { throw 'stable publisher install-location key mismatch' } }
finally { $key.Close() }
$entries | Format-List PSPath, DisplayVersion, Publisher, InstallLocation, UninstallString
exit 0
