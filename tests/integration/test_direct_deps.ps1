# direct_deps.ps1's Dynarmic step against a throwaway upstream repository and
# checkout root in the temp directory: it must never lose changes made in
# third_party/dynarmic, and must not trust the stamp over the files.
$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot '../../scripts/build/direct_deps.ps1'
$shell = (Get-Process -Id $PID).Path
$fixture = Join-Path ([IO.Path]::GetTempPath()) "axrb-direct-deps-test-$PID"
$upstream = Join-Path $fixture 'upstream'
$root = Join-Path $fixture 'root'
$patches = Join-Path $root 'direct/patches'
$store = Join-Path $fixture 'patches'
$tree = Join-Path $root 'third_party/dynarmic'
$stamp = Join-Path $tree '.axrb-patches'

function Git([string]$Repo, [string[]]$Arguments) {
    $output = & git.exe -C $Repo -c core.autocrlf=false -c user.name=axrb -c user.email=axrb@localhost @Arguments
    if ($LASTEXITCODE -ne 0) { throw "git $($Arguments -join ' ') failed in $Repo" }
    return $output
}
function Write-File([string]$Path, [string]$Text) {
    New-Item -ItemType Directory -Force (Split-Path $Path) | Out-Null
    [IO.File]::WriteAllText($Path, $Text)
}
function Read-File([string]$Relative) { [IO.File]::ReadAllText((Join-Path $tree $Relative)) }
function Assert([bool]$Condition, [string]$Message) { if (!$Condition) { throw "FAILED: $Message" } }

# Runs the script in its own process; returns its exit code and everything it wrote.
function Deps([string[]]$Extra) {
    $ErrorActionPreference = 'Continue'
    $text = (& $shell -NoProfile -ExecutionPolicy Bypass -File $script -Root $root -DynarmicUrl $upstream -DynarmicCommit $script:pinned -DynarmicOnly @Extra *>&1 | Out-String)
    return [pscustomobject]@{ Code = $LASTEXITCODE; Text = $text }
}
function Use-Patches([string[]]$Names) {
    Get-ChildItem -LiteralPath $patches -Filter '*.patch' | Remove-Item -Force
    foreach ($name in $Names) { Copy-Item -LiteralPath (Join-Path $store $name) -Destination $patches }
}
# Every file of the tree but .git and the stamp, with its content.
function Snapshot {
    $files = Get-ChildItem -LiteralPath $tree -Recurse -File -Force | Where-Object { $_.FullName -notlike "$tree\.git\*" -and $_.Name -ne '.axrb-patches' } | Sort-Object FullName
    ($files | ForEach-Object { "$($_.FullName.Substring($tree.Length)) $((Get-FileHash -LiteralPath $_.FullName).Hash)" }) -join "`n"
}
function Saved-Patches { @(Get-ChildItem -LiteralPath (Join-Path $root 'out/deps') -Filter 'dynarmic-local-*.patch' -ErrorAction SilentlyContinue) }

