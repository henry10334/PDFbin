# Porting ledger: PdfCraft -> PDFbin

Every crate of [storytold/pdfcraft](https://github.com/storytold/pdfcraft) (and the parts
of its companion repository `storytold/craft-libs` that it uses), with the decision for
each and its status. Three buckets:

- **Replace** - engine code (parsing, rendering, fonts, filters, crypto, writing). Not
  translated; MuPDF provides it. Translating this would be re-implementing MuPDF.
- **Port** - editor logic and semantics. Re-implemented in C++ on MuPDF's object API; the
  Rust is the specification (behaviour, edge cases, tests).
- **Rewrite** - the user interface. Built from scratch in C++ (Win32 + Direct2D); the egui
  code is a layout / shortcut / behaviour reference only.

Status values: *done*, *in progress*, *scheduled (M#)*, *not applicable*.
Milestones: M0 foundation, M1 reader, M2 documents (session, organize, create, protect, reader
extras, CLI), M3 comments + forms + JavaScript, M4 redaction / signatures / OCR / measure,
M5 editing a PDF, M6 export / optimize / compare / standards / print production / accessibility /
actions / automation, M7 the long tail (XFA, 3D, control channel, updates). Every feature pdfcraft
has is in `docs/FEATURE_MATRIX.md` with its milestone.

## pdfcraft crates

| Crate | Bucket | Status | Notes / MuPDF mapping |
|---|---|---|---|
| `geom` | Port | **done** (build 1) | `src/core/geom`: PageRect, Rotation, Homography (perspective.rs), orderQuad, usableQuads (quad_points.rs). All Rust tests ported. |
| `model` | Port (partly) | **done** for the engine-independent half (build 1); page-tree walk = Replace | `src/core/model/page_attributes.*`: kMaxUserUnit, kMinBoxSide, rotation / UserUnit normalisation, visible box (crop clipped to media, US Letter fallback), display size, view matrix. Page tree traversal and inheritance (Resources, MediaBox, CropBox, Rotate) come from MuPDF (`fz_load_page`, `fz_bound_page`, `pdf_page_presentation`). |
| `cos` | Replace | - | COS object model; MuPDF `pdf_obj`. |
| `filters` | Replace | - | Flate / LZW / ASCII85 / CCITT / JBIG2 decoders; MuPDF. |
| `crypt` | Replace | - | Standard security handler RC4/AES; MuPDF `fz_authenticate_password`, `pdf_save_document` encryption options. Needed by M2 (passwords), M4 (protect). |
| `fonts` | Replace | - | Font parsing and shaping; MuPDF. |
| `content` | Replace | - | Content-stream interpreter and renderer (built on hayro); MuPDF. |
| `render` | Replace | - | Rasterisation and the display list; MuPDF `fz_new_pixmap_from_page`. |
| `engine` | Port | **done for M1** (builds 2–20); **the M2 write half landed in build 25** | `src/engine/document.*` is the read half of the session facade: open / close / password, page count, bounds, labels, rotation, metadata, outline, layers (OCG UI), attachments, annotations (list, kind, contents, author, date, colour, opacity, rect), form fields (name, label, type, value, flags, page), text search with hit quads, tagged flag, render to BGRA. Compiled against MuPDF 1.28.7 headers. Build 20 added `PageLayout` (`/PageLayout`, the four values) and `inkBounds(page, zoom)` (the ink of a rendered page, for Fit visible). Build 25 adds the write half: the edit session (MuPDF's journal as pdfcraft's undo history with `MAX_UNDO` snapshots - object fragments instead of byte snapshots, merge on nested operations), `saveBytes`/`saveTo` with incremental update (with `/ModDate` stamped and the snapshot option) or a full rewrite, atomic replace via a temporary file, `revert()` (undo history cleared, as Acrobat), dirty tracking against the saved journal position, protection (`protect`/`removeSecurity`/`SecuritySummary`/`unlock`/`unlockOwner`, the journal-position protection steps written by the save), ISO 32000 permission gating (`allows(Right)`) in every edit, and `Document::blank`/`fromBytes` for Create. Organize / Create / Protect UI and autosave + crash recovery come with the next M2 builds. |
| `organize` | Port | **engine done (build 25)**; page-grid UI pending | Page grid operations: rotate, delete, insert blank / from file, reorder, combine, extract, split, carrying links, form fields, layers. MuPDF: `pdf_graft_mapped_page`, `pdf_delete_page`, `/Rotate`, `pdf_save_document`. |
| `edit` | Port | scheduled (M5) | Text editing and find & replace in Edit-text mode. MuPDF: stext glyph positions + text-only redaction + re-typesetting with the embedded font. |
| `create` | Port | **engine done (build 25)** - `Document::blank`, `Document::fromBytes`/`fromImageBytes`/`fromImages`/`fromText`; UI pending | Blank-document creation and image-to-PDF; MuPDF `pdf_new_document`, `pdf_add_image`. |
| `annot` | Port | scheduled (M3) | Annotation model and appearances; MuPDF `pdf_create_annot`, `pdf_update_appearance`, `pdf_update_annot`. |
| `forms` | Port | scheduled (M3) | AcroForm inspection, filling, field creation, XFDF round-trips; MuPDF `pdf_set_field_value`, `pdf_update_page`. |
| `xfa` | Port | scheduled (M7, the long tail) | XFA forms: `pdfcraft-xfa` lays a dynamic XFA template out into ordinary pages and AcroForm fields (static XFA shows its placeholder page); FormCalc runs through `pdfcraft-js/formcalc`. MuPDF has no XFA support; the FormCalc evaluator is one of the largest subsystems in pdfcraft - the last item ported, and the one to drop if any is. |
| `redact` | Port | scheduled (M4) | Mark / apply redaction; MuPDF `pdf_redact_page`. `geom::usableQuads` already ported because redaction reads `/QuadPoints`. |
| `sign` | Port | scheduled (M4) | Digital signatures; MuPDF `pdf_sign_document`, `pdf_check_signature`. |
| `ocr` | Port | scheduled (M4) | Scan & OCR pipeline; MuPDF built with Tesseract, or an external OCR stage. |
| `measure` | Port | scheduled (M4) | Measurement and page-size tools. |
| `optimize` | Port | scheduled (M6) | Compression / cleanup: garbage collect, compress streams, subset fonts; MuPDF `pdf_save_document` options (garbage, compress, clean, pretty, linear). |
| `compare` | Port | scheduled (M6) | Document comparison (visual + text). |
| `preflight` | Port | scheduled (M6) | PDF/A and preflight rule checks. |
| `export` | Port | scheduled (M6) | Image (PNG), all images, text, HTML, RTF, Markdown (writer only), Word (DOCX), PowerPoint (PPTX). Spreadsheet and PostScript / EPS are pdfcraft placeholders (nothing happens there). |
| `print` | Port | **done** (build 17, M1); imposition **M6** | `Shell::printDocument()` in `src/shell_cmds.cpp`: the Windows Print dialog (`PrintDlgW`, page ranges), each page rendered by the engine at up to 240 dpi, flattened onto white and centred on the paper with GDI (`StartDocW` / `StretchDIBits`). M6 adds pdfcraft's `imposition`: pages per sheet (2-16, four orders, borders, auto-rotation), booklet, poster, what to print (document / with markups / form fields only), scale, paper sizes and units. |
| `xfdf` | Port | scheduled (M3) | XFDF import / export of annotations and form data. |
| `a11y` | Port | scheduled (M6) | Tagged-PDF accessibility tree. |
| `audit` | Port | scheduled (M4) | `audit_redactions`: faux redactions (opaque covers painted over text that is still extractable, and "hidden under white"), redaction marks never applied - reported after Apply and from Sanitize. (Not a general fonts / colour audit.) |
| `oracle` | - | dev tooling, not a feature | External verifier processes (qpdf, ...) that pdfcraft's own test suite runs; a missing oracle is a declared skip or a failure. Nothing to port into PDFbin; PDFbin's tests are the `geom_tests` project. |
| `js` | Port (partly) | scheduled (M3) | Form JavaScript; MuPDF's built-in MuJS covers AcroForm scripts; pdfcraft's own extras ported where needed. |
| `testkit` | Port | ongoing | Test corpus and fixtures; grows with each milestone. |
| `platform` | Rewrite | done for M1 (build 2) | Custom-framed window (`WM_NCCALCSIZE` / `WM_NCHITTEST`), file dialogs, drag-drop, per-monitor DPI, command line; `src/shell.cpp`, `src/shell_cmds.cpp`, `src/main.cpp`. The M0 `app.cpp` / `view.cpp` / `dialogs.cpp` were replaced by the shell in build 2. |
| `ui-egui` | Rewrite | **shell done** (build 2, M1); **reader view done** (build 20); panels fill in with each milestone | The whole frame is pdfcraft's: title bar + tabs, menu bar, mode bar, tools pane + palette + rail, Home view, right panel set, bottom toolbar, find bar, command palette, dialogs, light/dark themes (`docs/UI_SPEC.md`). egui is immediate-mode; PDFbin is Win32 + Direct2D with an in-house immediate-mode widget layer (`src/ui/`). The panels are drawn from the Document facade but are read-only until their tools land. |
| `automation` | Port | scheduled (M6 tools, M7 control channel) | The headless tool set over a `Session` (open, inspect, render, extract, find, edit pages and metadata, undo / redo, save, combine, extract, split; JSON in and out, JSON Schema per tool) drives `pdfbin-cli run` and the MCP server in M6; the live shell's control channel (`crates/ui-egui/src/control`) is M7. |
| `prc`, `prc-render` | Port | scheduled (M7) | 3D annotations: `craft-prc` parses PRC, `prc-render` draws it headless (CPU raster, camera navigation), `annot/threed.rs` and `annot/model3d` add the annotation. MuPDF does not render 3D. |

## craft-libs crates used by pdfcraft

| Crate | Bucket | Status | Notes |
|---|---|---|---|
| `craft-pdf` (cos, crypt, filters, fonts) | Replace | - | The PDF core pdfcraft is built on (hayro underneath); MuPDF replaces it. |
| `craft-ui`, `craft-menu`, `craft-keymap`, `craft-quit` | Rewrite | with each milestone | Shared UI components, menu model, keymap, quit handling. |
| `craft-i18n` | - | **dropped** (build 20) | Interface translations (CLDR plurals) are out of v1 by the user's decision: PDFbin is English-only, no string table. |
| `craft-print`, `craft-cms` | Replace / Port | print done (build 17); imposition and colour conversion **M6** | Printing goes through the Windows Print dialog and GDI (`Shell::printDocument()`); pdfcraft's imposition (`crates/print/src/imposition.rs`) is ported in M6. Display colour management stays with MuPDF; Convert colours (pdfcraft `edit/convert_colours.rs`, craft-cms) is M6. |
| `pages` (`layout.rs`, `ui/view.rs`) | Port | **done** (build 20, M1) | `src/core/layout/page_layout.*` (`place_pages`, `fit_scale`, `spread_first`, the offset range, the zoom ladder) and the page view in `src/shell_page.cpp` (`PageViewState`: fits, `zoom_about`, `go_to`, `reveal_rect`, `KeyMoves`, `run_pass`: centred on a scale change, top kept on a room change) - `tests/page_layout_tests.cpp`. |
| `ui-canvas` (`navigate/wheel.rs`, `scroll_speed.rs`) | Port | **done** (build 20, M1) | `WheelScheme::Scroll` (the reader's): plain wheel pans 100 pt a notch by the scroll speed (paged: turns the page at the row's edge), Shift / Ctrl + wheel pans sideways, Alt + wheel zooms 1.1 a notch about the pointer, Shift + Alt + wheel steps the zoom ladder with the part of a notch kept (`tab->wheelCarry`). |
| `text` (`text_selection.rs`, `find/matches.rs`) | Port | **done** (build 19–20, M1) | `src/shell_select.*` (`TextSelectGesture`: `glyph_at` press / drag, `unit_run` with the pointer's x → `rows_between`, Shift + arrow `Nudge` by character / word / line) and `src/core/find/find_matches.*` (`FindMatches`: the document's hits in order, the current one, the page the search follows from) driving the find bar's search-as-you-type - `tests/find_matches_tests.cpp`. |
| `behavior` (`overlay.rs`) | Port | **done** (build 21) | `src/core/geom/place.*`: `place` - where a popup goes around its anchor (the preferred side unless the other has more room and the content does not fit; kept inside the bounds; height capped to the room; a menu that fits neither side slides over its anchor; a submenu beside a low row opens upward) - used by every popup in `src/shell_views.cpp`, `tests/place_tests.cpp` (the Rust tests). |
| `craft-font-catalog`, `craft-fonts-build` | Port | scheduled (M5) | Installed-font enumeration for "Add text" and embedding; Windows: DirectWrite font enumeration. |
| `craft-zip`, `craft-docpath` | Port | scheduled (M6) | Attachments (zip), safe opening of relative link targets. |
| `craft-update` | Port | scheduled (M7) | "Check for updates..." (Help): compares the running build with the latest release. `craft-nightly` is release plumbing - not ported. |
| `craft-rtf`, `craft-wordmodel`, `craft-docx`, `craft-drawingml`, `craft-pptx`, `craft-opc` | Port | scheduled (M6) | Office export writers (DOCX / RTF / PPTX). |
| `craft-csv`, `craft-xml`, `craft-mime`, `craft-jsonrpc`, `craft-mcp-server`, `craft-markdown` | Port | scheduled (M6) | Export helpers; the MCP server is later. |
| `craft-image-codecs`, `craft-jpeg`, `craft-tiff` | Replace | - | Image codecs; MuPDF (and WIC for UI thumbnails). |
| `edit-session` (vendored) | Port | scheduled (M5) | UI drafts for edit sessions. |

## Applications

| App | Bucket | Status | Notes |
|---|---|---|---|
| `apps/pdfcraft` (desktop) | Rewrite | M0, M1 done | PDFbin itself. |
| `apps/pdfcraft-cli` | Port | scheduled (M2: info, text, render, combine, extract, split; M6: run, mcp) | Command-line tool (`pdfbin-cli`): `info` (JSON: pages, fields, bookmarks, annotations, links, layers, attachments, transitions, warnings, repairs, PDF/A), `text`, `render`, `combine`, `extract`, `split`; `run` (batch of automation tools) and `mcp` (MCP server over stdio) in M6. |
| `apps/pdfcraft-ocr-worker` | Replace | M4 | pdfcraft runs OCR in a worker process (ocrs or a `tesseract` binary); PDFbin uses MuPDF's Tesseract in process. |
| `apps/pdfcraft-web` | - | not applicable | Browser build (wasm32); not a desktop feature. |

## Order of work

M1 (reader): `engine` session, search + text selection (MuPDF stext), page layout modes,
navigation, find, thumbnails, outline, links, print. i18n was in the list and is dropped
(build 20, the user's decision). **Status (build 20): complete.** Session, search, text
selection (glyph granularity: a port of pdfcraft's `PageText` text layer - `crates/render/src/
text.rs` - and of craft-libs' `TextSelectTool` - `crates/pages/src/ui/text_selection.rs`, with
`visual_between` table rows and `nearest`'s gutter rules; see `src/core/text/text_page.*` and
`src/shell_select.*`), the page view (craft-libs `pages/src/layout.rs` and `ui/view.rs`: Single /
Two-up / cover, continuous, gaps, the fits and the zoom ladder, `KeyMoves`, history, `/PageLayout`
and the default view settings; `src/core/layout/page_layout.*`, `src/shell_page.cpp`), the wheel
scheme, pdfcraft's command registry chords (`src/ui/menus.cpp` `shortcutFor`, `Shell` key
handling), find (`FindMatches`, search as you type, next / previous across pages), thumbnails
(Pages panel), outline (Bookmarks panel), links, print and the pdfcraft shell are done.
**M2 - Documents (status, build 25):** the engine write half is done and ASan-clean (incremental
save verified byte-for-byte against the pre-save prefix, second-save ordering, undo-to-clean,
protection write/remove, permission denial wording, PDF/X identification removal, blank-document
save/reopen/incremental save), and the shell wires File > Save / Save as / Revert, Undo / Redo,
the modified tab marker and the unsaved-changes close prompt with pdfcraft's wording and button
order. Organize (page grid), Create and Protect *interfaces*, autosave + crash recovery, document
rename, open parameters and `pdfbin-cli` are **not** in this build; the engine portions they need
are in place. i18n stays dropped (build 20). The whole of pdfcraft is accounted for in
`docs/FEATURE_MATRIX.md` (every registered command,
catalogue tool, panel, quick tool, mode, app and craft-libs crate, with its milestone). Build 21
also updates the "Planned" notes in `src/ui/catalog.cpp` to PDFbin's milestone numbers (Edit a
PDF M5, Protect M2, JavaScript M3, print production M6; search index and the AI assistant stay
as pdfcraft has them).

**M2 - Documents** (`engine` write half: `session/`, `editing/`, `persist/recovery.rs`; `organize`;
`create`; `crypt`; `pdfbin-cli`): the edit session (change notifications, undo / redo, Save / Save
as with incremental + atomic `pdf_save_document`, Revert, unsaved markers, close prompt, autosave +
crash recovery, document rename, open parameters `#page=` / `#nameddest=`); Organize (page grid:
select, reorder, rotate, delete, insert blank / from file, replace, extract, split - every N,
before pages, by size, at bookmarks -, duplicate, reverse, copy / cut / paste pages, Combine files
(list and grid views), page labels, page boxes, crop (dialog and the drag tool), page transitions,
page properties, the presenter, bookmarks - new, edit, from structure, from text styles, suggest
outline, import / export -, attachments add / remove / open / save, metadata + XMP, initial view,
templates, prune, dedupe); Create (blank, images, clipboard, text, multiple files / separate PDFs,
Office documents through a LibreOffice sidecar); Protect (passwords, permissions, unlock, remove,
properties); reader extras (Advanced search + Search panel, snapshot, marquee zoom, split view,
F8, word count, tooltips, tab groups, page context menu, Pin a tool, zoom dropdown, per-document
last view, units, Layers toggle, rich copy, copy image, relative link targets); `pdfbin-cli`
(info, text, render, combine, extract, split).
**M3 - Review & forms** (`annot`, `forms`, `xfdf`, `js`): every comment tool (sticky note,
highlight, underline, strikethrough, squiggly, freehand highlight, text box, ink, line, arrow,
rectangle, oval, polygon, polyline, cloud, callout, caret, replace text, attach, eraser, stamp,
custom stamps) with properties, replies, colours, flatten, import / export, copy / paste, hide all,
the comment summary and the Comments panel (editing); forms (fill, Prepare a form, Detect form
fields, Clear form, field properties, tab order rows / columns / structure, calculation order,
flatten, duplicate field, text field table, bulk fields, import / export data as FDF / XFDF / XML /
CSV / tab text, the ten field tools, the Fields panel (editing)); AcroForm JavaScript on MuJS
(field scripts, document scripts, the console).
**M4 - Redact, sign, OCR, measure** (`redact`, `audit`, `sign`, `ocr`, `measure`): redaction
marks (text and images, pages, find text and redact), properties, apply with the verification
pass, clear, Sanitize, Remove hidden information, the faux-redaction audit; Fill & Sign (text,
check, cross, dot, line, date, signature, initials; saved signatures and the scan from a photo);
digital signatures (PAdES B-B, PKCS#12 / Windows certificate store, certify visible / invisible,
validate, the Signatures panel; timestamp when pdfcraft exposes it); Scan & OCR (recognize,
batch, enhance scanned file, enhance camera image, correct recognized text; MuPDF's Tesseract);
Measure (distance, perimeter, area, scale, info, snapping, CSV export).
**M5 - Edit a PDF** (`edit`, `craft-font-catalog`, `craft-fonts-build`, `edit-session`): Edit
text & images (click a line to edit it, re-typeset with the embedded font, Format text, paragraph
alignment / spacing, superscript / subscript, bidi and Indic), Add text (installed fonts through
DirectWrite), Add image, copy / cut / paste objects, Header & footer, Watermark, Background, Bates
numbering, links (add / edit, from URLs, remove all), Attach file, Find & replace.
**M6 - Export, optimize, compare, standards, print production, accessibility, actions,
automation** (`export`, `optimize`, `compare`, `preflight`, `a11y`, print imposition, colour
conversion, `craft-docx` / `pptx` / `rtf` / `html` / `markdown` / `wordmodel` / `csv` / `xml` /
`zip` / `jsonrpc` / `mcp-server`): Export (image, all images, text, HTML, RTF, Markdown, Word,
PowerPoint); Reduce file size, Optimize PDF, Audit space usage; Compare files and the Compare
panel; PDF/A-2b / -3b verify and save (PDF/X, PDF/UA and the Preflight dialog when pdfcraft has
them); print production (printer marks, Convert colours, Fix hairlines, print readiness,
imposition); the Accessibility Checker (32 rules), fixes, autotag, tag form fields, alternate
text, reading options, Find untagged content, the report, the Tags panel; Action Wizard and
Prepare for distribution; `pdfbin-cli run` and `mcp`; the Convert mode.
**M7 - The long tail** (`xfa`, `prc`, `prc-render`, the control channel, `craft-update`): XFA
forms (static and dynamic, FormCalc), PRC 3D annotations, the live shell's control channel,
Check for updates.

Not carried: pdfcraft's own placeholders (the catalogue tools with no handler there: spreadsheet
and PostScript export, certificate encryption, the timestamp menu item, geospatial measure,
output preview, the Preflight dialog, PDF/X and PDF/UA, three guided actions, Fix reading order,
the embedded search index, document actions), the AI assistant (an optional pluggable provider
in pdfcraft - taken up only if a provider is wanted), the web build and the release plumbing
(not desktop features), `oracle` (test tooling) and `craft-i18n` (dropped, build 20).
