# PDFbin UI specification — the pdfcraft interface in C++

This document is the contract for PDFbin's window. It describes the interface of
[pdfcraft](https://github.com/storytold/pdfcraft) (v0.23.1, `crates/ui-egui`) as read from its
Rust source and from its own screenshots (`docs/reference/pdfcraft/*.png`), and how PDFbin
recreates it with Win32 + Direct2D + DirectWrite. The rule for every question not answered
here: **what pdfcraft does is what PDFbin does.**

pdfcraft is an egui ("immediate mode") program. PDFbin's `src/ui/` is a small immediate-mode
layer with the same model (`Ui::frame` draws the window every time anything changes and each
widget answers its own input), so the structure of pdfcraft's code maps one-to-one onto PDFbin's:

| pdfcraft (Rust)                 | PDFbin (C++)                        |
|---------------------------------|-------------------------------------|
| `chrome.rs` `AppShell`          | `src/shell.cpp` `Shell::layout`     |
| `chrome/doc_tabs.rs`            | `Shell::titleBar`                   |
| `chrome/mode_bar.rs`            | `Shell::modeBar`                    |
| `panels/side_panels.rs` (dock)  | `Shell::body` (tools pane, page area, right panels, rail) |
| `panels/all_tools_ui.rs`        | `ToolsPane` (quick list) and the Home view tiles |
| `panels/right.rs` + `comments_panel.rs` | `RightPanels`             |
| `chrome/view_rail.rs`           | `Shell::viewRail`                   |
| `canvas.rs`                     | `src/view.cpp` `DocumentView` (MuPDF) + `Shell::pageArea` |
| `canvas/bars.rs` floating toolbar | `Shell::toolPalette`              |
| `home.rs`                       | `HomeView`                          |
| `menus.rs`                      | `Shell::menuBar` + `menus.cpp`      |
| `icons.rs` + `build.rs` SVGs    | `src/ui/icons_data.h` (Lucide, ISC) |

## 1. Window

* Windows 11, custom (client-side) title bar; standard minimise / maximise / close caption
  buttons drawn by PDFbin (`DWMWA_USE_IMMERSIVE_DARK_MODE` so the system frame matches).
* Minimum size 640 × 420 DIP. The window opens maximised-to-work-area on first run.
* Title: the active document's file name; otherwise "PDFbin".
* Light and dark appearance. `System` follows Windows' app theme; `Light` / `Dark` force it.
  The title bar's appearance button cycles **System → Light → Dark**; its context menu opens
  Preferences ▸ Appearance. (`app/settings.rs`, `menus.rs` THEMES.)

## 2. Layout — top to bottom

```
┌──────────────────────────────────────────────────────────────────────────────────┐
│ title bar 42 pt  [⌂] [📄 name.pdf ×][+ Open]            …  [Discord][?][☾][⚙]    │
├──────────────────────────────────────────────────────────────────────────────────┤
│ mode bar 50 pt   [▤ Menu]  All tools · Read · Edit · Convert · E-Sign   [🔍 Find tools and commands ⌘K] [i][💾][🖨] │
├──────────┬──────────────────────────────────────────────────────┬───────────┬───┤
│ Tools    │  page area                                            │ Comments  │ v │
│ pane     │  ┌─┐                                                   │ 20     ×  │ i │
│ 272 pt   │  │▲│ tool palette (floating)        notice banner      │ Page 1  2 │   │
│          │  │✋│                                    ┌────────┐   │  ● Note… │ r │
│ All tools│  │💬│                                    │  page  │   │  ● …     │   │
│      ×   │  │✎│                                    │        │   │ Page 9 15│ ⌕ │
│ 🔍 Search│  │╱│                                    └────────┘   │  ● …     │   │
│ ▸ list   │                                                       │  └ reply │ ▣ │
│ View more│                                                       │        × │ 11│
├──────────┴───────────────────────────────────────────────────────┴───────────┴───┤
│ (no status bar)                                                      toasts ▭  │
└──────────────────────────────────────────────────────────────────────────────────┘
```

### 2.1 Title bar (`chrome.rs` `title_bar`, 42 pt)

Background `#e9e9eb` (dark `#1b1b1e`), no bottom border; the document tab strip sits on it.

* **Leading:** `home` icon button (selected while on Home, i.e. no document). Then the
  **document tabs**: each is "📄 *file name*" with a `×`; the active tab has a lighter fill
  (`#f7f7f8` / dark `#303035`) and shows its close button; inactive tabs show `×` on hover.
  Unsaved changes put a `●` before the name. After the last tab a "+ Open" text button.
  Dragging a tab reorders it. Right-click opens the tab context menu (Close, Close others,
  Close all, Copy path, Show in folder, Revert, Duplicate tab; `menus/tab_context.rs`).
* **Trailing:** Discord (`messages-square`), Shortcuts (`circle-help` → the Shortcuts dialog),
  Appearance (`monitor` / `sun` / `moon`), Settings (`settings` → Preferences).
* Double-click on empty title bar space toggles maximise; dragging moves the window.

### 2.2 Mode bar (`chrome/mode_bar.rs`, 50 pt)

Background `#ffffff` (dark `#26262a`), 1 pt bottom border `#e1e1e4` (`#323238`).

* **"Menu" button** (`panel-left` icon + "Menu") — opens the menu bar's menus as a dropdown.
  Shown because Windows builds have no native menu (`native_menu = None`). Clicking it
  toggles a horizontal menu bar (File Edit View Sign Window Help) *above* the mode bar.
* **Mode strip** (`TabStrip`, text tabs): **All tools · Read · Edit · Convert · E-Sign**.
  The active tab is semibold with a 2 pt accent underline; the strip is left-aligned next
  to Menu. "Read" is a command (`view.read_mode`), not a persistent tab: choosing it enters
  Read mode (mode bar and panels hidden, page only) and leaves the strip.
* **Trailing:** `CommandSearch` — a 240 pt pill-shaped field "Find tools and commands" with
  `search` icon and the `⌘K` / `Ctrl K` hint; under 256 pt of room it collapses to the
  `search` icon. Both open the **command palette** overlay. Then icon buttons `info`
  (Properties), `save` (Save), `printer` (Print), hidden when less than 200 pt remain.
* Hidden by a document's viewer preferences (`viewer_prefs.rs`): menubar, toolbar (this
  bar), window UI.

