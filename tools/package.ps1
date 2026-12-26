<#
.SYNOPSIS
Makes the files of a release in build/package: the zip with both programs and the licenses of everything in them, and the
signed update.txt that installed copies of beam look for. Without the key there is no update.txt.
#>
param([string]$Key = "$env:USERPROFILE/.beam-release/key")
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$repos = (Test-Path "$root/deps") ? "$root/deps" : (Resolve-Path "$root/../../repos").Path
$version = [regex]::Match((Get-Content -Raw "$root/CMakeLists.txt"), 'project\(beam VERSION ([\d.]+)').Groups[1].Value
& "$root/dev.ps1"

$stage = Join-Path ([IO.Path]::GetTempPath()) "beam-package-$PID"
$app = "$stage/app"; $out = "$root/build/package"
New-Item -ItemType Directory -Force $app, $out | Out-Null

$parts = @(
    @('beam', "$root/LICENSE"),
    @("hyperdht-cpp, changed (LGPL-3.0). Source: https://github.com/jjacke13/hyperdht-cpp with cmake/hyperdht-cpp.patch from beam's source", 'hyperdht-cpp/LICENSE'),
    @('The GNU GPL, which the LGPL refers to', 'libdatachannel/deps/json/LICENSES/GPL-3.0-only.txt'),
    @('libudx, https://github.com/holepunchto/libudx', 'hyperdht-cpp/deps/libudx/NOTICE'),
    @('libudx, the Apache License', 'hyperdht-cpp/deps/libudx/LICENSE'),
    @('libuv, https://github.com/libuv/libuv', 'hyperdht-cpp/deps/libuv/LICENSE'),
    @('libuv, parts by others', 'hyperdht-cpp/deps/libuv/LICENSE-extra'),
    @('libsodium, https://github.com/jedisct1/libsodium', 'hyperdht-cpp/deps/libsodium/LICENSE'),
    @('libdatachannel 0.25.0, unchanged, source: https://github.com/paullouisageneau/libdatachannel', 'libdatachannel/LICENSE'),
    @('libjuice, unchanged, source: https://github.com/paullouisageneau/libjuice', 'libdatachannel/deps/libjuice/LICENSE'),
    @('usrsctp, https://github.com/sctplab/usrsctp', 'libdatachannel/deps/usrsctp/LICENSE.md'),
    @('plog, https://github.com/SergiusTheBest/plog', 'libdatachannel/deps/plog/LICENSE'),
    @('JSON for Modern C++, https://github.com/nlohmann/json', 'libdatachannel/deps/json/LICENSE.MIT'),
    @('Mbed TLS 3.6, https://github.com/Mbed-TLS/mbedtls (used under the Apache License)', 'mbedtls/LICENSE'),
    @('Barlow, the font', "$root/assets/barlow-license.txt"))
$text = @"
beam $version, https://github.com/ThrowTop/beam (tag v$version), and the software it contains.
To use your own version of hyperdht-cpp, change it in deps and build beam again.

"@
foreach ($part in $parts) {
    $file = [IO.Path]::IsPathRooted($part[1]) ? $part[1] : "$repos/$($part[1])"
    $text += "`n$('=' * 100)`n$($part[0])`n$('=' * 100)`n`n" + (Get-Content -Raw $file).Trim() + "`n"
}
[IO.File]::WriteAllText("$app/LICENSES.txt", $text)
Copy-Item "$root/build/release/beam-app.exe", "$root/build/release/beam.exe" $app

Compress-Archive -Force "$app/*" "$out/beam-$version-windows-x64.zip"
Remove-Item -Recurse -Force $stage
Remove-Item -Force -ErrorAction Ignore "$out/update.txt"
if (Test-Path $Key) {
    cmake --build --preset release --target beam-sign
    $text = & "$root/build/release/beam-sign.exe" $Key $version "$out/beam-$version-windows-x64.zip"
    if ($LASTEXITCODE -ne 0) { throw 'The release could not be signed.' }
    [IO.File]::WriteAllText("$out/update.txt", ($text -join "`n") + "`n")
} else { Write-Warning "No key at ${Key}: this release cannot update installed copies." }
Get-ChildItem $out | Select-Object Name, Length
