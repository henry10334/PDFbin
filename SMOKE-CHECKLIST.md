# PDFbin smoke checklist (builds 34–68)

Everything here landed with green CI but has **never run on Windows** — the sandbox
has no display, so rendering, dialogs and OS integration are unverified until run by
hand. Work top to bottom (or by area); tick items off as they pass. Items are grouped
by the build that introduced them; the PR comments carry the same notes per build.

## Build 34 — measure depth, redaction audit, autotag, PDF/A verify
- [ ] Measure > Angle: three clicks draw the arc between the arms; Radius/Diameter fit a circle through 3+ clicked points.
- [ ] Drawing scale: set an anisotropic scale (separate Y numerator + area factor); Distance reads X-scaled, Area reads X·Y·factor.
- [ ] Snapping on: measure points snap to nearby glyph corners/midpoints or annotation vertices within ~10 px.
- [ ] Redaction options > "Audit marks before applying" lists each unapplied mark and the exact text it would cover.
- [ ] Autotag a document with a clear heading hierarchy: short lines ≥15% larger than body become H1–H6, levels ranked largest-first, adjacent heading lines merged.
- [ ] PDF/A verify on a non-conforming file reports the deep checks (XMP stream, title, /Lang, catalog actions, embedded files, device colour spaces, missing appearances); convert writes /Lang and mirrors the title.
- [ ] Images-to-PDF dialog: explicit DPI (1–1200) and page choice (hug image vs fixed page size, image fitted/centred) both take effect in the output.
- [ ] Action Wizard: name and save a step sequence; it survives a restart and loads with one click.
- [ ] Preferences > Initial view > "After full screen exits" writes NonFullScreenPageMode.

## Build 35 — OCR engine choice + verify
- [ ] Recognize text dialog: Engine picker (MuPDF / direct) is offered and honoured.
- [ ] Scan & OCR > Verify recognized text: the direct-OCR verify screen opens over the recognized page.

## Build 36 — web overlay AI/Search toggle
- [ ] Select text, open the web/AI overlay: title-bar toggle switches AI (`google.com/ai?q=…`) and Search (`google.com/search?q=…`) using the selection itself as the query; flipping rebuilds the URL in place.

## Build 37 — Tools pane catalog routing
- [ ] Every Tools-pane catalog item opens the feature its label names (spot-check Extract, Organize, Replace, Attach file, Comment list, Remove hidden info, Sanitize, Digitally sign, Drawing scale); AI-group items and "Text table" report as planned instead of opening something wrong.
- [ ] Attachments panel: each row's (info) button opens the description dialog; editing /Desc persists.
- [ ] Long messages (e.g. a big report) are no longer truncated at ~1,023 characters.

## Build 38 — Black theme + accent picker
- [ ] View > Display theme > Black: title bar, panels, canvas and fields go pure black.
- [ ] Preferences > Appearance > Accent colour: picking an accent recolours highlights/buttons and persists across restarts.

## Build 39 — signing + JavaScript
- [ ] Digitally sign a document (visible signature) and certify (incl. invisible certify); the signature validates afterwards.
- [ ] Validate signatures reports the chain/status honestly for a signed and a tampered copy.
- [ ] JavaScript console opens and document scripts run (MuJS) without crashing on a scripted form.

## Build 40 — annotation move/resize + stamps
- [ ] Select tool: click an annotation, drag to move it, drag a handle to resize it; Ctrl+Z undoes in one step.
- [ ] Stamp tool opens the 16-stamp picker; placing a stamp sticks and saves.

## Build 41 — OCR verify screen
- [ ] The verify screen shows the rendered page behind the corrections while you edit them.
- [ ] Custom dictionary (semicolon-separated word list) is honoured during recognition.
- [ ] Drag a rectangle on the page image to re-recognize just that region.

## Build 42 — own Print dialog
- [ ] File > Print / Ctrl+P opens PDFbin's dialog (not the OS one); page ranges parse: `1-3, 5, 8-`, open ends `-3`, odd/even subsets by Acrobat's counting.
- [ ] Layouts: Fit to paper, Actual size, Shrink oversized only, Custom scale % — printed/PDF output matches the choice.
- [ ] Printing a multi-page selection produces the right pages in the right order.