### 2.3 Body — the dock (`panels/side_panels.rs::default_workspace`)

Four columns, left to right (default rail side = right):

| Column | Width | Contents |
|--------|-------|----------|
| Tools pane | **272 pt** (resizable, 200–480) | quick list of tool groups (§2.3.1), or a tool's options panel |
| Toolbar (floating) | 48 × 400 at (pane + 10, 14) | the vertical tool palette (§2.3.3) |
| Page area | remainder (80 % share) | notice banner, pages on the canvas, Find bar, selection popups |
| Side-panel group + rail | rail **52 pt**; open panel 280–520 pt (default 320) | the collapsed panel icons, or one open panel with its header |

The left pane and the right panel are each followed by a 1 pt splitter (`#e1e1e4`) that can
be dragged; dropping the pane to its minimum closes it. The page area starts 3 pt past the
splitter. Dropping files anywhere shows a full-window veil "Drop to open the files".

#### 2.3.1 Tools pane (left, "All tools")

* Header: title "All tools" (semibold 13 pt) with a `minimize-2` collapse button at the right
  (closes the pane; "Menu" or `panel_left` reopens it).
* A search field "Search tools and commands…" (`TextField::search`, rounded 8 pt, `#f3f3f5`).
* Below it the **quick list**: one row per tool group in catalog order (§4): 20 pt Lucide icon
  in the group's hue, label 13 pt `#15151a`, row height 34 pt, hover `#f0f0f2`, selected row
  `#e3ecfd`-tinted with the icon tile filled in the hue at 12 % alpha. Groups that are not
  Ready are dimmed (40 % alpha) and carry "Planned M*n*" as detail text.
* After the last Ready group a "View more" link (accent) opens the **All tools view** — the
  tile grid of §3.2 over the page area.
* Selecting a group replaces the pane's body with that tool's options (the tool UIs in
  `tools/*`), each with the same header pattern (title + back/minimize).

#### 2.3.2 Page area

* Background (canvas) `#f1f1f3` (dark `#19191c`). Pages are white with a soft shadow, centred
  horizontally, 24 pt gap between pages in continuous mode, 40 pt top margin.
* **Notice banner** at the top centre (max 640 pt wide): `#e3ecfd` fill, `#c9d8f5` border,
  text `#1f2b4d` 12 pt, e.g. "This document contains 13 interactive form fields.
  [Highlight fields]" with a `×`. Examples: form fields present, encrypted document, tagged
  PDF, XFA, scanned document, signature present.
