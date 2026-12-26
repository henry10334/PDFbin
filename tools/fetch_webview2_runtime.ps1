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
# Usage:  pwsh -NoProfile -File tools/fetch_webview2_runtime.ps1 [-OutDir build\webview2]

param([string]$OutDir = "build\webview2")
$ErrorActionPreference = 'Stop'

$installer = Join-Path ([IO.Path]::GetTempPath()) 'MicrosoftEdgeWebView2RuntimeInstallerX64.exe'
Write-Host "Downloading WebView2 runtime standalone installer (x64)..."
Invoke-WebRequest -Uri 'https://go.microsoft.com/fwlink/?linkid=2124701' -OutFile $installer -UseBasicParsing

Write-Host "Installing WebView2 runtime silently (per-machine)..."
& $installer /silent /install | Out-Null
if ($LASTEXITCODE -ne 0) { throw "WebView2 runtime installer exited with code $LASTEXITCODE" }

$app = "${env:ProgramFiles(x86)}\Microsoft\EdgeWebView\Application"
if (-not (Test-Path $app)) { $app = "$env:ProgramFiles\Microsoft\EdgeWebView\Application" }
$ver = Get-ChildItem $app -Directory | Sort-Object Name -Descending | Select-Object -First 1
if (-not $ver) { throw "No WebView2 runtime folder found under $app" }

$dest = Join-Path $OutDir $ver.Name
Write-Host "Copying $($ver.FullName) -> $dest"
New-Item -ItemType Directory -Force -Path $dest | Out-Null
Copy-Item -Path "$($ver.FullName)\*" -Destination $dest -Recurse -Force
Write-Host "Bundled WebView2 runtime ready: $dest"