## Build 43 — layers panel completion
- [ ] Layers panel toolbar: create, rename, delete and lock layers; changes save and reload correctly.
- [ ] The panel shows the real /Order tree (section header rows, nested layers, visibility/lock state).
- [ ] "Save visibility as default" persists the current on/off state as the document default.
- [ ] With a comment selected, its layer-row action puts the comment on that layer.

## Build 44 — layers panel polish
- [ ] Spot-check the build-43 layer flows end-to-end in a saved-and-reopened file (names, order, visibility, locks survive).

## Build 45 — tiled rendering
- [ ] Open a very large-format page (raster longest side > 4096 px at fit zoom): tiles appear instead of a single stretched bitmap; scrolling/zooming stays smooth and tiles sharpen.
- [ ] Memory: flipping between two huge pages doesn't balloon RAM (512 MiB tile budget).
- [ ] A tall thin page (banner) renders correctly with no seams or offset tiles.

## Build 46 — presenter mode with page transitions
- [ ] F5/presenter on a document with /Trans: transitions play full-screen (fade, wipe, dissolve, split…); click/Space/Enter advance, Backspace goes back.
- [ ] A page's /Dur auto-advances after the transition; the pointer hides after ~3 s idle.
- [ ] Presenter is a no-op (plain zoom) in two-page/columns display, non-zero rotation, or on an oversized raster — no crash.
- [ ] Preferences > Rendering > "Page transitions" off → presenter hard-cuts instead.

## Build 47 — split view
- [ ] View > Split with two tabs open halves the window; the right pane shows the next tab and scrolls/zooms (Ctrl+wheel) independently.
- [ ] Clicking in pane 2 swaps the panes; closing pane 2's tab ends split view.
- [ ] Split with a single tab shows the toast and changes nothing; presenter refuses to start while split.
- [ ] Tools (select, annotate) work in the main pane only, never in pane 2.

## Build 48 — Tags panel
- [ ] View > Tags lists the structure tree with page labels; clicking a row selects it and jumps to its page.
- [ ] The filter keeps matches plus their ancestors; clearing restores the tree; a no-match filter says so.
- [ ] Pencil on the selected row opens the edit dialog: changing /S type or /T title applies, Ctrl+Z undoes in one step, and saving persists it.
- [ ] An untagged document shows the "no tag structure" note.

## Build 49 — print-production dialogs
- [ ] Print production > Fix hairlines… shows a live count; Fix raises only sub-threshold strokes (default narrower than 0.216 pt, zero-width always) to 0.72 pt; Ctrl+Z restores.
- [ ] Type 3 glyphs / Pattern strokes switches: off skips them, on fixes them in place.
- [ ] Print production > Convert colours…: Gray flattens to grayscale, RGB/CMYK round-trip via Ctrl+Z; toast reports the page count.
- [ ] Print readiness on an RGB-heavy, ink-heavy document lists spot colourants by name and flags >300% total ink coverage.

## Build 50 — XFA packets + 3D models panel
- [ ] Forms > XFA information on an XFA file lists its packets with sizes; selecting one and Extract saves that packet's XML.
- [ ] The same dialog on a plain AcroForm file says there is no XFA form; the datasets field names list appears when present.
- [ ] View > 3D models on a file with a 3D annotation lists page, name, format (U3D/PRC) and size; clicking a row jumps to the page.
- [ ] The row's save button extracts the model to a .u3d/.prc file that opens as the original model stream.
- [ ] A document without 3D annotations shows the empty-panel note; the old "3D annotations…" report is gone (menu item now opens this panel).

## Build 51 — annotation fixes (user-reported)
- [ ] Rectangle/Oval/Line/Arrow/Cloud/Freehand/Stamp: the shape is visible live while dragging, in the palette's current colour; release lands exactly what was previewed.
- [ ] Colour before: pick a swatch in the floating palette (current colour ringed), draw — the annotation uses it.
- [ ] Colour after: select an annotation, click a swatch — it recolours in place (Ctrl+Z undoes); double-click the selected annotation opens Comment properties prefilled (author/subject/opacity/colour intact), change colour there and Apply.
- [ ] Add text (Edit text tool): type in the box, press Enter — the text becomes a movable text box, already selected; drag to move it, Ctrl+Z removes it in one step. Save + reopen: still a box, not page text.
- [ ] AI/search overlay: open it on a text selection, close with the X — the app stays responsive (note: first-ever launch can sit blank for many seconds while the WebView2 profile is created).

## Build 52 — web overlay blank-white
- [ ] AI/search overlay: title shows "loading..." then either the results render, or (blocked/slow network, first-run profile creation) it falls back to the "open in your browser" panel within ~30 s instead of staying blank.
- [ ] Close (X) still works at every stage (loading, loaded, failed) with no freeze.
- [ ] If it still stays blank past 30 s or falls back unexpectedly: run Sysinternals DebugView, filter "[PDFbin]", and note the last stage logged (environment ready / controller ready / navigation failed: status N) — that status names the cause.

## Build 53 — overlay freeze/crash + still-blank page
- [ ] AI/search overlay: page either loads results, or falls back to "open in browser" within ~30 s (watchdog) / promptly (failed navigation) — never blank forever, never frozen.
- [ ] Close (X) at every stage (loading, loaded, failed, after fallback): the app stays responsive, no freeze, no crash; reopening the overlay works.
- [ ] Resize the app window with the overlay open: no stutter/freeze; the overlay tracks the page area.
- [ ] If still blank: DebugView [PDFbin] stage lines localise it (environment ready / controller ready / navigation failed: status N) — send those lines.

## Build 54 — AI mode endpoint
- [ ] AI toggle in the overlay (and "Open in Google AI" in the fallback panel) now opens google.com/search?udm=50&q=... (AI Mode results), not google.com/ai.

## Build 55 — WebView2 runtime detection
- [ ] Machine WITH WebView2 runtime: overlay opens as before; DebugView [PDFbin] shows "Detected WebView2 runtime: <version>".
- [ ] Machine WITHOUT the runtime (portable): AI/Search goes straight to the "open in browser" panel — no blank overlay, no freeze on close.
- [ ] Non-English/UTF-8 selected text still builds a correct encoded query URL.
- [ ] Slow first launch: overlay may take longer than 30 s on first ever use before the watchdog (now 45 s) falls back.

## Build 56 — WebView2 rewrite (Sumatra pattern) + tessdata_best OCR
- [ ] AI search overlay: results render inside the app window (no blank panel); DebugView [PDFbin] shows "Detected WebView2 runtime: ...", "environment ready", "controller ready", "navigation completed".
- [ ] Web search overlay: same; the AI/Search toggle re-navigates in place.
- [ ] Close (✕) the overlay while loading and after loaded: app stays responsive, no freeze/crash; reopening works.
- [ ] Machine without a WebView2 runtime: straight to the "open in browser" panel, no blank overlay.
- [ ] Resize the app window with the overlay open: the overlay tracks the size (no stale white/black surface).
- [ ] Portable zip: NO WebView2Loader.dll beside the exe (statically linked now); tessdata\eng.traineddata present.
- [ ] Installer: no WebView2Loader.dll installed; on a runtime-less machine the Evergreen bootstrapper still runs; upgrading from build <=55 removes a leftover WebView2Loader.dll.
- [ ] OCR (Edit > Scan & OCR): eng.traineddata is found automatically in both editions; recognize a scanned page and sanity-check quality.