* **Find bar** (`panels/search_ui.rs`, Ctrl F): a floating card at the top right of the page
  area: search field, `Aa` case toggle, "Whole words", count, `chevron_up/down`, `×`; hits are
  highlighted `#ffe566` at 55 %, current hit `#ff9f1c` at 75 %; "Replace" expands it with a
  second field and Replace / Replace all buttons.
  **Matches** follow craft-libs `text/src/find/matches.rs` (`FindMatches` in
  `src/core/find/find_matches.*`): the hits of the whole document in document order
  (`FindMatchRef{page, index}`), a current index, and a page the search starts from. The bar
  searches as you type, 8 pages per frame from the current page round the document (so the
  pages in view answer first); the status reads "Searching… 12/180" until every page is done,
  then "3 of 12" ("+ more" past the 512-hit cap) or "No matches". While the search follows the
  typing, each newly found hit on another page than the one shown moves the view to it (page
  and the hit's rectangle centred); `Enter` / `Shift Enter` (`Ctrl G` / `Ctrl Shift G`, `F3` /
  `Shift F3`) step to the next / previous hit and end the following; scrolling or turning a
  row ends it too. Changing the case / whole-words toggles re-searches without losing the
  place. `Esc` clears the field first, then closes the bar; switching tabs closes it.
* **Zoom and the wheel** (`WheelScheme::Scroll`, craft-libs `ui-canvas/navigate/wheel.rs`):
  plain wheel scrolls (100 pt a notch by the scroll speed, `canvas/scroll_speed.rs`; in paged
  view at the end of a row it turns the page); `Ctrl` + wheel zooms about the pointer by 1.1
  per notch (the Acrobat/browser convention, PDFbin build 30; `Alt` + wheel does the same);
  `Shift` (or `Ctrl Shift`) + wheel pans sideways; `Shift Alt` + wheel steps the zoom ladder
  (`ZoomLadder`: 8, 12.5, 17, 25, 33, 50, 67, 100, 200, 300, 400, 500, 600, 700, 800, 1200,
  1600, 3200, 6400 % within PDFbin's range); the scrollbar is hidden until hovered.
  Space-drag pans with the hand cursor. 8 %–6400 %. Fit visible = the page's ink bounds (`Fit::None` + a `Rect`
  go-to), falling back to Fit width on a blank page.
* **Selection popup** (`canvas/page_parts.rs`): a small floating toolbar above a text
  selection: Copy, Highlight, Underline, Strikethrough, Squiggly, Replace text (Edit mode).

#### 2.3.3 Floating tool palette (`canvas/bars.rs`, `state.rs` `QuickTool`)

A vertical rounded card 48 pt wide (`#ffffff`, dark `#2e2e33`, 1 pt border, shadow) docked
10 pt into the page area's left margin, 14 pt below the mode bar. Each tool is a 40 × 40
button with a 20 pt icon; the active tool has a tile `#e3ecfd`-tinted (dark `#253759`).
Order (All tools mode):

| Icon | Tool | Key |
|------|------|-----|
| `square-dashed-mouse-pointer` | Select | V |
| `hand` | Hand (momentary while Space is held) | H |
| `message-square-text` | Comments (Add comments: note, highlight, …) | — |
| `pen-line` | Draw / freehand (Fill & Sign) | — |
| `highlighter` | Highlight | — |
| `pencil` | Edit text (click a line to edit it) | — |

Tools the active mode adds (Edit: `type` Add text, `image-plus` Image, `link` Link,
`eraser` Redact; E-Sign: `signature` Signature, `pen-line` Fill & Sign; Measure: `ruler`) are
appended. A separator, then `square-dashed-mouse-pointer` again returns to Select. The palette
can be dragged anywhere in the page area and remembers its position.

### 2.4 Right panels (`panels/right.rs`, `RightPanel`)

