# Fetches the two small WebView2 pieces PDFbin ships for its in-app web/AI overlay:
#
#   1. WebView2Loader.dll (x64, ~160 KB) - placed beside PDFbin.exe by the installer.
#      The loader is part of the Microsoft.Web.WebView2 SDK NuGet package (that package is
#      the ~10 MB download people see on nuget.org: loader DLLs/libs for x86/x64/ARM64,
#      headers and build targets - it does NOT contain the Chromium runtime).
#   2. MicrosoftEdgeWebview2Setup.exe (~2 MB) - Microsoft's Evergreen Bootstrapper.
#      The installer runs it silently ONLY on machines with no WebView2 runtime yet; it
#      then downloads the runtime from Microsoft (needs internet at install time).
#
# The runtime itself is deliberately NOT fetched or bundled. PDFbin uses WebView2 in
# Evergreen mode (src\webview2.cpp): with the loader beside the exe, WebView2 finds the
# machine's shared Evergreen runtime through the EdgeUpdate registry key. Windows 11 ships
# that runtime and Microsoft keeps it updated in place, and most Windows 10 PCs received it
# through Windows Update. That replaces the previous fixed-version bundle - the full
# runtime folder is over 250 MB (Microsoft's own figure) inside every install/zip, versus
# ~2 MB here. tools\fetch_webview2_runtime.ps1 remains for anyone who wants a pinned
# fixed-version runtime under {app}\WebView2\<version>\ instead; src\webview2.cpp still
# recognizes that layout as a fallback.
#
# Failure policy: the loader is REQUIRED (this script exits non-zero without it, so an
# installer build can never silently ship an overlay that cannot even look for a runtime).
# The bootstrapper is best-effort: if its download fails, the installer simply skips it
# (skipifsourcedoesntexist) and runtime-less machines fall back to the external browser.
#
# Usage:  pwsh -NoProfile -File tools/fetch_webview2_evergreen.ps1 [-OutDir build\webview2]
# Windows PowerShell 5.1 works as well.

param([string]$OutDir = "build\webview2")
$ErrorActionPreference = 'Stop'
$ua = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0 Safari/537.36'

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$loaderDest = Join-Path $OutDir 'WebView2Loader.dll'

# --- 1. WebView2Loader.dll (x64) from the Microsoft.Web.WebView2 SDK package (required) ---
if ((Test-Path $loaderDest) -and (Get-Item $loaderDest).Length -gt 50KB) {
    Write-Host "Already fetched: $loaderDest ($([math]::Round((Get-Item $loaderDest).Length / 1KB)) KB)"
} else {
    Write-Host "Fetching WebView2Loader.dll (x64) from the Microsoft.Web.WebView2 NuGet package..."
    $nupkg = Join-Path ([IO.Path]::GetTempPath()) 'webview2-sdk.nupkg'
    Invoke-WebRequest -Uri 'https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2' -OutFile $nupkg -Headers @{ 'User-Agent' = $ua }
    $sdkDir = Join-Path ([IO.Path]::GetTempPath()) 'wv2-sdk'
    Remove-Item $sdkDir -Recurse -Force -ErrorAction SilentlyContinue
    # Expand-Archive (inbox since PS 5.1) instead of Add-Type + ZipFile: the latter's
    # assembly load is unreliable under pwsh 7. It only accepts .zip names, hence the copy.
    $zip = Join-Path ([IO.Path]::GetTempPath()) 'webview2-sdk.zip'
    Copy-Item $nupkg $zip -Force
    Expand-Archive -Path $zip -DestinationPath $sdkDir -Force
    $dll = Get-ChildItem $sdkDir -Recurse -Force -Filter WebView2Loader.dll | Where-Object { $_.FullName -match 'x64' } | Select-Object -First 1
    if (-not $dll) { throw 'WebView2Loader.dll (x64) not found in the Microsoft.Web.WebView2 package' }
    Copy-Item $dll.FullName $loaderDest -Force
    Write-Host "Copied WebView2Loader.dll from $($dll.FullName)"
}
$item = Get-Item $loaderDest -ErrorAction SilentlyContinue
if (-not $item -or $item.Length -le 50KB) {
    throw "WebView2Loader.dll missing or suspiciously small at $loaderDest; refusing to continue (the installer needs it beside PDFbin.exe)."
}

# --- 2. Evergreen Bootstrapper (~2 MB; best-effort, the installer skips it when absent) ---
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
Write-Host "WebView2 Evergreen pieces ready in $OutDir (loader required, bootstrapper optional)."
