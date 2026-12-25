<#
.SYNOPSIS
Builds and tests beam. Needs clang, cmake (4.3+) and ninja on PATH, and python for the transfer test.

.EXAMPLE
./dev.ps1                  # build/release/beam.exe and beam-app.exe
./dev.ps1 -Task test       # file rules, then real transfers over the public DHT (about a minute)
#>
[CmdletBinding()]
param(
    [ValidateSet('build', 'test')] [string]$Task = 'build',
    [int]$SpeedMB = 512  # test: size of the speed measurement, 0 to skip it
)
$ErrorActionPreference = 'Stop'
$build = Join-Path $PSScriptRoot 'build/release'

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed ($LASTEXITCODE)." }
}

Push-Location $PSScriptRoot
try {
    if (-not (Test-Path "$build/.work/build.ninja")) { Invoke-Checked cmake @('--preset', 'release') }
    $targets = if ($Task -eq 'test') { 'beam', 'beam-app', 'beam-tests', 'beam-discovery-test' } else { 'beam', 'beam-app' }
    Invoke-Checked cmake (@('--build', '--preset', 'release', '--target') + $targets)
    if ($Task -eq 'test') {
        # They do not depend on each other, so they run together.
        $quick = Start-ThreadJob { & "$using:build/beam-tests.exe"; if ($LASTEXITCODE -ne 0) { throw 'beam-tests failed.' } }
        $found = Start-ThreadJob { & "$using:build/beam-discovery-test.exe"; if ($LASTEXITCODE -ne 0) { throw 'beam-discovery-test failed.' } }
        $work = Join-Path ([IO.Path]::GetTempPath()) "beam-test-$PID"
        New-Item -ItemType Directory $work | Out-Null
        try { Invoke-Checked python @('-I', '-X', 'utf8', 'tests/transfer_test.py', "$build/beam.exe", $work, "$SpeedMB") }
        finally {
            Remove-Item -Recurse -Force $work
            $quick, $found | Receive-Job -Wait -AutoRemoveJob
        }
    }
} finally { Pop-Location }
