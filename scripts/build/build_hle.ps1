# Builds AXRB's HLE runtime (docs/hle_runtime.md) and stages what the Windows
# launcher ships in out/hle:
#   bin/        axrb-container.exe and axrb-direct.exe
#   framework/  the Android framework for the desktop JVM and the DEX converter
#   guest/      the arm64 libraries that run beside a game's own
#   licenses/   the texts of what is built into them, for the installer
#   jdk/        the Java it runs on, made from the JDK it was built with
# openxr_loader.dll goes beside the programs in launcher/prepare-release.mjs.
# Needs Visual Studio 2022, CMake, Python, a JDK 21 and of the Android SDK the
# NDK 29.0.14206865, build-tools;35.0.0 and platforms;android-36.
param(
    [string]$BuildDirectory,
    [string]$Jdk,
    [string]$Sdk = "$env:LOCALAPPDATA/Android/Sdk"
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/../paths.ps1"
. "$PSScriptRoot/native_tools.ps1"
function Run([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe failed ($LASTEXITCODE)" }
}
if (!$BuildDirectory) { $BuildDirectory = Join-Path $AxrbRoot 'out/distribution/build-direct' }
$Jdk = Find-Jdk21 $Jdk
$ndk = Find-DirectNdk $Sdk
Write-Output "JDK $Jdk"
Write-Output "NDK $ndk"

& "$PSScriptRoot/direct_deps.ps1"
if (!$?) { throw 'The HLE runtime''s dependencies failed.' }

Run cmake @('-S', (Join-Path $AxrbRoot 'direct'), '-B', $BuildDirectory, '-G', 'Visual Studio 17 2022', '-A', 'x64',
    "-DAXRB_NDK=$ndk", "-DAXRB_JDK=$Jdk", '-DAXRB_OPENXR_RUNTIME_SO=', '-DAXRB_GPU_LAYER_DLL=', '-DAXRB_BUILD_LEGACY_BOOT=OFF')
Run cmake @('--build', $BuildDirectory, '--config', 'Release', '--target', 'axrb-direct', 'axrb-container', '--parallel')
Run python @((Join-Path $AxrbRoot 'direct/framework/build.py'), '--out', (Join-Path $BuildDirectory 'framework'), '--jdk', $Jdk, '--sdk', $Sdk)

$out = [IO.Path]::GetFullPath((Join-Path $AxrbRoot 'out'))
$stage = Join-Path $out 'hle.new'
$destination = Join-Path $out 'hle'
if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Force "$stage/bin", "$stage/framework/lib", "$stage/guest/lib64", "$stage/licenses" | Out-Null
foreach ($name in 'axrb-container.exe', 'axrb-direct.exe') { Copy-Item -LiteralPath (Join-Path $BuildDirectory "Release/$name") -Destination "$stage/bin" }
foreach ($name in 'framework.jar', 'framework-res.apk', 'java-base-patch.jar', 'axrb-converter.jar') { Copy-Item -LiteralPath (Join-Path $BuildDirectory "framework/$name") -Destination "$stage/framework" }
Copy-Item -Path (Join-Path $BuildDirectory 'framework/lib/*.jar') -Destination "$stage/framework/lib"
# The other libraries of guest/lib64 are for the ART-based mode: the HLE runtime has
# those on the host. Of AAudio and OpenSL ES only the output is there (hle/entry.cpp).
foreach ($name in 'libaxrb_libc.so', 'libaxrb_extra.so', 'libaxrb_nativeactivity.so', 'libaaudio.so', 'libOpenSLES.so') { Copy-Item -LiteralPath (Join-Path $BuildDirectory "guest/lib64/$name") -Destination "$stage/guest/lib64" }

$dex2jar = @(Get-ChildItem -LiteralPath (Join-Path $AxrbRoot 'third_party/dex2jar') -Directory -Filter 'dex-tools-*')
if ($dex2jar.Count -ne 1) { throw 'third_party/dex2jar must hold one release.' }
Copy-Item -LiteralPath (Join-Path $dex2jar[0].FullName 'LICENSE.txt') -Destination "$stage/licenses/dex2jar.txt"
Copy-Item -LiteralPath (Join-Path $dex2jar[0].FullName 'NOTICE.txt') -Destination "$stage/licenses/dex2jar-NOTICE.txt"
Copy-Item -LiteralPath (Join-Path $dex2jar[0].FullName 'lib/open-source-license.txt') -Destination "$stage/licenses/dex2jar-libraries.txt"
# java-base-patch.jar holds changed classes of this JDK (GPLv2 with the Classpath
# Exception), so their sources go along.
Run python @((Join-Path $PSScriptRoot 'openjdk_sources.py'), "$stage/framework/java-base-patch.jar", $Jdk, "$stage/licenses/openjdk")
# The jar fits no other version of Java, so the package brings this one along: every
# module but the JDK's tools. That is Temurin's JRE and jdk.random, which has the
# algorithm that java.util.random.RandomGenerator.getDefault() asks for.
$java = Join-Path $Jdk 'bin/java.exe'
$tools = 'attach', 'compiler', 'editpad', 'hotspot.agent', 'internal.ed', 'internal.jvmstat', 'internal.le', 'internal.opt', 'jartool', 'javadoc', 'jcmd',
    'jconsole', 'jdeps', 'jdi', 'jlink', 'jpackage', 'jshell', 'jstatd', 'unsupported.desktop' | ForEach-Object { "jdk.$_" }
$modules = @(& $java --list-modules | ForEach-Object { $_.Split('@')[0] } | Where-Object { $_ -notin $tools })
if ($LASTEXITCODE -ne 0) { throw "$java failed ($LASTEXITCODE)" }
Run (Join-Path $Jdk 'bin/jlink.exe') @('--module-path', (Join-Path $Jdk 'jmods'), '--add-modules', ($modules -join ','), '--strip-debug', '--no-header-files', '--no-man-pages',
    '--dedup-legal-notices=error-if-not-same-content', '--release-info', (Join-Path $Jdk 'release'), '--output', "$stage/jdk")
Run "$stage/jdk/bin/java.exe" @('-version')

Get-ChildItem -LiteralPath $stage -Recurse -File | ForEach-Object { '{0,10}  {1}' -f $_.Length, $_.FullName.Substring($stage.Length + 1) }
if (Test-Path -LiteralPath $destination) { Remove-Item -LiteralPath $destination -Recurse -Force }
Move-Item -LiteralPath $stage -Destination $destination
exit 0
