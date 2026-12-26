# Finds the NDK and the JDK that direct/ is built with; dot-source it.
# A variable counts only if it names the right version: GitHub's runners, and
# many PCs, point ANDROID_NDK_HOME and JAVA_HOME at another one.
$AxrbDirectNdk = '29.0.14206865'

function Find-DirectNdk([string]$Sdk) {
    $installed = Join-Path $Sdk "ndk/$AxrbDirectNdk"
    if ($env:ANDROID_NDK_HOME) {
        $properties = Join-Path $env:ANDROID_NDK_HOME 'source.properties'
        $revision = if (Test-Path -LiteralPath $properties) { (Get-Content -LiteralPath $properties | Where-Object { $_ -match '^Pkg\.Revision\s*=\s*(.+)$' } | ForEach-Object { $Matches[1].Trim() }) }
        if ($revision -eq $AxrbDirectNdk -or !(Test-Path -LiteralPath $installed)) { return $env:ANDROID_NDK_HOME }
    }
    if (Test-Path -LiteralPath $installed) { return $installed }
    $newest = Get-ChildItem -LiteralPath (Join-Path $Sdk 'ndk') -Directory -ErrorAction SilentlyContinue | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
    if (!$newest) { throw "No Android NDK found. Install 'ndk;$AxrbDirectNdk' with sdkmanager or set ANDROID_NDK_HOME." }
    return $newest.FullName
}

function Test-Jdk21([string]$Directory) {
    if (!$Directory -or !(Test-Path -LiteralPath (Join-Path $Directory 'bin/javac.exe'))) { return $false }
    $release = Join-Path $Directory 'release'
    return (Test-Path -LiteralPath $release) -and [bool](Get-Content -LiteralPath $release | Where-Object { $_ -match '^JAVA_VERSION="21(\.|")' })
}
function Find-Jdk21([string]$Named) {
    if ($Named) {
        if (Test-Jdk21 $Named) { return $Named }
        throw "$Named is not a JDK 21."
    }
    $candidates = @($env:AXRB_JDK, $env:JAVA_HOME, $env:JAVA_HOME_21_X64)
    foreach ($vendor in 'Eclipse Adoptium', 'Java', 'Microsoft') {
        $candidates += @(Get-ChildItem -LiteralPath (Join-Path $env:ProgramFiles $vendor) -Directory -Filter 'jdk-21*' -ErrorAction SilentlyContinue | Sort-Object Name -Descending | ForEach-Object FullName)
    }
    foreach ($candidate in $candidates) { if (Test-Jdk21 $candidate) { return $candidate } }
    throw 'A JDK 21 is required (https://adoptium.net/temurin/releases/?version=21). Set AXRB_JDK or JAVA_HOME, or install it in Program Files.'
}
