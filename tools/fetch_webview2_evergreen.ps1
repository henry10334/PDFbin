# Fetches the one small WebView2 piece PDFbin still ships for its in-app web/AI overlay:
# MicrosoftEdgeWebview2Setup.exe (~2 MB) - Microsoft's Evergreen Bootstrapper.
#
# There is NO loader download any more (build 56): PDFbin.exe statically links Microsoft's
# official WebView2LoaderStatic.lib from the Microsoft.Web.WebView2 1.0.4443.33 NuGet
# package, vendored in third_party\webview2\ (headers build/native/include + x64 static
# lib). The static loader finds the machine's Evergreen runtime itself, so no
# WebView2Loader.dll is placed beside the exe (builds <= 55 shipped the ~160 KB dynamic
# loader there and loaded it by path, which shared the search-order fragility of every
# other by-hand loader lookup). The package itself is the ~10 MB SDK download on nuget.org
# (loader DLLs/libs for x86/x64/ARM64, headers, build targets - it does NOT contain the
# Chromium runtime). To update the vendored copy: download the new package, replace
# third_party\webview2\WebView2.h, WebView2EnvironmentOptions.h and
# x64\WebView2LoaderStatic.lib (build/native/x64), and the LICENSE.txt.
#
# The runtime itself is deliberately NOT fetched or bundled. PDFbin uses WebView2 in
# Evergreen mode (src\webview2.cpp): Windows 11 ships the runtime and Microsoft keeps it
# updated in place, and most Windows 10 PCs received it through Windows Update. That
# replaces the previous fixed-version bundle - the full runtime folder is over 250 MB
# (Microsoft's own figure) inside every install/zip, versus ~2 MB here. The installer
# runs the bootstrapper silently ONLY on machines with no runtime yet; it then downloads
# the runtime from Microsoft (needs internet at install time). tools\fetch_webview2_
# runtime.ps1 remains as a manual fallback for anyone who wants a pinned fixed-version
# runtime folder for side-by-side experiments, but the app no longer scans for one.
#
# Failure policy: best-effort. If the bootstrapper download fails, this script warns and
# exits 0; the installer skips it (skipifsourcedoesntexist) and runtime-less machines
# simply keep the overlay unavailable, falling back to the external browser. (There is
# no required piece any more: the loader is compiled into PDFbin.exe.)
#
# Usage:  pwsh -NoProfile -File tools/fetch_webview2_evergreen.ps1 [-OutDir build\webview2]
# Windows PowerShell 5.1 works as well.

param([string]$OutDir = "build\webview2")
$ErrorActionPreference = 'Stop'
$ua = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0 Safari/537.36'

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$bootDest = Join-Path $OutDir 'MicrosoftEdgeWebview2Setup.exe'

function Test-Bootstrapper($path) {
    $f = Get-Item $path -ErrorAction SilentlyContinue
    if (-not $f -or $f.Length -le 0.5MB -or $f.Length -gt 20MB) { return $false }
    # Raw .NET byte reads: Get-Content -Encoding Byte does not exist in pwsh 7 (it is
    # -AsByteStream there), which must never take down this best-effort check - any
    # doubt simply means "not usable" and the caller warns and moves on.
    try {
        $fs = [IO.File]::OpenRead($path)
        try { $b0 = $fs.ReadByte(); $b1 = $fs.ReadByte() } finally { $fs.Dispose() }
        return ($b0 -eq 0x4D -and $b1 -eq 0x5A)   # 'MZ'
    } catch {
        return $false
    }
}

if (Test-Bootstrapper $bootDest) {
    Write-Host "Already fetched: $bootDest ($([math]::Round((Get-Item $bootDest).Length / 1MB, 1)) MB)"
} else {
    Write-Host "Downloading the Evergreen Bootstrapper (fwlink LinkId=2124703)..."
    try {
        Invoke-WebRequest -Uri 'https://go.microsoft.com/fwlink/?LinkId=2124703' -OutFile $bootDest -Headers @{ 'User-Agent' = $ua }
    } catch {
        Write-Warning "Bootstrapper download failed: $_"
    }
    if (Test-Bootstrapper $bootDest) {
        Write-Host "Bundled Evergreen Bootstrapper ready: $bootDest ($([math]::Round((Get-Item $bootDest).Length / 1MB, 1)) MB)"
    } else {
        Remove-Item $bootDest -Force -ErrorAction SilentlyContinue
        Write-Warning "No usable bootstrapper at $bootDest (missing, wrong size, or not an exe). The installer will skip it; machines without a WebView2 runtime then fall back to the external browser. Re-run this script with internet access to bundle it."
    }
}
Write-Host "WebView2 Evergreen bootstrapper ready in $OutDir (the loader is compiled into PDFbin.exe from src\webview2_loader.cpp - nothing else to fetch)."
