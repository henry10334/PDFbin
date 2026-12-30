# PDFbin

A PDF reader and editor for Windows 11, written in C++20 with Win32 + Direct2D, built with
Visual Studio 2026. The PDF engine is [MuPDF](https://github.com/ArtifexSoftware/mupdf)
(AGPL-3.0). The editor's behaviour is a C++ re-implementation of
[PdfCraft](https://github.com/storytold/pdfcraft) (MIT OR Apache-2.0); see
`docs/PORTING_LEDGER.md` for what has been ported so far and `docs/FEATURE_MATRIX.md` for every
pdfcraft feature and the milestone PDFbin gives it.

**Current version: 1.0.0, build 2.** Status: *M1 - the pdfcraft shell, first compile.* The
whole interface is now the pdfcraft layout (`docs/UI_SPEC.md` is the contract): custom
title bar with tab strip and caption buttons, menu bar (File / Edit / Pages / View / Sign /
Window / Help), the All-tools pane with the 48x400 tool palette and 52 pt rail, the Home
view, the right panel set (Comments, Bookmarks, Page thumbnails, Form fields, Layers,
Attachments, Signatures, Accessibility, Tags, Search, Compare), the bottom toolbar with
page/zoom/display controls, the find bar, the command palette (Ctrl+K), toasts, the About
and Preferences dialogs, light and dark themes. It opens PDFs through MuPDF, renders pages
into a Direct2D canvas with continuous and two-up display modes, bookmarks, thumbnails,
layers, attachments, form fields, annotations and text search, and it is drawn on a single
immediate-mode Direct2D canvas. **This build has not been compiled with MSVC yet** - it was
only syntax-checked on Linux with a Win32 header stub; the first Visual Studio build is the
next step and its error list will drive build 3. The editing tools themselves (organize,
annotate, fill forms, redact, sign, edit text) open their pdfcraft panels but are not
implemented yet; the ledger says what comes next.

## Requirements

- Windows 11, Visual Studio 2026 with the **Desktop development with C++** workload
  (MSVC, Windows 11 SDK, C++20).
- Git (to fetch MuPDF's sources with its submodules).
- Nothing else: no CMake, no vcpkg, no package manager.

## Getting MuPDF (once)

PDFbin renders with [MuPDF](https://mupdf.com), which is **not included** in this
repository: you download its source once and build its library once with Visual Studio
(a few minutes). Then `PDFbin.sln` finds it automatically.

1. **Download the source archive** from <https://mupdf.com/releases>: the newest
   `mupdf-1.xx.x-source.tar.gz` (the source `.tar.gz`, not the Windows viewer `.zip`).
   (Or, with Git: `git clone --recursive https://github.com/ArtifexSoftware/mupdf.git
   third_party/mupdf` from the PDFbin folder.)
2. **Extract it**, rename the folder (e.g. `mupdf-1.28.7-source`) to `mupdf`, and move it
   so that this file exists: `PDFbin\third_party\mupdf\platform\win32\mupdf.sln`.
3. **Build the library**: open that `mupdf.sln` in Visual Studio 2026, accept the
   retarget prompt, set **Release** and **x64**, right-click the project **libmupdf** >
   **Build**. Wait for the build to finish. You now have `libmupdf.lib` (and its companion
   libraries) in `third_party\mupdf\platform\win32\x64\Release\`.
4. Open `PDFbin.sln`, choose **Release | x64**, press F5.

The pre-build step stops with a clear message if step 3 has not been done. The full story,
the exact list of libraries, Debug-build notes and a troubleshooting table are in
`docs/MUPDF_INTEGRATION.md`.

## Build and run

Open `PDFbin.sln`, choose **Release | x64**, press **F5** (or **Ctrl+Shift+B**).
Output: `build\x64\Release\PDFbin.exe`. The `geom_tests` project builds and runs the tests
for the ported crates on every build.

You can also pass a PDF on the command line, drop one on the window, or use File > Open.
The Release build also copies the Visual C++ runtime DLLs next to the exe (app-local
deployment), so the `build\\x64\\Release` folder is a complete, self-contained program folder.

**OCR language data:** recognizing scanned text (Edit > Scan & OCR) runs MuPDF's
Tesseract engine, which needs a `<language>.traineddata` file. Shipped builds carry
`eng.traineddata` from the tesseract-ocr [tessdata_best](https://github.com/tesseract-ocr/tessdata_best)
project (the full-size best-accuracy LSTM model, ~15 MB; build 56+, was tessdata_fast) in
`tessdata\` beside the exe - CI fetches it with `tools\fetch_tessdata.ps1` into
`build\tessdata\` (the installer ships it as `tessdata\`). Run the script yourself with
`-Language <code>` for other languages, and the OCR dialog can also browse to any tessdata
folder. Without data, OCR says where to put it instead of failing.

**WebView2 (in-app web/AI search):** the overlay uses the machine's Evergreen WebView2
runtime (Windows ships and updates it). Since build 57 the loader is compiled straight
into `PDFbin.exe` from source (`src\webview2_loader.cpp`, the SumatraPDF/wry technique;
only the SDK headers are vendored, from the Microsoft.Web.WebView2 1.0.4443.33 package) - no
`WebView2Loader.dll` beside the exe any more (builds <= 55 shipped the ~160 KB dynamic
loader). The installer still ships Microsoft's ~2 MB Evergreen bootstrapper (run at install
time only on PCs that have no runtime yet); run `tools\fetch_webview2_evergreen.ps1` once
to fetch it into `build\webview2\` before building the installer - no 250 MB runtime
folder is bundled any more.

**Crash recovery:** unsaved work is snapshotted into `%TEMP%\\PDFbin\\recovery\\` as you edit.
A clean quit clears it; if PDFbin crashes, the next launch reopens the recovered tabs
(unsaved changes included, marked modified until saved). Turn it off in
Edit > Preferences > General ("Recover documents after a crash").

## Settings

PDFbin keeps **`settings.ini`** (preferences, window placement) and **`history.ini`** (open
documents, recent files) next to `PDFbin.exe` - the install directory - in plain INI text (UTF-8;
safe to edit, delete to reset). If that folder is read-only, both fall back to `%APPDATA%\PDFbin\`; data
written there by builds 1-17 is imported once. Edit > Preferences (Ctrl+,) edits the settings:

| Page | Settings |
|---|---|
| General | Open files in a new tab (or replace the current tab); remember window size and position |
| Appearance | Theme: System / Light / Dark; view rail side |
| Documents | Page layout (single, two pages, continuous, two pages continuous); gaps between pages; default zoom (fit width / fit page / 100 %); ignore accents when searching; run document JavaScript; reopen documents from the last session |
| Rendering | Anti-aliasing (off / low / medium / high); smooth text; colour management (ICC); page resolution (100 / 150 / 200 %); night mode; cache size (128 MB - 1 GB) |
| Tools | Show the tools pane; show the menu bar |
| Shortcuts | Keyboard reference |
| Advanced | Settings file location, open its folder, reset all settings |

## Building the Windows installer

PDFbin ships as a normal Windows installer (not a portable zip): Program Files location,
Start Menu shortcut, entry in *Apps & Features* with version and uninstaller, licence text,
optional desktop icon, and registration as a candidate PDF viewer in *Open with* / *Default
apps* (it never takes over the user's current default). The installer is produced by
[Inno Setup 6](https://jrsoftware.org/isinfo.php) (free) from `installer/PDFbin.iss`.

1. Install Inno Setup 6 (once): <https://jrsoftware.org/isinfo.php> - "Inno Setup 6",
   default options.
2. Build PDFbin as **Release | x64** (step above). The build copies the VC++ runtime DLLs
   next to `PDFbin.exe`; the installer packages the whole folder.
3. Double-click **`tools\\make_installer.cmd`** (or open `installer\\PDFbin.iss` in the Inno
   Setup compiler and press Ctrl+F9).
4. Result: **`build\\installer\\PDFbin-Setup-1.0.0.exe`** - a single setup file to distribute.
   When the version changes, update `MyVersion` / `MyBuild` at the top of `PDFbin.iss` to
   match `src/version.h`.

## Project layout

```
PDFbin.sln                 solution (x64, Debug/Release)
src/
  main.cpp                 wWinMain: COM init, DPI awareness, Shell
  shell.h                  the Shell class: state, tabs, layout geometry, message handlers
  shell_internal.h         constants and helpers shared by the five shell .cpp parts
  shell.cpp                window, custom frame (WM_NCCALCSIZE/NCHITTEST), input, mode bar,
                           title bar, tabs, tools pane, rail, bottom toolbar, toasts
  shell_draw.cpp           layout + render loop, Home view, right panel frame
  shell_page.cpp           page area, find bar, right panels (bookmarks, thumbnails, fields,
                           layers, attachments, comments, search, ...), dialogs
  shell_views.cpp          All-tools / Edit / Convert / E-Sign views, tool groups, palette
  shell_cmds.cpp           command dispatch (every menu item), file open/save, About, preferences
  page_cache.h/.cpp        rendered page bitmaps keyed by (tab, page, zoom)
  util.h/.cpp              WinError, string conversion, DPI, formatting (namespace pdfbin::util)
  version.h                version + build number (single source of truth, also read by the .rc)
  resource.h, PDFbin.rc    icon + VERSIONINFO
  PDFbin.manifest          PerMonitorV2 DPI, Common Controls v6, long paths
  messages.h               private window messages
  engine/
    mupdf_raii.h           RAII over fz_context / fz_document / fz_page; the only place fz_try lives
    document.h/.cpp        Document facade: open, passwords, pages, metadata, outline, layers,
                           attachments, annotations, fields, text search, render to BGRA
  ui/                      the immediate-mode toolkit the shell is written against
    ui.h/.cpp              widgets: buttons, toggles, text fields, lists, scroll bars, menus
    graphics.h/.cpp        D3D11 swap chain + D2D device context + DirectWrite formats
    theme.h/.cpp           light/dark palettes as portable Colour values
    icon.h/.cpp            SVG icon cache (geometry per icon, filled per call)
    icons_data.h           the 111 Lucide icon paths used by pdfcraft
    svg_shapes.cpp, svg_geometry.cpp   SVG path parser -> ID2D1PathGeometry
    catalog.h/.cpp         the tool catalogue (23 groups, pdfcraft TOOL_GROUPS / TOOL_CATEGORIES)
    menus.h/.cpp           menu bar model, CommandId, accelerator table
  core/                    C++ ports of PdfCraft crates (engine-independent)
    geom/                  pdfcraft-geom: PageRect, Rotation, Homography, orderQuad, usableQuads
    model/                 pdfcraft-model (engine-independent part): page attributes, view matrix
tests/                     geom_tests (ported Rust tests: geom, settings, text layer, text field editing, page layout, find matches, popup placement), svg_tests (icon path parser)
docs/                      UI_SPEC (the GUI contract), FEATURE_MATRIX, MUPDF_INTEGRATION, PORTING_LEDGER, VERSIONING
assets/                    the app icon (pdfbin.ico) and its sources
tools/                    make_icon.py (icon), fetch_icons.py (Lucide icon set)
third_party/mupdf/         MuPDF checkout (not committed)
CHANGELOG.md               one entry per build
```

## Versioning

`1.0.0`, build number starts at 1 and increases by one with every change to the source tree;
every build gets an entry in `CHANGELOG.md`. The numbers live in `src/version.h` and feed the
window title, About box and the exe's version resource. See `docs/VERSIONING.md`.

## License

AGPL-3.0 (required by MuPDF). PdfCraft-derived code is dual-licensed MIT OR Apache-2.0
upstream; "PdfCraft" and "ArtCraft" are trademarks of their authors and are not used for
this product. See `LICENSE` and `NOTICE.md`.
