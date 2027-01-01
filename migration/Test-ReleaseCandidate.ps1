#requires -Version 7.0
# Verify the real bundle without running it. Exercise a recompiled copy of
# its NSIS script with the registry and install target redirected to fixtures.
[CmdletBinding()]
param([string]$StableReleaseFolder, [switch]$UsePublishedBaseline, [switch]$IncludeOlderReleases)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$stage = (Resolve-Path "$PSScriptRoot/../builds/staged").Path
$tauri = (Resolve-Path "$PSScriptRoot/../src-tauri").Path
$render = Join-Path $tauri 'target/release/nsis/x64'
$version = (Get-Content "$tauri/native-package.json" -Raw | ConvertFrom-Json).version
if ($version -cne '2.0.3') { throw 'Expected stable Watchman 2.0.3' }
$native = (Resolve-Path "$PSScriptRoot/../builds/native").Path
$setup = Join-Path $stage "Watchman_$($version)_x64-setup.exe"
$installed = Join-Path $env:ProgramFiles 'Watchman'
$id = 'WatchmanFixture-' + [guid]::NewGuid().ToString('N')
$temp = Join-Path $stage $id
$app = Join-Path $temp 'Watchman'
$regPath = "Software\$id"
$arp = 'Uninstall\Watchman'
$oldMaker = 'Noman Dhoni\Watchman'
$maker = 'Dhoni Labs\Watchman'
New-Item -Path $app -ItemType Directory | Out-Null
if ($UsePublishedBaseline) {
    # A clean runner has no Watchman installation. Never install the old release.
    if (!$StableReleaseFolder) {
        $StableReleaseFolder = $temp
        $name = 'Watchman_2.0.2_x64-setup.exe'
        $url = "https://github.com/rayhan138/Watchman/releases/download/v2.0.2/$name"
        Invoke-WebRequest $url -OutFile "$temp/$name"
        Invoke-WebRequest "$url.sig" -OutFile "$temp/$name.sig"
        [IO.File]::WriteAllBytes("$temp/old.minisig", [Convert]::FromBase64String((Get-Content "$temp/$name.sig" -Raw)))
    }
} else {
    $entry = Get-ItemProperty 'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Watchman'
    $supported = @('2.0.2','2.0.3-rc.1') + @(1..16 | ForEach-Object { "2.0.3-test.$_" })
    if ($entry.DisplayVersion -notin $supported -or $entry.InstallLocation -ne ('"' + $installed + '"')) {
        throw 'Expected a default 2.0.2, 2.0.3-rc.1 or test.1 through test.16 installation. Use -UsePublishedBaseline on a clean PC.'
    }
}
if ($StableReleaseFolder) {
    # Check the public updater's signature and extract its application without
    # ever launching the archived installer or the extracted executable.
    $stable = Join-Path $StableReleaseFolder 'Watchman_2.0.2_x64-setup.exe'
    if ((Get-FileHash $stable).Hash -cne '423D9A6D47B5CD4678D75E5A7EFF892F3E53A180393A3070A236E19E557AC587') {
        throw 'Unexpected Watchman 2.0.2 artifact'
    }
    & "$tauri/watchman-verify-release.exe" $stable (Join-Path $StableReleaseFolder 'old.minisig')
    & "$env:ProgramFiles/7-Zip/7z.exe" e $stable "-o$temp\stable" -y watchman.exe | Out-Null
    $previous = Get-Item "$temp/stable/watchman.exe"
    if ($previous.VersionInfo.ProductVersion -cne '2.0.2' -or $previous.VersionInfo.CompanyName -cne 'Noman Dhoni') {
        throw 'Unexpected stable baseline'
    }
    if ($UsePublishedBaseline) {
        $installed = $previous.DirectoryName
        $entry = @{ DisplayVersion = '2.0.2' }
    }
}
$original = (Get-FileHash "$installed/watchman.exe").Hash
& "$env:ProgramFiles/7-Zip/7z.exe" e $setup "-o$temp\payload" -y watchman.exe watchman-verify-release.exe | Out-Null
foreach ($name in 'watchman.exe','watchman-verify-release.exe') {
    $binary = if ($name -eq 'watchman.exe') { "$native/Release/$name" } else { "$tauri/$name" }
    if ((Get-FileHash "$temp/payload/$name").Hash -ne (Get-FileHash $binary).Hash) { throw "Bundle mismatch: $name" }
}
Copy-Item "$render/*.nsh" -Destination $temp
$script = Get-Content "$render/installer.nsi" -Raw
if (!$script.Contains('!define VERSION "' + $version + '"')) { throw 'Rebuild the selected installer before running this test' }
# Prevent all shell integration and application launches, including on clean installs.
$script = $script.Replace('$SMPROGRAMS', "$temp\StartMenu").Replace('$DESKTOP', "$temp\Desktop")
$script = $script -replace '(?m)^[ \t]*nsis_tauri_utils::RunAsUser .*$', '  Abort'
$script = $script.Replace('!define BUNDLEID "app.blinkeye.watchman"', ('!define BUNDLEID "' + $id + '"'))
if ($script -match 'RunAsUser|\$SMPROGRAMS|\$DESKTOP|app\.blinkeye\.watchman') { throw 'Unredirected shell integration' }
New-Item -ItemType Directory -Path "$temp\StartMenu","$temp\Desktop" | Out-Null
$script = $script.Replace('!define INSTALLMODE "perMachine"', '!define INSTALLMODE "currentUser"')
$script = $script.Replace('Software\Microsoft\Windows\CurrentVersion\Uninstall\', "$regPath\Uninstall\")
$script = $script.Replace('!define MANUKEY "Software\', ('!define MANUKEY "' + $regPath + '\'))
$script = $script.Replace((Resolve-Path "$tauri/upgrade.nsh").Path, "$temp\fixture.nsh")
# Never launch an app from an elevated test, or use the production registry.
foreach ($expected in @('!define INSTALLMODE "currentUser"',('!define MANUKEY "' + $regPath),
    ('!define UNINSTKEY "' + $regPath),('!include "' + $temp + '\fixture.nsh"'),'Call CheckWatchmanTarget')) {
    if (!$script.Contains($expected)) { throw "Missing fixture redirection: $expected" }
}
$hooks = Get-Content "$tauri/upgrade.nsh" -Raw
$hooks = $hooks.Replace("Software\$oldMaker", "$regPath\$oldMaker")
$hooks = $hooks.Replace('Software\blinkeye\Watchman', "$regPath\blinkeye\Watchman")
if ($hooks.Contains("Software\$oldMaker") -or !$hooks.Contains('!define WATCHMAN_OLD_KEY "' + "$regPath\$oldMaker" + '"')) {
    throw 'Unredirected legacy publisher key'
}
$hooks = $hooks.Replace('FindProcess "watchman.exe"', ('FindProcess "' + $id + '.exe"'))
$hooks = $hooks.Replace('$PROGRAMFILES64\Watchman', $app)
$hooks = $hooks.Replace('FindWindow $1 "WatchmanWindowClass"', 'IfFileExists "$INSTDIR\busy.flag" still_running 0' + [Environment]::NewLine + '  FindWindow $1 "' + $id + '"')
if (!$hooks.Contains('StrCpy $INSTDIR "' + $app + '"') -or $hooks.Contains('$PROGRAMFILES64')) { throw 'Unredirected install directory' }
Set-Content "$temp/fixture.nsh" $hooks -Encoding utf8BOM
Set-Content "$temp/fixture.nsi" $script -Encoding utf8BOM
& "$env:LOCALAPPDATA/tauri/NSIS/makensis.exe" /V2 "$temp/fixture.nsi" *> "$temp/compile.log"
function Test-FixtureSetup([string]$case, [int]$expectedCode) {
    $p = Start-Process -FilePath "$temp/nsis-output.exe" -ArgumentList "/S /D=$temp\unexpected" -WindowStyle Hidden -PassThru
    if (!$p.WaitForExit(30000)) { throw "Timed out in $case" }
    if ($p.ExitCode -ne $expectedCode) { throw "$case returned $($p.ExitCode), expected $expectedCode" }
    if (Test-Path "$temp/unexpected") { throw 'Alternative directory created' }
    Write-Output "$case passed ($expectedCode)"
}

$hive = [Microsoft.Win32.Registry]::CurrentUser
$fixture = $hive.CreateSubKey($regPath, $true, [Microsoft.Win32.RegistryOptions]::Volatile)
try {
    $uninstall = $fixture.CreateSubKey($arp, $true, [Microsoft.Win32.RegistryOptions]::Volatile)
    $publisher = $fixture.CreateSubKey($maker, $true, [Microsoft.Win32.RegistryOptions]::Volatile)
    $legacy = $fixture.CreateSubKey($oldMaker, $true, [Microsoft.Win32.RegistryOptions]::Volatile)
    # This branch must start with a missing install directory in the fixture.
    Remove-Item -LiteralPath $app
    Test-FixtureSetup 'Clean install in disposable folder' 0
    if ($uninstall.GetValue('DisplayVersion') -ne $version -or
        $publisher.GetValue('') -ne $app -or !(Test-Path "$app\uninstall.exe") -or
        (Get-FileHash "$app/watchman.exe").Hash -ne (Get-FileHash "$temp/payload/watchman.exe").Hash) {
        throw 'Clean installation failed to register Watchman 2.0.3'
    }
    $publisher.DeleteValue('')
    $legacy.SetValue('', $app)
    $legacy.SetValue('Unrelated', 'retain')
    if (!$UsePublishedBaseline) {
        foreach ($field in 'DisplayName','DisplayVersion','Publisher','MainBinaryName','UninstallString','InstallLocation') {
            $uninstall.SetValue($field, $entry.$field.Replace($installed, $app))
        }
    }
    $uninstall.SetValue('Publisher', 'Noman Dhoni')
    $uninstall.SetValue('DisplayVersion', '2.0.1')
    Test-FixtureSetup 'File and registry version mismatch' 10
    $uninstall.SetValue('DisplayVersion', '2.0.4')
    # The clean fixture already supplied a matching uninstaller and verifier.
    $files = if ($UsePublishedBaseline) { 'watchman.exe' } else { 'watchman.exe','uninstall.exe','watchman-verify-release.exe' }
    foreach ($name in $files) {
        Copy-Item -LiteralPath "$installed/$name" -Destination $app -Force
    }
    Test-FixtureSetup 'Downgrade refused' 10
    $uninstall.SetValue('DisplayVersion', '2.0.3')
    Test-FixtureSetup 'Stable release protected' 10
    $uninstall.SetValue('DisplayVersion', $entry.DisplayVersion)
    $uninstall.SetValue('Publisher', 'Unexpected publisher')
    Test-FixtureSetup 'Another publisher' 10
    $uninstall.SetValue('Publisher', 'Noman Dhoni')
    $legacy.SetValue('', "$temp\unexpected")
    Test-FixtureSetup 'Mismatched legacy folder' 10
    $legacy.SetValue('', $app)
    $publisher.SetValue('', "$temp\unexpected")
    Test-FixtureSetup 'Conflicting new publisher folder' 10
    $publisher.DeleteValue('')
    New-Item "$app/busy.flag" -ItemType File | Out-Null
    Test-FixtureSetup 'Running app' 11
    Remove-Item -LiteralPath "$app/busy.flag"
    if ((Get-FileHash "$app/watchman.exe").Hash -ne $original) { throw 'Refusal modified the original' }
    if ($StableReleaseFolder) {
        $uninstall.SetValue('DisplayVersion', '2.0.2')
        Copy-Item -LiteralPath $previous.FullName -Destination $app -Force
    }
    Test-FixtureSetup "Upgrade from Noman Dhoni $($uninstall.GetValue('DisplayVersion')) to Dhoni Labs" 0
    if ($uninstall.GetValue('Publisher') -cne 'Dhoni Labs' -or $publisher.GetValue('') -ne $app -or
        $null -ne $legacy.GetValue('') -or $legacy.GetValue('Unrelated') -ne 'retain') {
        throw 'Publisher migration did not preserve the expected values'
    }
    # Model an already-renamed installation using the real baseline binary.
    $uninstall.SetValue('DisplayVersion', $entry.DisplayVersion)
    Copy-Item -LiteralPath "$installed/watchman.exe" -Destination $app -Force
    Test-FixtureSetup "Upgrade with existing Dhoni Labs $($entry.DisplayVersion) registration" 0
    if ($uninstall.GetValue('DisplayVersion') -ne $version -or
        $uninstall.GetValue('InstallLocation') -ne ('"' + $app + '"') -or
        $uninstall.GetValue('UninstallString') -ne ('"' + $app + '\uninstall.exe"') -or
        $publisher.GetValue('') -ne $app -or $fixture.OpenSubKey('Uninstall').SubKeyCount -ne 1) {
        throw 'Installation registration changed unexpectedly'
    }
    Test-FixtureSetup 'Repeat installation' 10
    foreach ($name in 'watchman.exe','watchman-verify-release.exe') {
        if ((Get-FileHash "$app/$name").Hash -ne (Get-FileHash "$temp/payload/$name").Hash) {
            throw "Installed payload differs from public-facing test bundle: $name"
        }
    }
    if ((Get-FileHash "$installed/watchman.exe").Hash -ne $original) { throw 'Baseline changed during test' }
    # Test real historical payloads without starting old programs. The fixture
    # only writes under its own folder and volatile registry key.
    if ($IncludeOlderReleases) {
        $classic = $fixture.CreateSubKey('blinkeye\Watchman', $true, [Microsoft.Win32.RegistryOptions]::Volatile)
        try {
            foreach ($older in '1.0.5','2.0.0','2.0.1') {
                $archive = "Watchman_$($older)_x64-setup.exe"
                $source = "https://github.com/rayhan138/Watchman/releases/download/v$older/$archive"
                $old = "$temp/$archive"
                Invoke-WebRequest $source -OutFile $old
                Invoke-WebRequest "$source.sig" -OutFile "$old.sig"
                [IO.File]::WriteAllBytes("$old.minisig", [Convert]::FromBase64String((Get-Content "$old.sig" -Raw)))
                & "$tauri/watchman-verify-release.exe" $old "$old.minisig"
                & "$env:ProgramFiles/7-Zip/7z.exe" e $old "-o$temp/$older" -y watchman.exe | Out-Null
                $exe = Get-Item "$temp/$older/watchman.exe"
                if ($exe.VersionInfo.ProductVersion -cne $older) { throw 'Wrong old payload version' }
                $custom = Join-Path $temp "Custom Watchman $older"
                New-Item -Path $custom -ItemType Directory | Out-Null
                Copy-Item $exe.FullName "$custom/watchman.exe"
                Copy-Item "$app/uninstall.exe" $custom
                $publisher.DeleteValue('')
                if ($older -eq '2.0.1') {
                    $uninstall.SetValue('Publisher','Noman Dhoni')
                    $legacy.SetValue('', $custom)
                } else {
                    $uninstall.SetValue('Publisher','blinkeye')
                    $classic.SetValue('', $custom)
                }
                $uninstall.SetValue('DisplayVersion',$older)
                $uninstall.SetValue('InstallLocation',('"' + $custom + '"'))
                $uninstall.SetValue('UninstallString',('"' + $custom + '\uninstall.exe"'))
                Test-FixtureSetup "Custom location upgrade from $older" 0
                if ($uninstall.GetValue('DisplayVersion') -ne $version -or $publisher.GetValue('') -ne $custom -or
                    $uninstall.GetValue('Publisher') -cne 'Dhoni Labs' -or
                    (Get-FileHash "$custom/watchman.exe").Hash -ne (Get-FileHash "$temp/payload/watchman.exe").Hash) {
                    throw "Upgrade from $older did not preserve the custom location"
                }
                $classic.DeleteValue('', $false)
            }
        } finally { $classic.Dispose() }
    }
    Write-Output 'Verified the installer payload, a single registration, the same path and an unchanged baseline.'
} finally {
    if ($legacy) { $legacy.Dispose() }
    if ($publisher) { $publisher.Dispose() }
    if ($uninstall) { $uninstall.Dispose() }
    $fixture.Dispose()
    $hive.DeleteSubKeyTree($regPath)
}
$resolved = (Resolve-Path -LiteralPath $temp).Path
if ((Split-Path $resolved -Parent) -eq $stage -and (Split-Path $resolved -Leaf) -ceq $id -and
    $id -cmatch '^WatchmanFixture-[0-9a-f]{32}$' -and !(Get-Item -LiteralPath $resolved).LinkType) {
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
