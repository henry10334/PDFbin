; PDFbin - Windows installer script for Inno Setup 6  (https://jrsoftware.org/isinfo.php)
;
; Build it:   tools\make_installer.cmd          (or open this file in the Inno Setup compiler, Ctrl+F9)
; Output:     build\installer\PDFbin-Setup-<version>.<build>.exe
; Prerequisite: build\x64\Release\PDFbin.exe (build PDFbin as Release | x64 first; the build also
;               copies the Visual C++ runtime DLLs next to it, see the post-build step in
;               src\PDFbin.vcxproj).
;
; What the installer does:
;   - installs PDFbin.exe, the VC++ runtime DLLs and the licence texts into Program Files\PDFbin
;   - settings.ini / history.ini are created next to PDFbin.exe at run time (users-modify on {app})
;     (per-machine by default, or per-user if the user picks "just me"),
;   - Start Menu shortcut (plus an optional desktop icon),
;   - registers PDFbin as a *candidate* PDF viewer (it shows up in "Open with" and in
;     Settings > Default apps); it never changes the user's current default,
;   - adds an entry to Apps & Features with the version, icon and an uninstaller,
;   - and asks at uninstall time whether to keep or delete the settings.ini /
;     history.ini files it finds in {app} (see [Code] below).
;
; Keep MyVersion / MyBuild in sync with src\version.h.

#define MyName      "PDFbin"
#define MyPublisher "PDFbin contributors"
#define MyVersion   "1.0.0"
#define MyBuild   "60"
#define MyExe       "..\build\x64\Release\PDFbin.exe"

[Setup]
; The AppId must never change between versions: it is what makes upgrades and the
; uninstall entry recognise the same product. (Equals the PDFbin project GUID.)
AppId={{7C2E9A41-6B8D-4F3A-9E21-2D5A8C4B7F90}
AppName={#MyName}
AppVersion={#MyVersion}
AppVerName={#MyName} {#MyVersion}
AppPublisher={#MyPublisher}
VersionInfoVersion={#MyVersion}.{#MyBuild}
VersionInfoCompany={#MyPublisher}
VersionInfoDescription={#MyName} setup
VersionInfoProductName={#MyName}
VersionInfoProductVersion={#MyVersion}.{#MyBuild}
VersionInfoCopyright=Copyright (C) 2026 PDFbin contributors. Licensed under the AGPL-3.0.
DefaultDirName={autopf}\{#MyName}
DefaultGroupName={#MyName}
DisableProgramGroupPage=yes
; "Install for all users" (Program Files, needs the UAC prompt) or "just me" - the user chooses.
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputDir=..\build\installer
OutputBaseFilename={#MyName}-Setup-{#MyVersion}.{#MyBuild}
SetupIconFile=..\assets\pdfbin.ico
UninstallDisplayIcon={app}\{#MyName}.exe
UninstallDisplayName={#MyName}
LicenseFile=..\LICENSE
Compression=lzma2
SolidCompression=yes
LZMAUseSeparateProcess=yes
WizardStyle=modern
; Smaller, faster compiles while the exe is 40 MB; raise to ultra64 for a release build.
; Compression=lzma2/ultra64

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked
Name: "register"; Description: "Register PDFbin as a PDF viewer (shows in ""Open with"" and Default apps)"; GroupDescription: "System integration:"

[Dirs]
; settings.ini and history.ini are written next to PDFbin.exe (the install directory), so
; standard users need write access to it.
Name: "{app}"; Permissions: users-modify

[Files]
Source: "{#MyExe}"; DestDir: "{app}"; DestName: "{#MyName}.exe"; Flags: ignoreversion
; Visual C++ runtime (vcruntime140.dll, vcruntime140_1.dll, msvcp140.dll, ...), copied next to
; the exe by the build. With these in the folder the program runs on any Windows 10/11 PC.
Source: "..\build\x64\Release\*.dll"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\NOTICE.md"; DestDir: "{app}"; DestName: "NOTICE.txt"; Flags: ignoreversion
Source: "..\CHANGELOG.md"; DestDir: "{app}"; DestName: "CHANGELOG.txt"; Flags: ignoreversion skipifsourcedoesntexist
; MuPDF's own licence text (AGPL-3.0), shipped with the program as the AGPL requires.
Source: "..\third_party\mupdf\COPYING"; DestDir: "{app}"; DestName: "MuPDF-LICENSE.txt"; Flags: ignoreversion skipifsourcedoesntexist
; WebView2 in Evergreen mode (build 57+): PDFbin's own loader (src\webview2_loader.cpp,
; the SumatraPDF/wry technique) is compiled into PDFbin.exe, so the installer ships
; NO WebView2Loader.dll any more (builds <= 55 did; [UninstallDelete] below removes a
; leftover copy on upgrade). The loader finds the machine's shared Evergreen runtime
; itself - Windows 11 ships it and Microsoft updates it in place - so the in-app
; AI/search overlay needs no bundled runtime.
; Microsoft's ~2 MB Evergreen Bootstrapper, run post-install ONLY on machines with no
; WebView2 runtime (see [Code] below). It downloads the runtime from Microsoft, so those
; installs need internet access; run from this elevated setup it installs per-machine.
; Optional at install time: without it, a runtime-less machine simply keeps the overlay
; unavailable and the app falls back to the external browser.
Source: "..\build\webview2\MicrosoftEdgeWebview2Setup.exe"; DestDir: "{app}"; DestName: "WebView2Bootstrapper.exe"; Flags: ignoreversion skipifsourcedoesntexist
; OCR language data (tessdata, e.g. eng.traineddata from the tesseract-ocr tessdata_best
; project), fetched into build\tessdata by tools\fetch_tessdata.ps1. The MuPDF pdfocr writer
; is pointed at {app}\tessdata by the shell (see src\shell_cmds.cpp). Optional at install
; time: without it, OCR still runs when a tessdata folder is found or chosen by the user.
Source: "..\build\tessdata\**"; DestDir: "{app}\tessdata"; Flags: recursesubdirs ignoreversion skipifsourcedoesntexist

[Icons]
Name: "{group}\{#MyName}"; Filename: "{app}\{#MyName}.exe"; Comment: "PDF reader and editor"
Name: "{group}\{cm:UninstallProgram,{#MyName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyName}"; Filename: "{app}\{#MyName}.exe"; Tasks: desktopicon

[Registry]
; "Open with" registration through the Registered Applications mechanism: PDFbin appears as a
; choice, the user's existing default stays untouched. Windows removes all of it on uninstall.
Root: HKLM; Subkey: "Software\Classes\Applications\{#MyName}.exe\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#MyName}.exe"" ""%1"""; Flags: uninsdeletekey; Tasks: register
Root: HKLM; Subkey: "Software\Classes\Applications\{#MyName}.exe\SupportedTypes\.pdf"; ValueType: string; ValueName: ""; ValueData: ""; Flags: uninsdeletekey; Tasks: register
Root: HKLM; Subkey: "Software\Classes\{#MyName}.pdf"; ValueType: string; ValueName: ""; ValueData: "PDF Document"; Flags: uninsdeletekey; Tasks: register
Root: HKLM; Subkey: "Software\Classes\{#MyName}.pdf\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\{#MyName}.exe,0"; Tasks: register
Root: HKLM; Subkey: "Software\Classes\{#MyName}.pdf\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#MyName}.exe"" ""%1"""; Tasks: register
Root: HKLM; Subkey: "Software\Classes\.pdf\OpenWithProgids"; ValueType: string; ValueName: "{#MyName}.pdf"; ValueData: ""; Flags: uninsdeletevalue; Tasks: register
Root: HKLM; Subkey: "Software\{#MyName}\Capabilities"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#MyName}"; Flags: uninsdeletekey; Tasks: register
Root: HKLM; Subkey: "Software\{#MyName}\Capabilities"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "{#MyName} - PDF reader and editor"; Tasks: register
Root: HKLM; Subkey: "Software\{#MyName}\Capabilities\FileAssociations"; ValueType: string; ValueName: ".pdf"; ValueData: "{#MyName}.pdf"; Tasks: register
Root: HKLM; Subkey: "Software\RegisteredApplications"; ValueType: string; ValueName: "{#MyName}"; ValueData: "Software\{#MyName}\Capabilities"; Flags: uninsdeletevalue; Tasks: register

[Run]
; Evergreen WebView2 runtime, only when the machine has none (NeedsWebView2Bootstrapper
; in [Code]): run the ~2 MB bootstrapper silently (it fetches the runtime from Microsoft),
; then delete it - it is the installer's tool, not part of the installed app. On machines
; that already have the runtime (Windows 11, most Windows 10) both entries are skipped
; and [UninstallDelete] still removes a leftover bootstrapper if setup was interrupted.
Filename: "{app}\WebView2Bootstrapper.exe"; Parameters: "/silent /install"; Flags: runhidden waituntilterminated; Check: NeedsWebView2Bootstrapper
Filename: "{cmd}"; Parameters: "/C del /F /Q ""{app}\WebView2Bootstrapper.exe"""; Flags: runhidden; Check: BootstrapperPresent
Filename: "{app}\{#MyName}.exe"; Description: "{cm:LaunchProgram,{#StringChange(MyName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent

[InstallDelete]
; Pre-build-31 installs carried a >250 MB fixed-version WebView2 runtime in
; {app}\WebView2\. Evergreen installs use the system runtime instead, so reclaim
; the space on upgrade: Inno Setup does not remove unknown files by itself.
Type: filesandordirs; Name: "{app}\WebView2"

[UninstallDelete]
Type: files; Name: "{app}\WebView2Bootstrapper.exe"
; Leftover from builds <= 55 (the dynamic loader beside the exe; build 56+ links the
; loader statically): reclaim it on upgrade/uninstall.
Type: files; Name: "{app}\WebView2Loader.dll"

[Code]
var
  UninstallDataPage: TInputOptionWizardPage;

function EdgeUpdatePv(RootKey: Integer; Subkey: String): Boolean;
var
  Pv: String;
begin
  Result := RegQueryStringValue(RootKey, Subkey, 'pv', Pv) and (Pv <> '');
end;

function BootstrapperPresent: Boolean;
begin
  Result := FileExists(ExpandConstant('{app}\WebView2Bootstrapper.exe'));
end;

{ True when no Evergreen WebView2 runtime is registered (per-machine HKLM - the native
  view for this 64-bit setup, plus the WOW6432Node view - or per-user HKCU) AND the
  bootstrapper was bundled. When both are false/true the [Run] entries above do nothing:
  a machine that already has the runtime never touches the network. }
function NeedsWebView2Bootstrapper: Boolean;
begin
  Result := not EdgeUpdatePv(HKLM, 'SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}') and
            not EdgeUpdatePv(HKLM, 'SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}') and
            not EdgeUpdatePv(HKCU, 'SOFTWARE\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}') and
            BootstrapperPresent;
end;

{ Uninstall data prompt. settings.ini / history.ini are created at run time next to
  PDFbin.exe, so the uninstaller does not know them and used to leave them behind in
  the install folder. When either file exists, the uninstall wizard first shows a
  Keep/Delete page; the files are removed only if the user picks Delete. Default is
  Keep, and a silent uninstall (no page possible) always keeps them. }
procedure InitializeUninstall();
begin
  UninstallDataPage := nil;
  if FileExists(ExpandConstant('{app}\settings.ini')) or
     FileExists(ExpandConstant('{app}\history.ini')) then
  begin
    UninstallDataPage := CreateInputOptionPage(wpWelcome,
      'Keep your settings?', 'PDFbin settings and history',
      'PDFbin created settings.ini and history.ini in the installation folder. ' +
      'Keep them if you might install PDFbin again (a new install into the same folder ' +
      'will pick them up again), or delete them to remove the app without a trace.',
      True, False);
    UninstallDataPage.Add('Keep settings.ini and history.ini');
    UninstallDataPage.Add('Delete settings.ini and history.ini');
    UninstallDataPage.Values[0] := True;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
  begin
    if UninstallDataPage <> nil then
    begin
      if UninstallDataPage.SelectedValueIndex = 1 then
      begin
        DeleteFile(ExpandConstant('{app}\settings.ini'));
        DeleteFile(ExpandConstant('{app}\history.ini'));
      end;
    end;
  end;
end;
