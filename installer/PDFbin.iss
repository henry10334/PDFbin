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
;   - adds an entry to Apps & Features with the version, icon and an uninstaller.
;
; Keep MyVersion / MyBuild in sync with src\version.h.

#define MyName      "PDFbin"
#define MyPublisher "PDFbin contributors"
#define MyVersion   "1.0.0"
#define MyBuild     "30"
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
; Bundled fixed-version WebView2 runtime (build\webview2\<version>\, fetched by
; tools\fetch_webview2_runtime.ps1). Microsoft permits redistributing the runtime with
; the app, so the in-app AI panel works on PCs with no WebView2 runtime installed.
; The app loads it from {app}\WebView2\<version>\WebView2Loader.dll (see src\webview2.cpp).
; No skipifsourcedoesntexist: the installer build must FAIL if the runtime was not fetched.
Source: "..\build\webview2\**"; DestDir: "{app}\WebView2"; Flags: recursesubdirs ignoreversion
; OCR language data (tessdata, e.g. eng.traineddata from the tesseract-ocr tessdata_fast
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
Filename: "{app}\{#MyName}.exe"; Description: "{cm:LaunchProgram,{#StringChange(MyName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent
