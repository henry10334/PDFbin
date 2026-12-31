# Notice

PDFbin contains work re-implemented from the following open-source projects. Their
licenses apply to the parts that derive from them.

## MuPDF

- Project: MuPDF, https://mupdf.com / https://github.com/ArtifexSoftware/mupdf
- Copyright (c) 2006-2026 Artifex Software, Inc.
- License: GNU Affero General Public License v3.0 (or a commercial license from Artifex).
- Use: the PDF engine, linked as a static library from `third_party/mupdf`.

## PdfCraft

- Project: PdfCraft, https://github.com/storytold/pdfcraft (and `storytold/craft-libs`)
- License: MIT OR Apache-2.0, at the recipient's option.
- Use: the editor's behaviour, algorithms and tests are ported from its Rust crates
  (`geom`, `model`, and the crates listed in `docs/PORTING_LEDGER.md`). The C++ in
  `src/core/` is a translation of those crates.
- "PdfCraft" and "ArtCraft" are names and marks of their authors. PDFbin is not affiliated
  with or endorsed by them, and does not use their names or logos.

## Microsoft Edge WebView2 Runtime

- Project: Microsoft Edge WebView2 Runtime, https://developer.microsoft.com/microsoft-edge/webview2
- Copyright (c) Microsoft Corporation.
- License: Microsoft Software License Terms for the Microsoft Edge WebView2 Runtime
  (redistributable - Microsoft explicitly permits distributing the runtime with apps).
- Use: the Evergreen runtime installed on the machine (Windows ships and updates it).
  PDFbin ships only the SDK's loader DLL (`WebView2Loader.dll`) beside its exe, plus
  Microsoft's ~2 MB Evergreen bootstrapper, which the installer runs only on PCs with no
  runtime yet; `src/webview2.cpp` loads the loader to render the in-app web/AI panel.
  (Installs before build 31 bundled a fixed-version runtime under `WebView2\` instead;
  that layout is still recognized as a fallback.)

## Application icon

`assets/pdfbin.ico` was generated from the logo supplied by the project owner
(`assets/source/pdfbin-logo-source.webp`) with `tools/make_icon.py`.