One open panel at a time, in a column of 280–520 pt (default 320), with the **rail** at its
right. Header: title "Comments" + count badge "20" (or "Bookmarks", "Page thumbnails", "Form
fields", "Layers", "Attachments", "Signatures", "Accessibility", "Tags", "Search", "Compare"),
then a `×` that closes the panel. Body scrolls.

**Comments** (`comments_panel.rs`): grouped by page with a sticky header row "Page 1" at the
left and the page number "2" at the right; each comment is a row with a 24 pt round type icon
(sticky note `sticky-note`, highlight `highlighter`, underline `text-underline`, strike
`text-strikethrough`, squiggly `spline`, text box `type`, freehand `pencil`, rectangle, oval,
line, arrow, cloud, stamp, reply `message-circle-reply`) tinted by its colour, author name
13 pt, a meta line "Note · 2026-09-30 15:32" 11 pt `#6f6f72`, the body 13 pt; replies are
indented 28 pt under a 2 pt thread line; status (Open / Resolved / Accepted) as a small
pill; the comment's menu (`ellipsis-vertical`) has Reply, Delete, Set status, Properties.
Clicking a comment navigates to it and selects the annotation.

**Bookmarks**: the outline tree with expand/collapse chevrons, nested indentation 16 pt,
label 13 pt, bold for open items; "Add bookmark" at the bottom.
**Page thumbnails**: 2–3 columns of thumbnails (120 pt wide) with the page number under each,
click and Ctrl/Shift-click selection, drag to reorder (Organize), rotation badge.
**Form fields**: list of fields by name with type icon and value; click selects on the page.
**Layers**: checkbox list of optional content groups.
**Attachments**, **Signatures**, **Accessibility**, **Tags**, **Search**, **Compare**: same
header/scroll pattern with their own lists.

### 2.5 View rail (`chrome/view_rail.rs`, 52 pt)

Vertical stack, white (dark `#26262a`), 1 pt border on its page side; the rail can be on the
left (`view.rail.left`) or right (`view.rail.right`) — default right.

1. **Page field**: 40 × 28 edit box showing the current page label ("11"); the caption below it
   (`chrome.rs` `page_position`) is the page count ("180") — or "3/180", page number and count,
   only when the label differs from the page number — in 11 pt `#6f6f72`; tooltip "Page 11 of
   180". Enter navigates (accepts "11", "vii", "3-2").
2. `chevron_left` / `chevron_right` — previous / next view (position history).
3. `chevron_up` / `chevron_down` — previous / next page.
4. **Zoom field**: "80 %" — type a number or expression ("100", "1.5x", "fit"); dropdown lists
   Fit width, Fit page, Fit content, 50–400 %, Actual size (100 % = 96/72 pt).
5. `zoom_in`, `zoom_out` (the ladder's next rung, `zoom_step`; Ctrl + `+`/`-`).
6. `maximize_2` — toggle Fit page / Fit width (`view.fit_toggle`).
7. `rotate_cw` — rotate the view 90° (context: rotate ccw).
8. `file-text` / `columns-2` — **Page display** menu in pdfcraft's order (radio group
   {Single pages, Two-up}, then the toggles and fits): Single pages, Two-up, Continuous, Show
   gaps, Two-up with cover, Fit width (scrolling), Fit one page, Actual size, Page level, Fit
   visible, Read mode, Full screen; current item checked; fit items disabled without a document.
9. `panel_left` / `panel_right` — move the rail to the other side (the icon names the side the
   rail moves *to*); the side is kept in `[Appearance] RailOnRight`.
10. (When the side-panel group is collapsed its icons — Comments, Bookmarks, Pages, Fields,
    Layers, Attachments, Signatures, Accessibility, Tags, Search — stack here as in the dark
    screenshot: `message-square-text`, `book-open`, `file-text`, `text-cursor-input`, `layers`,
    `paperclip`, `signature`, `accessibility`, `tag`, `search`.)

## 3. Modes and views

### 3.1 Modes (`state.rs` `Mode`: AllTools, Read, Edit, Convert, Sign, Organize, Prepare, FormFill, Present, hidden_interface)

| Mode | Mode bar | Left pane | Right | Palette |
|------|----------|-----------|-------|---------|
| All tools (default) | shown | All tools list | — | Select, Hand, Comments, Draw, Highlight, Edit text |
| Read | hidden; page only | hidden | hidden | hidden; Esc / Ctrl L leaves |
| Edit | shown | Edit a PDF tool options | Comments | + Add text, Image, Link, Redact, Edit text |
| Convert | shown | Create a PDF / Export options | — | Select, Hand |
| E-Sign | shown | Fill & Sign options | Signatures | Fill & Sign tools |
| Organize | shown | Organize pages | Page thumbnails | — (page grid) |
| Prepare | shown | Prepare a form | Form fields | field tools |
| Form fill | shown | — | Form fields | Highlight fields |

### 3.2 Home view (`home.rs`) — shown when no document is open

Replaces the page area; the Tools pane stays. Grey canvas `#f1f1f3`, content column 1064 pt
centred, 32 pt padding:

* "Welcome to PDFbin" 26 pt semibold; subtitle "An open-source PDF workbench — local, private, and scriptable." 14 pt `#6f6f72`.
* (Build 9: pdfcraft's community card on the home view is **omitted** in PDFbin - user decision.)
* Build 10 deviations (user decisions): the first page starts flush with the top of the page area
  (pdfcraft keeps a margin all round); the title-bar "+" has no "Open" label; the menu bar is shown
  by default; Preferences has real pages (see README "Settings").
* Build 11: the view rail has explicit **Fit width** and **Fit page** buttons (selected while active);
  the mode bar has a tools-pane toggle next to "Menu".
* **Recommended tools** card: five tiles in a row ( Organize pages · "Page grid · Rotate · Delete",  Add comments · "Sticky note · Highlight text · Underline",  Prepare a form · "Field list",  Edit a PDF · "Rotate pages · Insert pages · Delete pages",  Protect a PDF · "Protect with password · Remove hidden information") each with a "Use now" link, plus a square "Open file" drop tile.
* **Recent**: rows with a file icon, name, path under it, and "13 pages · 3.2 MB" at the right.
* **PRIVACY** caption + "PDFbin works offline. No telemetry, no account, and no cloud processing unless you add a provider."

### 3.3 All tools view (`panels/all_tools_ui.rs`) — "View more"

Tile grid over the page area grouped by category (**Create & Edit**, **Review & Compare**,
**Forms & Signatures**, **Protect & Standardize**, **Customize & Automate**): cards 184 × 96
with the group icon in its hue, label 14 pt, two item names 11 pt `#6f6f72`, dimmed when
Planned ("Planned · M7"), badge "Optional" (accent) for the AI group; the search field filters
by group name and item names; "No tools match your search." when empty.

## 4. Tool catalogue (`crates/engine/src/catalog.rs` `TOOL_GROUPS`)

Groups in pdfcraft's order with icon, hue and the first items (the full list is in
`src/ui/catalog.cpp`). "Planned" is pdfcraft's own marker (its execution-plan number in
brackets); PDFbin's milestone for every group is in the last column (`docs/FEATURE_MATRIX.md`).

