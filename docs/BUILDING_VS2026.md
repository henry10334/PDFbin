# Building PDFbin with Visual Studio 2026

This archive is self-contained: PDFbin's source plus the complete MuPDF 1.29.0
sources (with its bundled libraries) in `third_party\mupdf`, already retargeted to
the Visual Studio 2026 toolset (v145). PDFbin itself is build **1.0.0.63**.

## What you need

- **Visual Studio 2026** with the **Desktop development with C++** workload
  (MSVC v145 build tools, C++ ATL/MFC optional, Windows 11 SDK 10.0).
  Nothing else: no separate MuPDF download, no CMake, no Python.

## Build (two steps, once)

MuPDF is a set of static-library projects. Build them first (this mirrors
`docs\MUPDF_INTEGRATION.md`), then build PDFbin, which links the resulting `.lib`
files from `third_party\mupdf\platform\win32\x64\Release\`.

### Step 1 - build the MuPDF libraries

1. Open `third_party\mupdf\platform\win32\mupdf.sln`.
2. Set **Release | x64** in the toolbar.
3. Right-click project **libmupdf** > **Build** (it also builds libthirdparty,
   libharfbuzz, libextract, libmubarcode + libzxing, libpkcs7, libresources,
   libtesseract + libleptonica). First build takes a few minutes; warnings are normal.
4. Command-line equivalent (from a *Developer Command Prompt for VS 2026*):

   ```
   msbuild third_party\mupdf\platform\win32\mupdf.sln /p:Configuration=Release /p:Platform=x64 /t:libmupdf
   ```

The projects in this archive already name toolset **v145**, so there should be no
retarget prompt. If Visual Studio ever reports `MSB8020` (missing v142 toolset),
close the solution and run `tools\retarget_mupdf.cmd`, then reopen — see
`docs\MUPDF_INTEGRATION.md`, step 2.

### Step 2 - build PDFbin

1. Open `PDFbin.sln`.
2. Set **Release | x64**, then **Build > Build Solution** (F7) — or just press **F5**
   to build and run.
3. The program lands in `build\x64\Release\PDFbin.exe`, with the Visual C++ runtime
   DLLs copied next to it automatically (Release only).

Command-line equivalent:

```
msbuild PDFbin.sln /p:Configuration=Release /p:Platform=x64
```

Rebuilds after that are just step 2 (F7). Repeat step 1 only after changing
anything under `third_party\mupdf`.

## Notes and known limits

- **Debug builds:** PDFbin's Debug configuration uses MuPDF Debug libraries if you
  built them (`x64\Debug`), otherwise it silently falls back to the Release ones
  (see `src\PDFbin.vcxproj`). Building MuPDF Debug is optional.
- **Signing / PKCS#7 (OpenSSL):** the plain `Release|x64` MuPDF configuration builds
  `libpkcs7` **with** OpenSSL (`HAVE_LIBCRYPTO`), exactly as upstream intends - so
  step 1 needs OpenSSL first: headers under
  `third_party\mupdf\thirdparty\openssl\include\openssl` and a static `libcrypto.lib`
  in `third_party\mupdf\thirdparty\openssl\lib`. CI builds OpenSSL 3.5.1 from source
  and puts them there automatically (and caches them). Locally: download the OpenSSL
  3.5.1 source, open a Visual Studio developer prompt in it, run
  `perl Configure VC-WIN64A no-shared no-asm no-tests && nmake build_sw`, then copy
  `include\openssl` into the folder above and its `libcrypto*.lib` renamed to
  `libcrypto.lib`. Without them the `libpkcs7` compile fails on the missing
  `openssl/*.h` headers. (The plain Debug MuPDF configurations still build the stub,
  so signing reports unavailable in full-Debug builds.)
- **OCR** works through MuPDF's bundled Tesseract/Leptonica (built in step 1);
  Tesseract language data (`*.traineddata`) is a runtime download, not bundled.
- If the PDFbin build stops at the pre-build check ("MuPDF has not been built"),
  step 1 was skipped or built for the wrong platform/configuration.
- Full background, settings-matching table and troubleshooting:
  `docs\MUPDF_INTEGRATION.md`.