## Build 57 — WebView2 source loader + folder rescue + file log
- [ ] AI + web search overlays render results in-app; %TEMP%\PDFbin\webview2.log shows: runtime detected (loader: runtime X at ...), environment ready, controller ready (bounds WxH), navigation completed.
- [ ] Close (✕) while loading and after loaded: no freeze, no crash; reopening works.
- [ ] If creation fails on the primary profile folder, the log shows "rotating user-data folder to ..." and the overlay still opens from the fresh folder.
- [ ] The fallback panel (no runtime) mentions %TEMP%\PDFbin\webview2.log.
- [ ] Still no WebView2Loader.dll anywhere (portable/installer); the loader is compiled in from src/webview2_loader.cpp.
- [ ] OCR still finds tessdata\eng.traineddata automatically in both editions.

## Build 58 — diagnostics log location
- [ ] After any web/AI search attempt, %APPDATA%\PDFbin\webview2.log exists (beside the WebView2 folder) with timestamped [PDFbin] stage lines.
- [ ] The fallback panel names %APPDATA%\PDFbin\webview2.log.

## Build 59 — navigation timeout + profile rotation
- [ ] AI/web search: log shows navigation completed; close (✕) anytime: no crash.
- [ ] Toggle AI/Search during load: no rejection/destroy; the queued target loads after the first completes (log: "navigation deferred").
- [ ] If a load hangs: after ~15 s the log shows "navigation timed out" + a folder-rotation line, then the fallback panel; the NEXT search opens on the fresh folder and loads.
- [ ] If still failing, send %APPDATA%\PDFbin\webview2.log (new lines name the exact stage).

## Build 60 — direct installer download + uninstall settings prompt
- [ ] Installer: the run's Release (tag build-1.0.0.60) offers PDFbin-Setup-1.0.0.60.exe as a direct download (no ZIP wrap); the Actions artifact ZIP still exists too.
- [ ] Portable: unchanged - the PDFbin-portable-x64 artifact downloads as a ZIP.
- [ ] Install build 60, launch once so settings.ini/history.ini are created, then uninstall: a "Keep your PDFbin settings and history files?" dialog appears at the start (Yes = keep, pre-selected); answering Yes keeps both files in the install folder.
- [ ] Reinstall, launch once, uninstall answering No: settings.ini and history.ini are gone from the install folder afterwards.
- [ ] Files already absent: uninstall shows no dialog.
- [ ] Upgrade (install over an existing install): no prompt, settings/history preserved.

## Build 61 — app-wide logging + crash reports
- [ ] Launch: %APPDATA%\PDFbin\logs\pdfbin.log is created (previous run rotated to pdfbin.1.log); first lines show the version/exe/command line and a settings summary.
- [ ] Open and save a document, run a few commands: [document]/[command] lines appear; the WebView2 overlay's lines now appear in pdfbin.log as [webview2] (no webview2.log is written any more).
- [ ] Preferences > General: turn "Diagnostic logging and crash reports" off, relaunch — pdfbin.log is NOT rotated or appended; turn it back on, relaunch — rotation resumes.
- [ ] Preferences > Advanced: the log path is shown and "Open log folder" opens %APPDATA%\PDFbin\logs.
- [ ] If the app crashes: crashinfo\pdfbincrash.txt and pdfbincrash.dmp exist; the txt names the exception + faulting module, lists loaded modules/related processes, and ends with the recent-log tail. (The build-60 WebView2 timeout crash is the live test case — send both files plus pdfbin.log.)

## Build 62 — review fixes
- [ ] Logging latency: open/close files and run commands rapidly — no UI stalls attributable to logging; pdfbin.log still receives lines promptly (Error lines are flushed immediately, the rest within ~1 s).
- [ ] If the WebView2 timeout crash reproduces: pdfbin.log's teardown line now includes the exception code and address ("code 0x... at 0x..."), and crashinfo\pdfbincrash.txt exists — send both.
- [ ] Debug build with the Debug MuPDF libraries removed/renamed: the build fails immediately with the clear "MuPDF libraries for Debug|x64 not found" message (not a long build ending in link errors).
- [ ] If code signing is configured (PDFBIN_SIGN_PFX secret): the installer and PDFbin.exe show a valid publisher signature and no SmartScreen warning; without the secret they install exactly as before.