| id | Label | Icon | Hue | Items | PDFbin |
|----|-------|------|-----|-------|---------|
| export | Export a PDF | `file-output` | blue | Word (DOCX), Excel, PowerPoint, Image (PNG), Export all images, HTML, RTF, Text, PostScript | M6 |
| fill_sign | Fill & Sign | `pen-line` | purple | Add text, Checkmark, Cross, Dot, Line, Date, Signature, Initials, Change signature / initials | M4 |
| edit | Edit a PDF | `file-pen-line` | pink | *Planned M7*: Modify page (Edit text & images, Rotate, Insert, Delete, Extract, Organize); Add content (Text, Image, Header and footer, Watermark, Link, Bates numbering, Background, Attach file) | M2 (page operations), M5 (content) |
| create | Create a PDF | `file-plus-2` | red | Single file, Multiple files, Separate PDFs, Images, Clipboard, Blank page | M2 |
| combine | Combine files | `files` | blue | Combine files | M2 |
| organize | Organize pages | `layout-grid` | green | Page grid, Rotate, Delete, Extract, Insert, Replace, Split; More (Set page boxes, Crop, Duplicate, Reverse, Page labels) | M2 |
| comment | Add comments | `message-square-text` | orange | Markup (Sticky note, Highlight, Underline, Strikethrough, Squiggly, Text box); Drawing (Freehand, Rectangle, Oval, Line, Arrow, Cloud, Stamp); Review (Comment list, Flatten) | M3 |
| scan | Scan & OCR | `scan-text` | green | Recognize in this file, multiple files; Enhance scanned file; Enhance camera image; Correct recognized text | M4 |
| protect | Protect a PDF | `shield-check` | blue | *Planned M8*: password, remove hidden info, properties | M2 (password, properties), M4 (remove hidden info) |
| redact | Redact a PDF | `rectangle` | red | Mark text / images, Redact pages, Find & redact, Properties, Sanitize | M4 |
| compress | Compress a PDF | `file-down` | red | Reduce file size, Advanced optimization | M6 |
| form | Prepare a form | `text-cursor-input` | purple | Fields (list, detect, clear, properties, tab order, calculation order, flatten, import / export data); Add form components (text, checkbox, radio, drop-down, list box, button, image, date, digital signature) | M3 |
| stamp | Add a stamp | `stamp` | purple | Standard stamps, custom stamp library | M3 |
| certificate | Use a certificate | `badge-check` | teal | Digitally sign, Timestamp, Validate all signatures, Certify visible / invisible | M4 |
| print_production | Use print production | `printer` | purple | *Planned M11* | M6 |
| measure | Measure objects | `ruler` | pink | Distance, Perimeter, Area, Drawing scale, Info, Snapping, Export | M4 |
| compare | Compare files | `git-compare` | pink | Compare two files | M6 |
| actions | Use guided actions | `list-checks` | purple | Action Wizard, Make accessible, Prepare for distribution, Optimize scanned documents | M6 (the two pdfcraft has) |
| accessibility | Prepare for accessibility | `accessibility` | purple | Autotag, Tag fields, Reading options, Check, Find untagged, Report | M6 |
| standards | Apply PDF standards | `file-check` | red | PDF/A, PDF/X, PDF/UA, Preflight | M6 |
| search_index | Add search index | `file-search` | green | *Planned M12* | - (pdfcraft placeholder) |
| javascript | Use JavaScript | `braces` | blue | *Planned M6*: console, document scripts | M3 |
| ai | AI assistant | `sparkles` | pink | Optional: Summarize, Ask about this document, Translate | - (optional provider) |

