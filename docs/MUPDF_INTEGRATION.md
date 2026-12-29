# Integrating MuPDF into PDFbin

Short answer: **MuPDF is not shipped with PDFbin. You download its source once, build its
`libmupdf` project once with Visual Studio, and from then on PDFbin links the resulting
static libraries from `third_party\mupdf`.** This document is the step-by-step guide; the
project file is already wired for it.

Everything below was verified against the MuPDF **1.28.7** release and the **1.29.0**
development sources (December 2026). Names are the ones those versions use.

## 1. Get the MuPDF sources into `third_party\mupdf`

Pick one of the two ways. Both give you the folder `PDFbin\third_party\mupdf` containing
`include\`, `source\`, `platform\win32\mupdf.sln` and `thirdparty\` (the bundled
FreeType, HarfBuzz, OpenJPEG, JBIG2dec, zlib, Little-CMS, MuJS, Tesseract, ... which
MuPDF needs to build).

**Way A - release archive, no Git needed (recommended for a first build).**

1. Open <https://mupdf.com/releases> and download the newest **source** archive, e.g.
   `mupdf-1.28.7-source.tar.gz` (the `.tar.gz`, not the Windows viewer `.zip`).
2. Extract it (Windows 11: right-click > *Extract All...*; otherwise 7-Zip). You get a
   folder such as `mupdf-1.28.7-source`.
3. Rename that folder to `mupdf` and move it to `PDFbin\third_party\mupdf`, so that this
   file exists: `PDFbin\third_party\mupdf\platform\win32\mupdf.sln`.

The release archive contains the `thirdparty` libraries already checked out, so nothing
else is needed.

**Way B - Git checkout.**

```
cd PDFbin
mkdir third_party
git clone --recursive https://github.com/ArtifexSoftware/mupdf.git third_party/mupdf
```

`--recursive` is required: MuPDF's bundled libraries are git submodules. (A GitHub
"Download ZIP" does **not** include them and will not build.) `master` is the development
version (1.29.x); to use the release instead add `--branch 1.28.7` to the clone command.
To update later: `git pull && git submodule update --init --recursive` inside the folder.

## 2. Build `libmupdf` once (2-10 minutes)

1. In Visual Studio 2026, **open** `PDFbin\third_party\mupdf\platform\win32\mupdf.sln`
   (*File > Open > Project/Solution*).
2. Visual Studio 2026 opens a **"Setup assistant"** panel for the solution, saying
   *"Some projects are targeting older toolsets or might be missing components to build"*
   (MuPDF's project files name the older v142 toolset, which VS 2026 does not have).
   - Tick the checkbox under **"Upgrade to Platform Toolset (v145), MSVC Build Tools for
     x64/x86 (Latest)"** (the item named after the solution, `mupdf`; ticking it covers
     every project in it),
   - click **Apply**,
   - do **not** tick *"Platform Toolset (v142) ... is missing"* and do **not** click
     *Install all*: that would download the old v142 toolset, which is not needed.
   If the panel does not appear, or the projects still show "(Visual Studio 2019)" after
   Apply, read on - the assistant has a quirk.

   **Quirk to know about:** the checkbox in the Setup assistant can be the *project* named
   `mupdf` (the viewer), not the solution. Ticking it retargets only that one project
   (the Output window then says `Retargeting End: 1 completed`), and Solution Explorer
   keeps showing "(Visual Studio 2019)" on the other 28 projects; *Retarget Solution*
   afterwards reports "No toolsets upgrades ... detected" because the startup project is
   now fine. Right-click `libmupdf` > *Properties* > *General* > **Platform Toolset** shows
   the truth (`v142 (not installed)` = not done). The fix is the helper script that applies
   the identical edit to every project file:
   1. *File > Close Solution* in Visual Studio.
   2. Double-click **`PDFbin\tools\retarget_mupdf.cmd`**. It changes
      `<PlatformToolset>v142</PlatformToolset>` to `v145` in every `*.vcxproj` under
      `platform\win32` (plain text edit, nothing else) and lists what it changed.
      (If Windows SmartScreen warns about the script, click *More info > Run anyway*;
      it is a 30-line text file you can read in Notepad.)
   3. Open `mupdf.sln` again. No project shows "(Visual Studio 2019)" any more and the
      Setup assistant has nothing to report. If you still see the tag on a project:
      select all projects (click the first, Shift+click the last) > right-click >
      *Retarget Projects*, if your Visual Studio offers it.
3. In the toolbar set the configuration to **Release** and the platform to **x64**.
4. In Solution Explorer, right-click the project **libmupdf** > **Build**. Only that one;
   the viewer, `mutool` and the other tools are not needed.
   Building `libmupdf` also builds the libraries it depends on (`libthirdparty`,
   `libharfbuzz`, `libextract`, `libmubarcode` + `libzxing`, `libpkcs7`, `libresources`,
   `libtesseract` + `libleptonica`); Tesseract is the slow part. Warnings are normal.
5. Wait for `Build: 11 succeeded` (or similar) in the Output window. If the count shows
   errors, see *Troubleshooting* below.

You now have these files in `PDFbin\third_party\mupdf\platform\win32\x64\Release\`
(or `x64\Debug\` if you built the Debug configuration; PDFbin's Release configuration
wants the Release folder, its Debug configuration accepts either):

```
libmupdf.lib  libthirdparty.lib  libharfbuzz.lib  libextract.lib  libmubarcode.lib
libzxing.lib  libpkcs7.lib  libresources.lib  libtesseract.lib  libleptonica.lib
```

`libcrypto.lib` (OpenSSL, used by `libpkcs7` for PDF signing) lives separately in
`third_party\mupdf\thirdparty\openssl\lib`, with its headers in `...\openssl\include`.
Those are build outputs, not committed sources: CI downloads OpenSSL 3.5.1, builds a
static libcrypto and installs them there (see `.github\workflows\build.yml`); for local
builds see `docs\BUILDING_VS2026.md`.

That is all. Open `PDFbin.sln`, choose **Release | x64**, press F7 / F5.

**Debug builds of PDFbin:** the Debug configuration uses the libraries in
`platform\win32\x64\Debug\` when you built them, and otherwise silently falls back to
the Release ones, which works (MuPDF allocates and frees its own memory; nothing is freed
across the boundary). `libresources.lib` is taken from `x64\Release\` in both cases
(see step 5).

## How the project is wired

`src/PDFbin.vcxproj` defines these user macros (Property Group "UserMacros"):

| Macro | Value | Meaning |
|---|---|---|
| `MuPdfRoot` | `$(SolutionDir)third_party\mupdf\` | where the checkout lives |
| `MuPdfInclude` | `$(MuPdfRoot)include` | added to the include path |
| `MuPdfLibDir` | `...\platform\win32\$(Platform)\$(Configuration)\` | library folder; falls back to `...\Release\` when the configuration's own `libmupdf.lib` is missing |
| `MuPdfLibs` | `libmupdf.lib;libthirdparty.lib;...` | the ten libraries above, linked in that group |

A pre-build step checks that `libmupdf.lib` exists and otherwise stops the build with a
message that points back to this document. If a future MuPDF version renames or drops one
of the sibling libraries, the linker says `LNK1181: cannot open input file 'xyz.lib'`:
list the `x64\Release` folder, edit `MuPdfLibs`, rebuild.

Option B - have Visual Studio build MuPDF with F5 (project reference) - is possible but
not recommended for the first build: `PDFbin.sln` would reference projects that do not
exist until MuPDF is downloaded, and the retarget step has to happen before MSBuild can
build them.

## What must match between the two builds

| Setting | PDFbin | MuPDF (`libmupdf.vcxproj`) | Why |
|---|---|---|---|
| Platform | x64 | x64 | a Win32 library will not link into an x64 exe |
| Runtime library | `/MD` (Release), `/MDd` (Debug) | same (`MultiThreadedDLL` / `MultiThreadedDebugDLL`) | mixing them causes `LNK4098` and heap corruption |
| Configuration | Release links the Release libraries | build Release; Debug optional | the output folder contains the configuration name |
| Toolset | current (VS 2026) | retargeted to current at step 2 | MSBuild stops with `MSB8020` if a project names a toolset that is not installed |

## Upgrading MuPDF later

Replace `third_party\mupdf` with the new release (or `git pull` + `git submodule update
--init --recursive`), repeat step 2, then rebuild PDFbin. The C API PDFbin uses
(`fz_new_context`, `fz_open_document`, `fz_needs_password`, `fz_authenticate_password`,
`fz_count_pages`, `fz_load_page`, `pdf_load_page`, `fz_bound_page`, `fz_lookup_metadata`,
`fz_load_outline`, `pdf_page_label`, `pdf_lookup_page_obj`, `pdf_first_annot` /
`pdf_next_annot`, `pdf_annot_*`, `pdf_annot_obj`, `pdf_field_*`, `pdf_count_layer_config_ui`
/ `pdf_layer_config_ui_info`, `fz_match_page`, `fz_new_pixmap_from_page`) has been stable
for years; the complete list is in `src/engine/document.cpp`.

## How PDFbin calls MuPDF

- Only `src/engine/mupdf_raii.h` and `src/engine/document.cpp` include MuPDF headers
  (`mupdf/pdf.h`, the whole C API); the rest of the program goes through `pdfbin::Document`
  and never sees an `fz_*` name.
- MuPDF reports errors with `fz_try` / `fz_catch` (setjmp/longjmp). All `fz_try` blocks
  live in `guarded()` in `mupdf_raii.h`, which turns them into C++ exceptions
  (`pdfbin::mupdf::Error`). The rule that makes this safe: nothing with a C++ destructor is
  created between `fz_try` and the throw point. Keep to it when adding engine code.
- The PDF-specific functions need a `pdf_document *`; `document.cpp` casts the facade's
  `fz_document *` (MuPDF's own code does the same; the two are pointer-interconvertible).
- We use the C API directly with our own RAII owners rather than MuPDF's generated C++
  wrapper (`mupdfwrap.py`), so there is no Python step and no second library to link.
- Pages are rendered with `fz_new_pixmap_from_page(ctx, page, ctm, fz_device_bgr(ctx), 1)`:
  a 4-channel pixmap in B, G, R, A order with a transparent background, premultiplied -
  exactly the layout Direct2D wants (`DXGI_FORMAT_B8G8R8A8_UNORM`,
  `D2D1_ALPHA_MODE_PREMULTIPLIED`). (There is no `fz_device_bgra`; that is a pdfium name.)

## Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `error MSB3073` / "MuPDF has not been built" in the pre-build step | step 2 has not been done, or was done for another platform/configuration. Build `libmupdf` for **x64 Release**. |
| `MSB8020: The build tools for v142 cannot be found` while building MuPDF | the projects were not (all) retargeted: close the solution, run `tools\retarget_mupdf.cmd`, reopen `mupdf.sln` (step 2, "Quirk to know about"). |
| MuPDF build fails with missing headers such as `ft2build.h` | the sources came from a GitHub ZIP or a clone without `--recursive`; use the release archive or run `git submodule update --init --recursive`. |
| `LNK1181: cannot open input file 'xyz.lib'` when building PDFbin | your MuPDF version produces a different set of libraries: compare with the list in step 2, edit `MuPdfLibs` in `src/PDFbin.vcxproj`. |
| `LNK2019` on `fz_*` / `hb_*` / `FT_*` symbols | a sibling library is missing from `MuPdfLibs`, or the libraries are Win32 while PDFbin is x64. |
| `LNK4098: defaultlib 'MSVCRT' conflicts` | runtime library mismatch; both must be `/MD` (Release) or `/MDd` (Debug). |
| `fatal error C1083: cannot open include file: 'mupdf/fitz.h'` | `third_party\mupdf\include` is missing: the archive was extracted into a sub-folder (e.g. `third_party\mupdf\mupdf-1.28.7-source\`); move the contents up one level. |
| Build of `libtesseract` fails | rare, but Tesseract is the newest C++ in the tree. Check that the Windows SDK in the retarget dialog is 10.0 (latest), and that the "Desktop development with C++" workload is complete. Report the first error; PDFbin's M4 OCR work needs it too. |
| Pages render black or upside down | a regression in PDFbin's page drawing (`src/shell_page.cpp`), not MuPDF. |
