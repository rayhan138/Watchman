#requires -Version 7.0
# Build only. No signing, setup, publication or changes to the installed app.
[CmdletBinding()]
param([switch]$ReuseBuildTools)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$root = (Resolve-Path "$PSScriptRoot/..").Path
$stage = Join-Path $root 'builds/staged'
$tauri = Join-Path $root 'src-tauri'
$native = Join-Path $root 'builds/native'
$template = Join-Path $root 'builds/installer-template.nsi'
$package = Get-Content "$tauri/native-package.json" -Raw | ConvertFrom-Json
$config = Get-Content "$tauri/tauri.conf.json" -Raw | ConvertFrom-Json
$version = $package.version
$bundleName = "Watchman_${version}_x64-setup.exe"
if ($version -cne '2.0.3-rc.1' -or $package.bundle.publisher -cne 'Dhoni Labs' -or $config.version -cne '1.0.5') {
    throw 'Unexpected candidate version, publisher or historical Tauri identity'
}
$issuer = (Get-Content "$root/native/packaging/watchman-production-public-key.txt" -Raw).Trim()
New-Item -ItemType Directory -Force $stage | Out-Null

$cli = (Get-Content "$root/package-lock.json" -Raw | ConvertFrom-Json -AsHashtable).packages.'node_modules/@tauri-apps/cli'.version
if ($cli -ne '2.10.1') { throw 'Review the installer template before moving to another CLI' }
if (!(Test-Path -LiteralPath $template)) {
    Invoke-WebRequest "https://raw.githubusercontent.com/tauri-apps/tauri/tauri-cli-v$cli/crates/tauri-bundler/src/bundle/windows/nsis/installer.nsi" -OutFile $template
}
if ((Get-FileHash $template).Hash -ne 'FE22026F68BDB3292FAB376756035496CE0A35E3D580E06EBAA6A28295916EB3') {
    throw 'Unexpected Tauri template'
}

# Retain Tauri's app identity, resource, uninstaller and registration logic.
# Check the target before copying files. Never kill a running monitor.
function Replace-TemplateBlock([string]$text, [string]$start, [string]$end, [string]$replacement) {
    $from = $text.IndexOf($start, [StringComparison]::Ordinal)
    if ($from -lt 0) { throw "Missing template marker $start" }
    $to = $text.IndexOf($end, $from + $start.Length, [StringComparison]::Ordinal)
    if ($to -lt 0) { throw "Missing template marker $end" }
    return $text.Substring(0, $from) + $replacement + [Environment]::NewLine + $text.Substring($to)
}
$nsi = Get-Content $template -Raw
$versionMarker = 'VIAddVersionKey "ProductName" "${PRODUCTNAME}"'
$nsi = $nsi.Replace($versionMarker, $versionMarker + [Environment]::NewLine + 'VIAddVersionKey "CompanyName" "${MANUFACTURER}"')
$nsi = Replace-TemplateBlock $nsi '; 1. Welcome Page' '; 6. Start menu shortcut page' @'
!define MUI_WELCOMEPAGE_TITLE "Install Watchman 2.0.3-rc.1"
!define MUI_WELCOMEPAGE_TEXT "This release candidate installs or updates Watchman for all users. Your history and preferences stay in place.$\r$\n$\r$\nYour 30-day trial starts on the first successful online check. Only production licenses work here. Test activations stay separate.$\r$\n$\r$\nClick Install to continue."
!define MUI_WELCOMEPAGE_NEXTBUTTON "Install"
!define MUI_PAGE_CUSTOMFUNCTION_PRE SkipIfPassive
!insertmacro MUI_PAGE_WELCOME
'@
$nsi = Replace-TemplateBlock $nsi '; Use show readme button' '; Show run app after installation.' ''
$nsi = Replace-TemplateBlock $nsi '  ${If} $INSTDIR == "${PLACEHOLDER_INSTALL_DIR}"' 'Section EarlyChecks' @'
  Call CheckWatchmanTarget
FunctionEnd

!insertmacro WATCHMAN_TEST_GUARD
'@
$nsi = Replace-TemplateBlock $nsi 'Section Install' '  ; Copy main executable' @'
Section Install
  !insertmacro NSIS_HOOK_PREINSTALL
  SetOutPath $INSTDIR