Hues: red `#e03e3e`, purple `#8e4ee6`, blue `#3a6fe8`, green `#2d9d5b`, orange `#e88a1a`,
teal `#149ca8`, pink `#d63b8f`.

## 5. Menus (`menus.rs`)

Top level: **File, Edit, View, Sign, Window, Help** — shown through the "Menu" button (and
Alt reveals the menu bar). Items with their Windows accelerators; a `▸` marks a submenu.

**File**: New ▸ (Blank page, From file, From multiple files, From images, From clipboard) ·
Open… `Ctrl O` · Open recent ▸ (list, Clear recent files) · Pin folder… · Combine ▸ (File,
Multiple files, Separate PDFs, Images, Clipboard) · Save `Ctrl S` · Save as… `Ctrl Shift S` ·
Revert · Close `Ctrl W` · Close all `Ctrl Shift W` · Optimize ▸ (Reduce file size, Advanced
optimization) · Properties… `Ctrl D` · Word count · Print… `Ctrl P`.

**Edit**: Undo `Ctrl Z` · Redo `Ctrl Shift Z` · Copy `Ctrl C` · Copy comment · Paste comment ·
Find… `Ctrl F` · Advanced search… `Ctrl Shift F` · Replace… `Ctrl Shift H` · Column select ·
Snapshot · Attach file… · Clear form · Preferences… `Ctrl ,`.

