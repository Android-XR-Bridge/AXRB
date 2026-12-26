# Fetches the pinned third-party sources AXRB Direct builds against into
# third_party/ (gitignored): Digitalis and Dynarmic with AXRB's patches
# (direct/patches), mimalloc, zlib, the OpenXR headers and the Boost headers
# Dynarmic needs. Safe to rerun; existing checkouts must be at the pinned commits,
# and patches already applied are kept. The commits are those of direct_deps.sh.
# Changes made in third_party/dynarmic are never discarded unless -ResetDynarmic
# is given (and then they are saved to out/deps first).
param(
    # Makes third_party/dynarmic the pinned sources plus direct/patches again,
    # after saving what it held to out/deps/dynarmic-local-<time>.patch.
    [switch]$ResetDynarmic,
    # Fails, rather than warns, when third_party/dynarmic differs from the
    # pinned sources plus direct/patches.
    [switch]$Strict,
    # For tests/integration/test_direct_deps.ps1: another checkout root (its
    # third_party, direct/patches and out/deps), another Dynarmic, and nothing
    # but Dynarmic.
    [string]$Root,
    [string]$DynarmicUrl = 'https://github.com/lioncash/dynarmic.git',
    [string]$DynarmicCommit = 'a41c380246d3d9f9874f0f792d234dc0cc17c180',
    [switch]$DynarmicOnly
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/../paths.ps1"
if ($Root) { $AxrbRoot = $Root }
$boost = @{
    Url = 'https://archives.boost.io/release/1.84.0/source/boost_1_84_0.zip'
    Sha256 = 'cc77eb8ed25da4d596b25e77e4dbb6c5afaac9cddd00dc9ca947b6b268cc76a4'
}

function Run([string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe $($Arguments -join ' ') failed ($LASTEXITCODE)" }
}

$thirdParty = Join-Path $AxrbRoot 'third_party'
New-Item -ItemType Directory -Force $thirdParty | Out-Null

if (!$DynarmicOnly) {
foreach ($source in @(
        @{ Name = 'mimalloc'; Url = 'https://github.com/microsoft/mimalloc.git'; Commit = '8c532c32c3c96e5ba1f2283e032f69ead8add00f' }, # v2.1.7
        @{ Name = 'zlib'; Url = 'https://github.com/madler/zlib.git'; Commit = '51b7f2abdade71cd9bb0e7a373ef2610ec6f9daf' })) { # v1.3.1
    $checkout = Join-Path $thirdParty $source.Name
    if (!(Test-Path -LiteralPath (Join-Path $checkout '.git'))) {
        Run git @('-c', 'core.autocrlf=false', 'clone', '--filter=blob:none', '--no-checkout', $source.Url, $checkout)
        Run git @('-C', $checkout, '-c', 'core.autocrlf=false', 'checkout', '--detach', $source.Commit)
    }
    $at = ([string](& git -C $checkout rev-parse HEAD)).Trim()
    if ($at -ne $source.Commit) { throw "third_party/$($source.Name) is at $at; AXRB Direct needs $($source.Commit)." }
}

# The OpenXR headers, release 1.1.60: the version of the loader the launcher ships.
$openxr = Join-Path $thirdParty 'openxr-headers'
if (!(Test-Path -LiteralPath (Join-Path $openxr 'include/openxr/openxr.h'))) {
    $sdk = Join-Path $AxrbRoot "out/deps/openxr-sdk-$PID"
    try {
        Run git @('init', '--quiet', $sdk)
        Run git @('-C', $sdk, 'fetch', '--quiet', '--depth', '1', 'https://github.com/KhronosGroup/OpenXR-SDK.git', '64f2b37c8c6da3d83c9b4d11865ba1fb752cb8ec')
        Run git @('-C', $sdk, '-c', 'core.autocrlf=false', 'checkout', '--quiet', 'FETCH_HEAD', '--', 'include', 'LICENSE')
        New-Item -ItemType Directory -Force $openxr | Out-Null
        foreach ($name in 'LICENSE', 'include') { Copy-Item -LiteralPath (Join-Path $sdk $name) -Destination $openxr -Recurse -Force }
    } finally { Remove-Item -LiteralPath $sdk -Recurse -Force -ErrorAction SilentlyContinue }
}

# Digitalis's public ARM64 interpreter and lightweight JIT. The Windows adapter
# is built in direct/digitalis; the Android NativeBridge deployment is not used.
$digitalis = Join-Path $thirdParty 'digitalis'
$digitalisCommit = 'f5f1c90b17d0c1df9e9be41534c653a3e74bfc64'
if (!(Test-Path -LiteralPath (Join-Path $digitalis '.git'))) {
    Run git @('clone', '--filter=blob:none', '--no-checkout', 'https://github.com/DigitalisX64/platform_frameworks_libs_binary_translation.git', $digitalis)
    Run git @('-C', $digitalis, 'checkout', '--detach', $digitalisCommit)
}
if ((& git -C $digitalis rev-parse HEAD).Trim() -ne $digitalisCommit) {
    throw "third_party/digitalis must be at $digitalisCommit."
}
# Git says "patch failed" where a patch is not applied yet, as in every new
# checkout. Windows PowerShell 5.1 makes an error of a redirected message, and
# that error would end the script.
function DigitalisHas([string]$Patch) {
    $ErrorActionPreference = 'Continue'
    & git -C $digitalis apply --reverse --check --ignore-whitespace $Patch 2>$null
    return $LASTEXITCODE -eq 0
}
foreach ($patch in Get-ChildItem -LiteralPath (Join-Path $AxrbRoot 'direct/patches') -Filter 'digitalis-*.patch' | Sort-Object Name) {
    if (DigitalisHas $patch.FullName) { continue }
    Run git @('-C', $digitalis, 'apply', '--ignore-whitespace', $patch.FullName)
    Write-Output "Applied $($patch.Name)"
}
}

# Dynarmic. Its externals are vendored in its own tree, so no submodules.
$dynarmic = Join-Path $thirdParty 'dynarmic'
if (!(Test-Path -LiteralPath (Join-Path $dynarmic '.git'))) {
    Run git @('-c', 'core.autocrlf=false', 'clone', '--filter=blob:none', '--no-checkout', $dynarmicUrl, $dynarmic)
    Run git @('-C', $dynarmic, '-c', 'core.autocrlf=false', 'checkout', '--detach', $dynarmicCommit)
}
$head = (& git -C $dynarmic rev-parse HEAD).Trim()
if ($head -ne $dynarmicCommit) { throw "third_party/dynarmic is at $head; AXRB Direct needs $dynarmicCommit." }

# Later patches change lines that earlier ones added, so a patched tree cannot be
# checked or brought up to date patch by patch. Instead the patches are applied
# to the pinned sources in a scratch index, which proves that they apply before
# anything is touched and gives the tree they make. The working tree is then
# compared with that tree, and is only ever changed when what it holds is
# accounted for: the pinned sources, or what an earlier patch set made
# (recorded in .axrb-patches), with or without changes on top.
$dynarmicGitDir = ([string](& git -C $dynarmic rev-parse --absolute-git-dir)).Trim()
if ($LASTEXITCODE -ne 0) { throw 'third_party/dynarmic is not a git checkout.' }
$dynarmicWork = Join-Path $dynarmicGitDir "axrb-deps-$PID"

function DynarmicGit([string[]]$Arguments, [string]$Index) {
    $previous = $env:GIT_INDEX_FILE
    if ($Index) { $env:GIT_INDEX_FILE = $Index }
    try {
        $output = & git -C $dynarmic -c core.autocrlf=false -c core.safecrlf=false @Arguments
        if ($LASTEXITCODE -ne 0) { throw "git $($Arguments -join ' ') failed ($LASTEXITCODE) in third_party/dynarmic" }
        return $output
    } finally { $env:GIT_INDEX_FILE = $previous }
}

# The tree of the files in third_party/dynarmic as they are now. The index it is
# built in stays in .git so that unchanged files are not read again next time.
function DynarmicWorkingTree {
    $index = Join-Path $dynarmicGitDir 'axrb-worktree.index'
    if (!(Test-Path -LiteralPath $index)) { DynarmicGit @('read-tree', $dynarmicCommit) $index | Out-Null }
    DynarmicGit @('add', '-A', '--', '.', ':(exclude).axrb-patches') $index | Out-Null
    return ([string](DynarmicGit @('write-tree') $index)).Trim()
}

# Line endings aside: the patches are made and applied without regard to them.
function SameDynarmicTree([string]$Left, [string]$Right) {
    if ($Left -eq $Right) { return $true }
    & git -C $dynarmic -c core.autocrlf=false diff --quiet --ignore-cr-at-eol $Left $Right
    if ($LASTEXITCODE -gt 1) { throw "Could not compare the trees $Left and $Right in third_party/dynarmic." }
    return $LASTEXITCODE -eq 0
}

function DynarmicDiff([string]$From, [string]$To, [string]$File) {
    DynarmicGit @('diff', '--binary', '--full-index', '--no-color', '--no-ext-diff', '--no-textconv', '--no-renames', "--output=$File", $From, $To) | Out-Null
}

# Takes a working tree that holds exactly $From to $To. git apply checks the
# whole difference against the files before it writes any of them.
function MoveDynarmicTree([string]$From, [string]$To) {
    if ($From -ne $To) {
        $file = Join-Path $dynarmicWork 'move.patch'
        DynarmicDiff $From $To $file
        DynarmicGit @('apply', '--whitespace=nowarn', $file) | Out-Null
    }
    $now = DynarmicWorkingTree
    if ($now -ne $To) { throw "third_party/dynarmic holds tree $now after the update, not $To." }
}

function SaveDynarmicChanges([string]$Tree) {
    $directory = Join-Path $AxrbRoot 'out/deps'
    New-Item -ItemType Directory -Force $directory | Out-Null
    $file = Join-Path $directory "dynarmic-local-$((Get-Date).ToUniversalTime().ToString('yyyyMMdd-HHmmss')).patch"
    DynarmicDiff $dynarmicCommit $Tree $file
    return $file
}

# In name order, but the arm64 host backend builds on all the others.
$dynarmicPatches = @(Get-ChildItem -LiteralPath (Join-Path $AxrbRoot 'direct/patches') -Filter 'dynarmic-*.patch' | Sort-Object { $_.Name -eq 'dynarmic-arm64-host.patch' }, Name)
$dynarmicStamp = Join-Path $dynarmic '.axrb-patches'
$wantedSet = (($dynarmicPatches | ForEach-Object { "$($_.Name) $((Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash)" }) -join ';')
# The stamp: the patch set on its first line and, from this version of the
# script on, "tree <id>" on the second with the tree that set made.
$stampLines = @(if (Test-Path -LiteralPath $dynarmicStamp) { Get-Content -LiteralPath $dynarmicStamp | ForEach-Object { $_.Trim() } })
$hasStamp = $stampLines.Count -ge 1
$stampSet = if ($hasStamp) { $stampLines[0] } else { '' }
$stampTree = if ($stampLines.Count -ge 2 -and $stampLines[1] -match '^tree ([0-9a-f]{40,64})$') { $Matches[1] } else { '' }

New-Item -ItemType Directory -Force $dynarmicWork | Out-Null
try {
    $pinnedTree = ([string](DynarmicGit @('rev-parse', '--verify', "$dynarmicCommit^{tree}"))).Trim()
    $patchedIndex = Join-Path $dynarmicWork 'patched.index'
    DynarmicGit @('read-tree', $dynarmicCommit) $patchedIndex | Out-Null
    foreach ($patch in $dynarmicPatches) {
        try { DynarmicGit @('apply', '--cached', '--ignore-whitespace', '--whitespace=nowarn', $patch.FullName) $patchedIndex | Out-Null }
        catch { throw "$($patch.Name) does not apply to the pinned Dynarmic with the patches before it. third_party/dynarmic was not changed." }
    }
    $wantedTree = ([string](DynarmicGit @('write-tree') $patchedIndex)).Trim()
    $actualTree = DynarmicWorkingTree

    if ($stampTree) {
        # An unreachable tree can have been pruned since it was recorded.
        & git -C $dynarmic rev-parse --verify --quiet "$stampTree^{tree}" | Out-Null
        if ($LASTEXITCODE -ne 0) { $stampTree = '' }
    }

    $differences = {
        $lines = @(DynarmicGit @('diff', '--stat=120', '--ignore-cr-at-eol', '--no-color', '--no-renames', $wantedTree, $actualTree))
        if ($lines.Count -gt 25) { $lines = @($lines[0..22]) + '  ...' + $lines[-1] }
        $lines -join "`n"
    }
    $advice = 'Run direct/tools/hle/make_dynarmic_patch.py to put changes made there into direct/patches, or rerun direct_deps.ps1 with -ResetDynarmic to replace the tree (what it holds is saved to out/deps first).'

    if (SameDynarmicTree $actualTree $wantedTree) {
        # Up to date, whatever the stamp says.
    } elseif (SameDynarmicTree $actualTree $pinnedTree) {
        Write-Output 'Applying direct/patches to the pinned third_party/dynarmic'
        MoveDynarmicTree $actualTree $wantedTree
        $dynarmicPatches | ForEach-Object { Write-Output "Applied $($_.Name)" }
    } elseif ($stampTree -and (SameDynarmicTree $actualTree $stampTree)) {
        Write-Output 'Updating third_party/dynarmic from an earlier patch set (it holds no other changes)'
        MoveDynarmicTree $actualTree $wantedTree
    } elseif ($ResetDynarmic) {
        $saved = SaveDynarmicChanges $actualTree
        Write-Output "Replacing third_party/dynarmic with the pinned sources plus direct/patches. What it held, as a patch to the pinned sources: $saved"
        MoveDynarmicTree $actualTree $wantedTree
    } elseif ($hasStamp -and $stampSet -eq $wantedSet) {
        $message = "third_party/dynarmic differs from the pinned sources plus direct/patches (expected while changes there are not in a patch yet):`n$(& $differences)`n$advice"
        if ($Strict) { throw $message }
        Write-Warning $message
    } elseif ($stampTree) {
        # direct/patches changed under a tree with changes of its own: the
        # changes are tried on top of the new patch set, in an index first.
        # -Strict refuses here, before anything is written: failing after the
        # update would leave the new tree under the stamp of the old patch set.
        if ($Strict) { throw "direct/patches changed, and third_party/dynarmic holds changes that are not in direct/patches. It was not changed; rerun direct_deps.ps1 without -Strict to update it and keep those changes.`n$advice" }
        $saved = SaveDynarmicChanges $actualTree
        $local = Join-Path $dynarmicWork 'local.patch'
        DynarmicDiff $stampTree $actualTree $local
        $carriedIndex = Join-Path $dynarmicWork 'carried.index'
        DynarmicGit @('read-tree', $wantedTree) $carriedIndex | Out-Null
        try { DynarmicGit @('apply', '--cached', '--whitespace=nowarn', $local) $carriedIndex | Out-Null }
        catch { throw "direct/patches changed, and the changes made in third_party/dynarmic do not apply on top of the new patches. The tree was not changed; what it holds was saved as a patch to the pinned sources: $saved`n$advice" }
        $carriedTree = ([string](DynarmicGit @('write-tree') $carriedIndex)).Trim()
        Write-Output "Updating third_party/dynarmic to the changed direct/patches and keeping the changes made there (saved as well: $saved)"
        MoveDynarmicTree $actualTree $carriedTree
        Write-Warning "third_party/dynarmic still holds changes that are not in direct/patches. $advice"
    } else {
        throw "third_party/dynarmic is neither the pinned sources nor those plus direct/patches, and nothing records which patches it was made from, so it was not changed. Differences from the pinned sources plus direct/patches:`n$(& $differences)`n$advice"
    }

    $stampText = "$wantedSet`ntree $wantedTree`n"
    $stampNow = if (Test-Path -LiteralPath $dynarmicStamp) { [IO.File]::ReadAllText($dynarmicStamp) } else { $null }
    if ($stampNow -ne $stampText) { [IO.File]::WriteAllText($dynarmicStamp, $stampText, [Text.Encoding]::ASCII) }
} finally {
    Remove-Item -LiteralPath $dynarmicWork -Recurse -Force -ErrorAction SilentlyContinue
}

if (!$DynarmicOnly) {
# Boost headers (header-only use).
$boostRoot = Join-Path $thirdParty 'boost_1_84_0'
if (!(Test-Path -LiteralPath (Join-Path $boostRoot 'boost/version.hpp')) -or !(Test-Path -LiteralPath (Join-Path $boostRoot 'LICENSE_1_0.txt'))) {
    $downloads = Join-Path $AxrbRoot 'out/deps'
    New-Item -ItemType Directory -Force $downloads | Out-Null
    $archive = Join-Path $downloads 'boost_1_84_0.zip'
    if (!(Test-Path -LiteralPath $archive) -or (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $boost.Sha256) {
        Write-Output "Downloading $($boost.Url)"
        $ProgressPreference = 'SilentlyContinue'
        Invoke-WebRequest -Uri $boost.Url -OutFile $archive -UseBasicParsing
    }
    $hash = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash
    if ($hash -ne $boost.Sha256) { Remove-Item -LiteralPath $archive -Force; throw "Boost archive SHA-256 $hash does not match the pinned $($boost.Sha256)." }
    # Just the header tree and the license. (Windows tar rejects a few of the
    # archive's directory entries, so read it with .NET instead.)
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($archive)
    try {
        foreach ($entry in $zip.Entries) {
            if (!$entry.Name -or !($entry.FullName.StartsWith('boost_1_84_0/boost/') -or $entry.FullName -eq 'boost_1_84_0/LICENSE_1_0.txt')) { continue }
            $target = Join-Path $thirdParty $entry.FullName
            New-Item -ItemType Directory -Force (Split-Path $target) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target, $true)
        }
    } finally { $zip.Dispose() }
}
}
Write-Output 'AXRB Direct dependencies are ready.'