## Build 63 — WebView2 timeout teardown fix
- [ ] The old crash path: open the AI panel and let a navigation hang past the 15 s timeout (or open/close the panel repeatedly). The app must NOT crash: the fallback panel appears, and pdfbin.log shows timeout -> rotation -> teardown -> "retired environment(s) released".
- [ ] After a timeout, reopening the AI panel works on the fresh profile folder and the navigation completes this time.
- [ ] Log lines show complete prefixes again ([tid=NNNN] in full, [webview2-loader] not truncated).
- [ ] If it still crashes: send the new crashinfo files + pdfbin.log - the fault will be a different one and will say why.

## Build 64 — fallback-panel formatting crash fix
- [ ] The build-63 crash path: open the AI panel, let the navigation time out (15 s), and land on the fallback panel. The app must NOT crash, and the panel's text renders in full — including the line naming `%APPDATA%\PDFbin\logs\pdfbin.log` and the crashinfo folder.
- [ ] The fallback panel's "Open in Google AI/Search" button still opens the URL in the default browser.
- [ ] If any CRT invalid-parameter crash still occurs, crashinfo\pdfbincrash.txt now includes an "Invalid parameter: expression=... function=... file=... line=..." line naming the failed validation.

## Build 65 — WebView2 diagnostic ladder (temporary)
- [ ] Open the AI panel (1st time): it loads https://example.com/; pdfbin.log shows "navigation starting" then "navigation completed in NNN ms" with the source. (If it stalls, wait for the 60 s timeout line + "timeout diagnostic: current source = ..." — send the log either way.)
- [ ] Close the panel and open it again (2nd time): it loads https://www.google.com/ (the homepage). Note in the log whether it completed, failed (with which error status), or timed out.
- [ ] Close and open a 3rd time: real search runs on DuckDuckGo (start.duckduckgo.com) for the selected text, in both AI and Search toggle positions; results show inside the panel.
- [ ] Fallback panel (if a load fails/times out): text names DuckDuckGo, and "Open in DuckDuckGo" opens the search in the default browser.
- [ ] Send back the new pdfbin.log (and crashinfo if any) — the three ladder outcomes pinpoint whether the stall is machine-wide, Google-specific, or search-specific.

## Build 66 — CI single-run (no app changes)
- [ ] A push to the branch triggers exactly one "Build PDFbin" Actions run (event=push), and its checks appear on PR #18. The prerelease for the build publishes from that run as before.
- [ ] App behavior identical to build 65 (diagnostic ladder still active until the field diagnosis concludes).

## Build 67 — diagnosis cleanup + BSTR crash fix
- [ ] The old crash path: open the AI panel and let the navigation time out (15 s again). The app must NOT crash (the build-66 `SysFreeString` heap corruption is fixed), the fallback panel appears, and pdfbin.log shows the timeout + "timeout diagnostic: current source = ..." lines.
- [ ] No ladder any more: every panel open goes straight to the DuckDuckGo search for the selection (both toggle positions); the log's first navigation line is "navigation starting: https://start.duckduckgo.com/...".
- [ ] On a machine where WebView2 loads work: results show inside the panel (log: "navigation completed in NNN ms ... (source: ...)"). If they load now, revisit restoring the Google URLs / separating AI vs Search.
- [ ] Field-machine checks for the "never starts" wedge (build-66 log proved even example.com stays at about:blank): kill any lingering msedgewebview2.exe processes in Task Manager and retry; confirm google.com loads in the regular browser; check antivirus/firewall exclusions for PDFbin + msedgewebview2.exe (temporarily disable real-time protection and retest once); delete %APPDATA%\PDFbin\WebView2 and retry; note any proxy/VPN in use.

## Build 68 — bare start-page test (no query)
- [ ] Select text, click AI (and, after closing, Internet): the panel loads exactly https://start.duckduckgo.com/ with no query (log: "navigation request accepted: https://start.duckduckgo.com/"). Note whether the DuckDuckGo start page renders inside the panel, shows the fallback after 15 s, or stays blank — and what pdfbin.log's navigation lines say ("starting" / "completed in NNN ms" / timeout + source). No crash either way.