**View**: Zoom ▸ (Fit visible `Ctrl 3`, Marquee zoom) · Rotate view ▸ (Clockwise `Ctrl Shift +`,
Counterclockwise `Ctrl Shift -`) · Page navigation ▸ (Go to page… `Ctrl Shift N`, First page
`Ctrl Shift ↑`, Previous page `Ctrl ←`, Next page `Ctrl →`, Last page `Ctrl Shift ↓`, Find
next `Ctrl G`, Find previous `Ctrl Shift G`, Previous view `Ctrl [`, Next view `Ctrl ]`) ·
Page display ▸ (Single pages, Two-up, Continuous, Show gaps, Two-up with cover, Fit width
scrolling `Ctrl 2`, Fit one page, Actual size `Ctrl 1`, Page level `Ctrl 0`, Fit visible
`Ctrl 3`) · Display theme ▸ (System, Light, Dark) · Tools ▸ (all groups) · Side panels ▸ (All
tools, Tools pane `Shift F4`, Split `Ctrl \`; Comments `Ctrl M`, Form fields, Reset dock;
Side panel `F4`) · Full screen `Ctrl L` · Read mode `Ctrl H`.

**Edit ▸ Pages** (also the Organize panel's menu): Organize pages, Insert blank page, Insert…,
Replace…, Extract…, Split…, Duplicate, Delete, Rotate, Rotate back, Rotate…, Reverse, Crop,
Page boxes…, Number…, Page properties…, Add bookmark, Bookmarks from structure, Bookmarks
from text styles.

**Sign**: Change signature…, Change initials…, Remove signature, Remove initials, Digitally
sign…, Certify…, Certify invisibly, Add signature field, Validate all signatures, Panel.

**Window**: Next tab `Ctrl Tab`, Previous tab `Ctrl Shift Tab`.
**Help**: Keyboard shortcuts, PDFbin page, GitHub, Website, Discord, Check for updates…, About.

Disabled items are 40 % alpha; checked items show a `check` glyph at the left; the shortcut
is right-aligned in `#6f6f72`.

## 6. Dialogs (`dialogs/*`)

Modal, centred over the window, dimmed backdrop (black 35 %), card `#ffffff` (dark
`#26262a`), radius 12, 1 pt border, 24 pt padding, title 16 pt semibold, body 13 pt, buttons
bottom-right (primary = accent, white text, secondary outlined). Sizes: About 420 ×
360; Preferences 720 × 560 with a left tab list (General, Appearance, Documents, Tools,
Shortcuts, Advanced); Properties 520 × 480 (tabs Document, Fonts, Security, Page); Page boxes
520 × 460; Split 440 × 360; Rotate 360 × 240; Password 400 × 200; Go to page 320 × 160;
Shortcuts 640 × 520 (search + table); Word count 360 × 240. Native file dialogs use `IFileOpenDialog`
/ `IFileSaveDialog` (pdfcraft uses `rfd`, the same OS dialog).

## 7. Typography and metrics

* Font: **Segoe UI Variable Text** (falls back to Segoe UI); sizes 11 (meta), 12 (body
small / fields), 13 (rows, menus, panel text), 14 (tile labels), 16 (dialog titles), 26
(Home title). Weights: regular, semibold (titles, active tabs, group headers).
* Icon sizes: 20 pt in lists / palette, 18 pt in bars and the rail, 16 pt in menus.
* Radii: buttons 6, fields 8, cards 12, palette 10, tiles 8, pills 999.
* Spacing: bar padding 12; row height 34 (lists) / 32 (menus); icon button 32 × 32 in bars,
  40 × 40 in the palette and the rail; separators 1 pt.
* Control accent (primary buttons, links, selection, active-mode underline): **orange**
  `#e8590c`; dark `#ff922b`. (User decision, build 9: PDFbin is orange where pdfcraft is blue.)

## 8. Colours

| Token | Light | Dark |
|-------|-------|------|
| title bar | `#e9e9eb` | `#1b1b1e` |
| bars / panels / rail | `#ffffff` | `#26262a` |
| canvas | `#f1f1f3` | `#19191c` |
| palette | `#ffffff` | `#2e2e33` |
| border | `#e1e1e4` | `#323238` |
| hover / pressed | `#f0f0f2` / `#e4e4e8` | `#303036` / `#3a3a41` |
| selected (row, tool) | `#e3ecfd` | `#253759` |
| field | `#f3f3f5` | `#1e1e22` |
| active tab | `#f7f7f8` | `#303035` |
| text / secondary / tertiary | `#15151a` / `#6f6f72` / `#9a9a9f` | `#dadadd` / `#a0a0a6` / `#74747a` |
| accent / link | `#e8590c` | `#ff922b` |
| banner | `#e3ecfd` bg, `#c9d8f5` border, `#1f2b4d` text | `#233150` / `#3b4a73` / `#dce6fa` |
| search hit / current | `#ffe566` 55 % / `#ff9f1c` 75 % | same at 45 % / 70 % |
| toast | `#2b2b30` 96 %, white text | `#3a3a40` 96 % |

## 9. Keyboard

pdfcraft's chords come from its command registry (`engine/src/commands.rs`, Windows labels);
PDFbin binds that registry (`src/ui/menus.cpp` `shortcutFor`, mirrored in the Keyboard
shortcuts dialog and §5): File `Ctrl O` / `Ctrl S` / `Ctrl Shift S` / `Ctrl W` / `Ctrl Shift W`
/ `Ctrl P` / `Ctrl D`; Edit `Ctrl Z` / `Ctrl Shift Z` (Redo; `Ctrl Y` alias) / `Ctrl C` /
`Ctrl A` / `Ctrl F` / `Ctrl Shift F` / `Ctrl Shift H`; Find `Ctrl G` / `Ctrl Shift G` and
`F3` / `Shift F3`, `Enter` / `Shift Enter` in the field; View `Ctrl L` full screen, `Ctrl K`
palette, `Ctrl H` read mode, `Ctrl M` comments, `Ctrl B` bookmark, `Ctrl Shift N` go to page,
`Ctrl Tab` / `Ctrl Shift Tab` tabs, `Ctrl [` / `Ctrl ]` views, `Ctrl \` split, `Ctrl ,`
preferences, `Ctrl +` / `Ctrl -` zoom, `Ctrl Shift +` / `Ctrl Shift -` rotate, `Ctrl 0` page
level, `Ctrl 1` actual size, `Ctrl 2` fit width, `Ctrl 3` fit visible, `Ctrl ←` / `Ctrl →`
pages, `Ctrl Shift ↑` / `Ctrl Shift ↓` first / last page, `F4` side panel, `Shift F4` tools
pane, `V` Select tool, `H` Hand tool. Keys the registry leaves
to the canvas (`pages/src/ui/view.rs` `KeyMoves`): `Home` / `End` first / last page,
`PageUp` / `PageDown` pages in paged view, a screenful in continuous, `←` `→` `↑` `↓` pan by a
line (at a page edge in paged view they turn the page; `→` at the end of a row turns it and
goes across), `Shift ←/→/↑/↓` extend the selection by a character / word / line, `Esc`
clears the selection / the find field / closes the find bar (one thing at a time: menu →
dialog → find → read mode), `F1` shortcuts, `F5` present (`Ctrl L` leaves), `Ctrl N` new blank,
`Ctrl Shift O` combine, `Ctrl E` E-Sign, `Ctrl Shift E` Edit, `Ctrl R` toggle rail side,
`Ctrl Shift R` rotate ccw.

## 10. What PDFbin does *not* copy

pdfcraft's name, logo and brand art (`docs/brand/artcraft-*`); its Discord / GitHub / website
links point to PDFbin's own pages (placeholders until the user supplies them). Everything else
follows this document.

## Build 12 deviations (from the user's build-11 screenshots)

- No horizontal menu bar: the **Menu** button opens a vertical dropdown of the seven top-level
  menus (submenus expand to the right). Alt alone opens it.
- Caption buttons use the Windows 11 look (46 px wide, full title-bar height, thin glyphs,
  red close hover `#C42B1C`); the title-bar right icon group ends 6 px left of them.
- Fold button (`chevron-up`, right of Print in the mode bar) hides the **mode bar only**; a
  `chevron-down` button appears at the right of the title-bar icon group to unfold it (build 14).
- Popups, dialogs, the tool palette, the find bar and pages carry a single 1 px hairline
  shadow ring, not a multi-layer glow (build 14).
- Dialogs close on ✕ and on a press outside the panel; the Menu dropdown and every submenu
  level keep their highlight while the pointer is in the open submenu (builds 14-15).
- Maximized: the client area is exactly the monitor's work area (build 15), so the custom title
  bar is never clipped by the off-screen frame Windows adds to maximized windows.
- Build 17 (M1): links navigate; File ▸ Print uses the Windows Print dialog; the Pages panel
  shows thumbnails; the file history persists in `[Recent]`.
- Build 19 (M1): the Select tool is pdfcraft's `TextSelectTool`: press-drag selects glyphs in
  reading order (across pages), Alt-drag a column, double-click a word, triple-click a line, four
  clicks the page, Shift-click extends, Escape clears; Ctrl+C copies the text, Ctrl+A the page or
  (continuous view) the document. Cursor: I-beam only inside a glyph's box (`glyph_box_at`),
  crosshair with Alt, arrow elsewhere and over popups / dialogs / find bar / tool palette.
- Build 22: text fields (`src/core/text/field_edit.*`, `Ui::textField`) are pdfcraft's `TextField`
  editing (craft-libs `text_adapter.rs` `apply`, `intent.rs`, `edit_history.rs`): a click places
  the caret and a drag selects; a field its surface opened on (the find bar, the palette, Go to
  page) selects everything, so typing replaces it; while a field has the focus, Ctrl+A / C / X /
  V / Z / Y, Delete, Backspace, the arrows and Home / End are the field's keys (by a word with
  Ctrl, extending with Shift), not the document's; a run of typing is one undo step (100 steps);
  the text scrolls to keep the caret in view. The command palette is a modal layer: a press
  outside its card closes it and reaches nothing below, and every opener (the command, the title
  bar's search box, the tools pane's search field) goes through `Shell::openPalette`, so it
  always opens with its entries built; its search glyph shows only while the query is empty.
