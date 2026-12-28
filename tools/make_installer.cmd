@echo off
rem ---------------------------------------------------------------------------
rem PDFbin helper: compile installer\PDFbin.iss with Inno Setup 6 into
rem build\installer\PDFbin-Setup-<version>.exe.
rem
rem Prerequisites (once): install Inno Setup 6 from https://jrsoftware.org/isinfo.php (free),
rem and build PDFbin as Release | x64 (creates build\x64\Release\PDFbin.exe plus the Visual
rem C++ runtime DLLs next to it). Keep MyVersion / MyBuild in installer\PDFbin.iss in sync
rem with src\version.h.
rem ---------------------------------------------------------------------------
setlocal
set "ROOT=%~dp0.."
set "ISSCC=%LocalAppData%\Programs\Inno Setup 6\ISCC.exe"
if not exist "%ISSCC%" set "ISSCC=%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe"
if not exist "%ISSCC%" set "ISSCC=%ProgramFiles%\Inno Setup 6\ISCC.exe"
if not exist "%ISSCC%" (
    echo Inno Setup 6 was not found. Install it from https://jrsoftware.org/isinfo.php, then run this again.
    pause
    exit /b 1
)
if not exist "%ROOT%\build\x64\Release\PDFbin.exe" (
    echo build\x64\Release\PDFbin.exe not found. Build PDFbin ^(Release ^| x64^) in Visual Studio first.
    pause
    exit /b 1
)
if not exist "%ROOT%\build\webview2\WebView2Loader.dll" (
    echo Fetching the WebView2 loader + Evergreen bootstrapper into build\webview2 ...
    powershell -NoProfile -ExecutionPolicy Bypass -File "%ROOT%\tools\fetch_webview2_evergreen.ps1" -OutDir "%ROOT%\build\webview2" || echo WARNING: WebView2 loader fetch failed - the installer build will fail until build\webview2\WebView2Loader.dll exists.
)
echo Compiling the installer with %ISSCC% ...
"%ISSCC%" "%ROOT%\installer\PDFbin.iss"
echo.
echo Done. The installer is in build\installer\ .
pause
