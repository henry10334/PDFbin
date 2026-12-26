# Bundles a fixed-version Microsoft Edge WebView2 Runtime with PDFbin.
#
# Downloads the latest Evergreen STANDALONE installer (x64) from Microsoft's stable
# fwlink (https://go.microsoft.com/fwlink/?linkid=2124701), installs it silently, and
# copies the newest runtime folder into <OutDir>\<version>\ (default build\webview2).
# The installer script (installer\PDFbin.iss) then ships those files as
# {app}\WebView2\<version>\ and the app loads WebView2Loader.dll from there
# (see src/webview2.cpp), so the in-app AI panel works even on machines where no
# WebView2 runtime is installed.
#
# This script FAILS HARD (non-zero exit) if no runtime files were produced, so a CI
# run or installer build can never silently ship without the bundled runtime.
#
# Usage:  pwsh -NoProfile -File tools/fetch_webview2_runtime.ps1 [-OutDir build\webview2]

param([string]$OutDir = "build\webview2")
$ErrorActionPreference = 'Stop'

function Find-NewestRuntimeFolder {
    param([string[]]$Roots)
    $candidates = @()
    foreach ($root in $Roots) {
        $app = Join-Path $root 'Microsoft\EdgeWebView\Application'
        if (Test-Path $app) {
            $candidates += Get-ChildItem $app -Directory
        }
    }
    if (-not $candidates) { return $null }
    # Proper version sort (folder names are x.y.z.w), newest first.
    return ($candidates | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1)
}

$installer = Join-Path ([IO.Path]::GetTempPath()) 'MicrosoftEdgeWebView2RuntimeInstallerX64.exe'
Write-Host "Downloading WebView2 runtime standalone installer (x64) from Microsoft..."
Invoke-WebRequest -Uri 'https://go.microsoft.com/fwlink/?linkid=2124701' -OutFile $installer
Write-Host "Downloaded $([math]::Round((Get-Item $installer).Length / 1MB, 1)) MB to $installer"

Write-Host "Installing WebView2 runtime silently..."
& $installer /silent /install | Out-Null
# 0 = success, 1641/3010 = success-with-reboot-pending variants.
if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 1641 -and $LASTEXITCODE -ne 3010) {
    throw "WebView2 runtime installer exited with code $LASTEXITCODE"
}

# Per-machine installs land under Program Files; per-user under LocalAppData. Check both.
$roots = @(
    ${env:ProgramFiles(x86)},
    $env:ProgramFiles,
    $env:LocalAppData
) | Where-Object { $_ }
$ver = Find-NewestRuntimeFolder -Roots $roots
if (-not $ver) { throw "No WebView2 runtime folder found after install (checked: $($roots -join ', '))" }
if (-not (Test-Path (Join-Path $ver.FullName 'WebView2Loader.dll'))) {
    throw "Runtime folder $($ver.FullName) has no WebView2Loader.dll"
}

$dest = Join-Path $OutDir $ver.Name
Write-Host "Copying $($ver.FullName) -> $dest"
New-Item -ItemType Directory -Force -Path $dest | Out-Null
Copy-Item -Path "$($ver.FullName)\*" -Destination $dest -Recurse -Force

# Hard verification: the bundled copy must contain the loader and the browser process.
foreach ($f in @('WebView2Loader.dll', 'msedgewebview2.exe')) {
    if (-not (Test-Path (Join-Path $dest $f))) { throw "Bundled runtime is incomplete: $f missing in $dest" }
}
$count = (Get-ChildItem $dest -Recurse -File | Measure-Object).Count
$sizeMB = [math]::Round((Get-ChildItem $dest -Recurse -File | Measure-Object Length -Sum).Sum / 1MB, 1)
Write-Host "Bundled WebView2 runtime ready: $dest ($count files, $sizeMB MB)"
