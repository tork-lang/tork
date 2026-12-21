# SPDX-License-Identifier: Apache-2.0. Copyright (c) 2026 Erick Jung.
#
# Installs a prebuilt Tork CLI binary on Windows from GitHub Releases with SHA-256 verification.
#
# Usage:
#   irm https://raw.githubusercontent.com/tork-lang/tork/main/scripts/install.ps1 | iex
#
# Environment variables:
#   TORK_VERSION      Release tag to install (default: latest, e.g. v0.2.0)
#   TORK_INSTALL_DIR  Destination folder (default: $env:LOCALAPPDATA\tork\bin)
#   TORK_REPO         GitHub repository (default: tork-lang/tork)
#   TORK_BASE_URL     Override release download base URL (optional)

$ErrorActionPreference = 'Stop'

if (-not [Environment]::Is64BitOperatingSystem) {
    throw "Tork prebuilt Windows binaries require 64-bit Windows (x64)."
}

$Repo = if ($env:TORK_REPO) { $env:TORK_REPO } else { 'tork-lang/tork' }
$Version = if ($env:TORK_VERSION) { $env:TORK_VERSION } else { 'latest' }
$InstallDir = if ($env:TORK_INSTALL_DIR) { $env:TORK_INSTALL_DIR } else { Join-Path $env:LOCALAPPDATA 'tork\bin' }

if ($Version -eq 'latest' -or [string]::IsNullOrWhiteSpace($Version)) {
    if ($env:TORK_BASE_URL) {
        throw "TORK_VERSION must be set when using TORK_BASE_URL."
    }
    $headers = @{ 'User-Agent' = 'tork-installer' }
    $release = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers $headers
    $Tag = $release.tag_name
    if ([string]::IsNullOrWhiteSpace($Tag)) {
        throw "Could not resolve latest release tag from GitHub."
    }
} else {
    $Tag = if ($Version.StartsWith('v')) { $Version } else { "v$Version" }
}

$Archive = "tork-$Tag-windows-x64.zip"
$BaseUrl = if ($env:TORK_BASE_URL) { $env:TORK_BASE_URL.TrimEnd('/') } else { "https://github.com/$Repo/releases/download/$Tag" }

$TempDir = Join-Path ([System.IO.Path]::GetTempPath()) ("tork-install-" + [System.Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $TempDir -Force | Out-Null

try {
    $ArchivePath = Join-Path $TempDir $Archive
    $SumsPath = Join-Path $TempDir 'SHA256SUMS.txt'

    Write-Host "Downloading Tork $Tag (windows-x64)..."
    Invoke-WebRequest -Uri "$BaseUrl/$Archive" -OutFile $ArchivePath -UseBasicParsing
    Invoke-WebRequest -Uri "$BaseUrl/SHA256SUMS.txt" -OutFile $SumsPath -UseBasicParsing

    $Expected = $null
    foreach ($line in Get-Content -Path $SumsPath) {
        $trimmed = $line.Trim()
        if ($trimmed -match '^([0-9a-fA-F]{64})\s+\*?(.+)$') {
            if ($Matches[2].Trim() -eq $Archive) {
                $Expected = $Matches[1].ToLowerInvariant()
                break
            }
        }
    }
    if (-not $Expected) {
        throw "Checksum for $Archive not found in SHA256SUMS.txt."
    }

    $Actual = (Get-FileHash -Path $ArchivePath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($Actual -ne $Expected) {
        throw "SHA-256 mismatch for $Archive : expected $Expected, got $Actual."
    }
    Write-Host "Verified SHA-256 checksum."

    $ExtractDir = Join-Path $TempDir 'extract'
    Expand-Archive -Path $ArchivePath -DestinationPath $ExtractDir -Force

    $Exe = Get-ChildItem -Path $ExtractDir -Filter 'tork.exe' -Recurse | Select-Object -First 1
    if (-not $Exe) {
        throw "Archive $Archive did not contain tork.exe."
    }

    New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
    $DestExe = Join-Path $InstallDir 'tork.exe'
    Copy-Item -Path $Exe.FullName -Destination $DestExe -Force

    $UserPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    $Entries = @()
    if ($UserPath) {
        $Entries = $UserPath -split ';' | Where-Object { $_ -ne '' }
    }
    if ($Entries -notcontains $InstallDir) {
        $NewUserPath = if ($UserPath) { "$UserPath;$InstallDir" } else { $InstallDir }
        [Environment]::SetEnvironmentVariable('Path', $NewUserPath, 'User')
        Write-Host "Added $InstallDir to your user PATH (restart your terminal for new sessions)."
    }
    if (($env:Path -split ';') -notcontains $InstallDir) {
        $env:Path = "$InstallDir;$env:Path"
    }

    $VerOut = & $DestExe --version
    Write-Host "Installed $VerOut to $DestExe"
} finally {
    Remove-Item -Path $TempDir -Recurse -Force -ErrorAction SilentlyContinue
}
