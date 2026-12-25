@echo off
rem ---------------------------------------------------------------------------
rem PDFbin helper: retarget every MuPDF Visual Studio project to the toolset that
rem ships with Visual Studio 2026 (v145).
rem
rem Why: MuPDF's project files name the old v142 toolset. Visual Studio 2026's
rem "Setup assistant" sometimes retargets only the startup project (the "mupdf"
rem viewer), leaving the other 28 projects - including libmupdf - on v142, and
rem the build then fails with MSB8020 "The build tools for v142 cannot be found".
rem
rem What it does: exactly the edit Visual Studio's "Retarget Solution" makes,
rem applied to every *.vcxproj in third_party\mupdf\platform\win32:
rem     <PlatformToolset>v142</PlatformToolset>  ->  <PlatformToolset>v145</PlatformToolset>
rem Nothing else is touched. Close the solution in Visual Studio before running.
rem See docs\MUPDF_INTEGRATION.md, step 2.
rem ---------------------------------------------------------------------------
setlocal
set "WIN32DIR=%~dp0..\third_party\mupdf\platform\win32"
if not exist "%WIN32DIR%\mupdf.sln" (
    echo ERROR: %WIN32DIR%\mupdf.sln not found.
    echo MuPDF must be unpacked in third_party\mupdf first - see docs\MUPDF_INTEGRATION.md, step 1.
    pause
    exit /b 1
)
echo Retargeting the MuPDF projects in %WIN32DIR% to Platform Toolset v145 ...
echo.
powershell -NoProfile -ExecutionPolicy Bypass -Command "$dir = (Resolve-Path -LiteralPath '%WIN32DIR%').Path; $changed = 0; $total = 0; Get-ChildItem -Path (Join-Path $dir '*') -Include *.vcxproj,*.props | ForEach-Object { $total++; $t = [IO.File]::ReadAllText($_.FullName); $u = [regex]::Replace($t, '<PlatformToolset>v1[0-9][0-9]</PlatformToolset>', '<PlatformToolset>v145</PlatformToolset>'); if ($u -ne $t) { [IO.File]::WriteAllText($_.FullName, $u, (New-Object System.Text.UTF8Encoding $false)); $changed++; Write-Host ('  retargeted  ' + $_.Name) } else { Write-Host ('  already ok  ' + $_.Name) } }; Write-Host ''; Write-Host ('Done: ' + $changed + ' of ' + $total + ' project files changed. Reopen mupdf.sln in Visual Studio.'); if ($changed -eq 0) { Write-Host 'If Visual Studio still shows "(Visual Studio 2019)" after reopening, tell PDFbin support: a newer MuPDF may use a different toolset name.' }"
echo.
pause
