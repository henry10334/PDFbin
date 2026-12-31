# Bundles a fixed-version Microsoft Edge WebView2 Runtime with PDFbin.
#
# Preferred path: query Microsoft's public WebView2 catalog API for the newest Stable
# x64 Fixed Version runtime .cab and unpack it with `expand` (no installer, no
# elevation, no registry - the most reliable option on a CI runner).
# Fallback: download the Evergreen standalone x64 installer, install silently, and copy
# the runtime folder out of the install location.
#
# Output: <OutDir>\<version>\ containing WebView2Loader.dll + msedgewebview2.exe.
#
# NOTE (build 56): PDFbin no longer scans for a bundled fixed-version runtime folder -
# the overlay statically links Microsoft's loader and uses the Evergreen runtime only
# (the WEBVIEW2_BROWSER_EXECUTABLE_FOLDER override still works through the loader).
# This script is kept for side-by-side experiments only; nothing in the shipped
# installer/portable uses its output any more.
#
# This script FAILS HARD (non-zero exit) if no runtime files were produced, so a CI run
# or installer build can never silently ship without the bundled runtime.
#
# Usage:  pwsh -NoProfile -File tools/fetch_webview2_runtime.ps1 [-OutDir build\webview2]

param([string]$OutDir = "build\webview2")
$ErrorActionPreference = 'Stop'
$ua = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0 Safari/537.36'

function Get-CabUrls($obj) {
    if ($obj -is [string]) {
        if ($obj -match '^https://.*\.cab$') { $obj }
    } elseif ($obj -is [array]) {
        foreach ($i in $obj) { Get-CabUrls $i }
    } elseif ($null -ne $obj -and $obj -isnot [string]) {
        foreach ($p in $obj.PSObject.Properties) { Get-CabUrls $p.Value }
    }
}

function Test-RuntimeComplete($dir) {
    return (Test-Path (Join-Path $dir 'WebView2Loader.dll')) -and (Test-Path (Join-Path $dir 'msedgewebview2.exe'))
}

function Save-Runtime($version, [string]$srcDir, [string]$cabPath) {
    $dest = Join-Path $OutDir $version
    if (Test-RuntimeComplete $dest) { Write-Host "Already bundled: $dest"; return $dest }
    # Stage into a temp dir first: the fixed-version .cab nests everything one folder
    # deep (Microsoft.WebView2.FixedVersionRuntime.<ver>.x64\), the installed runtime
    # does not. We locate the folder that actually holds WebView2Loader.dll and flatten
    # it into <OutDir>\<version>\ so the loader sits at a predictable place.
    $tmp = Join-Path ([IO.Path]::GetTempPath()) "wv2-$version"
    Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    if ($cabPath) {
        Write-Host "Expanding $cabPath ..."
        & expand.exe $cabPath -F:* $tmp | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "expand.exe failed with $LASTEXITCODE" }
    } else {
        Copy-Item -Path "$srcDir\*" -Destination $tmp -Recurse -Force
    }
    Write-Host "Staging $tmp exists=$(Test-Path $tmp); raw dir listing:"
    cmd /c dir "$tmp" 2>&1 | Select-Object -First 30 | ForEach-Object { Write-Host $_ }
    # The cab nests everything one folder deep; the installed runtime does not.
    # Locate the folder holding the browser process - that is the runtime root.
    $exe = Get-ChildItem $tmp -Recurse -Force -Filter msedgewebview2.exe | Select-Object -First 1
    if (-not $exe) {
        Write-Host "Recursive listing of $tmp (first 60):"
        Get-ChildItem $tmp -Recurse -Force | Select-Object -First 60 | ForEach-Object FullName | ForEach-Object { Write-Host $_ }
        throw "No msedgewebview2.exe found after staging into $tmp"
    }
    $loaderDir = $exe.DirectoryName
    Write-Host "Bundling WebView2 runtime $version ($loaderDir) -> $dest"
    New-Item -ItemType Directory -Force -Path $dest | Out-Null
    Copy-Item -Path "$loaderDir\*" -Destination $dest -Recurse -Force
    # The runtime cab/install does NOT contain WebView2Loader.dll - it ships in the
    # WebView2 SDK nuget package. Fetch it from there and place it next to the runtime.
    if (-not (Test-Path (Join-Path $dest 'WebView2Loader.dll'))) {
        Write-Host "Fetching WebView2Loader.dll from the Microsoft.Web.WebView2 nuget package..."
        $nupkg = Join-Path ([IO.Path]::GetTempPath()) 'webview2-sdk.nupkg'
        Invoke-WebRequest -Uri 'https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2' -OutFile $nupkg -Headers @{ 'User-Agent' = $ua }
        $sdkDir = Join-Path ([IO.Path]::GetTempPath()) 'wv2-sdk'
        Remove-Item $sdkDir -Recurse -Force -ErrorAction SilentlyContinue
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [IO.Compression.ZipFile]::ExtractToDirectory($nupkg, $sdkDir)
        $dll = Get-ChildItem $sdkDir -Recurse -Force -Filter WebView2Loader.dll | Where-Object { $_.FullName -match 'x64' } | Select-Object -First 1
        if (-not $dll) { $dll = Get-ChildItem $sdkDir -Recurse -Force -Filter WebView2Loader.dll | Select-Object -First 1 }
        if (-not $dll) { throw 'WebView2Loader.dll not found in the WebView2 SDK nuget package' }
        Copy-Item $dll.FullName (Join-Path $dest 'WebView2Loader.dll') -Force
        Write-Host "Copied WebView2Loader.dll from $($dll.FullName)"
    }
    if (-not (Test-RuntimeComplete $dest)) { throw "Bundled runtime incomplete in $dest (need WebView2Loader.dll + msedgewebview2.exe)" }
    $files = Get-ChildItem $dest -Recurse -Force -File
    Write-Host ("Bundled WebView2 runtime ready: {0} ({1} files, {2:N1} MB)" -f $dest, $files.Count, ($files | Measure-Object Length -Sum).Sum / 1MB)
    return $dest
}