'@
$nsi = '!define WATCHMAN_ACTIVATION_SETUP' + [Environment]::NewLine + $nsi
Set-Content -LiteralPath "$tauri/upgrade.nsi" -Value $nsi -Encoding utf8NoBOM
Copy-Item "$root/native/watchman_shell.ico" "$tauri/watchman_shell.ico"

Push-Location $root
try {
    cmake -S native -B builds/native -A x64 -DBUILD_TESTING=ON -DWATCHMAN_BUILD_RUNTIME_SMOKE=ON
    cmake --build builds/native --config Release --target ALL_BUILD TrialMonitoringProbe --parallel 4
    ctest --test-dir builds/native -C Release --output-on-failure --timeout 45
    & "$native/Release/TrialMonitoringProbe.exe" "$native/trial-$([guid]::NewGuid())"
    $exe = Get-Item "$native/Release/Watchman.exe"
    if ($exe.VersionInfo.CompanyName -cne $package.bundle.publisher) { throw 'App publisher mismatch' }
    if ($exe.VersionInfo.ProductVersion -cne $version -or !$exe.VersionInfo.IsPreRelease) { throw 'Wrong app version' }
    $binary = [IO.File]::ReadAllBytes($exe.FullName)
    $ascii = [Text.Encoding]::ASCII.GetString($binary)
    $wide = [Text.Encoding]::Unicode.GetString($binary)
    if (!$ascii.Contains($issuer) -or !$ascii.Contains('watchman-production/') -or
        !$wide.Contains('watchman-production.rayhankhan138.workers.dev') -or
        !$wide.Contains('ActivationProduction') -or $ascii.Contains('watchman-staging') -or
        $wide.Contains('watchman-staging') -or $wide.Contains('CheckoutRehearsal16') -or
        $wide.Contains('ActivationStaging') -or $wide.Contains('sandbox.polar.sh')) {
        throw 'Production licensing isolation check failed'
    }
    # Build the installed signature verifier with the static runtime.
    $previousRustflags = $env:RUSTFLAGS
    try {
        $env:RUSTFLAGS = '-C target-feature=+crt-static'
        if (!$ReuseBuildTools) { cargo build --locked --release --manifest-path migration/verify/Cargo.toml }
    } finally { $env:RUSTFLAGS = $previousRustflags }
    New-Item "$tauri/target/release" -ItemType Directory -Force | Out-Null
    Copy-Item $exe.FullName "$tauri/target/release/watchman.exe"
    Copy-Item migration/verify/target/release/watchman-verify-release.exe "$tauri/"
    Copy-Item "$root/native/fonts/*-*.txt" "$tauri/"
    if (!$ReuseBuildTools) { npm.cmd ci --ignore-scripts --no-audit --no-fund --prefer-offline }
    if ((Get-Content node_modules/@tauri-apps/cli/package.json -Raw | ConvertFrom-Json).version -ne $cli) {
        throw 'Local Tauri CLI differs from the pinned release'
    }
    & ./node_modules/.bin/tauri.cmd bundle --config src-tauri/native-package.json --bundles nsis --no-sign --ci
} finally { Pop-Location }
$rendered = Get-Content "$tauri/target/release/nsis/x64/installer.nsi" -Raw
foreach ($item in @('!define PRODUCTNAME "Watchman"','!define MAINBINARYNAME "watchman"',
    '!define BUNDLEID "app.blinkeye.watchman"','!define MANUFACTURER "Dhoni Labs"',
    '!define INSTALLMODE "perMachine"','!define ALLOWDOWNGRADES "false"','!define ARCH "x64"',
    '!insertmacro WATCHMAN_TEST_GUARD','Call CheckWatchmanTarget')) {
    if (!$rendered.Contains($item)) { throw "Missing expected installer field $item" }
}
if ($rendered.Contains('MUI_PAGE_DIRECTORY') -or $rendered.Contains('PageReinstall')) { throw 'Unexpected install choices' }
$setup = Get-Item "$tauri/target/release/bundle/nsis/$bundleName"
if ($setup.VersionInfo.CompanyName -cne $package.bundle.publisher) { throw 'Installer publisher mismatch' }
if ($setup.VersionInfo.ProductVersion -cne $version) { throw 'Wrong installer version' }
Copy-Item $setup.FullName "$stage/$bundleName"
Get-FileHash "$stage/$bundleName" | Format-List
(Get-FileHash $exe.FullName).Hash | Set-Content "$stage/Watchman.exe.sha256"
