# Feature matrix: pdfcraft v0.23.1 -> PDFbin

Everything pdfcraft v0.23.1 has (read from its source: the tool catalogue `crates/engine/src/catalog.rs`,
the command registry `crates/engine/src/commands.rs`, `QuickTool`, `RightPanel`, `Mode`, the apps, the
crates' `lib.rs` headers, and the craft-libs crates it depends on) against what PDFbin does with it.
Milestone contents are defined in `docs/PORTING_LEDGER.md` ("Order of work").

pdfcraft itself lists 234 registered commands and 21 tool groups (149 tools); 19 of the catalogue tools
are placeholders there - the menu item exists, nothing happens (`execute` finds no handler). Those
are listed as "pdfcraft placeholder" and are not ported until pdfcraft has them.

## Summary

| Status | Features |
|---|---|
| **done** | 60 |
| M2 | 55 |
| M3 | 58 |
| M4 | 41 |
| M5 | 21 |
| M6 | 32 |
| M7 | 5 |
| pdfcraft placeholder | 15 |
| provider (optional) | 3 |
| not applicable | 2 |
| dropped | 1 |
| **total** | **293** |

"done" = in PDFbin build 20. The build-20 reader covers every view / navigation / find /
selection feature of pdfcraft; what remains is editing, and it is spread over M2-M7 below so that
nothing pdfcraft has is left without a milestone.

## Milestones (the routine)

| Milestone | Theme | What it brings |
|---|---|---|
| M1 | Reader | **done, build 20**: session read half, shell, page view, find, selection, print, panels (read-only) |
| M2 | Documents | edit session (undo / redo, save, revert, autosave + recovery), Organize (page grid ... bookmarks, attachments, metadata, initial view), Create (blank / images / clipboard / text / Office via LibreOffice), Protect (passwords), reader extras (Advanced search + Search panel, snapshot, marquee zoom, split view, F8, word count, tooltips, tab groups, presenter, open parameters, rich copy, copy image, Layers toggle), `pdfbin-cli` (info / text / render / combine / extract / split) |
| M3 | Review & forms | comments (all tools, properties, replies, stamps, flatten, import / export, summary), Forms (fill, prepare, detect, tab / calculation order, flatten, data import / export, field tools), XFDF, AcroForm JavaScript (MuJS) |
| M4 | Redact, sign, OCR, measure | redaction (marks, apply, sanitize, remove hidden information, faux-redaction audit), Fill & Sign, digital signatures (PAdES, certify, validate), Scan & OCR (MuPDF Tesseract), Measure |
| M5 | Edit a PDF | edit text & images (re-typesetting, format text), add text (installed fonts), add image, header & footer, watermark, background, Bates, links (add / edit / from URLs / remove), attach file, find & replace |
| M6 | Export, optimize, compare, standards, print production, accessibility, actions, automation | Export (image, text, HTML, RTF, Markdown, Word, PowerPoint, all images), Optimize (reduce, advanced, audit), Compare, PDF/A (+ PDF/X, PDF/UA, Preflight when pdfcraft has them), print production (printer marks, convert colours, hairlines, print readiness, imposition), Accessibility Checker + Tags, Action Wizard / Prepare for distribution, `pdfbin-cli run` + MCP, Convert mode |
| M7 | Long tail | XFA forms (static + dynamic, FormCalc), PRC 3D annotations, the live control channel, check for updates |
| - | Not carried | pdfcraft's 19 placeholders (until pdfcraft implements them), the AI assistant (needs a cloud provider; optional), the web app and release plumbing (not desktop features), `oracle` (test tooling), i18n (dropped) |

## Commands

### Read: documents

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `file.open` | Open… | **done** | build 2; recent files persist (build 18) |
| `file.open_recent` | Open Recent | **done** | build 2; recent files persist (build 18) |
| `file.clear_recent` | Clear Recent Files | **done** | build 2; recent files persist (build 18) |
| `file.pin_folder` | Pin folder to Home… | M2 |  |
| `file.save` | Save | M2 | needs the edit session (incremental + atomic save) |
| `file.save_as` | Save as… | M2 | needs the edit session (incremental + atomic save) |
| `file.close` | Close file | **done** | build 2; recent files persist (build 18) |
| `file.close_all` | Close all | **done** | build 2; recent files persist (build 18) |
| `file.revert` | Revert | M2 | needs the edit session (incremental + atomic save) |
| `print.dialog` | Print… | **done** | build 17: Windows Print dialog, page ranges; imposition and "what to print" in M6 |
| `file.properties` | Document properties… | **done** | dialog shows the metadata; editing it comes with save (M2) |
| `file.word_count` | Word count… | M2 |  |

### Organize

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `page.copy` | Copy pages | M2 | the page clipboard (pages between documents) |
| `page.cut` | Cut pages | M2 | the page clipboard (pages between documents) |
| `page.paste` | Paste pages | M2 | the page clipboard (pages between documents) |
| `page.combine` | Combine files… | M2 | Combine files (list and grid views) |
| `page.organize` | Organize pages | M2 | the page grid and the Organize panel |
| `bookmark.add` | New bookmark | M2 | the Bookmarks panel (editing); suggest outline |
| `bookmark.from_structure` | New bookmarks from structure | M2 | the Bookmarks panel (editing); suggest outline |
| `bookmark.from_text_styles` | New bookmarks from text styles… | M2 | the Bookmarks panel (editing); suggest outline |
| `page.rotate` | Rotate pages clockwise | M2 | the page grid and the Organize panel |
| `page.rotate_ccw` | Rotate pages counterclockwise | M2 | the page grid and the Organize panel |
| `page.delete` | Delete pages | M2 | the page grid and the Organize panel |
| `page.insert_blank` | Insert blank page | M2 | the page grid and the Organize panel |
| `page.rotate_dialog` | Rotate pages… | M2 | the page grid and the Organize panel |
| `page.duplicate` | Duplicate pages | M2 | the page grid and the Organize panel |
| `page.reverse` | Reverse pages | M2 | the page grid and the Organize panel |
| `page.crop` | Crop pages | M2 | the page grid and the Organize panel |
| `page.boxes` | Set page boxes… | M2 | the page grid and the Organize panel |
| `page.insert` | Insert pages from file… | M2 | the page grid and the Organize panel |
| `page.replace` | Replace pages… | M2 | the page grid and the Organize panel |
| `page.extract` | Extract pages… | M2 | the page grid and the Organize panel |
| `page.split` | Split document… | M2 | the page grid and the Organize panel |
| `page.number` | Number pages… | M2 | the page grid and the Organize panel |
| `page.properties` | Page properties… | M2 | the page grid and the Organize panel |

### Create

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `create.blank` | New blank PDF | M2 | blank, images, clipboard, text; Office documents through a LibreOffice sidecar |
| `create.file` | Create PDF from file… | M2 | blank, images, clipboard, text; Office documents through a LibreOffice sidecar |
| `create.multiple` | Create PDF from multiple files… | M2 | blank, images, clipboard, text; Office documents through a LibreOffice sidecar |
| `create.multiple_separate` | Create separate PDFs… | M2 | blank, images, clipboard, text; Office documents through a LibreOffice sidecar |
| `create.images` | Create PDF from images… | M2 | blank, images, clipboard, text; Office documents through a LibreOffice sidecar |
| `create.clipboard` | Create PDF from clipboard | M2 | blank, images, clipboard, text; Office documents through a LibreOffice sidecar |

### Edit

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `edit.undo` | Undo | M2 | the session history |
| `edit.redo` | Redo | M2 | the session history |
| `edit.find` | Find… | **done** | find: build 20 (as you type); copy: build 19 |
| `edit.replace` | Replace… | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.advanced_search` | Advanced search… | M2 | Advanced search + Search panel; snapshot (page area as image) |
| `edit.copy` | Copy | **done** | find: build 20 (as you type); copy: build 19 |
| `comment.copy` | Copy comments | M3 |  |
| `comment.paste` | Paste comments | M3 |  |
| `edit.column_select` | Column select | **done** | Alt-drag with the Select tool (build 19); the dedicated quick tool comes in M2 |
| `edit.snapshot` | Take a snapshot | M2 | Advanced search + Search panel; snapshot (page area as image) |
| `form.clear` | Clear form | M3 |  |
| `edit.text` | Add text | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.edit_text` | Edit text & images | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.link` | Add or edit links | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.attach` | Attach a file… | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.links_from_urls` | Create links from URLs | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.remove_links` | Remove all links | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.bates` | Add Bates numbering… | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.image` | Add image… | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `app.preferences` | Preferences… | **done** | build 18 |
| `edit.header_footer` | Add header & footer… | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.header_footer.update` | Update header & footer… | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.header_footer.remove` | Remove header & footer | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.watermark` | Add watermark… | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.watermark.update` | Update watermark… | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.watermark.remove` | Remove watermark | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.background` | Add background… | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.background.update` | Update background… | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |
| `edit.background.remove` | Remove background | M5 | Edit a PDF: text, images, page marks, links, Bates, attach |

### View

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `view.select_tool` | Select | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.hand_tool` | Hand | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.palette` | Find tools and commands… | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.layout.single` | Single page | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.layout.two_up` | Two-page view | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.continuous` | Continuous scrolling | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.page_gaps` | Show gaps between pages | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.layout.cover` | Show cover page in two-page view | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.fit_width_scrolling` | Fit to width scrolling | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.fit_one_page` | Fit one full page | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.fit_visible` | Fit visible | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.marquee_zoom` | Marquee zoom | M2 | marquee zoom; split view (two panes, one document in both); F8 |
| `view.zoom.in` | Zoom in | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.zoom.out` | Zoom out | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.zoom.page_level` | Zoom to page level | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.zoom.actual_size` | Actual size | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.zoom.fit_width` | Fit to width | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.rotate.cw` | Rotate view clockwise | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.rotate.ccw` | Rotate view counterclockwise | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.first_page` | First page | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.last_page` | Last page | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.next_page` | Next page | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.previous_page` | Previous page | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.full_screen` | Full screen mode | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.read_mode` | Read mode | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.split` | Split | M2 | marquee zoom; split view (two panes, one document in both); F8 |
| `view.toggle_interface` | Show or hide toolbars and panels | M2 | marquee zoom; split view (two panes, one document in both); F8 |
| `view.next_tab` | Next tab | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.previous_tab` | Previous tab | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.previous_view` | Previous view | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.next_view` | Next view | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.focus_page_input` | Go to page… | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.side_panel` | Show or hide the side panel | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.tools_pane` | Show or hide the Tools panel | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `ui.dock.reset` | Reset side panels | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.theme` | Switch light / dark theme | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.theme.system` | Use system setting | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.theme.light` | Light gray | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `view.theme.dark` | Dark gray | **done** | layout, fits, zoom, navigation, keys: build 20; the rest since build 2 |
| `form.fields` | Form fields panel | M3 | the panels exist as read-only lists; editing comes with M3 |
| `sign.panel` | Signatures panel | M4 | Signatures panel |
| `comment.list` | Comments panel | M3 | the panels exist as read-only lists; editing comes with M3 |

### Comments

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `comment.note` | Add a sticky note | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.freetext` | Add a text box | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.highlight` | Highlight text | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.underline` | Underline text | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.strikeout` | Strikethrough text | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.squiggly` | Squiggly underline text | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.freehand_highlight` | Freehand-Highlight | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.ink` | Draw freehand | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.line` | Draw a line | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.arrow` | Draw an arrow | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.square` | Draw a rectangle | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.circle` | Draw an oval | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.polygon` | Draw a polygon | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.polyline` | Draw connected lines | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.cloud` | Draw a cloud | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.callout` | Add a callout | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.caret` | Insert text | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.replace` | Replace text | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.attach` | Attach a file | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.eraser` | Erase drawings | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.flatten` | Flatten comments | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.import` | Import comments… | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.stamp` | Add a stamp | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.export` | Export all comments to data file… | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.hide_all` | Hide all comments | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |
| `comment.summarize` | Summarize comments | M3 | the comment tools, their properties and replies, the Comments panel (editing), stamps, XFDF / data-file exchange, the comment summary |

### Forms

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `form.import_data` | Import form data… | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.export_data` | Export form data… | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.detect` | Detect form fields | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.merge_data` | Merge data files into spreadsheet… | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.flatten` | Flatten form fields | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.prepare` | Prepare a form | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.tab_order.row` | Tab order: by rows | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.tab_order.column` | Tab order: by columns | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.tab_order.structure` | Tab order: by document structure | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.calculation_order` | Calculation order | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.field.properties` | Field properties… | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.add.text` | Add a text field | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.add.text_table` | Add text field table | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.add.checkbox` | Add a checkbox | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.add.radio` | Add a radio button | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.add.combo` | Add a drop-down list | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.add.list` | Add a list box | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.add.button` | Add a button | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.add.image` | Add an image field | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.add.date` | Add a date field | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `form.add.signature` | Add a digital signature field | M3 | filling, Prepare a form, detection, tab and calculation order, flatten, data import / export, the field tools, the Fields panel (editing) |
| `tools.js_console` | JavaScript console… | M3 | AcroForm JavaScript (MuJS): field scripts, document scripts, the console |
| `tools.document_js` | Document JavaScripts… | M3 | AcroForm JavaScript (MuJS): field scripts, document scripts, the console |

### Redact

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `redact.mark` | Redact text and images | M4 | marks, apply (with the verification pass), sanitize, remove hidden information, the audit of faux redactions |
| `redact.pages` | Redact pages… | M4 | marks, apply (with the verification pass), sanitize, remove hidden information, the audit of faux redactions |
| `redact.search` | Find text and redact… | M4 | marks, apply (with the verification pass), sanitize, remove hidden information, the audit of faux redactions |
| `redact.properties` | Redaction properties… | M4 | marks, apply (with the verification pass), sanitize, remove hidden information, the audit of faux redactions |
| `redact.apply` | Apply redactions… | M4 | marks, apply (with the verification pass), sanitize, remove hidden information, the audit of faux redactions |
| `redact.clear` | Clear redaction marks | M4 | marks, apply (with the verification pass), sanitize, remove hidden information, the audit of faux redactions |
| `protect.remove_hidden` | Remove hidden information… | M4 | marks, apply (with the verification pass), sanitize, remove hidden information, the audit of faux redactions |
| `redact.sanitize` | Sanitize document… | M4 | marks, apply (with the verification pass), sanitize, remove hidden information, the audit of faux redactions |

### Sign

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `sign.digital` | Digitally sign | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.certify` | Certify (visible signature) | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.certify_invisible` | Certify (invisible signature) | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.validate` | Validate all signatures | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.text` | Fill & Sign: add text | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.check` | Fill & Sign: checkmark | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.cross` | Fill & Sign: cross | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.dot` | Fill & Sign: dot | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.line` | Fill & Sign: line | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.date` | Fill & Sign: date | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.signature` | Fill & Sign: sign | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.initials` | Fill & Sign: initials | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.signature.change` | Fill & Sign: change signature | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.signature.remove` | Fill & Sign: remove saved signature | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.initials.remove` | Fill & Sign: remove saved initials | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |
| `sign.fill.initials.change` | Fill & Sign: change initials | M4 | Fill & Sign (saved signatures, scan from a photo), PAdES signing, certify, validate |

### Scan & OCR

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `ocr.recognize` | Recognize text… | M4 | MuPDF's Tesseract; enhance scanned file / camera image; correct recognized text |
| `ocr.enhance_camera` | Enhance camera image | M4 | MuPDF's Tesseract; enhance scanned file / camera image; correct recognized text |
| `ocr.enhance` | Enhance scanned file… | M4 | MuPDF's Tesseract; enhance scanned file / camera image; correct recognized text |
| `ocr.recognize_batch` | Recognize text in multiple files… | M4 | MuPDF's Tesseract; enhance scanned file / camera image; correct recognized text |
| `ocr.correct` | Correct recognized text… | M4 | MuPDF's Tesseract; enhance scanned file / camera image; correct recognized text |

### Measure

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `measure.distance` | Measure distance | M4 | ISO 32000-2 measure dictionaries; CSV export |
| `measure.perimeter` | Measure perimeter | M4 | ISO 32000-2 measure dictionaries; CSV export |
| `measure.area` | Measure area | M4 | ISO 32000-2 measure dictionaries; CSV export |
| `measure.scale` | Set measurement scale | M4 | ISO 32000-2 measure dictionaries; CSV export |
| `measure.info` | Measurement information | M4 | ISO 32000-2 measure dictionaries; CSV export |
| `measure.snap` | Measurement snapping | M4 | ISO 32000-2 measure dictionaries; CSV export |
| `measure.export` | Export measurements as CSV | M4 | ISO 32000-2 measure dictionaries; CSV export |

### Protect

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `protect.password` | Protect using password… | M2 | passwords and permissions (MuPDF `pdf_save_document` encryption) |
| `protect.remove` | Remove security | M2 | passwords and permissions (MuPDF `pdf_save_document` encryption) |
| `protect.unlock` | Enter permissions password… | M2 | passwords and permissions (MuPDF `pdf_save_document` encryption) |
| `protect.properties` | Security properties… | M2 | passwords and permissions (MuPDF `pdf_save_document` encryption) |

### Export

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `export.image` | Export to image… | M6 | Export a PDF, Reduce file size / Optimize PDF / audit space usage |
| `optimize.reduce` | Reduce file size… | M6 | Export a PDF, Reduce file size / Optimize PDF / audit space usage |
| `optimize.advanced` | Optimize PDF… | M6 | Export a PDF, Reduce file size / Optimize PDF / audit space usage |
| `export.text` | Export to text… | M6 | Export a PDF, Reduce file size / Optimize PDF / audit space usage |
| `export.docx` | Export to Word… | M6 | Export a PDF, Reduce file size / Optimize PDF / audit space usage |
| `export.pptx` | Export to PowerPoint… | M6 | Export a PDF, Reduce file size / Optimize PDF / audit space usage |
| `export.html` | Export to HTML… | M6 | Export a PDF, Reduce file size / Optimize PDF / audit space usage |
| `export.rtf` | Export to RTF… | M6 | Export a PDF, Reduce file size / Optimize PDF / audit space usage |
| `export.all_images` | Export all images… | M6 | Export a PDF, Reduce file size / Optimize PDF / audit space usage |

### Compare

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `doc.compare` | Compare files… | M6 | text diff and the Compare panel |

### Standards

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `standards.pdfa` | PDF/A… | M6 | PDF/A-2b / -3b verify and save; PDF/X, PDF/UA and Preflight when pdfcraft has them |

### Print production

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `prepress.marks` | Add printer marks… | M6 | printer marks, convert colours, fix hairlines, print readiness check, imposition |
| `prepress.marks.remove` | Remove printer marks | M6 | printer marks, convert colours, fix hairlines, print readiness check, imposition |
| `prepress.convert_colors` | Convert colours… | M6 | printer marks, convert colours, fix hairlines, print readiness check, imposition |
| `prepress.hairlines` | Fix hairlines… | M6 | printer marks, convert colours, fix hairlines, print readiness check, imposition |

### Accessibility

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `a11y.check` | Check for accessibility… | M6 | the Accessibility Checker, fixes, Tags panel, report |
| `a11y.find_untagged` | Find untagged content | M6 | the Accessibility Checker, fixes, Tags panel, report |
| `a11y.autotag` | Automatically tag PDF | M6 | the Accessibility Checker, fixes, Tags panel, report |
| `a11y.report` | Open accessibility report | M6 | the Accessibility Checker, fixes, Tags panel, report |
| `a11y.reading_options` | Change reading options… | M6 | the Accessibility Checker, fixes, Tags panel, report |
| `a11y.alt_text` | Add alternate text… | M6 | the Accessibility Checker, fixes, Tags panel, report |
| `a11y.autotag_fields` | Tag form fields | M6 | the Accessibility Checker, fixes, Tags panel, report |
| `a11y.tags` | Tags panel | M6 | the Accessibility Checker, fixes, Tags panel, report |

### Guided actions

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `actions.wizard` | Action Wizard… | M6 | Action Wizard; Prepare for distribution |
| `actions.distribution` | Prepare for distribution… | M6 | Action Wizard; Prepare for distribution |
| `actions.optimize_scans` | Optimize scanned documents… | pdfcraft placeholder | pdfcraft lists it, nothing happens there |

### Help

| pdfcraft command | Label | PDFbin | Note |
|---|---|---|---|
| `help.shortcuts` | Keyboard shortcuts | **done** | the web links point at PDFbin's own pages |
| `help.discord` | Join the ArtCraft Discord | **done** | the web links point at PDFbin's own pages |
| `help.app_page` | PdfCraft web page | **done** | the web links point at PDFbin's own pages |
| `help.github` | PdfCraft on GitHub | **done** | the web links point at PDFbin's own pages |
| `help.website` | ArtCraft website | **done** | the web links point at PDFbin's own pages |
| `help.check_updates` | Check for updates… | M7 | currently a toast |
| `help.about` | About PdfCraft | **done** | the web links point at PDFbin's own pages |

## Catalogue tools without a registered command

| pdfcraft tool | PDFbin | Note |
|---|---|---|
| `export.xlsx` | pdfcraft placeholder | spreadsheet and PostScript / EPS export - pdfcraft lists them, nothing happens there (no writer); M6 if pdfcraft adds them |
| `export.ps` | pdfcraft placeholder | spreadsheet and PostScript / EPS export - pdfcraft lists them, nothing happens there (no writer); M6 if pdfcraft adds them |
| `Markdown` | M6 | the export crate has a Markdown writer (as_markdown.rs); pdfcraft has no menu item for it |
| `sign.timestamp` | pdfcraft placeholder | RFC 3161 code is in the sign crate; the menu item does nothing in pdfcraft |
| `protect.certificate` | pdfcraft placeholder | encrypt with a certificate - nothing happens in pdfcraft |
| `measure.geo` | pdfcraft placeholder | geospatial location - nothing happens in pdfcraft |
| `prepress.output_preview` | pdfcraft placeholder | output preview and the Preflight dialog do nothing in pdfcraft (the PDF/A check uses the preflight crate) |
| `preflight.run` | pdfcraft placeholder | output preview and the Preflight dialog do nothing in pdfcraft (the PDF/A check uses the preflight crate) |
| `standards.pdfx` | pdfcraft placeholder | nothing happens in pdfcraft |
| `standards.pdfua` | pdfcraft placeholder | nothing happens in pdfcraft |
| `actions.make_accessible` | pdfcraft placeholder | nothing happens in pdfcraft |
| `actions.archive` | pdfcraft placeholder | nothing happens in pdfcraft |
| `a11y.reading_order` | pdfcraft placeholder | nothing happens in pdfcraft |
| `search.index` | pdfcraft placeholder | embedded index - pdfcraft plans it (its M12), no code |
| `js.actions` | pdfcraft placeholder | document actions - nothing happens in pdfcraft (the console and document scripts are registered commands, M3) |
| `ai.summary` | provider (optional) | pdfcraft: an optional pluggable provider, nothing built in - PDFbin: not planned unless a provider is wanted |
| `ai.ask` | provider (optional) | pdfcraft: an optional pluggable provider, nothing built in - PDFbin: not planned unless a provider is wanted |
| `ai.translate` | provider (optional) | pdfcraft: an optional pluggable provider, nothing built in - PDFbin: not planned unless a provider is wanted |

## Beyond the command registry

| Area | Feature | PDFbin | Note |
|---|---|---|---|
| Panels | Bookmarks (view) | **done** | outline list, go to |
| Panels | Bookmarks (edit) | M2 | new, rename, reorder, delete; import / export |
| Panels | Pages (thumbnails) | **done** | build 17 |
| Panels | Pages (grid) | M2 | select, drag reorder, rotate, delete, insert, extract - the Organize panel |
| Panels | Comments, Fields, Layers, Attachments (lists) | **done** | read-only lists from the engine |
| Panels | Comments, Fields (editing) | M3 | with the comment and form tools |
| Panels | Layers (toggle), Attachments (open, save, add, remove) | M2 |  |
| Panels | Search | M2 | Advanced search results |
| Panels | Signatures | M4 |  |
| Panels | Accessibility, Tags, Compare | M6 |  |
| Tools | Select, Hand | **done** |  |
| Tools | Crop (drag), Marquee zoom, Snapshot, Column select | M2 |  |
| Tools | Comment tools, Stamp, Custom stamp, Field tools | M3 |  |
| Tools | Measure, Enhance camera, Fill & Sign, Redact, Sign area | M4 |  |
| Tools | Add text, Edit text, Link | M5 |  |
| Modes | All tools, Read | **done** |  |
| Modes | Sign | M4 |  |
| Modes | Edit | M5 |  |
| Modes | Convert | M6 | the export and optimize tools |
| Shell | Tooltips, tab groups, page context menu, Pin a tool (Home), presenter (transitions, durations in full screen), zoom dropdown in the rail | M2 |  |
| Shell | Per-document last view (scroll place per file), recent-files check, units (pt / in / mm) | M2 |  |
| Shell | Selection popup actions (Highlight, Underline, ...), colour picker, script dialog | M3 |  |
| Shell | All tools view: every group ready | M6 |  |
| Session | Unsaved-changes markers, close prompt, autosave + crash recovery, document rename, open parameters (#page=, #nameddest=), rich copy (HTML), copy image | M2 |  |
| Apps | pdfcraft (desktop) | **done** | PDFbin |
| Apps | pdfcraft-cli | M2 | info, text, render, combine, extract, split |
| Apps | pdfcraft-cli run, mcp | M6 | the batch and MCP tools of the automation crate |
| Apps | pdfcraft-ocr-worker | M4 | pdfcraft runs OCR in a worker process; PDFbin uses MuPDF's Tesseract in process |
| Apps | automation control channel | M7 | the live UI's control socket (agent control of the shell) |
| Apps | pdfcraft-web, xtask, craft-nightly | not applicable | browser build and release plumbing - not desktop features |
| Libraries | craft-xfa (XFA forms: static + dynamic, FormCalc) | M7 | the largest single item; MuPDF has no XFA |
| Libraries | craft-prc, prc-render (3D annotations) | M7 | MuPDF does not render 3D |
| Libraries | craft-update (check for updates) | M7 |  |
| Libraries | craft-docx, pptx, rtf, html, markdown, wordmodel, csv, xml, zip, jsonrpc, mcp-server | M6 | the export writers and the batch / MCP protocol |
| Libraries | craft-print (imposition), craft-cms (colour conversion for print) | M6 | n-up, booklet, poster; convert colours |
| Libraries | craft-font-catalog, craft-fonts-build | M5 | installed fonts for Add text (DirectWrite) |
| Libraries | craft-xfdf | M3 | XFDF / FDF / XML / CSV form data |
| Libraries | craft-docpath | M2 | relative link targets between files |
| Libraries | craft-ui, menu, keymap, quit; craft-libs pages, ui-canvas, text | **done** | the shell, the page view, the wheel, the selection (builds 2-20) |
| Libraries | craft-i18n | dropped | interface translations - out of v1 (user decision, build 20) |
| Testing | oracle | not applicable | external verifier processes (qpdf, ...) for pdfcraft's own test suite - dev tooling, not a feature |

