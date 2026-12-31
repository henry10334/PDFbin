# Changelog

All notable changes to PDFbin, newest first. Every change to the source tree bumps the build
number in `src/version.h` and adds an entry here (see `docs/VERSIONING.md`).

## 1.0.0 (build 68) - 2026-12-31

### Field test: bare DuckDuckGo start page, no query (user request)
Both AI and Internet buttons now load exactly `https://start.duckduckgo.com/`
with no `?q=` - isolating "does anything at all load in WebView2 on the field
machine" from search-query handling entirely. No other behavior changes
(restored 15 s/45 s timeouts and the navigation logging from build 67 stay).

## 1.0.0 (build 67) - 2026-12-31

### Field-diagnosis results + crash fix (from the build-66 logs)
The build-65 diagnostic ladder ran in the field and answered the question -
but the run crashed at the first timeout. Both findings are addressed here:

- **Why no page ever shows (field-proven):** ladder step 1 (`example.com`) was
  accepted, never started (no `NavigationStarting`), and timed out at 60 s with
  `current source = about:blank`. So on the affected machine **no WebView2
  navigation ever begins**, whatever the URL - it is not Google, not the search
  endpoint, and not the profile (fresh folders behave identically). The wedge
  is at browser/renderer startup on that machine (antivirus/filtering of the
  WebView2 child processes and orphaned wedged browser processes are the prime
  suspects; see the smoke checklist for the machine-side checks). Nothing in
  app code can start a load Chromium itself never begins; the fallback panel
  remains the graceful path there.
- **Crash fix:** the timeout diagnostic's `SysFreeString` on an EBWebView-returned
  BSTR corrupted the heap (0xC0000374 inside OLEAUT32, the first such free the
  process ever executed - builds <=64 never freed EBWebView BSTRs). All
  EBWebView BSTRs (`get_Source`, `get_Uri`) are now deliberately leaked instead
  (bounded, a few per navigation). Do not "fix" this back to freeing.
- **Diagnostic cleanup:** ladder and test URLs removed; navigation timeout
  restored 60 s -> 15 s and shell watchdog 75 s -> 45 s. The navigation logging
  (starting/redirects, duration + source, source-at-timeout) is kept - it is
  what localized the stall. Search URLs stay on DuckDuckGo for both modes
  (user-directed swap; revisit once in-app loads work on the field machine).

## 1.0.0 (build 66) - 2026-12-31

### CI: one Actions run per push (no app changes)
Every push to the PR branch triggered two identical workflow runs (one for the
`push` event, one for `pull_request`); only the push run ever published the
prerelease. Removed the `pull_request` trigger - same-repo PR branches are
covered by the push runs, whose checks still appear on the PR. App behavior is
identical to build 65 (diagnostic ladder still in; cleanup follows the field
diagnosis as build 67).

## 1.0.0 (build 65) - 2026-12-31

### Diagnostic build: why WebView2 navigations never complete in the field
Build 64 stopped crashing, but the in-app search view still never showed a page:
every navigation hit the 15 s timeout, across four fresh profile folders and two
runs. The build-64 field evidence narrows it to Chromium never completing *or*
failing a load (`Network Persistent State` has no recorded servers; no Google
visit in History) - our handler logs both outcomes and neither ever appeared.
This is a diagnostic build to localize the stall; behavior changes are temporary
and marked `BUILD 65 DIAGNOSTIC` in the source:

- **Test-URL ladder:** successive AI-panel opens (new views only) load
  `https://example.com/`, then `https://www.google.com/`, then the real search
  URL. example.com hanging means a machine/network-wide WebView2 stall;
  example.com + homepage loading but search hanging means Google-search-specific.
- **Search URLs swapped to DuckDuckGo** (`https://start.duckduckgo.com/?q=...`)
  for both AI and web modes (the Google `search?udm=50` / `search?q=` URLs are
  retired until the diagnosis concludes; the toggle is inert meanwhile).
- **Navigation logging:** `NavigationStarting` (incl. redirect hops), plus
  completion/failure lines now carry duration and the final `Source`; at timeout
  the current `Source` is logged (`about:blank` = load never started).
- **Timeouts raised for the test:** navigation 15 s -> 60 s, shell ready-watchdog
  45 s -> 75 s, distinguishing "very slow" from "never". Restore both (and remove
  the ladder) once the cause is known.

## 1.0.0 (build 64) - 2026-12-31

### Fix for the crash after WebView2 teardown (from the build-63 field dump)
Build 63's timeout teardown completed in the field (rotation, guarded Close/Release,
retired-environment release all logged), but the process still died ~2 ms later with a
synthetic `PDFBIN_SYNTHETIC` exception through ucrtbase's wide-format path. The dump's
stack led to the fallback AI/Search panel's explanatory text:

- That text was passed through `util::format` while containing the literal
  `%APPDATA%\\PDFbin\\logs\\pdfbin.log`. The CRT parsed `%A` as a format specifier and
  the following `%\\` as an invalid one; `_vsnwprintf_s` invoked the invalid-parameter
  handler, which the crash recorder turned into a crash. The percents are now escaped
  (`%%APPDATA%%`). A tree-wide scan of `util::format` / `swprintf_s` format strings found
  no other stray-`%` sites.
- This bug was latent: the fallback-panel path was only reached if teardown survived,
  which builds ≤62 did not (their teardown AV came first).

Crash-handler hardening: invalid-parameter reports now include the CRT expression,
function, file and line that failed, so any future `_s` validation failure names itself
in `pdfbincrash.txt` instead of requiring stack archaeology.

## 1.0.0 (build 63) - 2026-12-31

### Fix for the WebView2 timeout crash (from the build-62 field dump)
Two consecutive build-62 runs crashed identically; the crashinfo dump
(pdfbincrash.txt/.dmp) plus pdfbin.log pin the cause in our own teardown:

- On navigation timeout, `RotateUserDataFolder -> ResetEnvironment` released
  the shared WebView2 environment while the timed-out popup's controller was
  still live. EBWebView destroyed that controller object; the deferred
  teardown then called `Close()` on the dead object (AV, caught+logged) and
  `controller->Release()` read its clobbered vtable (fatal AV in popupProc's
  WM_DESTROY - confirmed by disassembling the faulting instruction in the
  minidump: `call [rax+0x10]` with the vtable pointer already overwritten).
- Fix: `ResetEnvironment` now *retires* the environment and releases it only
  once the last live popup has been torn down, so controllers always outlive
  their environment.
- Hardening: the WM_DESTROY `Release()` calls are now SEH-guarded
  (`SafeComRelease`), so a dead EBWebView object can never take the app down
  during teardown again.
- `app_log`: widened the timestamp-prefix buffer (48 -> 128 wchars); long
  categories/thread ids were being truncated mid-prefix in every log line
  (visible in field logs as `[tid=62...` / `[webview2-loaloader:`).

The wedged orphaned browser process that made the navigation hang is
unchanged - rotation still routes the next view to a fresh profile folder,
and with the environment now outliving its controllers the teardown survives
the wedge. If a run still crashes, the new crashinfo will show a different
fault - send it plus pdfbin.log.

## 1.0.0 (build 62) - 2026-12-30

### Repository-review fixes
From the build-61 code review; behavior changes are deliberately small:

- **Crash handler:** `uninstall()` now restores the previous unhandled-exception
  filter only if ours is still installed, so it can no longer clobber another
  component's filter chained after PDFbin's.
- **Diagnostic log flush policy:** writes are buffered and flushed on Error
  lines, at most once a second, every 256 KiB, and at close/shutdown - instead
  of a synchronous `FlushFileBuffers` on every line from UI-thread log calls.
  Crash reports are unaffected (they use the ring buffer).
- **WebView2:** a `controller Close()` that raises during teardown now logs the
  SEH exception code and fault address (build 61's crash handler cannot see
  SEH-swallowed raises). The timeout/reset root-cause fix itself still waits
  for a build-61 `crashinfo` dump from the field.
- **Builds:** a Debug build now fails immediately with a clear message when the
  Debug MuPDF libraries are missing, instead of silently linking the Release
  ones (`CheckMuPdfLibs` target in `src/PDFbin.vcxproj`).
- **CI:** new Linux `hostcheck` job runs the host syntax/type gate (shell, core
  and now engine TUs against the Win32 stub + vendored MuPDF headers) on every
  push/PR; a version-consistency step fails the build when `PDFbin.exe`
  FileVersion and the installer name drift apart (`version.h` vs
  `PDFbin.iss`); optional code signing runs when the `PDFBIN_SIGN_PFX` secret
  is configured (unsigned otherwise); runner pinned to `windows-2025`,
  `actions/cache` v5.
- **Docs/repo:** README status refreshed (it still described build 2);
  `.gitignore` covers the `settings.ini`/`history.ini` a local run writes
  beside the exe.

Still open from the review: engine *runtime* tests (a fixture harness linking
the real MuPDF libraries in CI - the hostcheck now at least type-checks the
engine TUs), splitting the 7,915-line `shell_cmds.cpp`, `/WX` warning policy,
and un-vendoring MuPDF.

## 1.0.0 (build 61) - 2026-12-30

### App-wide diagnostic logging + crash reports (Preferences toggle)
The build-60 field log shows the WebView2 navigation timing out, the profile
folder rotating, controller Close() raising - and then the whole app crashing
seconds later with nothing recorded. This build makes the next such failure
self-describing, following SumatraPDF's CrashHandler/Log design and
PdfCraft's rotating desktop log:

- **Session log** at `%APPDATA%\PDFbin\logs\pdfbin.log`: startup (version,
  exe, command line, settings/history paths, recovery/session restore),
  window lifecycle, every shell command, document open/save outcomes, print
  requests, render errors, and the WebView2 stage lines (now category
  `webview2` in this one file instead of a separate `webview2.log`). Lines
  are timestamped with level/category/thread id, flushed immediately, and
  mirrored to OutputDebugString. Each launch rotates the previous log to
  `pdfbin.1.log` / `pdfbin.2.log` (a crashed run's log survives the next
  start); the file stops growing at 16 MiB.
- **Crash reports** at `%APPDATA%\PDFbin\crashinfo\pdfbincrash.txt` +
  `pdfbincrash.dmp`: an unhandled-exception filter (plus a vectored handler
  for heap corruption and the CRT terminate/abort/invalid-parameter/
  out-of-memory paths) hands off to a dump thread - a thread cannot dump
  itself usefully - which writes the exception code and faulting module +
  stack walk, loaded modules, related running processes (other PDFbin /
  msedgewebview2 instances - the orphaned-browser case), system and
  graphics-driver info, the minidump (with the report as its comment
  stream), and the last ~512 log lines kept in a ring buffer. Chained to the
  previous filter; under a debugger the exception is left to it.
- **Toggle:** Preferences > General > "Diagnostic logging and crash
  reports" (default on, persisted as `General\DiagnosticLogging`). Off stops
  log writing and crash reports immediately; Preferences > Advanced shows
  the log path with an "Open log folder" button. The fallback panel points
  at the new locations.

This build deliberately changes no WebView2 behaviour: the timeout/Close()
crash should now land in `crashinfo` with a faulting module and stack,
which is what the follow-up fix needs.

## 1.0.0 (build 60) - 2026-12-30

### Installer downloads as a bare .exe; uninstall asks about settings/history
- **Direct installer download:** GitHub Actions artifacts are always delivered
  wrapped in a ZIP, so a bare installer .exe was impossible to get from a run.
  Every branch build now also publishes a prerelease (tag `build-<version>`,
  e.g. `build-1.0.0.60`) with the installer attached - release assets download
  as the raw `PDFbin-Setup-<version>.exe`. Re-running the same build replaces
  the asset in place. The portable build stays a ZIP artifact (as before);
  `v*` tag version releases keep working unchanged.
- **Uninstall prompt for settings.ini / history.ini:** both files are created
  at run time next to PDFbin.exe, so the uninstaller used to leave them in the
  install folder. If either exists, the uninstall wizard now asks Keep (the
  default; silent uninstalls also keep) or Delete, and Delete removes both
  before uninstalling. Upgrades never prompt - setup leaves the files alone.

## 1.0.0 (build 59) - 2026-12-29

