<#
.SYNOPSIS
Builds and tests beam. Needs clang, cmake (4.3+) and ninja on PATH, and python for the transfer test.

.EXAMPLE
./dev.ps1 -Task deps       # once: gets the libraries into deps
./dev.ps1                  # build/release/beam.exe
./dev.ps1 -Task test       # file rules, then real transfers and shared folders over the public DHT (about a minute)
./dev.ps1 -Task fuzz       # shared folders and broken messages in a build that finds memory errors (about a minute)
#>
[CmdletBinding()]
param(
    [ValidateSet('build', 'test', 'fuzz', 'deps')] [string]$Task = 'build',
    [int]$SpeedMB = 512  # test: size of the speed measurement, 0 to skip it
)
$ErrorActionPreference = 'Stop'
$build = Join-Path $PSScriptRoot 'build/release'

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed ($LASTEXITCODE)." }
}

# Its three parts do not depend on each other.
function Start-FolderTests([string]$Build) {
    foreach ($part in 'normal', 'owners', 'readers') {
        Start-ThreadJob {
            $work = Join-Path ([IO.Path]::GetTempPath()) "beam-folder-test-$PID-$using:part"
            $lines = & "$using:Build/beam-folder-test.exe" $work $using:part
            $failed = $LASTEXITCODE -ne 0
            if ($failed) { $lines } else { "shared folders, $using:part`: passed" }
            # The junction goes first, and only the link: what it points to is in the work folder too.
            Get-ChildItem $work -Recurse -Force -Attributes ReparsePoint | ForEach-Object { [IO.Directory]::Delete($_.FullName) }
            Remove-Item -Recurse -Force $work
            if ($failed) { throw "beam-folder-test $using:part failed." }
        }
    }
}

function Start-NetworkTests([string]$Build) {
    foreach ($name in 'tunnel', 'clipboard', 'invite', 'rogue') {
        Start-ThreadJob {
            $lines = & "$using:Build/beam-$using:name-test.exe"
            if ($LASTEXITCODE -ne 0) { $lines; throw "beam-$using:name-test failed." }
            $lines[-1]
        }
    }
}

Push-Location $PSScriptRoot
try {
    if ($Task -eq 'deps') {
        $libraries = @(
            @('hyperdht-cpp', 'https://github.com/jjacke13/hyperdht-cpp', 'd228d0850da66fcfbd3f8a0a55371b181b7cbd6c'),
            @('libdatachannel', 'https://github.com/paullouisageneau/libdatachannel', 'af4d275e6a61ba3da7ed83dec8d2edb63f51a2bc'),
            @('mbedtls', 'https://github.com/Mbed-TLS/mbedtls', '82e69999f91126589a28b70dd75b69fbcabe2711'))
        foreach ($library in $libraries) {
            $name, $url, $commit = $library
            if (Test-Path "deps/$name") { throw "deps/$name is there already. Delete it to get it again." }
            Invoke-Checked git @('init', '-q', "deps/$name")
            Invoke-Checked git @('-C', "deps/$name", 'config', 'core.autocrlf', 'false')
            Invoke-Checked git @('-C', "deps/$name", 'fetch', '-q', '--depth', '1', $url, $commit)
            Invoke-Checked git @('-C', "deps/$name", 'checkout', '-q', 'FETCH_HEAD')
            # Only libdatachannel's own submodules: theirs are for tests.
            Invoke-Checked git @('-c', 'core.longpaths=true', '-C', "deps/$name", 'submodule', 'update', '-q', '--init', '--depth', '1')
        }
        Invoke-Checked git @('-C', 'deps/hyperdht-cpp', 'apply', "$PSScriptRoot/cmake/hyperdht-cpp.patch")
        return
    }
    if ($Task -eq 'fuzz') {
        $build = Join-Path $PSScriptRoot 'build/checked'
        if (-not (Test-Path "$build/.work/build.ninja")) { Invoke-Checked cmake @('--preset', 'checked') }
        Invoke-Checked cmake @('--build', '--preset', 'checked', '--target', 'beam-tests', 'beam-folder-test', 'beam-tunnel-test', 'beam-clipboard-test', 'beam-invite-test', 'beam-rogue-test', 'beam-fuzz')
        Copy-Item (Join-Path (& clang -print-resource-dir) 'lib/windows/clang_rt.asan_dynamic-x86_64.dll') $build
        New-Item -ItemType Directory -Force "$build/corpus" | Out-Null  # Kept: every run starts from what the last ones found.
        $folders = Start-FolderTests $build
        $quick = Start-ThreadJob { & "$using:build/beam-tests.exe"; if ($LASTEXITCODE -ne 0) { throw 'beam-tests failed.' } }
        $network = Start-NetworkTests $build
        try { Invoke-Checked "$build/beam-fuzz.exe" @("$build/corpus", '-max_total_time=60', '-max_len=2000', '-verbosity=0', "-artifact_prefix=$build/") }
        finally { @($quick) + $network + $folders | Receive-Job -Wait -AutoRemoveJob }
        return
    }
    if (-not (Test-Path "$build/.work/build.ninja")) { Invoke-Checked cmake @('--preset', 'release') }
    $targets = if ($Task -eq 'test') { 'beam', 'beam-tests', 'beam-discovery-test', 'beam-folder-test', 'beam-menu-test', 'beam-tunnel-test', 'beam-clipboard-test', 'beam-invite-test', 'beam-rogue-test' } else { 'beam' }
    Invoke-Checked cmake (@('--build', '--preset', 'release', '--target') + $targets)
    if ($Task -eq 'test') {
        # They do not depend on each other, so they run together.
        $quick = Start-ThreadJob { & "$using:build/beam-tests.exe"; if ($LASTEXITCODE -ne 0) { throw 'beam-tests failed.' } }
        $found = Start-ThreadJob { & "$using:build/beam-discovery-test.exe"; if ($LASTEXITCODE -ne 0) { throw 'beam-discovery-test failed.' } }
        $menu = Start-ThreadJob {
            $work = Join-Path ([IO.Path]::GetTempPath()) "beam-menu-test-$PID"
            New-Item -ItemType Directory $work | Out-Null
            $lines = & "$using:build/beam-menu-test.exe" "$using:build/beam.exe" $work
            $failed = $LASTEXITCODE -ne 0
            Remove-Item -Recurse -Force $work
            if ($failed) { $lines; throw 'beam-menu-test failed.' }
            'right-click menu: passed'
        }
        $network = Start-NetworkTests $build
        $folders = Start-FolderTests $build
        $work = Join-Path ([IO.Path]::GetTempPath()) "beam-test-$PID"
        New-Item -ItemType Directory $work | Out-Null
        try { Invoke-Checked python @('-I', '-X', 'utf8', 'tests/transfer_test.py', "$build/beam.exe", $work, "$SpeedMB") }
        finally {
            Remove-Item -Recurse -Force $work
            @($quick, $found, $menu) + $network + $folders | Receive-Job -Wait -AutoRemoveJob
        }
    }
} finally { Pop-Location }
