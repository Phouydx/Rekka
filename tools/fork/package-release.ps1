# SPDX-License-Identifier: GPL-3.0-or-later
#
# Collects the files of a Rekka release. The download is ONE file: the single-file launcher
# built by tools\fork\build-launcher.ps1, which already embeds both cores (zen4 + v3)
# compressed inside it.
#
#   .\tools\fork\package-release.ps1 -Version 1.3.3 -ProfData path\to\rekka.profdata
#
# Writes to release-out\v1.3.3:
#   Rekka.exe        <- the whole emulator; this is what users download
#   rekka.profdata   <- the profile both cores were built with
#   SHA256SUMS.txt

[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$Version,
    [Parameter(Mandatory=$true)][string]$ProfData,
    [string]$OutDir = "$PWD\release-out"
)
$ErrorActionPreference = 'Stop'
$src = (Get-Location).Path
if (-not (Test-Path "$src\src\rekka")) { throw 'Run this from the repository root.' }

$launch = "$src\bin-launcher\Rekka.exe"
foreach ($f in @($launch, $ProfData)) {
    if (-not (Test-Path $f)) { throw "missing: $f" }
}

$fileVersion = (Get-Item $launch).VersionInfo.FileVersion
if ($fileVersion -ne "$Version.0") { throw "$launch is version $fileVersion, not $Version" }

$stage = "$OutDir\v$Version"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage | Out-Null
Copy-Item $launch "$stage\Rekka.exe"
Copy-Item $ProfData "$stage\rekka.profdata"

# Checksums for everything a user downloads.
$sums = foreach ($f in @("$stage\Rekka.exe", "$stage\rekka.profdata")) {
    $h = (Get-FileHash $f -Algorithm SHA256).Hash.ToLower()
    "$h  $(Split-Path $f -Leaf)"
}
$sums | Out-File -Encoding ascii "$stage\SHA256SUMS.txt"

"Release: $stage"
$sums