if (Test-Path -LiteralPath $fixture) { Remove-Item -LiteralPath $fixture -Recurse -Force }
New-Item -ItemType Directory -Force $upstream, $patches, $store | Out-Null
try {
    # Upstream: the pinned commit, then one commit per patch. The second patch
    # changes a line the first one added; the third is independent.
    Git $upstream @('init', '-q') | Out-Null
    Write-File (Join-Path $upstream 'src/a.cpp') "int a = 0;`nint keep = 0;`nint tail = 0;`n"
    Write-File (Join-Path $upstream 'src/b.cpp') "int b = 0;`n// one`n// two`n// three`n// four`n// five`n// six`nint b_end = 0;`n"
    Write-File (Join-Path $upstream 'src/crlf.cpp') "int c = 0;`r`nint d = 0;`r`n"
    Git $upstream @('add', '-A') | Out-Null
    Git $upstream @('commit', '-q', '-m', 'pinned') | Out-Null
    $script:pinned = ([string](Git $upstream @('rev-parse', 'HEAD'))).Trim()
    $steps = @(
        @{ Name = 'dynarmic-1-first.patch'; Do = { Write-File (Join-Path $upstream 'src/a.cpp') "int a = 0;`nint first = 1;`nint keep = 0;`nint tail = 0;`n"; Write-File (Join-Path $upstream 'src/new.cpp') "int added = 1;`n" } },
        @{ Name = 'dynarmic-2-second.patch'; Do = { Write-File (Join-Path $upstream 'src/a.cpp') "int a = 0;`nint first = 2;`nint keep = 0;`nint tail = 0;`n" } },
        @{ Name = 'dynarmic-3-third.patch'; Do = { Write-File (Join-Path $upstream 'src/b.cpp') "int b = 3;`n// one`n// two`n// three`n// four`n// five`n// six`nint b_end = 0;`n" } },
        # What the patch generator would write for a change made in the tree: on top of 1 and 2.
        @{ Name = 'dynarmic-3-local.patch'; From = 'dynarmic-2-second.patch'; Do = { Write-File (Join-Path $upstream 'src/b.cpp') "int b = 0;`n// one`n// two`n// three`n// four`n// five`n// six`nint b_end = 7;`n" } },
        # The arm64 host backend applies last, whatever its name sorts before.
        @{ Name = 'dynarmic-z-last.patch'; From = 'dynarmic-2-second.patch'; Do = { Write-File (Join-Path $upstream 'src/a.cpp') "int a = 0;`nint first = 2;`nint keep = 0;`nint tail = 1;`n" } },
        @{ Name = 'dynarmic-arm64-host.patch'; Do = { Write-File (Join-Path $upstream 'src/a.cpp') "int a = 0;`nint first = 2;`nint keep = 0;`nint tail = 2;`n" } }
    )
    $commits = @{}
    $previous = $script:pinned
    foreach ($step in $steps) {
        if ($step.From) { $previous = $commits[$step.From]; Git $upstream @('checkout', '-q', '--detach', $previous) | Out-Null }
        & $step.Do
        Git $upstream @('add', '-A') | Out-Null
        Git $upstream @('commit', '-q', '-m', $step.Name) | Out-Null
        $commits[$step.Name] = ([string](Git $upstream @('rev-parse', 'HEAD'))).Trim()
        Git $upstream @('diff', '--no-color', "--output=$(Join-Path $store $step.Name)", $previous, $commits[$step.Name]) | Out-Null
        $previous = $commits[$step.Name]
    }
    Write-File (Join-Path $store 'dynarmic-9-broken.patch') "diff --git a/src/a.cpp b/src/a.cpp`n--- a/src/a.cpp`n+++ b/src/a.cpp`n@@ -1,2 +1,2 @@`n-int nothing = 0;`n+int something = 0;`n int like_this = 0;`n"
    $two = @('dynarmic-1-first.patch', 'dynarmic-2-second.patch')
    $three = $two + 'dynarmic-3-third.patch'

    # A patch that does not apply stops a clean fetch before anything is patched.
    Use-Patches ($two + 'dynarmic-9-broken.patch')
    $run = Deps
    Assert ($run.Code -ne 0 -and $run.Text -match 'dynarmic-9-broken\.patch does not apply') "a broken patch is reported: $($run.Text)"
    Assert ((Read-File 'src/a.cpp') -notmatch 'first' -and !(Test-Path (Join-Path $tree 'src/new.cpp')) -and !(Test-Path $stamp)) 'a broken patch leaves the pinned tree alone'

    # Clean fetch (here: the pinned checkout the failed run left).
    Use-Patches $two
    $run = Deps
    Assert ($run.Code -eq 0) "clean fetch: $($run.Text)"
    Assert ((Read-File 'src/a.cpp') -match 'first = 2' -and (Read-File 'src/new.cpp') -match 'added') 'clean fetch applies the patches in order'
    Assert ((Read-File 'src/crlf.cpp') -eq "int c = 0;`r`nint d = 0;`r`n") 'untouched files keep their line endings'
    Assert (([IO.File]::ReadAllText($stamp)) -match "\ntree [0-9a-f]{40}\n$") 'the stamp records the tree'
    $patched = Snapshot

    # Rerun: nothing to do, nothing rewritten.
    $times = (Get-ChildItem -LiteralPath (Join-Path $tree 'src') -File | ForEach-Object { $_.LastWriteTimeUtc.Ticks }) -join ','
    $run = Deps
    Assert ($run.Code -eq 0 -and $run.Text -notmatch 'differs from|still holds|Applying|Updating') "rerun is quiet: $($run.Text)"
    Assert ($times -eq ((Get-ChildItem -LiteralPath (Join-Path $tree 'src') -File | ForEach-Object { $_.LastWriteTimeUtc.Ticks }) -join ',')) 'rerun rewrites no file'

    # Only line endings differ: still up to date.
    Write-File (Join-Path $tree 'src/a.cpp') ((Read-File 'src/a.cpp') -replace "`n", "`r`n")
    $run = Deps @('-Strict')
    Assert ($run.Code -eq 0) "line endings alone are not a difference: $($run.Text)"
    Write-File (Join-Path $tree 'src/a.cpp') ((Read-File 'src/a.cpp') -replace "`r`n", "`n")

    # Changes made in the tree (an edit and a new file) under an unchanged patch set: kept, reported.
    Write-File (Join-Path $tree 'src/b.cpp') ((Read-File 'src/b.cpp') -replace 'b_end = 0', 'b_end = 7')
    Write-File (Join-Path $tree 'src/mine.cpp') "int mine = 1;`n"
    $edited = Snapshot
    $run = Deps
    Assert ($run.Code -eq 0 -and $run.Text -match 'differs from|still holds' -and $run.Text -match 'b\.cpp' -and $run.Text -match 'mine\.cpp') "local changes are reported: $($run.Text)"
    Assert ((Snapshot) -eq $edited) 'local changes are kept'
    $run = Deps @('-Strict')
    Assert ($run.Code -ne 0 -and (Snapshot) -eq $edited) '-Strict fails on local changes and keeps them'
    Remove-Item -LiteralPath (Join-Path $tree 'src/mine.cpp')
    $edited = Snapshot

    # The old data loss: the change is put into a patch (as the generator does),
    # so the patch set differs from the stamp. The tree already is the result.
    Use-Patches ($two + 'dynarmic-3-local.patch')
    $run = Deps @('-Strict')
    Assert ($run.Code -eq 0 -and (Snapshot) -eq $edited) "a tree that already matches the new patches is kept as it is: $($run.Text)"
    Assert (([IO.File]::ReadAllText($stamp)) -match 'dynarmic-3-local\.patch') 'the stamp follows the patch set'

    # Patch set changed under a tree without other changes: updated (a patch dropped, another added).
    Use-Patches $three
    $run = Deps @('-Strict')
    Assert ($run.Code -eq 0 -and $run.Text -match 'earlier patch set') "update from an earlier patch set: $($run.Text)"
    Assert ((Read-File 'src/b.cpp') -match 'b = 3' -and (Read-File 'src/b.cpp') -match 'b_end = 0') 'the new patch set is what the tree holds'
    $patchedThree = Snapshot

    # Patch set changed under a tree with changes that fit on top: both end up in the tree.
    Use-Patches $two
    Assert ((Deps).Code -eq 0 -and (Snapshot) -eq $patched) 'back to two patches'
    Write-File (Join-Path $tree 'src/b.cpp') ((Read-File 'src/b.cpp') -replace 'b_end = 0', 'b_end = 7')
    Write-File (Join-Path $tree 'src/mine.cpp') "int mine = 1;`n"
    Use-Patches $three
    # -Strict refuses before it moves anything (tree, stamp, saved patches), twice over.
    $edited = Snapshot
    $stampBefore = [IO.File]::ReadAllText($stamp)
    foreach ($attempt in 1, 2) {
        $run = Deps @('-Strict')
        Assert ($run.Code -ne 0 -and $run.Text -match 'It was not changed' -and $run.Text -notmatch 'keeping the changes') "-Strict refuses to carry local changes over (run $attempt): $($run.Text)"
        Assert ((Snapshot) -eq $edited -and [IO.File]::ReadAllText($stamp) -eq $stampBefore -and (Saved-Patches).Count -eq 0) "the refused -Strict run changes nothing (run $attempt)"
    }
    # The run without -Strict then finds everything as it was and carries them over.
    $run = Deps
    Assert ($run.Code -eq 0 -and $run.Text -match 'keeping the changes') "local changes are carried over: $($run.Text)"
    Assert ((Read-File 'src/b.cpp') -match 'b = 3' -and (Read-File 'src/b.cpp') -match 'b_end = 7' -and (Read-File 'src/mine.cpp') -match 'mine') 'new patches and local changes are both there'
    Assert ((Saved-Patches).Count -eq 1 -and (Get-Content -Raw (Saved-Patches)[0].FullName) -match 'b_end = 7') 'the local changes were saved first'
    $run = Deps
    Assert ($run.Code -eq 0 -and $run.Text -match 'differs from|still holds' -and (Read-File 'src/b.cpp') -match 'b_end = 7') 'and stay there on the next run'
    $carried = Snapshot
    $run = Deps @('-Strict')
    Assert ($run.Code -ne 0 -and $run.Text -match 'differs from' -and (Snapshot) -eq $carried) "-Strict then fails on the carried changes and keeps them: $($run.Text)"

    # Patch set changed under a tree with a change the new patches collide with: refused, untouched.
    Use-Patches $two
    Remove-Item -LiteralPath (Join-Path $tree 'src/mine.cpp')
    Write-File (Join-Path $tree 'src/b.cpp') ((Read-File 'src/b.cpp') -replace 'b = 3', 'b = 0' -replace 'b_end = 7', 'b_end = 0')
    Assert ((Deps @('-Strict')).Code -eq 0 -and (Snapshot) -eq $patched) 'back to two patches again'
    Write-File (Join-Path $tree 'src/b.cpp') ((Read-File 'src/b.cpp') -replace 'b = 0', 'b = 5')
    $collides = Snapshot
    $stampBefore = [IO.File]::ReadAllText($stamp)
    Use-Patches $three
    $run = Deps
    Assert ($run.Code -ne 0 -and $run.Text -match 'do not apply on top') "colliding local changes stop the update: $($run.Text)"
    Assert ((Snapshot) -eq $collides -and [IO.File]::ReadAllText($stamp) -eq $stampBefore) 'and nothing is changed'

    # A stamp of the earlier script (no tree) for another patch set, over a changed tree: refused, untouched.
    [IO.File]::WriteAllText($stamp, "dynarmic-1-first.patch 00`r`n")
    $run = Deps
    Assert ($run.Code -ne 0 -and $run.Text -match 'was not changed' -and (Snapshot) -eq $collides) "an unaccounted tree is refused: $($run.Text)"
    Remove-Item -LiteralPath $stamp
    $run = Deps
    Assert ($run.Code -ne 0 -and (Snapshot) -eq $collides) 'also without any stamp'

    # -ResetDynarmic replaces it, after saving what was there.
    $before = (Saved-Patches).Count
    Start-Sleep -Milliseconds 1100
    $run = Deps @('-ResetDynarmic')
    Assert ($run.Code -eq 0 -and (Snapshot) -eq $patchedThree) "-ResetDynarmic makes the patched tree: $($run.Text)"
    $saved = Saved-Patches | Sort-Object Name
    Assert ($saved.Count -eq $before + 1 -and (Get-Content -Raw $saved[-1].FullName) -match 'b = 5') 'and saves the replaced changes'

    # Stale stamps: the stamp names the current patch set, the files say otherwise.
    Git $tree @('checkout', '--', '.') | Out-Null
    Remove-Item -LiteralPath (Join-Path $tree 'src/new.cpp')
    $run = Deps @('-Strict')
    Assert ($run.Code -eq 0 -and (Snapshot) -eq $patchedThree) "a pinned tree under a current stamp is patched: $($run.Text)"
    Write-File (Join-Path $tree 'src/a.cpp') ((Read-File 'src/a.cpp') -replace 'first = 2', 'first = 1')
    $run = Deps
    Assert ($run.Code -eq 0 -and $run.Text -match 'differs from|still holds' -and $run.Text -match 'a\.cpp') "a missing modification under a current stamp is reported: $($run.Text)"
    Assert ((Deps @('-Strict')).Code -ne 0) 'and fails with -Strict'
    Write-File (Join-Path $tree 'src/a.cpp') ((Read-File 'src/a.cpp') -replace 'first = 1', 'first = 2')

    # A stamp of the earlier script for the current patch set over the matching tree: accepted, upgraded.
    [IO.File]::WriteAllText($stamp, (([IO.File]::ReadAllText($stamp) -split "`n")[0] + "`r`n"))
    $run = Deps @('-Strict')
    Assert ($run.Code -eq 0 -and (Snapshot) -eq $patchedThree -and [IO.File]::ReadAllText($stamp) -match "\ntree ") "an earlier stamp is upgraded: $($run.Text)"

    # A patch that stopped applying is found before the patched tree is touched.
    Use-Patches ($three + 'dynarmic-9-broken.patch')
    $run = Deps
    Assert ($run.Code -ne 0 -and $run.Text -match 'dynarmic-9-broken\.patch does not apply' -and (Snapshot) -eq $patchedThree) "a broken patch leaves a patched tree alone: $($run.Text)"

    # The order the patches are applied in.
    Use-Patches ($three + 'dynarmic-z-last.patch' + 'dynarmic-arm64-host.patch')
    $run = Deps @('-Strict')
    Assert ($run.Code -eq 0 -and (Read-File 'src/a.cpp') -match 'tail = 2') "dynarmic-arm64-host.patch applies after all others: $($run.Text)"
    Use-Patches $three
    Assert ((Deps @('-Strict')).Code -eq 0 -and (Snapshot) -eq $patchedThree) 'back to three patches'

    # The checkout's own index and HEAD are not used for any of this.
    Assert (([string](Git $tree @('rev-parse', 'HEAD'))).Trim() -eq $script:pinned) 'HEAD stays at the pinned commit'
    Assert (!(Git $tree @('diff', '--cached', '--name-only'))) 'nothing is staged in the checkout'
    Assert (!(Get-ChildItem -LiteralPath (Join-Path $tree '.git') -Filter 'axrb-deps-*')) 'scratch files are removed'

    # Another commit than the pinned one is refused.
    Git $tree @('update-ref', '--no-deref', 'HEAD', $commits['dynarmic-1-first.patch']) | Out-Null
    $run = Deps
    Assert ($run.Code -ne 0 -and $run.Text -match 'AXRB Direct needs') "a checkout at another commit is refused: $($run.Text)"

    Write-Output 'direct_deps Dynarmic checks passed.'
} finally {
    Remove-Item -LiteralPath $fixture -Recurse -Force -ErrorAction SilentlyContinue
}