# --- Path 1: Fixed Version .cab from Microsoft's public catalog (no install needed) ---
try {
    Write-Host "Querying Microsoft WebView2 catalog for the newest Stable x64 fixed-version cab..."
    $catalog = Invoke-RestMethod -Uri 'https://developer.microsoft.com/microsoft-edge/api/webview2' -Headers @{ 'User-Agent' = $ua }
    $cabs = @(Get-CabUrls $catalog | Where-Object { $_ -match 'x64' -and $_ -match 'FixedVersionRuntime' })
    if ($cabs.Count -gt 0) {
        $picked = $cabs | Sort-Object { [version]($_ -replace '.*?(\d+\.\d+\.\d+\.\d+)\.x64\.cab$', '$1') } -Descending | Select-Object -First 1
        $version = ($picked -replace '.*?(\d+\.\d+\.\d+\.\d+)\.x64\.cab$', '$1')
        Write-Host "Newest stable x64 cab: $version"
        $cab = Join-Path ([IO.Path]::GetTempPath()) "Microsoft.WebView2.FixedVersionRuntime.$version.x64.cab"
        Write-Host "Downloading $picked ..."
        Invoke-WebRequest -Uri $picked -OutFile $cab -Headers @{ 'User-Agent' = $ua }
        Write-Host "Downloaded $([math]::Round((Get-Item $cab).Length / 1MB, 1)) MB"
        Save-Runtime $version -cabPath $cab | Out-Null
        exit 0
    }
    Write-Host "No fixed-version x64 cab found in the catalog; falling back to the standalone installer."
} catch {
    Write-Host "Catalog/cab path failed: $_"
    Write-Host "Falling back to the standalone installer."
}

# --- Path 2: Evergreen standalone x64 installer, installed silently ---
$installer = Join-Path ([IO.Path]::GetTempPath()) 'MicrosoftEdgeWebView2RuntimeInstallerX64.exe'
Write-Host "Downloading WebView2 runtime standalone installer (x64) from Microsoft..."
Invoke-WebRequest -Uri 'https://go.microsoft.com/fwlink/?linkid=2124701' -OutFile $installer -Headers @{ 'User-Agent' = $ua }
Write-Host "Downloaded $([math]::Round((Get-Item $installer).Length / 1MB, 1)) MB"

Write-Host "Installing WebView2 runtime silently..."
& $installer /silent /install | Out-Null
if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 1641 -and $LASTEXITCODE -ne 3010) {
    throw "WebView2 runtime installer exited with code $LASTEXITCODE"
}

# Per-machine installs land under Program Files; per-user under LocalAppData. Check both,
# plus the EdgeUpdate registry version.
$roots = @(${env:ProgramFiles(x86)}, $env:ProgramFiles, $env:LocalAppData) | Where-Object { $_ }
$candidates = @()
foreach ($root in $roots) {
    $app = Join-Path $root 'Microsoft\EdgeWebView\Application'
    if (Test-Path $app) { $candidates += Get-ChildItem $app -Directory }
}
$key = 'SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}'
foreach ($hive in @('HKLM:', 'HKCU:')) {
    $pv = (Get-ItemProperty -Path "$hive\$key" -Name pv -ErrorAction SilentlyContinue).pv
    if ($pv) {
        foreach ($root in $roots) {
            $p = Join-Path $root "Microsoft\EdgeWebView\Application\$pv"
            if (Test-Path $p) { $candidates += Get-Item $p }
        }
    }
}
# Keep only real version folders (x.y.z.w) - the Application dir also holds
# non-version folders like PlatformExperiencesHelper, which break [version] casts.
$candidates = @($candidates | Where-Object { $_.Name -match '^\d+(\.\d+){2,3}$' })
$ver = $candidates | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (-not $ver) {
    Write-Host "No runtime folder found after silent install; trying choco webview2-runtime..."
    choco install webview2-runtime -y --no-progress | Out-Null
    $candidates = @()
    foreach ($root in $roots) {
        $app = Join-Path $root 'Microsoft\EdgeWebView\Application'
        if (Test-Path $app) { $candidates += Get-ChildItem $app -Directory }
    }
    $candidates = @($candidates | Where-Object { $_.Name -match '^\d+(\.\d+){2,3}$' })
    $ver = $candidates | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
}
if (-not $ver) { throw "No WebView2 runtime folder found (roots checked: $($roots -join ', '))" }
Write-Host "Chosen runtime folder: $($ver.FullName); file count: $((Get-ChildItem $ver.FullName -Recurse -Force -File | Measure-Object).Count)"
Save-Runtime $ver.Name -srcDir $ver.FullName | Out-Null
exit 0