- Build 23: the view rail's **Page display** menu opens beside the rail, away from it (left of
  the button with the rail docked right, right of it docked left), its top level with the
  button's, opening upward from the button's bottom on a short window - the user's choice
  (pdfcraft hangs it below the button, where it covers the rail's other controls).
- Vertically centred text next to icons uses `Graphics::textCentreLift()` (0.35 em), derived
  from the uniform 1.3 em line box every text format uses.
- Escape leaves full screen.
- Build 20 (M1): the view is pdfcraft's (`pages/src/ui/view.rs`): Single / Two-up / Two-up
  with cover, Continuous, Show gaps, rotation, and the fits — Page level (`Fit::Page`, the
  whole page in view), Fit width, Fit one page (paged fit width), Fit visible (ink bounds),
  Actual size (100 % = 96/72 pt); each tab keeps its own view; `rebuildLayout` places the
  pages every frame (centred on Single; the fitted page is the current one in Single paged
  view, the largest otherwise); zooming keeps the point under the pointer (or the page
  centre) fixed; a change of room keeps the top of the current page; the view rail's display
  menu follows pdfcraft's catalogue order; `/PageLayout` and the default view settings
  (`[Documents] DefaultDisplay` 0 single / 1 two-page, `ContinuousScrolling`, `ShowGaps`,
  `AlwaysDefaultView`; a legacy `DefaultDisplay` of 2 / 3 means two-page / single +
  continuous) are applied when a document opens. Find, the wheel and the keys are as §2.3
  and §9. Selection: `Shift` + arrows nudge the head by a character / word / line; a drag
  across a table takes the rows between (`rows_between`).
