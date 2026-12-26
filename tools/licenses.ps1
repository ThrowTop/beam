<#
.SYNOPSIS
Writes assets/licenses.txt, which is built into beam.exe: the licenses of everything in it. Run it after a library changes.
#>
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$repos = (Test-Path "$root/deps") ? "$root/deps" : (Resolve-Path "$root/../../repos").Path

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
beam, https://github.com/ThrowTop/beam, and the software it contains.
To use your own version of hyperdht-cpp, change it in deps and build beam again.

"@
foreach ($part in $parts) {
    $file = [IO.Path]::IsPathRooted($part[1]) ? $part[1] : "$repos/$($part[1])"
    $text += "`n$('=' * 100)`n$($part[0])`n$('=' * 100)`n`n" + (Get-Content -Raw $file).Trim() + "`n"
}
[IO.File]::WriteAllText("$root/assets/licenses.txt", $text.Replace("`r`n", "`n"))