### Fixed - navigation hang diagnosed from the reporter's log: rotate profile on failure/timeout, defer toggle-during-load
The build-57/58 log from the reporter's machine finally names the stages:
runtime detected (158.0.4370.61), environment ready in ~4 ms (i.e. attached
instantly to an already-running browser process for the profile folder),
controller ready (840x1067), navigation accepted - then silence: no completion
and no failure event. A toggle click ~8 s later had its Navigate() rejected
synchronously, and controller Close() raised an access violation during
teardown (the build-56 crash; build 57's SEH guard caught and survived it).
The consistent explanation is a wedged shared browser process holding the
%APPDATA%\PDFbin\WebView2 profile (orphaned by an earlier crash): it accepts
environment/controller creation but never progresses a navigation.

- **Profile rotation on navigation failure/timeout/rejection:** the next open
  uses a fresh per-process temp folder (new browser process) instead of
  re-attaching to the wedged one; rotation paths are unique per attempt.
- **15 s internal navigation timeout** (the shell's 45 s watchdog remains as
  backstop): a load that never completes logs, rotates, and falls back fast.
- **Toggle during load no longer destroys the view:** navigate() while a load
  is pending queues the target; NavCompletedHandler navigates to it when the
  current load settles. Navigate() failures now log their HRESULT.
- Stage logging completed (navigation WebErrorStatus by name in the handler;
  an earlier edit applying it had been lost to a parallel-edit race, as had
  the folder rescue - both are now in and verified in the file).

If the overlay still fails on build 59, the new log lines (timeout vs
WebErrorStatus name vs Navigate HRESULT, plus whether rotation happened) will
say exactly which of the remaining causes it is.

## 1.0.0 (build 58) - 2026-12-29

### Diagnostics log moved next to the WebView2 profile folder
The build-57 log went to %TEMP%\PDFbin\webview2.log, where the reporter (reasonably)
did not look - they checked the PDFbin app-data folder. webview2.log now lives in
%APPDATA%\PDFbin\, right beside the WebView2 profile folder (%TEMP% remains the
fallback when APPDATA is unavailable), and the fallback panel names the new path.
Evidence from the profile folder itself: its Default profile was modified
2026-12-30 04:54, i.e. environment creation does reach a running browser process
on that machine - the failure happens at a later stage, which the log names.

## 1.0.0 (build 57) - 2026-12-29

### Rebuilt again - WebView2 loader is now SumatraPDF's exact mechanism (source loader); profile-folder rescue; file diagnostics
Build 56 (Microsoft's static loader lib) still showed a blank overlay on the
reporter's machine, then the fallback panel, then a crash on click. Build 57
removes the remaining variables and matches SumatraPDF exactly:

- **Loader from source.** src/webview2_loader.cpp replaces the vendored
  WebView2LoaderStatic.lib: the wry/SumatraPDF technique - locate the Evergreen
  runtime via EdgeUpdate registry (ClientState EBWebView, then pv+location) or an
  MSIX package dependency, honoring the same WEBVIEW2_* env vars and group-policy
  overrides as Microsoft's loader, then call
  CreateWebViewEnvironmentWithOptionsInternal in EmbeddedBrowserWebView.dll
  (with a one-shot retry handler). Only the SDK headers remain vendored. (For the
  record, nothing from the NuGet zip was missing in build 56: the zip's
  WebView2Loader.dll + .dll.lib are the dynamic-linking pair - an alternative to
  static linking, not a requirement alongside it - the runtimes/ copies are the
  same DLL for packaging, and lib/net462 + the winmd are the managed .NET pieces
  a native exe never uses.)
- **User-data folder rescue.** If environment creation exhausts its retries on
  the profile folder (the classic cause: that folder locked by orphaned browser
  processes from an earlier crash, or otherwise wedged), creation rotates once
  to a fresh per-process temp folder and tries again before any view is failed.
- **File diagnostics.** Every [PDFbin] WebView2 line is now also appended to
  %TEMP%\PDFbin\webview2.log (DebugView still works): runtime version + client
  DLL, folder used, HRESULT per stage, navigation WebErrorStatus by name,
  ProcessFailed kind by name, target URL (query stripped). The fallback panel
  mentions the file. Please send it if the overlay still misbehaves.
- **Teardown hardening.** ICoreWebView2Controller::Close() during window
  teardown is SEH-guarded and logged, so a wedged browser process can no
  longer take the app down with it while the overlay closes.

## 1.0.0 (build 56) - 2026-12-29

### Rebuilt - WebView2 overlay mechanism (SumatraPDF pattern, static loader) + best OCR data
The in-app web/AI search overlay was rewritten from scratch (builds 52-55 only patched
around it): it now follows SumatraPDF's WebView2 hosting (src/gui/win/WebView.cpp),
which is proven in production, with Microsoft's official static loader from the
Microsoft.Web.WebView2 1.0.4443.33 NuGet package (its build\native tree) statically
linked instead of a WebView2Loader.dll loaded by path:

- **No loader DLL any more.** WebView2LoaderStatic.lib (x64) + the 1.0.4443.33 SDK
  headers are vendored in third_party\webview2 and linked into PDFbin.exe; the
  loader finds the Evergreen runtime itself. The installer/portable no longer ship
  WebView2Loader.dll (upgrades clean up a leftover copy); the Evergreen
  bootstrapper is still shipped and still runs only on runtime-less machines.
- **One shared environment per process** with timer-based creation retry and a
  cooldown (instead of a fresh environment per popup racing the same user-data
  folder), browser flags via ICoreWebView2EnvironmentOptions, a hidden host window
  shown only when the controller is ready/sized/navigated, visibility respecting
  the parent window, bounds via NotifyParentWindowPositionChanged, ProcessFailed
  handling (browser-process death resets the environment), real COM handler
  lifetimes, and Close()-based teardown (SumatraPDF: Release-only leaves the
  browser bound to the dead window and hangs exit). The shell watchdog now
  restarts on every navigation of a reused view.

### OCR - tessdata_best English data
tools\fetch_tessdata.ps1 now downloads eng.traineddata from tessdata_best (full-size
best-accuracy LSTM model, ~15 MB) instead of tessdata_fast (~4 MB quantized). CI now
fetches it for every build: the installer ships it as {app}\tessdata and the portable
artifact carries tessdata\ beside the exe, so OCR works out of the box in both
editions (the vendored Tesseract 5.5.2 handles the LSTM-only best data natively).

## 1.0.0 (build 55) - 2026-12-29

### Fixed - WebView2 availability now means a runtime, not just a loader DLL
An external diagnosis (ChatGPT) of the still-blank overlay was validated claim
by claim against this branch. Adopted where verified:

- **available() really detects the runtime** via the loader's
  GetAvailableCoreWebView2BrowserVersionString. Previously a present
  WebView2Loader.dll (which loads fine with NO runtime installed - the portable
  on a clean machine) counted as "available", producing a blank overlay that
  later fell back. Now a missing runtime goes straight to the browser panel,
  and the detected version is logged.
- **Diagnostics**: the [PDFbin] log line ended in a literal backslash-n (fixed
  to CRLF); environment-creation rejections, put_Bounds/put_IsVisible results,
  and Navigate() acceptance are now logged (and a rejected Navigate falls back
  immediately); the loader is loaded deterministically from beside the exe
  instead of via DLL search order.
- **URL encoding** no longer relies on locale-dependent isalnum for UTF-8
  bytes; the startup watchdog allowance is 45 s for slow first starts.

Verified already-present on this branch (the report assumed older code):
installer Evergreen bootstrapper with registry-gated silent install (build 31),
WS_CLIPCHILDREN on the main window, handler-QI GUIDs and runtime registry
paths, environment/navigation failure logging. Deliberately kept, contra the
report: the appended browser flags (--disable-gpu, AutomationControlled off,
native-occlusion off) - each targets a documented blank-view cause matching
the reported symptoms, they append to (never clobber) user settings, and
removing them now would re-test the original failing configuration before the
runtime hypothesis is confirmed.

## 1.0.0 (build 54) - 2026-12-29

### Fixed - AI mode pointed at the wrong Google endpoint
Build 36 changed AI mode from Google's AI Mode search URL
(google.com/search?udm=50, still what main uses) to google.com/ai?q= - the AI
product landing page, which ignores the query and can never return results for
it. Restored search?udm=50 for AI mode (Search mode's google.com/search?q= was
always correct). Note this fixes AI mode's destination; a view that never
finishes loading in *either* mode is the separate startup/navigation issue
builds 52-53 instrumented (watchdog + fallback + [PDFbin] stage logging).

## 1.0.0 (build 53) - 2026-12-29

### Fixed - overlay freeze/crash on close (second report; external diagnosis verified claim by claim)
The AI/search overlay still froze then crashed on the X button, and pages still
never finished loading. An external AI agent's diagnosis was checked against the
code point by point; the verified defects are fixed here:

- **Lost repaints (freeze)**: WM_PAINT paired render() with ValidateRect(nullptr).
  A repaint that landed while a WebView2 call was pumping messages was re-entered,
  skipped by the re-entrancy guard, and then validated away by the handler - gone
  for good. WM_PAINT now brackets render() with BeginPaint/EndPaint (validates
  only the captured region), and m_rendering resets via RAII.
- **Blocking teardown (freeze)**: controller Close() waits for the browser
  process; with the wedged browser behind the blank overlay that wait froze the
  UI thread, and the loader's state after it is where the crash followed.
  Teardown is now Release-only: the process exits on its own when its pipes
  close, with no acknowledgement wait on our thread.
- **Wedged input**: capture had no WM_CAPTURECHANGED fallback, so losing capture
  mid-press (overlay destroyed under a drag) left the press state stuck. The
  handler now drops it and repaints.
- **Resize storm**: move() forced SWP_FRAMECHANGED and a bounds round-trip on
  every resize/layout call. Unchanged rects are now skipped and the frame flag
  is gone.
- **Browser flags** (page never loads): the --disable-gpu argument is now always
  appended (to any user value), joined by AutomationControlled-off and
  native-occlusion calculation off - the latter stops Chromium throttling a
  child it wrongly believes is occluded by a flip-model parent.

Not adopted from that report, with reasons: a custom User-Agent (WebView2's
default already is a genuine Edge UA, so it changes nothing identifiable);
per-PID profile-folder retry on busy (that failure already degrades to the
browser panel, it cannot produce a forever-blank view); composition hosting
(the durable last resort if windowed hosting still misbehaves on a machine -
untestable here, high regression risk).

## 1.0.0 (build 52) - 2026-12-29

### Fixed - web/AI overlay blank white: make the view self-diagnosing
The overlay could sit blank forever with no feedback. Checked first: the search
URL is correctly percent-encoded, the window/controller choreography is sound,
and creation failures already fell back to the browser panel. A forever-blank
view therefore means startup or navigation never completes - a hung GPU
process and a failed page load were both invisible. Now:

- **--disable-gpu** is passed to the WebView2 browser process (via the
  documented WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS variable, only when the user
  has not set their own): a hung GPU process is the classic cause of a
  permanently white WebView2, and software rendering sidesteps it.
- **NavigationCompleted** is now observed: success marks the view ready; failure
  (blocked network, DNS, certificate...) tears the embed down so the shell's
  "open in your browser" panel shows instead of a blank panel. The handler is
  unregistered on destroy. Each stage logs through the existing [PDFbin]
  OutputDebugString channel (environment ready / controller ready / navigation
  outcome), so a remaining failure can be pinpointed with DebugView.
- **Loading state + watchdog**: the overlay title reads "loading..." until the
  first successful navigation, and a view that never becomes ready within 30 s
  drops to the browser panel rather than sitting blank.
- The fallback panel's copy now describes load failure generally, not only a
  missing runtime.

## 1.0.0 (build 51) - 2026-12-29

### Fixed - user-reported annotation issues (checked in code first, then fixed)
Reported against the portable build; each was traced to its cause before changing anything.

- **Live preview while drawing** (was: nothing visible until release): the drag
  state for shape tools existed but was never painted. The in-progress rectangle,
  oval, line, arrow (with head), cloud, freehand stroke, stamp placement and
  free-text box now draw live in the current colour.
- **Annotation colour, before**: there was no way to choose the draw colour - the
  markup colour could only be set from the text-selection menu. The floating tool
  palette gains a swatch grid (8 colours, current one ringed); picking one sets
  the colour for subsequent drawings.
- **Annotation colour, after**: picking a swatch while an annotation is selected
  recolours it in place; double-clicking the selected annotation opens its
  properties on the canvas. The properties dialog now prefills author/subject/
  opacity/colour (it never did - applying after touching only the colour used to
  wipe author and subject), and a colour chosen there becomes the draw colour.
- **Add-text box is movable and non-destructive**: Enter used to burn the text
  into the page content stream, after which it could not be moved or deleted.
  The box now commits as a FreeText annotation (Word-like): after Enter it is
  selected and the Select tool is active, so it drags immediately; it stays
  resizable, editable and deletable, and Ctrl+Z removes it in one step.
- **Web/AI overlay freeze/crash on close** (portable report): the WebView2
  teardown itself was already deferred and null-guarded, so the remaining hazard
  was re-entrancy - WebView2 COM calls made during painting (navigate/move and
  controller Close) can pump messages and re-enter a nested WM_PAINT mid-frame,
  corrupting the immediate-mode UI state. render() now ignores nested paints,
  and the controller is Closed before the web view is Released, as documented.
  Note first-launch environment creation can still take many seconds (blank
  until the browser profile exists); if creation outright fails, the
  "open in browser" panel shows instead.

## 1.0.0 (build 50) - 2026-12-29

### Added - XFA packet inspection/extraction and a 3D models panel (long tail, v1)
The last of the audit's remaining ports. Neither XFA layout rendering nor 3D
rendering is possible here - MuPDF has no engine for either, and pdfcraft's own
XFA crate is a renderer of its own - so this build does what is honestly
possible: inspect, and rescue the data.

- **XFA information** (Forms menu) is now a dialog instead of a text report: every
  packet of the XFA form (config, template, datasets, ...) with its size, the
  field names the datasets packet declares, and **Extract packet** to save the
  selected packet's XML. The single-stream XFA form is listed too. On a plain
  AcroForm document it says there is no XFA form.
- **3D models panel** (View menu, replacing the old 3D annotations report): the
  document's 3D annotations as rows - page, name (/NM or contents), format and
  model size. Clicking a row jumps to the page; the save button **extracts the
  U3D/PRC stream** to a file. The engine now follows 3D reference dictionaries
  (/3DD -> /Type /3DRef -> /3D) exactly as pdfcraft does, reads the format from
  the stream's /Subtype, and refuses streams that are neither U3D nor PRC or
  decode past 256 MiB.

### Added - SMOKE-CHECKLIST.md
The per-build Windows smoke items from builds 34-50, consolidated into the repo
as tickable checklists, since nothing in this range has run on Windows yet.

## 1.0.0 (build 49) - 2026-12-29

### Added - Print production: parameter dialogs for hairlines and colour conversion
Fifth of the audit's remaining ports. The Print production commands now open parameter
dialogs (pdfcraft's model) instead of running with hardcoded values:

- **Fix hairlines** gets pdfcraft's parameters: a narrower-than threshold and a
  replacement width (zero-width strokes are always raised), plus Type 3 glyphs and
  pattern strokes switches. A live count ("N strokes on M pages") previews exactly what
  Fix will change - the engine's new `countHairlines` shares the fix pass, so preview
  and result agree. Shared Type 3/pattern streams are rewritten in place, once.
- **Convert colours** (menu label updated) chooses Gray, RGB or CMYK; the engine's
  pass generalised from CMYK-only to MuPDF's recolor target. No ICC profiles are
  applied (the dialog says so), and MuPDF's pass has no preserve-black knob, so blacks
  convert with everything else - pdfcraft's preserve-black remains a known gap.
- **Print readiness** gains two checks: spot colourants named in the page resources
  (Separation/DeviceN), listed by name; and total ink coverage over the usual 300%
  limit, measured from a small CMYK render of each page.

## 1.0.0 (build 48) - 2026-12-29

### Added - Tags panel: browse and edit the structure tree
Fourth of the audit's remaining ports. View > Tags opens a right panel listing the
document's structure tree (the same walk behind Tools > Accessibility > Tags report),
ported from pdfcraft's `tags_ui` panel:

- Indented rows (type, with the element's /T or /Alt title), the page label at the
  right, and a find box that keeps matches together with their ancestors. Clicking a
  row selects it and jumps to its page.
- The pencil on the selected row opens an Edit tag dialog for the element's type (/S)
  and title (/T) - one undo step, refused on documents that do not allow assembly, like
  other edits. The engine gained `setTagType` / `setTagTitle` by walk index.
- Documents over the walk's 1000-tag cap say so in the panel instead of silently
  truncating; untagged documents get a plain note. Known v1 limits vs pdfcraft:
  no collapse/expand, no marked-content preview under the selection, and /Alt text
  and language are read (as the title fallback) but not yet editable.

## 1.0.0 (build 47) - 2026-12-29

### Added - Split view: a second document beside the main pane
Third of the audit's remaining ports. View > Split (Ctrl+\) divides the page area in
halves: the main pane keeps the active tab with full tool support, and the right pane
shows a second open document (the next tab after the main one). This is the first step
toward pdfcraft's pane model (`crates/ui-egui/src/panes.rs` - there, each pane has its
own tab strip; here the second pane is view-only):

- The second pane scrolls with the wheel and zooms with Ctrl+wheel, independently of
  the main pane (each tab already carried its own view state). Clicking in the second
  pane swaps it into the main pane; the previous main document becomes the second pane.
- Splitting needs a second open document; with only one tab it says so. Closing the
  second pane's tab advances it to the next document, and split ends when none remain.
  Split does not persist across sessions (pdfcraft reopens unsplit too).
- The page-drawing loop moved into `drawPagesFor(tab, area, interactive)` so both panes
  share it; overlays and the presenter turn draw only in the main pane, and the
  presenter itself stays off while split (two documents are on show).

## 1.0.0 (build 46) - 2026-12-29

### Added - Presenter: /Trans page transitions + /Dur auto-advance in full screen
Second of the audit's remaining ports (the tiled renderer was build 45). Full screen is
now a presenter, ported from pdfcraft's `crates/ui-egui/src/canvas/presenter.rs` together
with its effect decomposition (`crates/render/src/transition.rs`, now `src/transition_fx.h`):

- When a page with a `/Trans` entry comes into view, its transition plays from the outgoing
  page's snapshot to the incoming page: Split, Blinds, Box, Wipe (incl. the 315 diagonal),
  Dissolve, Glitter, Fly, Push, Cover, Uncover, Fade - and Replace (a cut) for unknown
  styles. The engine reads `/Trans` + `/Dur` per page with pdfcraft's lenient defaults
  (`PageTransitionInfo`); durations are bounded (10 s transitions, display times counted
  from the transition's end), and pages whose raster would exceed the 4096px tile
  threshold hard-cut instead. Transitions play in single-page view only, unrotated and
  non-continuous, as in pdfcraft.
- A page with `/Dur` advances by itself once its display time elapses (keys and clicks
  still turn pages meanwhile); leaving full screen stops the timers.
- Clicks turn pages in full screen (plain forward, Shift back, deferred 300 ms so a
  double-click can still cancel - pdfcraft's `click_turn`); Space/Enter forward,
  Backspace / Shift+Enter back. Links and annotation handles keep their clicks.
- The pointer hides after 3 s still (pdfcraft's `HIDE_POINTER_AFTER`) and reappears on
  movement.
- New preference (Preferences > Rendering): **Page transitions** (on by default); turning
  it off restores the previous full-screen behaviour exactly.

## 1.0.0 (build 45) - 2026-12-29

### Added - Tiled page rendering (pdfcraft canvas model)
First of the audit's remaining ports. Pages whose raster would exceed 4096 device pixels
(pdfcraft's `TILE_THRESHOLD`) are now drawn in 512px tiles: only the tiles intersecting the
viewport are rendered, cached, and composited, so deep zoom (up to the existing 6400%
maximum) never allocates a whole-page pixmap. Smaller rasters keep the whole-page bitmap
path unchanged.

- **Engine**: new `Document::renderRegion(page, rect, ppp)` rasterises just the requested
  region (display page points) using MuPDF's own pixmap-from-page recipe clipped to the
  region's device-pixel box — contents, annotations and widgets included, exactly like
  `renderPage`. (pdfcraft renders tiles from its Rust engine; the semantics port, the
  rasteriser stays MuPDF.)
- **Cache**: `PageCache` gains a tile API (`tile(tx, ty)`) sharing the one LRU with
  whole-page entries, and the size bound changes from a page count to a **byte budget**
  (512 MiB main cache, 64 MiB thumbnails) — the old count cap could worst-case hold
  ~1.5 GB of 4096px pages.
- **View**: `drawPageArea` picks tiles vs whole-page per page and frame, requests only
  intersecting tiles (inverse-rotating the visible box when the view is rotated, plus one
  tile of margin), and draws them under the same rotation transform as before. Thumbnails,
  print and export full-page renders are untouched.

Notes: tiles are rendered synchronously on first request (pdfcraft streams them behind a
low-res backdrop; ours appear in the same frame). MuPDF interprets the page content per
tile, so first paint of a huge page at high zoom can hitch briefly — tiles cache afterwards.

## 1.0.0 (build 44) - 2026-12-29

### Added - UI/engine wiring audit: four engine features reach the UI at last
A full audit of every `Document::` method against shell callers found four features that
existed in the engine but were unreachable, plus three dead declarations. All wired now,
before the Windows smoke test:

- **Bookmark properties** (Bookmarks panel pencil): the rename dialog is now "Bookmark
  properties" - destination page (1-based; blank leaves it unchanged), bold, italic,
  expanded/collapsed, and title colour as RRGGBB hex (blank clears to the default).
  Wires `setBookmarkPage/Open/Style/Color`. Title edits rename as before; properties
  apply as one undo step ("Bookmark properties").
- **Editable Properties** (File > Properties): Title, Author, Subject, Keywords, Creator
  and Producer are text fields prefilled from the document Info dictionary (empty clears
  the key), applied via `setInfo` only when changed. Below, **custom properties** list
  every non-standard Info key (`customInfo`) with Remove, and an add row validates the
  key with `customKeyProblem` before `setInfo`. File facts (name, path, dates, version,
  pages, encryption) stay read-only at the top; the body scrolls.
- **Page labels editor** (Pages > Page labels..., and the catalog's "Page labels" tool
  now routes here instead of the stamp-style Number dialog): edit/add/remove the logical
  numbering ranges - style chips (1,2,3 / I,II,III / i,ii,iii / A,B,C / a,b,c / none),
  start page, prefix, first number - then Apply writes via `setPageLabelRanges`. Print
  ranges already accept the resulting labels.
- **Dynamic Undo/Redo menu labels**: Edit > Undo/Redo now read e.g. "Undo Add layer" /
  "Redo Set bookmark colour" (engine `undoLabel()`/`redoLabel()`), still greyed out when
  there is nothing to undo/redo.

### Removed
- Dead engine declarations with no definition and no caller: `renderRegion`,
  `imagesOnPage`, `imagePng` (and the `ImageOnPage` struct) - they only existed as
  build-33-style link traps.

### Verified wired (audit leftovers, no change needed)
Signature-field placement (`addField` handles `FieldKind::Signature` -> `/FT /Sig`),
field filling (`setFieldValue` by name), Bookmarks from structure/text styles,
`searchDocument`/`canSaveIncrementally`/`tabOrder` (engine-internal plumbing behind
wired features).

## 1.0.0 (build 43) - 2026-12-29

### Added - Layer authoring (OCG dictionaries)
- **Create, rename, delete and lock layers** from the Layers panel toolbar. New layers are
  real OCGs (`/Type /OCG`) registered in the catalog's `/OCProperties`: `/OCGs`, the default
  configuration's `/ON` or `/OFF` list (plus `/BaseState`), and the end of `/Order` - created
  on the spot for documents that have no optional content yet. Deleting removes the OCG from
  `/OCGs`, every configuration's `/ON`/`/OFF`/`/Locked`/`/Order` (nested trees included) and
  `/RBGroups`. All steps are single undo steps, and MuPDF's cached layer descriptor is rebuilt
  after each structural edit (and after undo/redo) so panel and renderer agree with the file.
- **Panel now shows the real tree**: `/Order` header rows render as section labels, layers
  indent by depth, locked layers show a lock (clicking one no longer toggles it), and the
  list scrolls. Rows are addressed by OCG object number internally, so duplicate names
  (common in CAD exports) still rename/delete the right layer.
- **Save visibility as default** button wires up the existing engine support
  (`pdf_set_layer_config_as_default`): the eye states become the file's /D defaults.
- **Put a comment on a layer**: with a comment selected (Select tool), its Layers-panel row
  gains a put/remove button that sets or clears the annotation's `/OC`. The comment's layer
  highlights in the panel. (Content already drawn on a page is not moved - it keeps whatever
  marked content it had; deleting a layer leaves such references dangling but harmless.)

## 1.0.0 (build 42) - 2026-12-28

### Added - Print dialog v2: ranges, layouts, imposition
- **Our own Print dialog** (File > Print / Ctrl+P): the page selection is ours now, and the
  system dialog that follows only picks printer, paper, copies and duplex.
- **Page ranges** ported from pdfcraft's print range parser: `1-3, 5, 8-`, open ends (`-3`,
  `-`), reversed spans (`5-2` prints backwards), logical page labels win over numbers
  (`A-1-A-3`), `(n)` names the page at position n, and a 100k-page selection cap. The
  dialog validates live and shows "N pages -> M sheets" (or the error) as you type.
- **Subset & order**: All/Odd/Even by page number (Acrobat's counting: range `2,7-10` +
  Even prints 2, 8, 10) and a Reverse-order toggle.
- **Layouts**: Fit to paper, Actual size, Shrink oversized only, or Custom scale % for
  single pages; **2-up, 4-up and Booklet** impose sheets through the engine (selected
  pages extracted in print order, then imposed - booklet pads to a multiple of 4 and
  wants duplex flipped on the short edge). Rendering at up to 300 dpi (was 240).

## 1.0.0 (build 41) - 2026-12-28

### Added - OCR Verify (full): page image, dictionary, region re-recognition
- **See the page while you correct it**: the verify screen now shows the rendered page on
  the left with every recognized word boxed, colour-coded by confidence (red below 60%,
  amber below 85%, neutral trusted). Click a word's box to jump to its editable field; the
  word list is grouped by line with a preview of each.
- **Custom dictionary** (pdfcraft's UI-dictionary format, ported): semicolon-separated
  words in a text field, case-insensitive, persisted in settings. Words in the dictionary
  show green and count as trusted regardless of raw confidence, and any low-confidence
  word can be added with one click (+dict on its row).
- **Re-recognize a region**: drag a rectangle on the page image to re-run OCR on just
  that area (nearest words are replaced by the fresh recognition). New engine entry
  `Document::ocrRegionDirect` shares the direct-Tesseract path with full-page OCR.

## 1.0.0 (build 40) - 2026-12-28

### Added - annotation move/resize + stamp palette
- **Move & resize annotations**: with the Select tool, click an annotation to select it
  (accent outline + handles), drag its body to move it, drag a corner/edge handle to
  resize it. The Hand tool drags the selected annotation too; arrow keys nudge it 1 pt
  (Shift = 10 pt) and Delete removes it. Everything commits as one undo step on release.
  Geometry is type-aware (pdfcraft's move/resize mechanism, ported to MuPDF's setters):
  text-markup quad points, line ends + callout line, polygon/polyline vertices and ink
  strokes are mapped from the old rectangle to the new one; stamps, shapes, free text and
  sticky notes move by /Rect (a note's pop-up follows it); locked annotations refuse.
- **Stamp palette**: the Stamp tool now opens a picker with the 16 standard rubber stamps
  (ISO 32000-2 Table 184: Approved, Confidential, TopSecret, Draft, ...) plus a custom-text
  field. Placed stamps carry a drawn appearance - tinted rounded frame with a bold label
  in the stamp's colour - instead of a bare /Name, so they render in every viewer and
  scale along when resized (previously a stamp without an appearance stream could be
  invisible).

## 1.0.0 (build 39) - 2026-12-28

### Added - real PDF signing (OpenSSL) and working JavaScript
- **Digital signing / signature validation**: the plain `Release|x64` `libpkcs7`
  configuration now defines `HAVE_LIBCRYPTO` (as upstream MuPDF intends), so the
  PKCS#7 helper compiles its real OpenSSL implementation instead of the
  "No OpenSSL support" stub. CI downloads OpenSSL 3.5.1, builds a static libcrypto
  (`VC-WIN64A no-shared no-asm`) and installs headers + `libcrypto.lib` under
  `third_party\mupdf\thirdparty\openssl` (cached, not committed); `PDFbin.vcxproj`
  links `libcrypto.lib`. Sign / Certify / verify now work instead of reporting the
  feature unavailable. Local builds: see `docs\BUILDING_VS2026.md`.
- **JavaScript console / document scripts**: MuJS was already compiled in
  (`FZ_ENABLE_JS` defaults on; libthirdparty carries MuJS), but MuPDF only reports
  support once a JS interpreter exists for the document, so the engine gate always
  answered "MuJS was not compiled in". The gate now enables-then-probes (a safe
  no-op in stub builds), so the console, document-level scripts and form
  calculations actually run.

## 1.0.0 (build 38) - 2026-12-29

### Added - Black (OLED) theme + selectable accent colours
- **Black theme**: pure-black (#000000) title bar, panels, canvas and fields with
  dark-grey borders/hover layers, so nothing but the white pages emits light - made
  for OLED displays. Available everywhere Light/Dark are: Preferences > Appearance,
  View > Display theme, the title-bar appearance menu, and the theme cycle command.
  ("System" still follows the Windows app mode between Light and Dark.)
- **Accent colour picker** (Preferences > Appearance > Accent colour): Orange (the
  original brand colour, unchanged), Blue, Violet, Teal, Green, Rose. Each preset has
  a deeper light-theme and a brighter dark-theme variant; accent-derived surfaces
  (selected row, banner) are re-tinted from the accent by colour mixing instead of
  being hard-coded orange shades. The choice persists in settings.ini
  ([Appearance] Accent) alongside the theme and applies instantly.

## 1.0.0 (build 37) - 2026-12-29

### Fixed - Tools pane catalog routing (full-source audit follow-up)
`commandForToolItem` reworked: per-group exact routes for labels reused across groups
("Text", "Date", "Image", "Line", "Flatten", "Properties" mean different things in
different panes), new exact routes for the ~45 items the substring fallbacks missed
(Extract, Organize, Replace, Attach file, Comment list, Remove hidden info, Sanitize,
Digitally sign, Drawing scale, ...), and case-insensitive substring matching - catalog
labels capitalize only the first word, so needles like "All images", "Scale" or
"Untagged" silently never matched. Ten items that opened the wrong feature are fixed
too (Export > Text opened the Fill&Sign stamp; form Date/Flatten/Tab-order-column,
Fill&Sign Line, Certify invisible, ...). Every non-planned catalog item now resolves
to a command - verified by simulating the router over all 154 items - and the AI
group items plus "Text table" are marked planned instead of toasting on click.

Also from the audit: attachment rows gain the (info) button that opens the existing
Attachment description dialog (it previously had no opener, so /Desc was uneditable);
the unreachable GoToPage dialog kind and the dead wv::showPopup/wv::close popup path
are removed; util::format grows its buffer instead of truncating long messages at
1,023 chars; the settings parser rejects overlong/surrogate/out-of-range UTF-8; the
500 ms timer no longer re-arms itself on every tick.

## 1.0.0 (build 36) - 2026-12-29

### Changed - AI/Search toggle on the web overlay title bar
The web/AI search overlay (and its no-WebView2 fallback panel) gains a title-bar toggle:
**AI** uses `https://www.google.com/ai?q=<selected text>`, **Search** uses
`https://www.google.com/search?q=<selected text>`. The query is now the selected text
itself (previously `"..." means` against Google AI Mode's udm=50). Flipping the toggle
rebuilds the URL from the same selection and navigates the embedded view in place (or
retargets the fallback's Open button, whose label and text follow the mode). Defaults to
the AI side, as before.

## 1.0.0 (build 35) - 2026-12-29

### Added - direct Tesseract OCR engine + OCR Verify screen
The MuPDF pdfocr writer and the direct libtesseract engine are the same recognizer
(Tesseract's LSTM, the same .traineddata files); what the direct path adds is control:
segmentation mode, declared DPI, and per-word confidences. MuPDF stays the one-click
default; the direct engine powers the new review workflow.

- **Engine choice in Recognize text**: the OCR dialog gains an Engine picker (MuPDF /
  Tesseract direct) and, for the direct engine, a Segmentation picker (Auto, Auto +
  orientation detection, Single block, Sparse text, Single column).
- **OCR Verify (Scan & OCR > Verify recognized text)**: recognize a page with the direct
  engine, review every word with its confidence (red below 60%, amber below 85%), edit
  words in place, clear a word to drop it, flip pages, re-recognize with other settings -
  then create the searchable PDF: reviewed pages use your corrections, unvisited pages are
  recognized with the same settings in the same step. Engine: `ocrPageDirect` /
  `ocrDocumentDirect` (invisible alpha-0 text layer, each word fitted to its recognized
  box, so selection lands where the word was read).

## 1.0.0 (build 34) - 2026-12-29

### Added - measure depth, redaction audit, smarter tagging, PDF/A verify
Ported from PDFcraft's own mechanisms into native C++ (not transliterated): extended
measurements, a redaction safety audit, heading-aware autotagging, a deep PDF/A check,
image-to-PDF options, remembered wizard actions, and fixes for six wiring defects found in
build 33.

- **Measure**: Angle (three clicks: arm, vertex, arm - drawn as the arc, scale-free),
  Radius and Diameter (three or more clicks on the circle, least-squares fit) join Distance,
  Perimeter and Area. The drawing scale gains a separate Y numerator and an area factor
  (anisotropic scale: area scales by X*Y*factor). Snapping now actually applies: with
  Snapping on, measure points land on the nearest text glyph corner/midpoint or annotation
  vertex within 10 screen pixels.
- **Redaction audit**: "Audit marks before applying" in Redaction options lists unapplied
  marks and the exact text each mark would cover, before anything is applied.
- **Autotag**: headings are inferred from text size the way PDFcraft does it - body size is
  the size carrying the most characters; short lines at least 15% larger become H1-H6
  (levels ranked largest-first, never skipping), adjacent heading lines merge.
- **PDF/A**: the check is now a deep verify - XMP metadata stream, title, /Lang, catalog
  actions, embedded files, device-dependent colour spaces and missing annotation/widget
  appearance streams are reported on top of identification, fonts and encryption. Convert
  also declares a language and mirrors the title into DocInfo when missing.
- **Images to PDF**: the create/insert dialog gains resolution control (embedded DPI or an
  explicit 1-1200 DPI) and page choice (hug the image, or a fixed page size with the image
  fitted and centred).
- **Action Wizard**: steps can be named and saved; saved actions are remembered between
  sessions and load with one click.
- **Initial view**: a "After full screen exits" picker writes NonFullScreenPageMode.

### Fixed - six build-33 wiring defects
- Measure snapping toggled a flag nothing read; it now snaps (above).
- Signature/initials removal matched annotations by visible text, so a comment quoting the
  signature could be deleted instead. Marks now carry a private /PBFillSign key and removal
  matches the key (also true for check/cross/dot/line/text/date marks).
- Imposition sized every slot from the first page only; slots now fit the largest page.
- Copy comment guessed "the last annotation"; it now prefers the selected annotation
  (properties/editing target) and only falls back to the heuristic.
- Page boxes dialog showed effective values only; it now marks which boxes are inherited
  rather than defined on the page.
- Convert to CMYK and fix hairlines acted on the current page only; both now run over the
  whole document as a single undo step.

## 1.0.0 (build 33) - 2026-12-28

### Added - every engine feature now has a working surface
A full pass over the engine's capabilities wired the remaining features into the menus, the
tools pane, the Home view, shortcuts and the page tools - all routed through the one command
dispatcher, so every entry point does the same thing. Where the engine support is not compiled
in (MuJS JavaScript, OpenSSL signing, some export writers), the UI now says so honestly instead
of showing a button that silently does nothing.

- **Create / combine**: new blank page, from text, from images, from the clipboard image and
  from multiple files (combined into one tab); combine a file, multiple files, images or the
  clipboard image into the open document; open each file in its own tab.
- **Export**: current page as PNG/JPEG, all images to a folder, text / Markdown / RTF, and the
  writer formats (DOCX, ODT, XHTML, HTML, SVG, PostScript) plus PowerPoint. Page snapshot to
  the clipboard as an image, copy all text, save an embedded image.
- **Protection**: password-protect dialog (AES-256), remove security, owner-password unlock;
  list 3D annotations.
- **Pages**: extract / split / move / rotate dialogs, page boxes (media/crop/bleed/trim/art),
  insert or replace pages from a file, page properties with transitions + rotation, initial-view
  editor, booklet and n-up imposition.
- **Forms**: add text / check / radio / combo / list / button / image / date / signature fields
  by dragging (name + options dialog first), detect fields, import/export form data
  (XFDF/FDF/XML/CSV), flatten, tab order (row/column/structure), calculation-order editor,
  field properties (rename, label, value, read-only, required), XFA information.
- **Fill & Sign**: type / check / cross / dot / line / date marks and signature/initials stamps
  placed on the page; change signature/initials, remove placed stamps; digital signing and
  certification apply when the OpenSSL helper is compiled in and say so when it is not; clear
  a signature.
- **Measure**: distance / perimeter / area by drawing, scale calibration, snapping toggle,
  measurements list and CSV export.
- **Standards & print production**: PDF/A check report, convert to PDF/A, remove PDF/A or PDF/X
  identification; printer marks add/remove; print-readiness report; CMYK conversion;
  hairline fixing.
- **Automation & accessibility**: compare two files (differing pages + text diff), space audit,
  action wizard (watermark/header/footer/page numbers/compress), JavaScript console and
  document scripts (honest unavailable state without MuJS); autotag, tag form fields,
  accessibility check report, untagged-content count, reading options, image alt text,
  tag-structure report.
- **Markup & view**: cloud and custom-stamp drawing tools, redaction options dialog (images /
  line art / black boxes / remove text) from the redaction tool, comment properties from the
  Comments panel, add-link dialog, text recolouring, marquee zoom, left/right view rail,
  column-selection mode, advanced search, copy/paste comment, pinned folders on the Home view
  (persisted in history.ini), and bookmark move up/down.
- **Optimizer**: reduced-size copy and an advanced dialog (image downsampling, object-stream
  recompression).
- **Help > Check for updates** really queries the GitHub releases API (WinINet) now and offers
  the download when a newer build exists.

## 1.0.0 (build 32) - 2026-12-28

### Fixed - in-app web/AI overlay: crash hardening, view reuse, working close button
Hand-ported from a parallel branch's WebView2 fixes (its runtime-discovery rewrite and
build numbers were not taken; packaging stays with build 31's Evergreen model):

- **Crash hardening** (`src/webview2.cpp`): WebView2 callbacks now bail out on destroyed
  view windows (`popupFor()`/`IsWindow`) instead of calling Chromium APIs with dead
  handles while environment/controller creation is still in flight; `WM_DESTROY` detaches
  state before releasing the controller; destroys issued from callbacks and paint code are
  deferred via a posted message (`closeDeferred`); `QueryInterface` answers the handlers'
  real IIDs (hardcoded from the SDK header, like Microsoft's samples), and handler
  `Release()` never frees `this` or underflows.
- **Failed-start fallback:** environment/controller creation failures log the HRESULT and
  destroy the view (deferred) instead of leaving a blank overlay forever;
  `showPopup`/`showEmbedded` return nullptr when creation can't even start, and the shell
  drops dead view handles (`IsWindow` checks in `webSearchSelection`/`layoutWebEmbed`/
  `drawAiPopup`) and falls back to the "open in browser" panel.
- **View reuse:** a live overlay is re-navigated (`wv::navigate`) for a new query instead
  of tearing down and recreating the WebView2 environment while the previous one may
  still be starting up (the blank-view/crash race).
- **Close button:** the embedded overlay rect now counts as a floater in page input
  (`shell_page.cpp`) and in the cursor gate (`shell.cpp`), so its title-strip × is
  clickable (the same dead-click class as the notice banner); the main window gains
  `WS_CLIPCHILDREN|WS_CLIPSIBLINGS` so the child view composites above D2D painting.
- **Robustness/diagnostics:** the chosen runtime folder and creation HRESULTs go to
  `OutputDebugString` as `[PDFbin] …`; `move()`/`close()` guard with `IsWindow`; the
  user-data folder falls back to `%TEMP%` when APPDATA is unavailable.

### Verification
- Hostcheck: 26/26 app + 15/15 engine TUs compile clean, 0 warnings, 0 strong duplicate
  symbols. Unresolved non-engine refs are the five `wv::` helpers in `webview2.cpp` (that
  TU is not in the hostcheck - the real `WebView2.h` needs `rpc.h`); the ported hunks are
  verbatim from the parallel branch where they were in use on Windows.

## 1.0.0 (build 31) - 2026-12-28

### Changed - WebView2 ships Evergreen, not a bundled 250 MB runtime
- **The installer no longer bundles the fixed-version WebView2 runtime** (over 250 MB
  inside every install and portable zip - Microsoft's own figure for the fixed-version
  binaries). The in-app web/AI overlay now runs in **Evergreen** mode: the installer
  ships only the ~160 KB x64 `WebView2Loader.dll` beside `PDFbin.exe` (fetched from the
  `Microsoft.Web.WebView2` SDK package by the new `tools/fetch_webview2_evergreen.ps1`),
  and the loader finds the machine's shared Evergreen runtime through the EdgeUpdate
  registry key. Windows 11 ships that runtime and Microsoft updates it in place; most
  Windows 10 PCs have it via Windows Update. To keep the old "works on a PC with no
  runtime" guarantee, the installer also carries Microsoft's ~2 MB Evergreen
  Bootstrapper and runs it silently post-install only when no runtime is registered
  (HKLM/HKCU EdgeUpdate `pv` check in `installer/PDFbin.iss`), deleting it afterwards. Setup also removes
  a leftover fixed-runtime `{app}\WebView2\` folder from pre-31 installs
  (`[InstallDelete]`), so an in-place upgrade reclaims the ~250 MB.
  That path needs internet at install time; without it (or without the bootstrapper)
  `wv::available()` is false and search falls back to the external browser, as before.
  `tools/fetch_webview2_runtime.ps1` is kept for fixed-version bundles, and
  `src/webview2.cpp` still recognizes a `{app}\WebView2\<version>\` folder.
- **Evergreen-path code fixes** (`src/webview2.cpp`): `available()` consulted the cached
  `g_loader`, which the beside-exe branch never set - it could report "no runtime" with
  a good loader sitting next to the exe. The loader is cached on every successful load
  and `available()` uses the returned module; the registry branch now prepends each
  Application base to the `pv` version (it previously pushed a bare version string).
  The no-runtime panel text (`src/shell_select.cpp`) no longer mentions a bundled
  `WebView2\` folder.
- **About the "~10 MB WebView2 package":** that is roughly the size of the
  `Microsoft.Web.WebView2` *SDK* NuGet package (loader DLLs/libs for x86/x64/ARM64,
  headers, build targets) - the Chromium runtime is not in it, so it cannot run a
  search overlay by itself. What makes the overlay work at ~2 MB total is the loader
  plus the system Evergreen runtime (or the bootstrapper fetching that runtime on
  first install).
- CI (`.github/workflows/build.yml`) and `tools/make_installer.cmd` now fetch the
  Evergreen pieces; the portable artifact gets the loader beside the exe. Total WebView2
  payload in the installer: ~2 MB instead of ~250 MB. CI also caches the built MuPDF
  libraries between runs (keyed on the vendored MuPDF sources after toolset alignment),
  so runs that don't touch MuPDF skip its ~2,700-file rebuild.

### Verification
- Hostcheck + portable tests as in build 30 (`src/shell_select.cpp` text compiles
  clean; `src/webview2.cpp` is not part of the hostcheck, and the installer/CI/fetch
  scripts only run on Windows). Remaining manual check: a Windows build + install on a
  machine/VM with no WebView2 runtime, to watch the bootstrapper path fire.

## 1.0.0 (build 30) - 2026-12-28

Five fixes from user reports (crash recovery, OCR, the notice banner, Ctrl+wheel zoom,
drag-and-drop), abbreviated **CR · OCR · BNR · ZOOM · DND** below. The shell-internal
hostcheck now compiles every translation unit (26/26 app, 15/15 engine): the two TUs that
used `std::fstream` with a wide path (MSVC-only) go through new Win32 byte helpers
(`writeAllBytes`/`readAllBytes` in `src/shell.cpp`), and the Windows stub gained the
`RegDeleteTreeW` / `SHChangeNotify` / `IShellItemArray` declarations the shell already used.

### Added - crash recovery (CR): unsaved work survives a crash
- **PDFbin snapshots the working state of unsaved documents into `%TEMP%\PDFbin\recovery\`**
  (`shell.cpp`, the engine's `Document::workingFileBytes` - a full write that keeps the
  document's encryption, so a protected document never reaches the temp folder as plaintext)
  plus a `recovery.ini` manifest listing every open tab (path, title, page, snapshot id).
  Every edit through `applyPageEdit` and Undo/Redo marks its tab pending; the 500 ms timer
  flushes the snapshot once edits have been quiet for 2 s (leaving the window flushes at
  once). Snapshots are written beside their final name (`.pdf.tmp`) and atomically moved into
  place, so a crash mid-write keeps the previous snapshot. Undoing back to the saved state,
  saving, reverting and closing a tab each retire the tab's snapshot - the file on disk is
  the truth again, and a stale snapshot can never resurrect undone edits.
- **The next launch recovers a crashed session.** A clean quit clears the recovery folder
  (`finishPendingClose`), so anything left in it at start-up means the previous run died:
  each tab reopens from its snapshot where one exists (titled \u201c\u2026 (recovered)\u201d, counting
  as modified until saved back to its file), else from its original path at the saved page,
  and a toast says so. Recovery runs before the "reopen last session" setting, whose files
  the recovered tabs already cover. This is the write-ahead answer to a hard crash: a
  snapshot cannot be taken from an exception filter with MuPDF locks held, so it is taken
  while the app is healthy, like Acrobat's autosave. The one loss window is the last ~2 s of
  edits before a kill. Preferences > General gains **"Recover documents after a crash"**
  (on by default; off clears the snapshots and keeps none).

### Added - OCR (OCR): the MuPDF/Tesseract engine is wired to the shell
- **Edit > Scan & OCR** (and the Scan & OCR tool group's items, which used to toast
  "not available in this build yet"): *Recognize text in this file\u2026*,
  *Recognize text in multiple files\u2026*, *Enhance scanned document*,
  *Enhance camera image\u2026*. Recognition is `Document::ocrDocument` - MuPDF's pdfocr writer
  over the Tesseract + Leptonica libraries already linked from `libmupdf` (MuPDF's Windows
  solution builds them with `HAVE_TESSERACT`) - and produces a **searchable copy in a new
  tab**; the original is untouched, and the copy counts as modified until saved. Multiple
  files are recognized one by one, each saved where the user chooses (`<name> (OCR).pdf`
  pre-filled); encrypted files are skipped and counted in the summary toast. Enhancement is
  the engine's deskew/contrast pass (`enhanceScannedDocument` / `enhanceImageBytes`),
  likewise as a new tab / a saved PNG.
- **The OCR dialog** takes the Tesseract language code (default `eng`) and resolution
  (default 300 dpi), and shows whether the data was found. The folder is resolved in order:
  the dialog's folder (type it or Browse\u2026), `tessdata\` beside `PDFbin.exe`, beside the
  exe itself, then `$TESSDATA_PREFIX`. A missing language says so in the dialog instead of
  failing later.
- **Language data is fetched, not committed**: `tools/fetch_tessdata.ps1` downloads
  `eng.traineddata` (or `-Language <code>`) from the tesseract-ocr **tessdata_fast** project
  - the traineddata companion of the <https://github.com/tesseract-ocr/tesseract> engine
  MuPDF vendors - into `build\tessdata\`, and the installer ships it as `{app}\tessdata\`
  when present (optional at install time; the runtime guidance covers its absence).

### Fixed - the notice banner (BNR): its \u00d7 works, and it says what it is for
- **The banner's \u00d7 (and "Highlight fields") could not be clicked.** The banner is drawn
  over the page area, but the page area's press handling ran first in the frame and consumed
  the press (`pressedOn`), so the banner's button never became the active widget and its
  release did nothing. The banner now counts as a floater like the find bar and palette:
  presses over it never start a page gesture, and the cursor stays an arrow over it. The
  banner state is also per tab now - a shell-global banner showed the previous document's
  notice (and its dismissal) over the next one - and a dismissal survives the rebuilds an
  edit causes.
- **What the popup is for:** it is pdfcraft's notice banner (`docs/UI_SPEC.md` \u00a72.3.2) - a
  one-line heads-up about the document, dismissible with the \u00d7 and there until dismissed.
  Its three forms are: N interactive form fields (with Highlight fields), an encrypted
  document, and a **tagged PDF** - one whose catalog `MarkInfo/Marked` is true, i.e. it
  carries a structure tree giving screen readers the true reading order and headings instead
  of page geometry. Tagged is good news, so the text now says that in full ("Tagged PDF \u2014
  a reading order for screen readers is available.") instead of the cryptic "This document
  is tagged." An untagged document - no structure tree - shows no banner at all; most PDFs
  are untagged, and the accessibility tools (Prepare for accessibility) are where that is
  worked on, not a banner on every open.

### Fixed - Ctrl+wheel zoom (ZOOM)
- **Ctrl + mouse wheel now zooms** about the pointer (1.1\u00d7 a notch, wheel up zooms in),
  the Acrobat/browser convention. It previously scrolled sideways - which is what Shift
  (and now Ctrl+Shift) still does - and only Alt+wheel zoomed. Alt+wheel keeps zooming
  (pdfcraft's scheme, Ctrl may join it) and Shift+Alt+wheel keeps stepping the zoom ladder.

### Fixed - drag and drop (DND)
- **Dropping a PDF from Explorer now opens it.** The window never called
  `DragAcceptFiles` and had no `WM_DROPFILES` handler, despite the README's promise.
  `createWindow` accepts drops; the handler opens every dropped `.pdf` in a tab (the
  engine's `open` is PDF-only, so other files are counted and reported once, not with an
  error box each) and finishes the drop properly. `ChangeWindowMessageFilterEx`
  (MSGFLT_ALLOW for `WM_DROPFILES`/`WM_COPYDATA`/`WM_COPYGLOBALDATA`) keeps drops working
  when the source Explorer runs elevated and PDFbin does not (UIPI).

### Verification
- `tools/hostcheck/check.sh`: **26 app TUs + 15 engine TUs compile clean** (the two shell
  TUs that failed on Linux before this build are fixed by the byte helpers and stub
  declarations above), 0 strong duplicate symbols; the only unresolved shell references are
  the WebView2 `wv::` helpers, whose TU the script does not list.
- Portable suite (`geom_tests` built on the host): all checks pass, including the new
  `CrashRecovery` settings round-trip.

## 1.0.0 (build 29) - 2026-12-25

- WebView2 support: PDFbin now bundles a fixed-version Microsoft Edge WebView2 runtime
  (`{app}\WebView2\<version>\`, fetched at build time by `tools/fetch_webview2_runtime.ps1`
  and included by the installer / portable zip). `src/webview2.cpp` loads
  `WebView2Loader.dll` from that folder first and passes it as the browser executable
  folder, so the in-app AI panel (right-side 3:4 view, Google AI Mode) renders on any
  Windows 10/11 PC - no separate runtime install needed. If no runtime is found at all,
  the same 3:4 panel falls back to showing the query with an "Open in Google AI" button.

## 1.0.0 (build 28) - 2026-12-25

- Engine: the full build-28 API surface is implemented - annotations/forms/review,
  redaction, signing and Fill & Sign, OCR and measurement, content editing and stamps,
  document JavaScript, export/optimize/compare/impose, PDF/A verify+convert, printer
  marks, colour conversion, accessibility tagging/checks, and the automation wizard,
  XFA/3D info and MCP handler.
- Runtime fixes from the first Linux execution tests: PDF-device text placement
  (glyph matrix vs fill CTM), image matrix composition order, stamp streams now
  isolate graphics state (`q`/`Q` plus cancellation of the CTM the existing contents
  leave behind, since content streams run as one), annotation /Rect subtype gating
  and bound-rect getters, internal-link /Rect, the previously declared-but-undefined
  `encodePng`, PKCS#7 helper linkage (`extern "C"` include plus the verifier signatory
  API), `fromFile` accepting MuPDF's `PDF 1.7` format string instead of silently
  converting PDFs opened from disk to image pages, text-layer cache invalidation on
  every edit step, a StructTreeRoot reference double-drop in accessibility tagging,
  and image optimisation running inside a journal operation.

## 1.0.0 (build 27) - 2026-12-04

### Fixed - Escape left the reading view without a way out
- **Pressing Escape in Read mode (the "Read" tab - the chrome-free reading view) did nothing, and
  the mode bar (which carries the Read tab) is hidden in that mode, so the view had no way back.**
  Read mode hides the title bar, the mode bar, the tools pane, the rail and the tool palette, and
  Escape was only bound to full screen (`ViewFullScreen`), the find bar, the dialogs and the text
  selection - Read mode matched none of them. Escape now leaves Read mode (back to All tools),
  as it already did for full screen (Ctrl+H still toggles Read mode, as in pdfcraft's registry).
- Note: in **true full screen** (Full screen in the rail's Page display menu / Ctrl+L), Escape
  always exited; it exits before clearing a text selection on the page, which matches pdfcraft's
  order (selection falls through to it only when no surface is open).


Fix-up for build 25: the engine sources did not compile under MSVC (they are first-class
Visual Studio targets now - see `src/PDFbin.vcxproj`), and MSVC's warning set caught a handful
of narrowing / shadowing issues. No behaviour changes.

### Fixed - MSVC build of the engine
- **`src/engine/save.cpp` `localPdfDate` did not compile** (C2440 / C2171 / C4551):
  `_get_timezone` and `_get_daylight` are MSVC's secure *getter* functions (`errno_t
  _get_timezone(long*)`), not the POSIX globals `_timezone` / `daylight` the code assumed
  (it only compiled on Linux because the hostcheck stub macro-defined them). The UTC offset is
  now computed portably from `std::gmtime` + `std::mktime` with the same DST assumption the
  local clock makes, clamped to ±12/14 h - no platform globals, no `_MSC_VER` branch around
  the arithmetic; the `localtime_s`/`gmtime_s` calls themselves stay `_MSC_VER`-branched.
- **C4267** (possible loss of data, `size_t` → `int`): cast explicitly in
  `create.cpp` (`/Kids` array size) and `outline_edit.cpp` (a `/Dest` array size).
- **C4244** (`double` → `float`): explicit cast in `outline_edit.cpp` (`TextLineInfo::size`).
- **C4456 / C4458** (local hiding an outer local / class member): renamed in `edit.cpp` (the
  `/Dests` name list `names` → `victims`), `extract.cpp` (the `/C` array length `n` → `count`),
  `dedupe.cpp` (`all` → `entriesAreResources`, which had hidden `Deduper::all`).
- Verified: hostcheck (26 app TUs + 11 engine TUs) clean with `-Wall -Wextra`, ASan/LSan write
  harness clean, `writes_a` failures=0, incremental save still byte-identical prefix, portable
  suite 171 checks.


First drop of **M2 - Documents**: the engine write half (ported from pdfcraft's `organize` /
`create` / session and from ISO 32000's security model) plus the shell commands it makes
possible - Save, Save as, Revert, Undo / Redo, the modified marker and the unsaved-changes close
prompt. **Not** in this build yet: the Organize page grid, Create and Protect interfaces,
autosave + crash recovery, `pdfbin-cli` and the remaining organize surfaces (see
`docs/PORTING_LEDGER.md` for the exact status).

### Added - saving and the edit session (the engine's write half)
- **Save is real now** (`src/engine/save.cpp`): `Document::saveBytes`/`saveTo` write the document
  *incrementally* when it can (opened from a file, never repaired, no protection step in force,
  `pdf_can_be_saved_incrementally`) - an append with `/ModDate` stamped, the base file copied in
  front unchanged, the undo history kept - or a full rewrite otherwise (garbage collection at 2+
  compacts via a reopen-and-copy of the payload, never of the open document). A *signed* document
  refuses a rewrite outright ("the document is signed: a rewrite would break its signatures;
  save it incrementally"). The file is replaced atomically (a temporary file in the same folder,
  then `MoveFileEx(MOVEFILE_REPLACE_EXISTING)`); the document is never reopened after a save.
- **Revert** (`File > Revert`, the tab context menu): asks, then goes back to the last saved
  version; the undo history is cleared, as in Acrobat.
- **Undo / Redo in the shell** (Ctrl+Z, Ctrl+Shift+Z / Ctrl+Y; `Edit` menu): every ported edit is
  one undo step, titled with pdfcraft's wording ("Rotate page(s)", "Number pages", ...). The tab's
  modified marker (title bar `*`) follows the journal against the saved position; Undo back to the
  saved position makes it clean again. Undo cancels a pending dialog's document, and the pages that
  changed are re-read (thumbnails, caches, annotations, bookmarks, labels, form fields, selection,
  matches).
- **The unsaved-changes question** (pdfcraft `UnsavedChangesDialog`, verbatim production wording):
  "Save changes to “{name}” before closing?" / "…before quitting?" with
  "Your changes will be lost if you don't save them." and the buttons Don't Save, Cancel, Save
  (pdfcraft's `document_wording` order, Save accepting; Enter saves, Esc cancels). Closing a tab,
  Close other tabs, Close all and quitting (Alt+F4 / WM_CLOSE) all go through it, one document at
  a time; clean documents close without a word (Close all / quit close the clean ones at once).
  A failed save keeps the question open with the reason under the message
  ("Couldn't save {name}: {reason}"); Cancel keeps every document.
- **Save / Save as…** (Ctrl+S / Ctrl+Shift+S): untitled documents ask where to save (the Save As
  dialog); titled documents save in place. Toasts: `Saved {name}` /
  `Couldn't save {name}: {reason}` (pdfcraft wording, the file's short name). Save as uses
  `IFileSaveDialog` with the "PDF documents" filter, default extension `.pdf` and the overwrite
  question. The modified marker and title update; `Save` keeps the undo history.

### Added - pages, bookmarks, labels, attachments, info, security (the engines of Organize/Create/Protect)
- **Pages**: rotate (any multiple of 90), move, delete, duplicate, reverse, insert blank, insert
  from file (field hierarchy merged or renamed, per pdfcraft's `FieldConflicts`; file bookmarks
  travel under a top-level collapsed entry named after the file when a title is given; catalog
  attachments merged), replace pages (contents/resources/boxes swapped, links, comments, widgets
  and bookmarks kept), extract/copy into a new document, split (ranges, every N, before pages, by
  size, at bookmarks - `SplitBy`), dedupe (shared resources), prune of unused page objects,
  page boxes (Media/Crop/Bleed/Trim/Art) and page transitions, page labels (with pdfcraft's
  numeric/lower-roman rules), initial view and layer defaults, modification date touching.
- **Bookmarks**: new (and a collapsed top entry per inserted file), rename, move, delete,
  re-order, page colour and style, expand/collapse state, from structure and from text styles,
  suggest outline, import/export - one undo step each, titled as pdfcraft does.
- **Attachments**: add (unique `name (n)` keys, 1 GiB cap, message wording verbatim), delete,
  set description; listing reads the catalog's EmbeddedFiles name tree.
- **Info and XMP**: standard properties with empty-means-remove, XMP sync (custom properties as
  `pdfx:<key>`, `pdfaid` interplay), remove a PDF/A or PDF/X identification
  ("the document doesn't declare PDF/A" / "…PDF/X" wording), PDF/X custom property keys kept apart
  from standard ones.
- **Create**: `Document::blank(width, height, count)` (US Letter single page default, the
  `MAX_SIDE 14400`/10000 limits and the "invalid page size or count" message verbatim) and
  `Document::fromBytes`/`fromImageBytes`/`fromImages`/`fromText` - a first save creates the file,
  later saves are incremental like any opened document.
- **Protection** (ISO 32000-2 permissions, pdfcraft `protection.rs`): `protect()` (open password,
  permissions password, optional RC4/AES-128/256, permission preset), `removeSecurity()`,
  `SecuritySummary` (method/owner/permissions/pending), `unlock()`/`unlockOwner()`, and
  `allows(Right)` - every ported edit checks the permission bit (page ops and bookmarks:
  Assemble; labels/info/attachments: Modify; comments: Annotate; form filling: FillForms;
  extract/split: page copying), with pdfcraft's "the document's security settings don't allow
  {what}; open it with the owner password to make this change" message. Deliberately: an
  open-password-only file keeps working as owner (ISO 32000-2 Table 22); the protection is
  applied by the save that follows the Protect step, and once written the base file is protected
  so later saves keep it.

### Fixed
- **Closing a tab before the active one left the view blank**: the active index was clamped to
  `size()` instead of following the removal; it shifts down with the closed tab now (out-of-range
  means no active tab, as before).
- **`canSaveIncrementally` lied for new documents**: a document created from bytes (or blank)
  could "save incrementally" into a non-existent base; the check now requires an opened file with
  an on-disk base.
- **`needsPassword()` re-locked an authenticated document** (a "is a password needed?" query
  authenticated the empty password): opening, `unlock()` and `unlockOwner()` now record the
  authentication state; `needsPassword()` honours it.
- **A second incremental save corrupted the file** (section count reset inside MuPDF's write loop,
  and the ModDate stamp's abandon opened a new section): the journal's section count is restored
  before the stamp abandons.
- **`saveTo` reopened the file after rewriting it**, garbling the just-saved document and leaking
  22 KB: the document keeps its own state now; the undo history survives a save.

### Verification
- `tools/hostcheck/check.sh`: 26 application TUs + 11 engine TUs (with `MUPDF_INCLUDE`) compile
  clean, 0 strong duplicate symbols, 0 unresolved non-engine pdfbin references.
- ASan/LSan harness against MuPDF 1.28.7 (`leak`): the full write surface - incremental saves
  before and after reopening, undo-to-clean byte equality with the original file, protection
  write/remove, wrong-owner-password refusal, user-permission denial wording, PDF/X identification
  removal + undo, blank document save/reopen/incremental save - all clean.
- `writes_a` (libmupdf, `/tmp/writes_out.txt`): the end-to-end write sequence, failures=0.
- Portable suite: 171 checks, 0 failed.

### Notes for the user
- The **Organize page grid, Create and Protect dialogs are not in this build**; the engine they
  need is in place and verified. They arrive in the next M2 builds, then autosave + recovery, then
  `pdfbin-cli`. Protect/Remove security and undo/redo are available to commands as they land.
- The unsaved-changes close prompt applies to tab close, Close others, Close all and quitting.

## 1.0.0 (build 24) - 2026-12-04

### Fixed
- **A text field's text was invisible once typed** (build 22-23: the palette's search box, and
  every other field - find, page, zoom, prompts): the redrawn `Ui::textField` built the text's
  layout rectangle (and the selection's highlight) with `D2D1::RectF`, which takes left / top /
  right / bottom, from an x / y / width / height - an inverted rectangle, which Direct2D's clip
  drew nothing into; the rows still filtered because the value itself was right. Both rectangles
  are built with `Ui::rect(x, y, w, h)` now.

## 1.0.0 (build 23) - 2026-12-04

### Changed - the view rail's Page display menu opens beside the rail
- **The display menu covered the rail's other controls** (it hung below the display button, as
  pdfcraft's `view_rail.rs` hangs any control's menu, and flipped upward over the zoom / page
  buttons when the room below was short). By the user's choice it now opens beside the rail,
  away from it: left of the button when the rail is docked right, right of it when docked left
  (`placeRailMenu` in `src/shell_views.cpp`, over `geom::place`: `Side::Start` / `End`,
  `Align::Start`, a 4 px gap, flipping across), its top level with the button's, opening upward
  from the button's bottom when it would run past the window bottom (the beside-an-anchor rule
  of pdfcraft's `Overlay::submenu()`), back over the rail only when the canvas side has no room,
  and always inside the window. `tests/place_tests.cpp`: 5 checks for it (25 in all); the
  portable suite: 171 checks.

## 1.0.0 (build 22) - 2026-12-04

### Fixed - four bugs of build 21 (the find bar and the command palette)
Ported from the Rust source (craft-libs `c07d46d7` `crates/ui-contract/src/primitives/
text_adapter.rs` `apply` / `select_or_copy`, `crates/ui-contract/src/contract/text.rs` (the focus
gain rules), `crates/ui-contract/src/runtime/commands/library.rs` `EditCommands`,
`crates/behavior/src/intent.rs` `EditCommand` / `Granularity`, `crates/behavior/src/
edit_history.rs` `EditHistory`, `crates/ui-widgets/src/text/text_field.rs`), read before writing.

- **The find bar's field took no Ctrl+A / Ctrl+C / Ctrl+V** (nor Delete, nor the arrows): the
  field was a bare text sink - typing appended, Backspace removed the last character - and the
  chords went to the document (Ctrl+A selected the page, Ctrl+C copied the page's selection,
  Ctrl+V did nothing). The fields now have pdfcraft's editing model, `src/core/text/
  field_edit.{h,cpp}` (`text::FieldEdit`, 41 checks in `tests/field_edit_tests.cpp`): the caret
  and the selection, Select All (anchor 0, caret at the end), Copy (a selection only), Cut,
  Paste (line breaks as spaces, as pdfcraft), Delete / Backspace (the selection, else a
  character, else a word with Ctrl), the moves Left / Right / Home / End (by a word with Ctrl,
  Shift extends), Undo / Redo with a run of typing as one step and 100 steps at most, typed text
  replacing the selection. `Ui::textField` owns the pointer and the drawing over it: a click
  places the caret (the nearest character boundary, by measured widths), a drag selects, a
  field its surface opened on (`focus()`: the find bar, the palette, Go to page) selects
  everything so typing replaces it (pdfcraft `FocusOrigin::Open`), the selection is painted
  behind the text and the caret at its place, and a text wider than the field scrolls to keep
  the caret in view. The shell gives a focused field its keys first (`WM_KEYDOWN`): Ctrl+A / C /
  X / V / Z / Y, Delete, Backspace, the arrows and Home / End no longer reach the document's
  commands and the page's panning while a field has the focus. Every field has it: find,
  replace, palette, page, zoom, dialog prompts, the tools pane's search.
- **The command palette did not close on a click outside it**: the page area under the backdrop
  was drawn first and took the press (`pressedOn("pagesel")`), which also started a text
  selection under the palette, so the palette's own backdrop check never saw it. The palette is
  a modal layer now: the frame's input gate is its card (`setGate`), everything below is inert,
  the press outside closes it and reaches nothing below (pdfcraft `Dismiss::outside
  (Outside::Absorb)`); the tool palette's grip and the splitters take a press only when
  interactive (not under a dialog's or the palette's gate), and the empty title bar is not a
  drag handle while a dialog, the palette or a popup is up.
- **The search box and Ctrl+K opened "two different" palettes**: the title bar's search box
  (and the compact search icon) only set `m_paletteOpen`, without building the entries, so the
  palette opened empty (no rows) until Ctrl+K ran the command, which rebuilds them - the two
  looked like different popups. Every opener goes through `Shell::openPalette(query)` now (the
  command, the search box, the icon, the tools pane's search field on Enter): the entries are
  built, the highlight reset and the query set, the same every way.
- **The palette's search glyph stayed over the typed text**: it was drawn at the field's text
  origin whatever the query. The glyph shows only while the query is empty, and the text has
  its own room after it (the field's `leading`), so it no longer runs under the glyph.
- Found on the way: **a space typed into a field arrived twice** (`WM_KEYDOWN` pushed one and
  `WM_CHAR` another); and **a field kept the focus after its surface closed by Escape** (the
  palette, the find bar, a dialog), so typing went nowhere and the arrows did not pan: a field
  that was not drawn this frame loses the focus (`Ui::endFrame`).

### Project
- `src/core/text/field_edit.{h,cpp}` (new), `tests/field_edit_tests.cpp` (new, 41 checks) in the
  geom_tests project; `src/PDFbin.vcxproj` (+ `.filters`), `tests/geom_tests.vcxproj`;
  `tools/hostcheck/check.sh`: 26 TUs. Portable suite: 166 checks pass. `docs/UI_SPEC.md` §4.

## 1.0.0 (build 21) - 2026-12-04

### Fixed - the three bugs of build 20
Ported from the Rust source (pdfcraft v0.23.1, craft-libs `c07d46d7` `crates/behavior/src/
overlay.rs`, `crates/ui-contract/src/contract/overlay/{place,placement}.rs`, `crates/pages/src/ui/
text_selection.rs`), read before writing. MuPDF 1.28.7 was read for the engine side
(`source/pdf/pdf-page.c` `pdf_load_page_imp`, `source/fitz/document.c` `fz_load_page`).

- **The view rail's Page display menu was cut off at the window bottom** (the menu is 12 rows
  high; its last rows fell past the window). The popup was put below its button and only
  slid left; it never looked at the room below. Every popup is now placed by
  `geom::place` (below): it opens upward when the room below is too short and above is larger,
  and it always stays inside the window. The Menu button's dropdown, the appearance menu, the
  tab's context menu and the submenus go through the same placement (a submenu beside a low row
  opens upward, its bottom level with the row, as in pdfcraft).
- **Dragging over a word or a few sentences selected everything below, down to the last page.**
  `Shell::selectDrag` built the run with the page and the anchor glyph in each other's place
  (`makeRun(anchor, page, ...)` for `makeRun(page, anchor, ...)`), so the selection's start
  page became the anchor glyph's index (hundreds): the run went from the pointer's page to
  "page 300", which paints every page to the last one and, on the last page, asks the document
  for a page it has not got. A drag after a double or triple click took the other path
  (`unitRun`) and was right, which is why a double-clicked word looked fine. The run is now
  `TextSpan::run(anchor, placed.page, hit)` - the anchor on the gesture's page, the head on the
  page under the pointer - as in craft-libs `TextSelectTool::drag`. Two details of craft-libs
  `release` were ported with it: a drag ends where the pointer lets go (the last position is
  applied before the selection settles), and a Shift-click that does not drag, after a column
  selection, clears it (`column_click`).
- **Copy gave "invalid page number: 4"** (Ctrl+C on a 3-page document; 4 is MuPDF's 1-based
  count of the page asked for). It was the same run asking for page 3 of 3 (`Document::
  textLayer` -> `pdf_load_page` -> `fz_load_page`, which throws past the last page); the error
  surfaced in the shell's catch and became the dialog. Besides the fix above, no code path asks
  the engine for a page the document has not got: `textLayer(p)` answers "no text layer" for a
  page outside `0 .. pageCount()`, and `paintSelection` / `selectionText` clamp the run's pages
  to the document (a selection that outlives its pages copies what the pages hold, as
  craft-libs skips a page whose text cannot be read).

### Changed - popup placement ported from craft-libs `behavior`
- **`src/core/geom/place.{h,cpp}`**: `Side`, `Align`, `MinWidth`, `PlaceRequest`, `Placement`
  and `place()` (`behavior/src/overlay.rs`, LTR): the preferred side unless the other has more
  room and the content does not fit there; a kept side (a menu stays where it opened); the
  overlay is lined up with the anchor's start / centre / end, capped to the room on its side
  (or to the bounds when it covers its anchor), and finally clamped inside the bounds, so the
  rect is finite and inside for any request. Beside the anchor (`Side::End`, a submenu), a
  request that flips across lines up with the anchor's other end when the aligned end runs past
  the bounds and the other fits. `src/shell_views.cpp` places the display menu, the Menu
  button's dropdown, the appearance menu, the tab context menu and the submenus through it
  (`popupSize`, `placePopup`, `placeSubmenu`); the content size is the same as before (32 a
  row, 9 a separator, 4 + 4 margins, 300 / 200 wide at least).

### Project
- `tests/place_tests.cpp` (new, 20 checks: the Rust tests of `place`, ported) runs with the
  geom_tests project; `src/PDFbin.vcxproj` (+ `.filters`) and `tests/geom_tests.vcxproj` build
  `place.{h,cpp}`; `tools/hostcheck/check.sh`: 25 TUs. Portable suite: 125 checks pass.
  `docs/PORTING_LEDGER.md`: `behavior` (overlay placement) ported, done.

## 1.0.0 (build 20) - 2026-12-03

### Changed - M1 complete: the page view, keys, find and the last selection refinements are pdfcraft's
Ported from the Rust source (pdfcraft v0.23.1 `crates/render`, craft-libs `c07d46d7`
`crates/pages`, `crates/ui-canvas`, `crates/text`), read before writing; no layout or engine ideas
from anywhere else. MuPDF 1.28.7 was read for the engine side (`/PageLayout`, pixmap bounds).

- **Page layout modes** (`src/core/layout/page_layout.*`, port of craft-libs `pages/src/
  layout.rs`; `tests/page_layout_tests.cpp`, 56 checks): Single page / Two-page view, **Show
  cover page in two-page view**, **Continuous scrolling** (its own toggle, as in pdfcraft's
  catalogue), **Show gaps between pages**, rotation. The pages are placed every frame
  (`rebuildLayout`) with pdfcraft's spacing (24 pt between pages, 40 pt above the first and
  below the last row and at each side, flush at the top), centred on Single; the fitted page is
  the current one in Single paged view and the largest otherwise. Each tab keeps its own view.
- **Fits and zoom** (craft-libs `view.rs`, `behavior/src/canvas/zoom.rs`): Page level (`Ctrl 0`),
  Fit width (`Ctrl 2`), Fit one full page (Single, paged), Fit to width scrolling (Single,
  continuous), **Actual size** (`Ctrl 1`, 100 % = 96/72 pt), **Fit visible** (`Ctrl 3`: the ink
  bounds of the rendered page - `Document::inkBounds` - centred in view; Fit width on a blank
  page); the **zoom ladder** (`ZoomLadder`, 33 rungs) for Zoom in / Zoom out (`Ctrl +/-`) and
  Shift+Alt+wheel; typed zooms clamp to 8-6400 %; zooming keeps the point under the pointer
  (or the page centre) fixed (`zoom_about`); a change of room keeps the top of the current page
  (`run_pass`); the rail's `maximize-2` toggles Page <-> Width (`view.fit_toggle`).
- **Navigation** (craft-libs `pages/src/ui/view.rs` `KeyMoves`): `Ctrl <-` / `Ctrl ->` previous /
  next page, `Ctrl Shift Up` / `Ctrl Shift Down` first / last page, `Home` / `End`, `PageUp` /
  `PageDown` (a screenful in continuous view, a page in paged view), the arrows pan by a line and
  turn the page at a page edge in paged view (`->` at the end of a row turns it and goes
  across), `Ctrl Shift N` goes to page, **Previous / Next view** `Ctrl [` / `Ctrl ]` (also
  `Alt+Left` / `Alt+Right`, and the rail's chevrons): the position history, 200 entries.
- **Wheel** (craft-libs `ui-canvas/navigate/wheel.rs`, `WheelScheme::Scroll` - the reader's):
  plain wheel scrolls (100 pt a notch by the ScrollSpeed setting; paged view turns the page at
  the row's edge), `Shift` or `Ctrl` + wheel pans sideways, `Alt` + wheel zooms 1.1 per notch
  about the pointer, `Shift Alt` + wheel steps the zoom ladder (a trackpad's fractions kept
  between notches).
- **Keyboard shortcuts = pdfcraft's command registry** (`engine/src/commands.rs`, Windows labels;
  `src/ui/menus.cpp` `shortcutFor`, used by the menus and the Keyboard shortcuts dialog): Redo
  `Ctrl Shift Z` (`Ctrl Y` alias), Replace `Ctrl Shift H`, New bookmark `Ctrl B`, `Ctrl 0/1/2/3`,
  `Ctrl <-` / `Ctrl ->`, `Ctrl Shift Up` / `Ctrl Shift Down`, `Ctrl [` / `Ctrl ]`,
  `Ctrl Shift N`, `Ctrl L`, Read mode `Ctrl H`, Comments `Ctrl M`, Split `Ctrl \`, `F4` side
  panel, `Shift F4` tools pane, `Ctrl K` palette, `V` / `H` tools, `Ctrl Tab` / `Ctrl Shift Tab`.
- **View rail**: the **Page display** menu follows pdfcraft's catalogue order - Single page,
  Two-page view, Continuous scrolling, Show gaps between pages, Show cover page in two-page view,
  Fit to width scrolling, Fit one full page, Actual size, Zoom to page level, Fit visible, Read
  mode, Full screen mode - checked, and disabled without a document, as the catalogue says. The
  caption under the page field is pdfcraft's `page_position`: the page count, or "3/180" only
  when the page's label differs from its number. The rail-side button's icon names the side the
  rail moves to, and the side is kept (`[Appearance] RailOnRight`).
- **Settings** (`[Documents]`): `DefaultDisplay` 0 single / 1 two-page, `ContinuousScrolling`,
  `ShowGaps`, `AlwaysDefaultView`, `ScrollSpeed` 0-2, `DefaultZoom` 0 width / 1 page / 2 100 %. A
  `DefaultDisplay` of 2 / 3 written by builds before 20 (two-page / single + continuous) is read
  as that. A document's `/PageLayout` sets the view when it opens (SinglePage -> Single paged,
  OneColumn -> Single continuous, TwoPageLeft -> Two-page paged, TwoColumnLeft -> Two-page
  continuous, TwoPageRight / TwoColumnRight -> the same with the cover page) unless "Always use
  my default zoom and page layout" is on; otherwise the defaults apply.
- **Find** (`src/core/find/find_matches.*`, port of craft-libs `text/src/find/matches.rs`;
  `tests/find_matches_tests.cpp`, 22 checks): the find bar searches **as you type**, 8 pages a
  frame from the current page round the document (so the pages in view answer first); the count
  reads "Searching... 12/180" until every page is done, then "3 of 12" ("+" past the 512-hit
  limit of a page) or "No matches". While the search follows the typing, a hit found on another
  page moves the view to it (the hit centred). **Enter / Shift Enter**, `Ctrl G` /
  `Ctrl Shift G`, `F3` / `Shift F3` step to the next / previous hit across pages and end the
  following; `Aa` and Whole words re-search without losing the current hit; `Esc` clears the
  field, a second `Esc` closes the bar; switching tabs closes it.
- **Selection** (craft-libs `pages/src/ui/text_selection.rs`): **Shift + arrows** extend the
  selection by a character / word / line (`Nudge`); a drag whose end x lies past a row's end
  takes the **table rows between** (`rows_between`); press and drag take the glyph at the
  pointer (`glyph_at`); the gutter rules of `nearest` (a point level with a row takes it across
  a gutter). `tests/text_page_tests.cpp` gained the table / key-step / gutter checks (49 checks).

### Dropped
- `craft-i18n` (interface translations): out of v1 - PDFbin is English-only.

### Project
- `src/PDFbin.vcxproj` (+ `.filters`): new filters `core\layout` and `core\find` with
  `page_layout.{h,cpp}` and `find_matches.{h,cpp}`; `tests/geom_tests.vcxproj` builds
  `page_layout_tests.cpp` and `find_matches_tests.cpp` with them. Host check: 24 TUs.

## 1.0.0 (build 19) - 2026-12-03

### Fixed
- **Text selection did not work** (build 17): the page area's pan handler consumed every press
  before the Select tool saw it (`Ui::clicked` takes the press of the first widget under the
  pointer), so no drag could start and no link could be clicked. The page area now takes its
  presses explicitly (`Ui::pressedOn`), before anything else, and only when the pointer is not on
  the floating tool palette or the find bar.
- **I-beam cursor everywhere on the page and over the menus**: the cursor is now decided like
  pdfcraft's selection tool (`TextSelectTool::cursor`) - the I-beam only while the pointer is
  inside a glyph's box, the arrow everywhere else on the page, and always the arrow while a popup,
  dialog, the find bar or the tool palette is under the pointer; Alt shows the crosshair (column
  select).

### Changed - Select tool ported from pdfcraft (was: a rectangle over text lines)
- **Text layer** (`src/core/text/text_page.*`): port of pdfcraft's `PageText`
  (`crates/render/src/text.rs`) - every glyph in reading order with its box, line and word breaks,
  filled from MuPDF's structured text (`Document::textLayer`, cached per page); `nearest`,
  `word_at`, `line_at`, `line_rects`, `glyphs_in`, `column_text`, `text_of`.
- **Selection gesture** (`src/shell_select.*`): port of pdfcraft's `TextSelectTool`
  (craft-libs `crates/pages/src/ui/text_selection.rs`) and its text-layer glue
  (`crates/ui-egui/src/canvas/selection.rs`): press on the nearest glyph and drag selects in
  reading order, across pages too; **Alt-drag** selects a column (outlined while dragging, copy
  gives one row per line with tabs between cells); **double-click** a word, **triple-click** a
  line, four clicks the page, dragging after two or three clicks extends by whole words / lines;
  **Shift-click** extends from the anchor; **Escape** clears; a press off the text clears.
- Copy (`Ctrl+C`) gives the selected text with spaces and line breaks as pdfcraft does; Select All
  (`Ctrl+A`) selects the page, or in a continuous view of several pages the whole document
  (copied page by page, nothing painted), as pdfcraft's `select_all`.
- Not ported yet (pdfcraft refinements): table-row selection (`visual_between` / `rows_between`)
  and the gutter / barcode exceptions of `nearest`; a point level with a line always takes the
  nearest glyph of that row.
- Tests: `tests/text_page_tests.cpp` (30 checks on a synthetic two-line page; part of the
  `geom_tests` project).

## 1.0.0 (build 18) - 2026-12-02

### Changed
- **Settings and history moved out of %APPDATA% into the install directory** (the folder of
  `PDFbin.exe`) and split into two files: **`settings.ini`** (preferences, window placement) and
  **`history.ini`** (open documents for session restore, recent files). The executable's folder is
  probed for write access; only when it is read-only do both fall back to `%APPDATA%\PDFbin`.
  Data written by builds 1-17 (`%APPDATA%\PDFbin\settings.ini`) is imported once into the two
  new files; the old file is left untouched.
- Installer (`installer/PDFbin.iss`): a `[Dirs]` entry grants standard users write access to the
  install folder, so the two INI files can be created there when PDFbin is installed under
  Program Files. README documents the new locations.

## 1.0.0 (build 17) - 2026-12-02

### Fixed
- **Hand tool seemed to be the default**: Select is the start-up tool, but the momentary Hand
  shown while Space is held stuck when the window lost focus mid-press (the key-up went to
  another window). `WM_KILLFOCUS` now releases it.
- Home ▸ Recent: the file name's descenders were cut off (18 px text box for a 13 pt line); the
  rows are 46 px tall with roomier boxes.
- Zoom field on the view rail: `140 %` in a 40 px field became `140%` in a 46 px field (build 15
  note repeated because the screenshot still showed "14...": the fix is in this build).

### Added - M1 reader
- **File history persists** (`[Recent]` in settings.ini, saved the moment a file is opened):
  Home ▸ Recent and File ▸ Open recent survive restarts.
- **Text selection** with the Select tool: drag across a page; the text lines met by the
  rectangle are highlighted; **Ctrl+C / Edit ▸ Copy** copies them to the clipboard, **Ctrl+A**
  selects every line on the page, a click clears. Engine: `Document::textLines()` (MuPDF
  structured text, `fz_new_stext_page_from_page`). I-beam cursor over pages with the Select tool.
- **Links**: a click follows internal destinations (page) and opens external http / https /
  mailto / file targets with the system; hand cursor over links. Engine: `Document::links()`
  (`fz_load_links`, `fz_resolve_link`).
- **Printing** (File ▸ Print, Ctrl+P, the printer icon): the Windows Print dialog with page
  ranges; every page is rendered at up to 240 dpi, flattened onto white and centred on the
  paper through GDI (`StartDoc` / `StretchDIBits`); a toast confirms "Sent N pages to <printer>".
- **Pages panel** (View ▸ Side panels ▸ Page thumbnails): thumbnails rendered on demand (own
  bitmap cache), click to go to that page; the current page is highlighted.

### Changed
- The installer file name carries the build number: `PDFbin-Setup-1.0.0.17.exe`.

## 1.0.0 (build 16) - 2026-12-02

### Fixed
- **Title bar: the right-hand buttons (Discord, help, appearance, settings, minimise / maximise /
  close) were invisible but still clickable.** The tab clip introduced in build 15 lived to the
  end of `drawTitleBar()` and so also clipped everything drawn after the tabs. The clip is now
  scoped to the tabs and the "+" button only.

## 1.0.0 (build 15) - 2026-12-02

### Fixed
- **Maximised window: title bar glued to the top edge / not centred.** Windows places a maximized
  window so that its standard frame hangs off-screen; our client area covered the whole window,
  so its top ~7 DIP were clipped (pixel-measured from the user's 200 % screenshot: title bar 71 px
  instead of 84). `WM_NCCALCSIZE` now makes the client area exactly the monitor's work area when
  maximized (1 px short at the bottom with an auto-hiding taskbar). Normal windows were fine.
- **Sub-submenus** (Menu ▸ File ▸ New ▸ Blank page): the open popups now persist across frames as
  a chain (root -> submenu -> sub-submenu) and every level keeps its highlight while the pointer
  is inside its submenu, so each depth can be entered and clicked. Before, only the first
  submenu kept its highlight; a third level closed as soon as the pointer entered it.
- **Zoom field on the view rail** showed "14...": the value was formatted `140 %` (5 characters)
  in a 40 px field. Now `140%` in a 46 px field.
- Tab "modified" dot sat 1.5 px below the tab's centre line.

### Added
- Tabs are clipped at the trailing icon group, so many open documents can no longer draw over the
  settings / appearance / caption buttons.
- Minimum window size 760 x 480 DIP (`WM_GETMINMAXINFO`): the bars and rails can no longer be
  squeezed into a sliver.

## 1.0.0 (build 14) - 2026-12-02

Third parity pass (user screenshots of build 12/13).

### Fixed
- **Menu dropdown**: rows below the highlighted one were never drawn (the popup code returned
  as soon as it had drawn a submenu), and a submenu closed the moment the pointer left its
  parent row, so submenu items could not be clicked. The popup is drawn in full every frame,
  the highlight sticks while the pointer is in the open submenu or on the popup's margin, and
  submenu rows run their command.
- **Dialogs**: the ✕ in the title row did nothing (its click result was discarded); it now
  closes the dialog, and so does a press anywhere on the scrim outside the panel (Preferences,
  Properties, Shortcuts, About, Password, Go to page).
- **Fold button** (`^` right of Print): folds the **mode bar only**. The title bar (tabs and
  the minimise / maximise / close buttons) stays, and a `v` button appears at the right of the
  title-bar icon group to unfold the mode bar again. (Previously the floating restore button
  was drawn over the page canvas, where it could not be found.)

### Changed
- **Shadows**: pages, popups, dialogs, the tool palette and the find bar use a single 1 px
  hairline ring instead of the three-layer translucent glow.

## 1.0.0 (build 13) - 2026-12-02

### Fixed
- `shell_draw.cpp`: warning C4838 (narrowing `int` -> `UINT` in the caption-button table, from
  the restore/maximise ternary) - the command is now cast explicitly. No behaviour change; the
  PDFbin build is warning-free again (the remaining `regexp.c` / `quadlsq.cpp` warnings come from
  MuPDF's own sources under link-time code generation).

## 1.0.0 (build 12) - 2026-12-02

Second parity pass against the pdfcraft reference (user screenshots, build 11).

### Fixed
- **Caption buttons**: the minimise glyph never drew because the caption table asked for a
  `minimize` icon that does not exist in `icons_data.h` (now Lucide `minus`); maximise shows a
  square (`square`) and restore the overlapping-squares glyph (`copy`); the glyphs are 16 px,
  Windows 11 style. The close button fills red (`#C42B1C`) with a white glyph on hover. The
  outermost 8 px of the caption strip are client area again (`WM_NCHITTEST` no longer claims
  `HTRIGHT`/`HTTOPRIGHT` there), so the close button gets hover and clicks across its full width.
- **Title bar**: the settings / appearance / help / Discord group overlapped the minimise button
  by 16 px; the group now ends 6 px left of the caption buttons.
- **Text centring**: tab labels, mode-strip labels and Menu are optically centred with their
  icons. Every text format uses a uniform 1.3 em line box with the baseline at its bottom edge,
  so DirectWrite's centred line box sits low; `Graphics::textCentreLift()` returns the exact
  correction (0.35 em) instead of the previous guessed 0.11 em.
- **Horizontal menu bar removed.** The File / Edit / Pages / View / Sign / Window / Help row under
  the mode bar is gone, as in pdfcraft: **Menu** opens a vertical dropdown listing the seven
  menus, each expanding its items to the right; **Alt** alone opens the same dropdown. The
  Preferences switch "Show the menu bar" and the `Workspace/MenuBar` setting are removed.

### Added
- **Fold chrome** (small `^` button right of the Print icon in the mode bar): hides the title
  bar and mode bar; a floating `v` button at the top-right of the page area brings them back.
  Tools pane, rail and panels stay (session state, not persisted).

### Changed
- **Escape** leaves full screen (after popups, dialogs and the find bar).

## 1.0.0 (build 11) - 2026-12-02

### Fixed
- **No resize cursor on the splitter** between the tools pane and the page: `WM_SETCURSOR`'s
  `lParam` carries the hit-test code and the mouse message, not coordinates, so the handler tested a
  point near the window's top-left. The position now comes from `GetCursorPos`; the band is 5 DIP
  (the hand cursor over pages never worked for the same reason and does now).
- **Tools pane lost after dragging the splitter far left**: the mode bar has a `panel-left`
  toggle (shown as selected while the pane is open) that brings it back - as pdfcraft's
  `panel_left` does. Reopening restores a sane width (>= 200 pt).
- **Fit-width button on the view rail**: the single "fit" toggle is now two buttons, **Fit width**
  (`stretch-horizontal`) and **Fit page** (`maximize-2`), each shown selected while active
  (`DocumentTab::fitPage` tracks the second one; zooming clears both).
- Mode bar: the Menu button uses Lucide's `menu` icon; `icons_data.h`'s unused `find()` helper
  compared only the first character of the name (now a full comparison).

### Added - settings (Preferences)
- **Rendering page** (MuPDF engine options, `EngineOptions` / `applyEngineOptions()` in
  `engine/document.{h,cpp}`): anti-aliasing of vector graphics (Off / Low / Medium / High ->
  `fz_set_graphics_aa_level`), smooth text (`fz_set_text_aa_level`), colour management
  (`fz_enable_icc` / `fz_disable_icc`), page bitmap resolution 100 / 150 / 200 % (sharper pages on
  high-DPI screens), **night mode** (luminance tint of the rendered page: light text on a dark
  page; premultiplication preserved, paper drawn dark) and the MuPDF store size 128 MB - 1 GB
  (`fz_new_store_context`). Changes apply immediately; cached pages are dropped.
- Documents page: "Ignore accents when searching" (`FZ_SEARCH_IGNORE_DIACRITICS`), "Run document
  JavaScript" (`pdf_enable_js` / `pdf_disable_js`, applied to open documents at once), General page:
  "Reopen documents from the last session" (the `[Session]` paths / pages / active tab are saved
  at exit and reopened at start when the files still exist).
- `tests/settings_tests.cpp` continues to cover the store; the new fields clamp to their ranges.

## 1.0.0 (build 10) - 2026-12-02

Second round of fixes from the first Windows screenshots, plus the first real settings.

### Fixed
- **Dialog buttons did nothing** (Preferences: OK / Cancel / the close button). Cause: widgets are
  drawn back to front and the *first* widget under the pointer took the press - the page area
  under the dialog. New input gate (`Ui::setGate`): while a dialog is open only widgets inside it
  are interactive; while a menu popup is open only the popup (its submenu) and the menu bar are.
  Menu popups were affected the same way and work now.
- **Mouse wheel was inverted**: wheel forward now scrolls up and (with Ctrl) zooms in.
- **Gap above the first page**: the page layout starts flush with the top of the page area
  (`kPageMarginTop = 0`); the bottom keeps a 40 pt margin so the last page clears the status bar.
- **Text sat ~3 px lower than icons** in the bars, tabs and buttons: paragraph-centred text is
  lifted by 0.11 em (the line box reaches further above the baseline than below it).
- Home view: the "Recommended tools" card is exactly as tall as its content (was a fixed 288 pt
  with a large empty area), the five tiles plus "Open file" are spread evenly over the card's
  inner width (the sixth tile used to overflow the right edge), tighter vertical rhythm.
- Title bar: the "+" button no longer carries the word "Open" (the drag region follows).

### Added
- **Settings** (`core/settings.{h,cpp}`, `core/app_settings.{h,cpp}`): an INI-style key/value store
  (UTF-8 with BOM, written via a `.tmp` file and renamed) at `%APPDATA%\PDFbin\settings.ini`, and
  the typed `AppSettings`. Loaded at start-up, written when the program closes and whenever a
  setting changes. Unit tests in `tests/settings_tests.cpp` (run by `geom_tests`).
- **Preferences dialog pages are real now** (`shell_cmds.cpp`): General (open files in a new tab /
  replace the tab; remember window size and position), Appearance (theme System / Light / Dark
  with icons; view rail side), Documents (layout, gaps between pages, default zoom Fit width /
  Fit page / 100 %), Tools (show the tools pane; show the menu bar), Shortcuts (reference table
  from the menu accelerators), Advanced (settings file path, "Open settings folder", "Reset all
  settings"). Rows use a new toggle-switch and segmented-control widget; settings apply
  immediately. The dialog is 800 pt wide.
- Menu bar: File > **Exit** (Alt+F4), Window > **Minimize / Maximize / Close window**. View >
  Display theme / layout / gaps now persist. The menu bar is shown by default (Preferences >
  Tools turns it off).
- Theme "System" follows Windows live: `WM_SETTINGCHANGE` (`ImmersiveColorSet`) re-applies it.
- `openPath`: "Open files in a new tab" off replaces the current tab (the page cache is cleared
  because it keys pages by document pointer); a new document gets the default zoom / layout.

## 1.0.0 (build 9) - 2026-12-02

First run of build 7 on Windows: the interface draws; these are the fixes from the first screenshots.

### Fixed
- **Mode bar drawn inside the title bar** (`shell_draw.cpp`): the "Menu" button, the mode strip
  (All tools / Read / Edit / Convert / E-Sign), the print/save/info buttons and the search field
  were positioned from y = 0 instead of the mode bar's top edge, so they overlapped the home
  button, "+ Open" and the title-bar icons. Same for the menu bar row (revealed by "Menu").
  This was also the cause of the hover "glitches": two widgets fought over the same pixels.
- **Dragging the window moved it on every click instead of following the pointer** (`shell.cpp`):
  the drag start was stored in client coordinates but compared with screen coordinates. The drag
  now works in screen coordinates throughout; a maximised window is restored under the pointer
  after a real drag (a plain click keeps it maximised); the drag region excludes the trailing
  icons (`m_width - 262`) and is disabled in full screen. Double-click to maximise: same region.
- `shell_cmds.cpp`: `dialogButtons()` takes the theme (it is a free function, not a member).

### Changed
- **Accent colour is orange** (`ui/theme.{h,cpp}`): new `Theme::accent` (`#e8590c` light,
  `#ff922b` dark) replaces the hard-coded blue for primary buttons, the active-mode underline,
  links, check marks, selection outlines and the "Optional" badge; `selectedBg` and the banner
  colours are orange-tinted. The tool-category hues (pdfcraft's catalogue) are unchanged.
- **Home view: the "Join the PDFbin community" card is removed** (`shell_views.cpp`); the
  recommended-tools card moves up. `docs/UI_SPEC.md` records both decisions.

## 1.0.0 (build 8) - 2026-12-02

PDFbin now has a Windows installer.

### Added
- `installer/PDFbin.iss`: Inno Setup 6 script producing `build\installer\PDFbin-Setup-<version>.exe` -
  installs into Program Files (or per-user on request), Start Menu shortcut, optional
  desktop icon, *Apps & Features* entry with version/icon/uninstaller, AGPL licence page,
  ships `LICENSE`, `NOTICE`, `CHANGELOG` and MuPDF's `COPYING` next to the exe, registers
  PDFbin as a candidate `.pdf` viewer through Registered Applications (appears in *Open
  with* and *Default apps*, never changes the current default), x64 only, Windows 10+.
- `tools/make_installer.cmd`: finds `ISCC.exe` and compiles the script; checks that the
  Release exe exists first.
- `src/PDFbin.vcxproj`: the Release build copies the Visual C++ runtime DLLs
  (`vcruntime140.dll`, `vcruntime140_1.dll`, `msvcp140.dll`, ...) from
  `$(VCToolsRedistDir)` next to the exe - app-local deployment, so the installed folder
  runs on any Windows PC without a separate runtime install.
- README: "Building the Windows installer" section; the installer script and the tools
  are listed in the solution for convenience.

## 1.0.0 (build 7) - 2026-12-02

### Fixed
- `ui/catalog.h`: `toolGroupAt()` and `toolGroupIndex()` are now `inline`. They were
  defined in the header without `inline`, so every translation unit that includes it
  emitted its own copy and the link failed with `LNK2005 ... already defined in
  shell.obj` (six objects each).
- `engine/document.cpp`: explicit cast of MuPDF's `ptrdiff_t` pixmap stride to `int`
  (`C4244`).
- The host link audit now also looks for strong definitions appearing in more than one
  object (the `LNK2005` class), not only for undefined ones: 0 duplicates, 0 undefined.

## 1.0.0 (build 6) - 2026-12-02

First compile with Visual Studio 2026 (MSVC 14.52, Windows SDK 10.0.26100): the errors it
found, all of them places where the real Windows SDK differs from the Linux header stub
used for the syntax check. `geom_tests` built and passed on the first try.

### Fixed
- `util.cpp`: missing `<algorithm>` for `std::transform` (g++ pulled it in transitively).
- `ui/svg_geometry.cpp`: the Direct2D enum is `D2D1_SWEEP_DIRECTION_CLOCKWISE` /
  `D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE` (not `D2D1_ARC_SWEEP_DIRECTION_*`).
- `ui/ui.cpp`: `ID2D1RenderTarget::DrawTextW` takes the text format *before* the layout
  rectangle.
- `ui/graphics.cpp`: the C++ `DWriteCreateFactory` overload takes `IUnknown **`; `M_PI` is
  not defined by MSVC (now a local `kPi` constant).
- `shell.cpp`: `overPage` was declared in the `WM_MOUSEMOVE` case but used in
  `WM_SETCURSOR` (MSVC only warned; g++ rejects it) - now computed where it is used.
- Warnings at /W4: unused loop variables in `shell_page.cpp` (content height is now
  `rows x height`), unused `theme` parameter of `dialogButtons`, unused `parameter` of
  `Shell::runCommand` (both removed), MuPDF's own C4100 noise silenced around its include.
- The Linux stub header now mirrors the real `DrawTextW`, `DWriteCreateFactory` and
  `D2D1_SWEEP_DIRECTION` declarations, so the host syntax check catches this class of
  error from here on. The engine was also compiled against the MuPDF **1.28.7** release
  headers (previously only 1.29.0 master): clean.

## 1.0.0 (build 5) - 2026-12-02

### Fixed
- `src/PDFbin.vcxproj`, `tests/geom_tests.vcxproj`: both projects now name
  `<PlatformToolset>v145</PlatformToolset>` (Visual Studio 2026). Without it MSBuild fell
  back to the legacy default v100 (Visual Studio 2010), so opening `PDFbin.sln` raised the
  Setup assistant ("Platform Toolset (v100) ... upgrade to v145") and `geom_tests` showed
  "(Visual Studio 2010)". With the toolset named, the solution opens clean.

## 1.0.0 (build 4) - 2026-12-02

Link fix found while walking through the first MuPDF build on the target machine.

### Fixed
- `src/PDFbin.vcxproj`: the linker now also searches MuPDF's `platform\win32\x64\Release\`
  folder in every configuration. MuPDF's solution pins its `libresources` project (embedded
  fonts and ICC profiles) to Release|x64, so `libresources.lib` is only ever produced there;
  a Debug build of PDFbin linking the Debug MuPDF libraries would otherwise stop with
  `LNK1181: cannot open input file 'libresources.lib'`.
- `docs/MUPDF_INTEGRATION.md`, `README.md`: the MuPDF build takes a few minutes, not
  10-30; note on `libresources` always being Release; the Setup-assistant quirk (it
  retargets only the `mupdf` viewer project) and the `tools/retarget_mupdf.cmd` helper.
- Added `tools/retarget_mupdf.cmd`: sets Platform Toolset v142 -> v145 in every MuPDF
  project file (the edit Visual Studio's *Retarget Solution* makes, applied to all 29).

## 1.0.0 (build 3) - 2026-12-02

Build-system fix for the first compile: the MuPDF link was wrong and would have stopped at
the pre-build check even after MuPDF had been built.

### Fixed
- `src/PDFbin.vcxproj`: the MuPDF library is **`libmupdf.lib`** (was `mupdf.lib`), and
  `libmupdf` is linked together with the nine sibling libraries its project produces
  (`libthirdparty`, `libharfbuzz`, `libextract`, `libmubarcode`, `libzxing`, `libpkcs7`,
  `libresources`, `libtesseract`, `libleptonica`) - verified from the MuPDF 1.28.7 release
  and 1.29.0 project files. A Debug build of PDFbin now falls back to the Release libraries
  when no Debug library exists. Pre-build message names the exact steps. Added
  `oleaut32.lib` / `uuid.lib` to the link line (MuPDF's own tools link them).
- `docs/MUPDF_INTEGRATION.md` rewritten as a step-by-step guide with the verified facts:
  release archive vs. `git clone --recursive`, where the folder goes, the retarget prompt,
  build `libmupdf` for Release x64, the ten output files, the matching table, and a
  troubleshooting table (`MSB8020`, `LNK1181`, `C1083`, nested extraction folder).
- `README.md` "Getting MuPDF" section shortened to the four steps above.
- Corrected the rendering note in the docs: `fz_device_bgr` + alpha (no `fz_device_bgra`).

## 1.0.0 (build 2) - 2026-12-02

The pdfcraft shell (M1): the entire user interface re-built to match pdfcraft "same to
same". `docs/UI_SPEC.md` is the contract; it was written from the Rust sources of
`crates/ui-egui` (dock.rs, bars.rs, canvas.rs, state.rs, panels/*, views/*) and the 14
reference screenshots in `docs/reference/pdfcraft/`.

### Added
- **Shell** (`src/shell*.cpp`, 3,100 lines) on a single Direct2D canvas with a custom
  frame: `WM_NCCALCSIZE` client area, own caption buttons (minimize / maximize / close,
  46 px each at the right edge), caption drag, double-click restore, edge resize, maximize
  geometry that respects the monitor work area. Light title bar `#e9e9eb`, dark `#1b1b1e`.
- **Title bar / tab strip**: app button, document tabs with modified dot, close button,
  scroll arrows, new-tab button; Home tab; search field (compact below 256 pt); Comments
  toggle; appearance cycle (system / light / dark); Settings.
- **Menu bar** (28 px): File, Edit, Pages, View, Sign, Window, Help - the pdfcraft menu
  trees with 120+ items, separators, submenus, check marks and shortcut columns.
- **Mode bar** (50 px): All tools / Edit / Convert / E-Sign tabs, Read-mode button, right
  panel toggle, split-view toggle, window buttons in full screen.
- **All tools pane** (272 pt) with the 48x400 tool palette (Select, Hand, Comment, Measure,
  Crop, Enhance camera, Fill, Field, Redact, Add text, Edit text, Stamp, Custom stamp,
  Link, ...) and the 52 pt rail; the Edit / Convert / E-Sign views list the pdfcraft
  `TOOL_GROUPS` (23 groups, five categories) as hue-tinted tiles with their items;
  unavailable items show their pdfcraft note.
- **Home view**: Open PDFBin file, Open recent, Combine files, quick actions (Organize,
  Compress, Edit text, Sign), and the four tool-category cards with their items.
- **Right panel** (320 pt, 280-520 resizable): tab strip for Comments, Bookmarks, Page
  thumbnails, Form fields, Layers, Attachments, Signatures, Accessibility, Tags, Search,
  Compare; close button; the content of each panel is drawn from the Document facade.
- **Bottom toolbar**: page number field / page count, zoom out, zoom pop-up (fit page,
  fit width, fit height, 10..6400 %), zoom in, display menu (single, two-up, continuous,
  gaps, cover, fit width scrolling, fit one page), rotate, split, comments, first/previous
  page. **Find bar** (Ctrl+F): query field, match counter, previous / next / replace /
  replace all, close.
- **Command palette** (Ctrl+K) over every menu command and tool group, with path column
  and keyboard navigation; **context menus** for tabs, the page and the appearance button;
  **toasts**; **About** and **Preferences** dialogs (appearance, tools pane, panel width,
  dock reset).
- **Keyboard**: the Windows accelerators of `docs/UI_SPEC.md` section 5 (Ctrl+O, Ctrl+W,
  Ctrl+Tab, Ctrl+F, Ctrl+K, Ctrl+L, Ctrl+0, Ctrl+1/2, F5 read mode, Esc, ...).
- **Document tabs**: several files open at once, duplicate tab, close others / all, copy
  path, show in folder; drag-and-drop a file onto the window.
- **Page display**: continuous and two-up modes, cover facing, page gaps, fit-width
  scrolling, fit one page, rotation per tab, a `PageCache` of rendered pages so scrolling
  does not re-render visible pages.
- **Engine facade** grown for the panels: outline (bookmarks), page labels, layers (OCG,
  with visibility toggle), attachments (list, extract), annotations (list by page, kind,
  contents, author, date), form fields (name, type, value, flags), text search per page
  with hit rectangles, page attributes (crop/media boxes, rotation, user unit).
- **UI toolkit** (`src/ui/`): immediate-mode widgets, Direct2D + DirectWrite `Graphics`
  (device loss recovery, text format cache, PNG resource bitmaps), `Theme` (light / dark
  palettes as portable `Colour` values), SVG icon cache with the 111 Lucide icons pdfcraft
  uses (path parser + geometry builder, unit-tested), the tool catalogue and menu model.
- `docs/UI_SPEC.md`: geometry, colours, menus, accelerators and behaviour of every frame
  piece, with the Rust file each came from.
- `tools/fetch_icons.py`: downloads the Lucide SVG set pdfcraft uses.

### Changed
- `util` is now `namespace pdfbin::util` with `fromUtf8` / `toUtf8` aliases, `lower`,
  `containsIgnoreCase`, `isSystemDarkTheme`, `fileNamePart`, `fileFromCommandLine`.
- `Document` moved to `namespace pdfbin`; metadata keys are `pdfbin::meta::k*` (no MuPDF
  `FZ_META_*` leaks into the shell); `PageRect` is `pdfbin::geom::PageRect` (aliased into
  `pdfbin`), whose size accessors are `width()` / `height()`.
- `resource.h` reduced to the icon id: the shell draws its own menu and status area, so the
  Win32 menu/status-bar ids are gone. `messages.h` now holds the private `WM_APP` messages.
- Visual Studio project lists the 19 translation units and `shlwapi.lib`,
  `windowscodecs.lib`; the stale `app.*`, `view.*`, `dialogs.*` files were removed.

### Fixed
- Hundreds of cross-file mismatches found by a Linux syntax check of every Win32 source
  against a stub `windows.h` (namespaces, member vs. pointer access, missing includes,
  `MenuItem` vs. `std::wstring` palette vectors, a misplaced namespace brace in
  `shell.cpp` and `util.cpp`, duplicate `m_rightPanel` member, a `&&`/`||` precedence bug
  in the find bar's Replace handling).
- `engine/document.cpp` compiled for the first time against the real MuPDF 1.29.0 headers:
  it now includes `mupdf/pdf.h` (it uses the PDF-specific API), casts the facade's
  `fz_document*` to `pdf_document*` for those calls, uses `fz_device_bgr` + alpha (there is
  no `fz_device_bgra`; B,G,R,A is what Direct2D wants), `pdf_load_field_name`,
  `pdf_annot_modification_date`, `fz_caught_message(ctx)` (pointer return in 1.23+) and a
  string-keyed `MarkInfo` lookup; `= default();` typo on the destructor removed. Clean
  under `-Wall -Wextra`.

### Known limitations
- **Not yet compiled by MSVC.** Every source passed `g++ -std=c++20 -fsyntax-only` on
  Linux with a stub Win32/Direct2D header set; the first Visual Studio build is the next
  step. Treat this build as the first compile candidate.
- Page rendering is synchronous (no background renderer, no tiling); large zooms render at
  reduced resolution. Search, bookmarks, layers, attachments, annotations and form fields
  are read-only listings; the editing tools (organize, combine, split, extract, annotate,
  fill, redact, sign, edit text, OCR, measure) are not implemented yet - their panels and
  menu items exist and show "not in this build" toasts.
- No printing, no save, no undo/redo, no encryption yet. Single process, single window.

## 1.0.0 (build 1) - 2026-12-02

Initial source drop: the M0 foundation.

### Added
- Visual Studio solution `PDFbin.sln` (x64, Debug/Release) with the `PDFbin` app project and
  the `geom_tests` test project; MuPDF is linked from `third_party/mupdf` as a static library.
- Main window with menu (File / View / Navigate / Help), status bar, dark title bar,
  drag-and-drop, command-line file argument, IFileOpenDialog open dialog.
- Document view: Direct3D 11 + DXGI flip-model swap chain, Direct2D device context, page
  rendered by MuPDF into a premultiplied BGRA bitmap and drawn over a paper rectangle with a
  drop shadow; fit page / fit width / fit height / actual size / custom zoom (5 % to 1600 %),
  line/page scrolling, wheel and Ctrl+wheel zoom, page navigation, per-monitor DPI.
- Engine layer: `mupdf_raii.h` (RAII owners, the single `fz_try` discipline point),
  `Document` (open, needs-password / unlock, page count, page bounds, metadata, render).
- Ported from PdfCraft: `pdfcraft-geom` (PageRect, Rotation, Homography, orderQuad,
  usableQuads) and the engine-independent part of `pdfcraft-model` (page attributes,
  visible box, display size, view matrix). All of their Rust tests ported to `geom_tests`.
- App icon generated from the supplied logo with the background removed (`tools/make_icon.py`),
  embedded through `PDFbin.rc` together with the 1.0.0.1 VERSIONINFO.
- Documentation: `README.md`, `docs/MUPDF_INTEGRATION.md`, `docs/PORTING_LEDGER.md`,
  `docs/VERSIONING.md`, `LICENSE`, `NOTICE.md`.

### Known limitations
- Single-page view only; one page bitmap per paint, rendered synchronously (no tiling or
  background rendering yet). Very large zoom levels are rendered at reduced resolution.
- No search, text selection, continuous mode, thumbnails, printing or editing yet; see the
  porting ledger for the order of work.
