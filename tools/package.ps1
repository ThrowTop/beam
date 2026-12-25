<#
.SYNOPSIS
Makes the two files of a release in build/package: the app, and what the LGPL asks for (the source of
hyperdht-cpp and beam's object files, to link beam with a changed hyperdht-cpp).
#>
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$work = "$root/build/release/.work"
$repos = 'C:/custom/repos'
$version = [regex]::Match((Get-Content -Raw "$root/CMakeLists.txt"), 'project\(beam VERSION ([\d.]+)').Groups[1].Value
if (git -C "$repos/hyperdht-cpp" status --porcelain) { throw 'hyperdht-cpp has changes that are not committed.' }
& "$root/dev.ps1"

$stage = Join-Path ([IO.Path]::GetTempPath()) "beam-package-$PID"
$app = "$stage/app"; $lgpl = "$stage/lgpl"; $out = "$root/build/package"
New-Item -ItemType Directory -Force $app, "$lgpl/beam", "$lgpl/beam-app", "$lgpl/lib", $out | Out-Null

$parts = @(
    @("hyperdht-cpp, changed (LGPL-3.0). Its source and what is needed to relink beam: beam-$version-lgpl.zip, in the same release", 'hyperdht-cpp/LICENSE'),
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
beam $version contains the software below. You may change hyperdht-cpp for your own use, link beam with
your version, and reverse engineer beam to debug such changes.

"@
foreach ($part in $parts) {
    $file = [IO.Path]::IsPathRooted($part[1]) ? $part[1] : "$repos/$($part[1])"
    $text += "`n$('=' * 100)`n$($part[0])`n$('=' * 100)`n`n" + (Get-Content -Raw $file).Trim() + "`n"
}
[IO.File]::WriteAllText("$app/LICENSES.txt", $text)
Copy-Item "$root/build/release/beam-app.exe", "$root/build/release/beam.exe" $app

# The source, with the exact versions of what it builds on.
$source = "$lgpl/hyperdht-cpp"
foreach ($module in '', 'deps/libudx', 'deps/libuv', 'deps/libsodium') {
    New-Item -ItemType Directory -Force "$source/$module" | Out-Null
    git -C "$repos/hyperdht-cpp/$module" archive -o "$stage/source.tar" HEAD -- . ':(exclude)examples'  # Examples have symbolic links.
    if ($LASTEXITCODE -ne 0) { throw "git archive failed: $module" }
    & "$env:SystemRoot/System32/tar.exe" -xf "$stage/source.tar" -C "$source/$module"
    if ($LASTEXITCODE -ne 0) { throw "tar failed: $module" }
}
foreach ($name in 'main', 'model', 'shell', 'menus', 'tray', 'window', 'drop') { Copy-Item "$work/CMakeFiles/beam-app.dir/src/app/$name.cpp.obj" "$lgpl/beam-app" }
Copy-Item "$work/CMakeFiles/beam-app.dir/generated/*.rc.res" "$lgpl/beam-app" -Exclude 'beam-app.rc.res'
Copy-Item "$work/CMakeFiles/beam.dir/src/main.cpp.obj", "$work/CMakeFiles/beam.dir/generated/beam.rc.res" "$lgpl/beam"
$libraries = 'beam_core', 'hyperdht/hyperdht', 'hyperdht/udx', 'hyperdht/sodium_vendored', 'hyperdht/deps/libuv/libuv', 'libdatachannel/datachannel-static',
    'libdatachannel/deps/usrsctp/usrsctplib/usrsctp', 'mbedtls/library/mbedtls', 'mbedtls/library/mbedx509', 'mbedtls/library/mbedcrypto',
    'mbedtls/3rdparty/everest/everest', 'mbedtls/3rdparty/p256-m/p256m', 'libdatachannel/deps/libjuice/juice-static'
foreach ($library in $libraries) { Copy-Item "$work/$library.lib" "$lgpl/lib" }
Copy-Item "$app/LICENSES.txt" $lgpl
$link = 'clang++ -O3 -fuse-ld=lld -Xclang --dependent-lib=libcmt -nostartfiles -nostdlib'
$libs = (($libraries | ForEach-Object { "lib\$(Split-Path $_ -Leaf).lib" }) + (('dbghelp userenv psapi iphlpapi ws2_32 bcrypt crypt32 dnsapi winhttp dwmapi ' +
    'uxtheme advapi32 gdi32 shell32 ole32 oleaut32 user32 uuid kernel32 oldnames') -split ' ' | ForEach-Object { "-l$_" })) -join ' '
[IO.File]::WriteAllText("$lgpl/relink.cmd", @"
@rem Links beam again, with the libraries in lib. Needs LLVM and the Windows SDK. To use a changed hyperdht-cpp:
@rem   cmake -S hyperdht-cpp -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_POLICY_DEFAULT_CMP0091=NEW -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DHYPERDHT_BUILD_TESTS=OFF
@rem   cmake --build build
@rem and copy the new hyperdht.lib over lib\hyperdht.lib first.
cd /d "%~dp0"
$link beam\main.cpp.obj beam\beam.rc.res $libs -Xlinker /subsystem:console -o beam.exe || exit /b 1
$link $((Get-ChildItem "$lgpl/beam-app" | ForEach-Object { "beam-app\$($_.Name)" }) -join ' ') $libs -Xlinker /subsystem:windows -Xlinker /entry:mainCRTStartup -o beam-app.exe
"@.Replace("`r`n", "`n").Replace("`n", "`r`n"))

Compress-Archive -Force "$app/*" "$out/beam-$version-windows-x64.zip"
Compress-Archive -Force "$lgpl/*" "$out/beam-$version-lgpl.zip"
Remove-Item -Recurse -Force $stage
Get-ChildItem $out | Select-Object Name, Length
