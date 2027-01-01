# Builds the Steam Frame OpenXR compatibility layer (runtime/frame-compat/)
# for Android arm64-v8a and writes
#   out/frame/frame-compat/libaxrb_frame_compat.so
#   out/frame/frame-compat/axrb_frame_compat.json
# The .so goes into the APK's lib/arm64-v8a/, the manifest into
# assets/openxr/1/api_layers/implicit.d/.
#
# -HostTests additionally builds the x86_64 Linux variant in WSL and runs the
# Monado tests (runtime/frame-compat/tests/run_tests.sh).
param(
    [string]$Ndk,
    [string]$Sdk = "$env:LOCALAPPDATA\Android\Sdk",
    [int]$AndroidApi = 29,
    [switch]$HostTests,
    [string]$WslDistro = 'Ubuntu'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$src = Join-Path $root 'runtime/frame-compat'
$headers = Join-Path $root 'build/host/_deps/openxr_headers-src/include'
$out = Join-Path $root 'out/frame/frame-compat'

if (!(Test-Path -LiteralPath (Join-Path $headers 'openxr/openxr_loader_negotiation.h'))) {
    throw "OpenXR headers not found at $headers (configure the host build first; it fetches them)."
}
if (!$Ndk) {
    if ($env:ANDROID_NDK_HOME -and (Test-Path -LiteralPath $env:ANDROID_NDK_HOME)) { $Ndk = $env:ANDROID_NDK_HOME }
    elseif (Test-Path -LiteralPath (Join-Path $Sdk 'ndk/29.0.14206865')) { $Ndk = Join-Path $Sdk 'ndk/29.0.14206865' }
    else {
        $candidate = Get-ChildItem -LiteralPath (Join-Path $Sdk 'ndk') -Directory -ErrorAction SilentlyContinue |
            Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
        if ($candidate) { $Ndk = $candidate.FullName }
    }
}
$bin = Join-Path $Ndk 'toolchains/llvm/prebuilt/windows-x86_64/bin'
$clang = Join-Path $bin 'clang.exe'
if (!$Ndk -or !(Test-Path -LiteralPath $clang)) { throw "Android NDK not found (pass -Ndk). Looked for $clang" }
$readelf = Join-Path $bin 'llvm-readelf.exe'
$strip = Join-Path $bin 'llvm-strip.exe'

New-Item -ItemType Directory -Force $out | Out-Null
$so = Join-Path $out 'libaxrb_frame_compat.so'
# Plain C, no C++ runtime: nothing to clash with the game's libc++_shared.so.
$clangArgs = @(
    "--target=aarch64-linux-android$AndroidApi", '-std=c11', '-O2', '-fPIC', '-shared',
    '-fvisibility=hidden', '-fstack-protector-strong', '-D_FORTIFY_SOURCE=2',
    '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror=implicit-function-declaration',
    "-I$headers",
    '-Wl,--no-undefined', '-Wl,-z,noexecstack', '-Wl,-z,relro', '-Wl,-z,now', '-Wl,--build-id=sha1',
    '-Wl,-z,max-page-size=16384',
    "-Wl,--version-script=$(Join-Path $src 'exports.map')",
    '-Wl,-soname,libaxrb_frame_compat.so',
    '-o', $so, (Join-Path $src 'frame_compat.c'), '-llog'
)
& $clang @clangArgs
if ($LASTEXITCODE -ne 0) { throw 'clang failed for libaxrb_frame_compat.so' }
& $strip --strip-unneeded $so
if ($LASTEXITCODE -ne 0) { throw 'llvm-strip failed' }
Copy-Item -LiteralPath (Join-Path $src 'manifest/android/axrb_frame_compat.json') -Destination (Join-Path $out 'axrb_frame_compat.json') -Force

# Sanity checks: arm64, only system libraries, the negotiation entry point exported.
$header = & $readelf -h $so | Out-String
if ($header -notmatch 'Machine:\s+AArch64') { throw "Not an AArch64 ELF: $so" }
$needed = @(& $readelf -d $so | Select-String 'NEEDED' | ForEach-Object { if ($_ -match '\[(.+)\]') { $Matches[1] } })
$unexpected = @($needed | Where-Object { $_ -notin @('libc.so', 'libm.so', 'libdl.so', 'liblog.so') })
if ($unexpected.Count -gt 0) { throw "Unexpected NEEDED entries: $($unexpected -join ', ')" }
$exports = @(& $readelf --dyn-syms -W $so | Select-String ' GLOBAL ' | Where-Object { $_ -notmatch ' UND ' } |
    ForEach-Object { ($_ -split '\s+')[-1] })
if ($exports -notcontains 'xrNegotiateLoaderApiLayerInterface') { throw 'xrNegotiateLoaderApiLayerInterface is not exported' }
Write-Host "Built $so"
Write-Host "  NEEDED:  $($needed -join ', ')"
Write-Host "  exports: $($exports -join ', ')"
Write-Host "Manifest: $(Join-Path $out 'axrb_frame_compat.json')"

if ($HostTests) {
    $wslRoot = (& wsl.exe -d $WslDistro -- wslpath -a ($root -replace '\\', '/')).Trim()
    & wsl.exe -d $WslDistro -- bash "$wslRoot/runtime/frame-compat/tests/run_tests.sh"
    if ($LASTEXITCODE -ne 0) { throw 'Host tests failed' }
}
