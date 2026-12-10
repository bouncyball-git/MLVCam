# Copyright (C) 2026 bouncyball
# Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
# SPDX-License-Identifier: GPL-2.0-or-later

# Builds MLVCam's Android app on Windows: its debug APK; with --pkg the release APK instead, as
# build\MLVCam-<version>.apk.
#
#   .\build.ps1               the app's debug APK
#   .\build.ps1 --pkg         the release APK: build\MLVCam-<version>.apk
#   .\build.ps1 --install     ... and install the APK built (the release one with --pkg) with adb
#
# The desktop tools and tests need a POSIX system (unistd.h, writev): build them with build.sh
# (Linux, macOS, or WSL on Windows). Needs a JDK 17+ (JAVA_HOME, else Android Studio's own) and the
# Android SDK (android\local.properties or ANDROID_HOME). The version is the one in
# android\app\build.gradle.kts (mlvcamVersion). Several phones: ANDROID_SERIAL.
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

$pkg = $false; $install = $false
foreach ($a in $args) {
    switch ($a) {
        { $_ -in '--pkg', '-pkg', '-Pkg' } { $pkg = $true; continue }
        { $_ -in '--install', '-install', '-Install' } { $install = $true; continue }
        { $_ -in '-h', '--help', '-?' } {
            Get-Content $PSCommandPath | Select-Object -First 11 | ForEach-Object { $_ -replace '^# ?', '' }
            exit 0
        }
        default { [Console]::Error.WriteLine("unknown option: $a (see --help)"); exit 2 }
    }
}

$gradleFile = 'android\app\build.gradle.kts'
$m = Select-String -Path $gradleFile -Pattern '^val mlvcamVersion = "(.*)"'
if (-not $m) { [Console]::Error.WriteLine("no mlvcamVersion in $gradleFile"); exit 1 }
$version = $m.Matches[0].Groups[1].Value
Write-Host "== MLVCam $version"

# (Android Studio's JDK, where it usually is)
if (-not $env:JAVA_HOME) {
    foreach ($j in @("$env:ProgramFiles\Android\Android Studio\jbr", "$env:LOCALAPPDATA\Programs\Android Studio\jbr")) {
        if (Test-Path "$j\bin\java.exe") { $env:JAVA_HOME = $j; break }
    }
}

$task = if ($pkg) { 'assembleRelease' } else { 'assembleDebug' }
$apk = 'android\app\build\outputs\apk\debug\app-debug.apk'
Write-Host "== the app ($task)"
Push-Location android
try {
    & .\gradlew.bat -q $task
    if ($LASTEXITCODE -ne 0) { throw "gradle failed ($LASTEXITCODE)" }
} finally {
    Pop-Location
}
if ($pkg) {
    $apk = "build\MLVCam-$version.apk"
    New-Item -ItemType Directory -Force -Path build | Out-Null
    Copy-Item 'android\app\build\outputs\apk\release\app-release.apk' $apk -Force
}
Write-Host "== $apk"
if ($install) {
    Write-Host '== installing it'
    & adb install -r -g $apk
    if ($LASTEXITCODE -ne 0) { throw "adb install failed ($LASTEXITCODE)" }
}
