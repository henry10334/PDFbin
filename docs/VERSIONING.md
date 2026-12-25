# Versioning

## Numbers

- `src/version.h` is the single source of truth:

  | Macro | Meaning | Build 1 |
  |---|---|---|
  | `PDFBIN_VERSION_MAJOR` | major | 1 |
  | `PDFBIN_VERSION_MINOR` | minor | 0 |
  | `PDFBIN_VERSION_PATCH` | patch | 0 |
  | `PDFBIN_VERSION_BUILD` | build: +1 for every change to the source tree | 1 |
  | `PDFBIN_VERSION_STRING` | `"major.minor.patch"` | `"1.0.0"` |
  | `PDFBIN_VERSION_FULL_STRING` | `"major.minor.patch.build"` | `"1.0.0.1"` |

- The numeric macros feed `FILEVERSION` / `PRODUCTVERSION` in `PDFbin.rc`; the strings feed
  the window title, the About box and the `FileVersion` / `ProductVersion` strings. Keep all
  of them in sync when bumping.

## Rules

1. **Every change to anything under `src/`, `tests/` or `assets/` that changes the built
   program bumps the build number by one.** Documentation-only changes do not.
2. Every build-number bump adds an entry to `CHANGELOG.md` with the heading
   `## <version> (build <n>) - <YYYY-MM-DD>` and an `Added` / `Changed` / `Fixed` list.
3. The first build of a new release line is build 1; the build number does not reset for
   patch releases (1.0.1 continues from the last 1.0.0 build).
4. Tag releases in git as `v1.0.0-b17` (version + build).
