// Document: the engine-facing facade the rest of PDFbin talks to. Today it wraps MuPDF; nothing
// outside engine/ includes MuPDF headers.
#pragma once
#include <cmath>
#include <cstdint>
#include <map>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "core/geom/geom.h"
#include "core/text/text_page.h"

namespace pdfbin {

// The page-rectangle type the engine reports (PDF user space, points).
using geom::PageRect;

// Metadata keys for metadata() (MuPDF's FZ_META_* values; the shell never includes MuPDF).
namespace meta {
    inline constexpr const char* kFormat = "format";
    inline constexpr const char* kEncryption = "encryption";
    inline constexpr const char* kTitle = "info:Title";
    inline constexpr const char* kAuthor = "info:Author";
    inline constexpr const char* kSubject = "info:Subject";
    inline constexpr const char* kKeywords = "info:Keywords";
    inline constexpr const char* kCreator = "info:Creator";
    inline constexpr const char* kProducer = "info:Producer";
    inline constexpr const char* kCreationDate = "info:CreationDate";
    inline constexpr const char* kModificationDate = "info:ModDate";
}

// One rendered page: premultiplied BGRA, rows top-down, `stride` bytes per row.
/// One page's /Trans entry plus /Dur (ISO 32000-2 12.4.4), mirroring pdfcraft's
/// PageTransition (crates/render/src/inspect/model.rs) and its lenient parse:
/// each value outside the spec's choices falls back to that entry's default.
struct PageTransitionInfo {
    int page = -1;
    std::string style;       // /Trans /S name; empty = the page has only /Dur
    float duration = 1.0f;   // /Trans /D seconds (default 1)
    bool horizontal = true;  // /Dm /H (true) or /V (Split, Blinds)
    bool inward = true;      // /M /I (true) or /O (Split, Box, Fly)
    int direction = 0;       // /Di degrees 0/90/180/270/315; -1 = /None (Fly only)
    float scale = 1.0f;      // /Trans /SS, the Fly scale
    bool hasDisplay = false; // /Dur present
    float display = 0.0f;    // /Dur seconds the page shows before advancing
};

struct PageBitmap {
    int width = 0;
    int height = 0;
    int stride = 0;
    std::vector<uint8_t> pixels;
    bool empty() const noexcept { return width <= 0 || height <= 0; }
};

enum class PasswordResult { Ok, Wrong, NotNeeded };

// Engine-wide options, applied to the process-wide MuPDF context (they affect every document).
// The defaults are MuPDF's own. `applyEngineOptions` may be called again at any time.
struct EngineOptions {
    int graphicsAA = 8;           // bits of anti-aliasing for vector graphics: 0, 2, 4 or 8
    int textAA = 8;               // 8 = smooth (anti-aliased) text, 0 = aliased
    bool colourManagement = true; // ICC colour management
    size_t cacheMiB = 256;        // MuPDF store (fonts, images, decoded objects), MiB
};
void applyEngineOptions(const EngineOptions& options);

// A text search hit on a page, in page points as displayed (y down).
// A text line on a page (structured text): its box and its text, page points as displayed (y down).
struct TextLine {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    std::string text;
};

// A hyperlink. `page` is the 0-based destination page of internal links (-1 otherwise); `uri` is
// the target of external links (http:, https:, mailto:, file:, ...). Page points as displayed.
struct LinkInfo {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    int page = -1;
    std::string uri;
};

struct SearchHit {
    float x0, y0, x1, y1;
    // The hit's quads (a hit may wrap lines); empty means the bbox above is the quad.
    std::vector<float> quads;      // x0 y0 x1 y1 x2 y2 x3 y3 …
};

struct OutlineEntry {
    std::string title;
    int page = -1;                 // 0-based; -1 when the entry has no destination
    std::string uri;               // non-empty for external links
    bool open = false;
    int depth = 0;                 // 0 = top level
    bool bold = false, italic = false;
    float color[3] = { 0, 0, 0 };  // /C when set (hasColor)
    bool hasColor = false;
    // For an internal destination: where it goes on the page (PDF user space), when the
    // destination says (XYZ left/top); nan = the reader keeps its position that way.
    float left = NAN, top = NAN;
    // The structure element the entry stands for (/SE; 0 = none) - only for a tree made from
    // the document's structure.
    int element = 0;
};

// A bookmark as the Bookmarks panel lists it (pdfcraft organize::Bookmark): addressed by its path
// (child indices from the top level, in /First-/Next order).
struct Bookmark {
    std::vector<int> path;
    std::string title;
    bool open = false;
    int page = -1;                 // 0-based; -1 = no destination in this document
    float left = NAN, top = NAN;   // the destination's XYZ left / top (nan = none)
    float color[3] = { 0, 0, 0 };
    bool hasColor = false;
    bool bold = false, italic = false;
    int childCount = 0;
};

// An entry of the catalog's /Names /EmbeddedFiles tree (the Attachments panel).
struct AttachmentInfo {
    std::string key;               // the name-tree key
    std::string name;              // /F (the file name)
    std::string description;       // /Desc
    std::string mimeType;          // /Subtype
    int64_t size = -1;             // /Params /Size, -1 when unknown
};

enum class AnnotationType : uint8_t {
    Text, Link, FreeText, Line, Square, Circle, Polygon, PolyLine, Highlight, Underline, Squiggly,
    StrikeOut, Redact, Stamp, Caret, Ink, Popup, FileAttachment, Widget, Other
};

struct AnnotationInfo {
    int page = -1;                 // 0-based
    AnnotationType type = AnnotationType::Other;
    std::string author;
    std::string contents;
    std::string subject;
    time_t modified = 0;
    bool open = false;             // popup open
    float color[3] = { 0, 0, 0 };  // 0..1
    bool hasColor = false;
    float opacity = 1.0f;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // rect in page points as displayed
};

struct FieldInfo {
    std::string name;
    std::string label;
    std::string type;              // "Tx", "Btn", "Ch", "Sig" …
    std::string value;
    int page = -1;
    bool readOnly = false;
};

struct LayerInfo {
    std::string name;
    std::string uiName;
    bool visible = true;
    int ocgNum = -1;        // the OCG's object number (authoring identity; -1 on header rows)
    int ocgGen = 0;
    bool locked = false;    // in the default configuration's /Locked (headers report locked)
    bool header = false;    // an /Order label row, not a layer
    int depth = 0;          // nesting depth within /Order
};

class Document {
public:
    Document();
    ~Document();
    Document(const Document&) = delete;
    Document& operator=(const Document&) = delete;

    bool isOpen() const noexcept;
    const std::wstring& path() const noexcept;

    // Opens `path`; throws mupdf::Error for damaged, encrypted-with-wrong-password or
    // unsupported files. A document that needs a password opens fine and reports it below.
    void open(const std::wstring& path);
    void close() noexcept;

    bool needsPassword() const;
    PasswordResult unlock(const std::string& password);

    int pageCount() const;
    // Bounds of the page as displayed (points, after /Rotate and CropBox; origin 0,0).
    PageRect pageBounds(int pageIndex) const;
    // Metadata lookup: FZ_META_INFO_TITLE, FZ_META_INFO_AUTHOR, FZ_META_FORMAT, ...
    std::string metadata(const char* key) const;
    // The page's label ("i", "ii", "1", "A-3" …) or "" when the document defines none.
    std::string pageLabel(int pageIndex) const;
    int pageRotation(int pageIndex) const;        // 0, 90, 180, 270 from /Rotate
    // Outline (bookmarks) flattened in reading order with depths.
    std::vector<OutlineEntry> outline() const;
    // Annotations of every page that are not Links, Popups or Widgets (the Comments panel's list).
    std::vector<AnnotationInfo> annotations() const;
    std::vector<FieldInfo> fields() const;
    std::vector<LayerInfo> layers() const;
    bool isEncrypted() const;
    bool isTagged() const;
    // The document's own page layout (catalog /PageLayout, ISO 32000-2 Table 150), as pdfcraft's
    // `initial_view` reads it: how a viewer should show the pages unless the user prefers otherwise.
    enum class PageLayout : uint8_t { Default, SinglePage, OneColumn, TwoPageLeft, TwoPageRight, TwoColumnLeft, TwoColumnRight };
    PageLayout pageLayout() const;
    // Case-insensitive text search on one page; `maxHits` caps the quads returned.
    std::vector<SearchHit> search(int pageIndex, const std::string& needle, bool caseSensitive,
                                  bool wholeWords, int maxHits = 512, bool ignoreDiacritics = false) const;
    // Document JavaScript (form calculations, format scripts). PDF only; a no-op otherwise.
    void setJavaScriptEnabled(bool enabled);

    // Structured text and links, page points as displayed (y down): the text lines of a page
    // (Select tool, copy) and its hyperlinks (internal destinations and external URIs).
    std::vector<TextLine> textLines(int pageIndex) const;
    std::vector<LinkInfo> links(int pageIndex) const;

    // The page's text layer for the Select tool: every glyph in reading order with its box, line
    // and word breaks (pdfcraft `PageText`). Extracted from MuPDF's structured text on first use
    // and cached per page until the document is closed.
    std::shared_ptr<const text::PageText> textLayer(int pageIndex) const;

    // Rasterises page `pageIndex` at `pixelsPerPoint` into a premultiplied BGRA bitmap with a
    // transparent background (draw it over a white "paper" rectangle). Throws mupdf::Error.
    // `nightMode` maps the page to light text on a dark background (luminance-based, keeps alpha).
    // /Trans + /Dur of every page that has either; pages with neither are skipped.
    std::vector<PageTransitionInfo> transitions();

    PageBitmap renderPage(int pageIndex, double pixelsPerPoint, bool nightMode = false) const;
    // Rasterises the part of page `pageIndex` inside `rect` (display page points, the space
    // pageBounds reports) at `pixelsPerPoint` — the tile renderer's region draw (build 45).
    // Same bitmap format as renderPage. An empty/out-of-range rect yields an empty bitmap.
    PageBitmap renderRegion(int pageIndex, const PageRect& rect, double pixelsPerPoint, bool nightMode = false) const;
    // The page in a CMYK pixmap (samples are C,M,Y,K ink amounts, row-strided):
    // only the print-readiness ink-coverage check reads it (build 49).
    PageBitmap renderPageCmyk(int pageIndex, double pixelsPerPoint) const;

    // The bounds of what is drawn on page `pageIndex` - anything not near white - as fractions
    // [u0, v0, u1, v1] of the page as displayed, from a rendering at `pixelsPerPoint` (pdfcraft
    // canvas/zoom_snap.rs `ink_bounds` over a small snapshot: Fit visible). None for a blank page.
    // Throws mupdf::Error.
    std::optional<std::array<float, 4>> inkBounds(int pageIndex, double pixelsPerPoint) const;

    // ---- saving (pdfcraft session/save.rs) --------------------------------------------------
    // How the file is written. Incremental appends to the file as opened / saved (keeps
    // signatures, the format's chain of revisions); a full rewrite is used for a new document,
    // a repaired file, a changed encryption or garbage collection.
    struct SaveOptions {
        bool incremental = true;         // append to the file as last saved (pdfcraft Save, Save As)
        int garbage = 0;                 // 0 none, 1 unused objects, 2 + renumber, 3 + dedupe
        bool compress = true;
        bool pretty = false;
        enum class Encryption : uint8_t { Keep, None, Rc4_40, Rc4_128, Aes_128, Aes_256 } encryption = Encryption::Keep;
        int permissions = -1;            // PDF permission bits (FZ_PERMISSION_*), -1 = keep
        std::string ownerPassword, userPassword;
    };
    // =====================================================================================
    // The write half (pdfcraft session/editing.rs, history.rs, organize, create, crypt).
    // =====================================================================================
    // ---- the edit session: MuPDF's undo journal as pdfcraft's history -------------------
    // Every edit below runs inside an operation (pdfcraft `Edit` = one undo step, titled with
    // its EDIT_LABELS wording); a step is undone and redone as a whole, and a new edit after an
    // undo drops the redo steps (MuPDF does both). `MAX_UNDO` is unbounded here (MuPDF keeps
    // object fragments, not snapshots).
    struct UndoState { int position = 0; int steps = 0; };   // the current step, the last step
    UndoState undoState() const;
    bool canUndo() const;
    bool canRedo() const;
    std::string undoLabel() const;         // the title of the step an Undo takes back ("" = none)
    std::string redoLabel() const;         // the title of the step a Redo brings back
    void undo();
    void redo();
    // What an edit needs of a protected document that was opened without the owner password
    // (pdfcraft `check_permission`, ISO 32000-2 Table 22).
    enum class Right : uint8_t {
        Assemble,            // insert, rotate, delete or move pages; bookmarks; page labels
        AssembleAndCopy,     // Assemble and copying text (bookmarks from text styles)
        Annotate,            // comments
        FillForms,           // filling in form fields and signing
        Modify,              // changes to the document
        Security,            // changing the security (needs the owner password or nothing restricted)
        ExtractPages,        // pages out into new files (Extract, Split, Combine, Insert Pages)
    };
    // Whether the document, as opened, allows `right`: it isn't protected, it was opened with
    // the owner password, or the permission bit is set.
    bool allows(Right right) const;
    // Runs `edit` as one undo step titled `label` (nested calls join the outermost step). A
    // throw inside undoes whatever `edit` changed so far and rethrows.
    void runEdit(const char* label, const std::function<void()>& edit);
    // The same, after `allows(right)`: throws "the document's security settings don't allow ..."
    // otherwise (pdfcraft `NotPermitted`).
    void runEdit(const char* label, Right right, const std::function<void()>& edit);
    // Dirty (an unsaved-changes marker): the document was never saved where it belongs, or the
    // journal sits somewhere else than where the file was last opened / saved (pdfcraft
    // `sync_dirty`); undoing every edit makes it clean again.
    bool isDirty() const;
    bool isUnsavedFile() const noexcept;
    void setUnsavedFile(bool unsaved) noexcept;
    void markSaved() noexcept;             // after a successful save: the current state is the saved one
    const std::string& password() const noexcept;

    // ---- pages (pdfcraft organize lib.rs: rotate / delete / move / reverse / insert / duplicate / replace)
    void rotatePages(const std::vector<int>& pages, int degrees);         // a multiple of 90, clockwise
    void deletePages(const std::vector<int>& pages);                      // refuses to delete every page
    void movePages(const std::vector<int>& pages, int to);                // they start at `to`, in their order
    void reversePages(const std::vector<int>& pages);                     // reversed among the positions they occupy
    void insertBlankPage(int at, double width, double height);            // 0 = before the first page
    void duplicatePages(const std::vector<int>& pages, int at);           // at = -1: after the last of them
    // Replace Pages: what `pages` show is replaced by `srcPages` of `src` (same count): contents,
    // resources and boxes; the pages' links, comments, widgets and bookmarks stay (Acrobat).
    void replacePages(const std::vector<int>& pages, const Document& src, const std::vector<int>& srcPages);
    // How a form field whose fully-qualified name the destination already uses is kept apart.
    enum class FieldConflicts : uint8_t { Rename, Merge };
    struct ImportOutcome {
        std::vector<int> pages;                              // the new pages, 0-based, in order
        std::vector<std::pair<std::string, std::string>> renamedFields;   // old -> new name
    };
    // Insert Pages from File / the page clipboard: `srcPages` of `src` (empty = all) are inserted
    // at `at`, with everything they reference (pdfcraft `import_pages`): annotations, widgets with
    // their field hierarchy (registered in /AcroForm, names kept apart per `conflicts`), links to
    // copied pages rewired to the copies, layers registered. `title` (a file's name) adds one
    // collapsed top-level bookmark for the file holding its own bookmarks (pdfcraft
    // `insert_file_pages`); empty adds none. Also merges the file's catalog attachments.
    ImportOutcome insertPagesFrom(const Document& src, const std::vector<int>& srcPages, int at,
                                  FieldConflicts conflicts = FieldConflicts::Rename, const std::string& title = {});

    // ---- page boxes and transitions (pdfcraft organize boxes.rs, transition.rs) ----------
    enum class PageBox : uint8_t { Media, Crop, Bleed, Trim, Art };
    struct BoxSpec {
        enum class Kind : uint8_t { Remove, Rect, Margins } kind = Kind::Remove;
        // Rect: x0 y0 x1 y1 (user space); Margins: left bottom right top, zero or more.
        double v[4] = { 0, 0, 0, 0 };
        static BoxSpec remove() { return {}; }
        static BoxSpec rect(double x0, double y0, double x1, double y1) { return { Kind::Rect, x0, y0, x1, y1 }; }
        static BoxSpec margins(double left, double bottom, double right, double top) { return { Kind::Margins, left, bottom, right, top }; }
    };
    struct PageBoxes { std::array<double, 4> media, crop, bleed, trim, art; };   // effective, x0 y0 x1 y1
    // Which boxes are actually defined on the page (vs inherited or defaulted).
    struct PageBoxDefined { bool media = false, crop = false, bleed = false, trim = false, art = false; };
    std::vector<PageBoxes> pageBoxes() const;
    // Per-page "actually defined on this page object" flags (MediaBox/CropBox inherited
    // from the Pages tree count as not defined here).
    std::vector<PageBoxDefined> pageBoxesDefined() const;
    void setPageBox(const std::vector<int>& pages, PageBox which, const BoxSpec& spec);
    // A page's transition and display time (ISO 32000-2 12.4.4): `style` "" = none.
    struct Transition {
        std::string style;                     // Split, Blinds, Box, Wipe, Dissolve, Glitter, R, Fly, Push, Cover, Uncover, Fade
        float duration = 1.0f;
        bool horizontal = true, inward = true;  // Split/Blinds direction; Split/Box/Fly motion
        std::optional<int> direction = 0;       // Wipe/Glitter/Fly/Cover/Uncover/Push: 0 90 180 270 315; Fly: none
        float scale = 1.0f;                     // Fly
        bool opaque = false;                    // Fly
    };
    struct PageTransition { std::optional<Transition> transition; std::optional<float> display; };
    PageTransition pageTransition(int pageIndex) const;
    void setTransition(const std::vector<int>& pages, const PageTransition& spec);

    // ---- page labels (pdfcraft organize labels.rs; Acrobat "Number pages") ----------------
    enum class LabelStyle : uint8_t { Decimal, UpperRoman, LowerRoman, UpperAlpha, LowerAlpha, None };
    struct LabelRange {
        int start = 0;              // 0-based first page of the range
        LabelStyle style = LabelStyle::Decimal;
        std::string prefix;
        uint32_t first = 1;
    };
    static std::string formatLabel(LabelStyle style, uint32_t n);
    std::vector<LabelRange> pageLabelRanges() const;      // sorted by start, unique
    void setPageLabelRanges(const std::vector<LabelRange>& ranges);   // empty = no labels
    // Label pages `from`..`to` (0-based, inclusive) with `style`, `prefix` from `first`; later
    // pages keep their labels.
    void numberPages(int from, int to, LabelStyle style, const std::string& prefix, uint32_t first);

    // ---- document information (pdfcraft organize lib.rs set_info + xmp.rs) ---------------
    // Set (or clear, with an empty value) a document-information entry; a document with XMP
    // metadata has the packet's property changed to match (Title, Author, Subject, Keywords,
    // Creator, Producer; a custom property as pdfx:<key>).
    void setInfo(const std::string& key, const std::string& value);
    // A standard a document can declare it meets, for `removeStandardId`.
    enum class Standard : uint8_t { PdfA, PdfX };
    // Removes what identifies the document as meeting `standard` (pdfcraft `remove_standard_id`):
    // the pdfaid: XMP properties of ISO 19005, or ISO 15930's GTS_PDFXVersion and
    // GTS_PDFXConformance in the information dictionary and as pdfxid: XMP properties (with the
    // pdfx: copies that mirror them). Output intents and other metadata stay. An edit ("Remove
    // PDF/A identification") that throws, changing nothing, when nothing of the kind is declared.
    void removeStandardId(Standard standard);
    // The document's XMP packet as UTF-8 text (what Document Properties and the CLI show); none
    // when the document has no metadata stream.
    std::optional<std::string> xmpPacket() const;
    // The value of a document-information entry as pdfcraft `info` reads it: /Info's value when
    // not blank, else the XMP packet's (files that state it only there).
    std::string info(const std::string& key) const;
    std::vector<std::pair<std::string, std::string>> customInfo() const;
    // Whether `name` may be a custom property's key (not a standard one, <= 127 bytes, no
    // whitespace or delimiter); the reason when it may not.
    static std::optional<std::string> customKeyProblem(const std::string& name);

    // ---- bookmarks (pdfcraft organize outline.rs) ----------------------------------------
    std::vector<Bookmark> bookmarks() const;               // in listing order, with paths
    // Adds `title` going to `page` as child `index` of the bookmark at `parent` (empty = top
    // level); returns the new bookmark's path.
    std::vector<int> addBookmark(const std::vector<int>& parent, int index, const std::string& title, int page,
                                 double left = NAN, double top = NAN);
    void renameBookmark(const std::vector<int>& path, const std::string& title);
    void deleteBookmark(const std::vector<int>& path);     // and the bookmarks under it
    std::vector<int> moveBookmark(const std::vector<int>& from, const std::vector<int>& toParent, int index);
    void setBookmarkPage(const std::vector<int>& path, int page);
    void setBookmarkColor(const std::vector<int>& path, bool has, const float rgb[3]);
    void setBookmarkStyle(const std::vector<int>& path, const std::optional<bool>& bold, const std::optional<bool>& italic);
    void setBookmarkOpen(const std::vector<int>& path, bool open);
    // A new top-level bookmark `parentTitle` (first in the list) holding `entries` nested by
    // level (1 = under it, 2 = under the last level-1 entry, ...), as Acrobat does for bookmarks
    // made from structure; everything starts expanded. Returns the parent's path (pdfcraft
    // `add_bookmark_tree`). Throws when `entries` is empty or one of their pages is missing.
    std::vector<int> addBookmarkTree(const std::string& parentTitle, const std::vector<OutlineEntry>& entries);
    // The tagged headings (H, H1-H6 after the role map) with their text, in document order
    // (pdfcraft a11y `headings`): entries for `addBookmarkTree`, each linked to its element.
    // `truncated` is set when headings may be missing (a limit was met).
    std::vector<OutlineEntry> structureEntries(bool* truncated = nullptr) const;
    // Bookmarks for the tagged headings under a new first "Untitled" bookmark; false when the
    // document has no tagged headings (nothing is added then).
    bool bookmarksFromStructure();
    // How a line of text looks (pdfcraft `TextStyle`): the font's name without its subset tag,
    // the size the text is shown at in points (rounded to a tenth), and whether it is bold and
    // italic. Sizes within a quarter point match, as one heading size is often written with
    // rounding differences (12 and 11.96).
    struct TextStyle { std::string font; float size = 12.0f; bool bold = false, italic = false; };
    // The text styles the document's text is set in, the largest size first (then the most
    // used), at most 200 (pdfcraft `text_style_bookmarks::styles`).
    struct TextStyleUse { TextStyle style; size_t lines = 0, pages = 0; std::string sample; };
    std::vector<TextStyleUse> textStyles() const;
    // The bookmarks for the lines set in `levels`' styles: a line in `levels[0]`'s style is a
    // level-1 bookmark, `levels[1]`'s a level-2 one under the level-1 bookmark before it, and so
    // on. A heading set on several lines close below each other is one bookmark. Each goes to
    // the top of its heading as displayed, also on a turned page. Throws when two levels share
    // a style, when no text is set in the chosen styles, or when a limit was met.
    std::vector<OutlineEntry> textStyleEntries(const std::vector<TextStyle>& levels) const;
    // `textStyleEntries` under a new first "Untitled" bookmark; returns how many were added.
    int bookmarksFromTextStyles(const std::vector<TextStyle>& levels);
    // A bookmark and the bookmarks under it, independent of any document (pdfcraft outline_io
    // `OutlineNode`): titles, nesting, open state, colour, style and destinations as page index
    // plus view in the file's own user space. A node whose page the target lacks keeps its place
    // in the tree without a destination. Not carried: actions other than a GoTo, named
    // destinations (they travel resolved to their page) and structure links (/SE).
    struct PortableOutline {
        std::string title;
        int page = -1;                         // 0-based; -1 = goes nowhere
        // The destination type (Table 149: XYZ, Fit, FitH, FitV, FitR, FitB, FitBH, FitBV) and
        // exactly as many values as it takes (nan = the reader keeps its value); none when the
        // destination names no known type.
        std::optional<std::string> view;
        std::vector<double> viewValues;
        float color[3] = { 0, 0, 0 };
        bool hasColor = false, italic = false, bold = false, open = false;
        std::vector<PortableOutline> children;
    };
    struct OutlineTree {
        std::vector<PortableOutline> nodes;
        bool truncated = false;                // bookmarks nested deeper than 32 levels left out
    };
    // The bookmark at `path` with everything under it, or the whole outline for an empty path.
    OutlineTree outlineTree(const std::vector<int>& path = {}) const;
    // Writes `nodes` as children of the bookmark at `parent` (empty = top level) from child
    // `index` on (past the end appends), or with `replace` in place of the outline's top-level
    // bookmarks (then `parent` must be empty). Everything is checked before anything is written
    // (depth <= 33 counting `parent`, at most 100 000 bookmarks, colours 0-1, a known view with
    // finite values). Returns the path of the first node written.
    std::vector<int> importBookmarks(const std::vector<int>& parent, int index, const std::vector<PortableOutline>& nodes, bool replace);

    // ---- attachments (pdfcraft organize attachments.rs) -----------------------------------
    std::vector<AttachmentInfo> attachments() const;
    // A media type from a file name's extension for an attachment's /Subtype (pdfcraft
    // mime_for_name): "" when it is not one of the common kinds.
    static std::string mimeTypeForName(const std::string& name);
    // Attaches `bytes` under the file name `name` (the key is the name, made unique).
    std::string addAttachment(const std::string& name, const std::vector<uint8_t>& bytes,
                              const std::string& description = {}, const std::string& mimeType = {});
    std::vector<uint8_t> attachmentContents(const std::string& key) const;   // throws when not found
    void deleteAttachment(const std::string& key);
    void setAttachmentDescription(const std::string& key, const std::string& description);

    // ---- layers (pdfcraft layers.rs) -------------------------------------------------------
    // Shows or hides a layer of the Layers panel (a view choice, not an edit: nothing is
    // marked unsaved), `index` into layers().
    void setLayerVisible(int index, bool visible);
    // Makes the layers' current visibility the document's default (an edit).
    void setLayerDefaultState();
    // Layer authoring (build 43): structural edits to the /OCProperties dictionaries.
    // Layers are addressed by OCG object number (LayerInfo::ocgNum/ocgGen) because /Order
    // rows can repeat names or hide groups altogether. Each edit rebuilds MuPDF's cached
    // layer descriptor afterwards so the panel and renderer see the new structure.
    int createLayer(const std::string& name, bool visible);            // returns the new OCG number
    void renameLayer(int ocgNum, int ocgGen, const std::string& name);
    void setLayerLocked(int ocgNum, int ocgGen, bool locked);
    void deleteLayer(int ocgNum, int ocgGen);

    // ---- the initial view (pdfcraft organize view.rs) -------------------------------------
    enum class Navigation : uint8_t { PageOnly, Bookmarks, Pages, Attachments, Layers };
    enum class Layout : uint8_t { Default, SinglePage, SinglePageContinuous, TwoUp, TwoUpContinuous, TwoUpCoverPage, TwoUpContinuousCoverPage };
    enum class MagnificationKind : uint8_t { Default, ActualSize, FitPage, FitWidth, FitHeight, FitVisible, Percent };
    struct Magnification {
        MagnificationKind kind = MagnificationKind::Default;
        double percent = 100.0;
    };
    struct InitialView {
        Navigation navigation = Navigation::PageOnly;
        Layout layout = Layout::Default;
        Magnification magnification;
        int page = 0;                    // 0-based
        bool fitWindow = false, centerWindow = false, fullScreen = false, displayTitle = false;
        bool hideMenubar = false, hideToolbar = false, hideWindowUI = false;
        std::string language;            // /Lang
        bool rightToLeft = false;
        Navigation nonFullScreen = Navigation::PageOnly;
    };
    InitialView initialView() const;
    void setInitialView(const InitialView& view);
    bool displaysDocTitle() const;

    // The bytes to write for Save (pdfcraft `save_bytes`): an incremental update of the file as
    // last saved with /ModDate stamped, or a full rewrite when the file has no base to append to.
    std::vector<uint8_t> saveBytes() const;                       // the default options
    std::vector<uint8_t> saveBytes(const SaveOptions& options) const;
    // Whether an incremental save is possible: a document opened from a file that was not repaired.
    bool canSaveIncrementally() const;
    // Whether the document carries a signed signature field (a /FT /Sig widget whose value has
    // /Contents and /ByteRange): a full rewrite would break it, so Save As "Optimized" refuses.
    bool isSigned() const;
    bool hasFileBase() const noexcept { return !path().empty(); }
    // Reopens the document from its file (File > Revert: back to the last saved version; the undo
    // history is cleared, as in Acrobat). Throws when it has no file.
    void revert();
    // Writes `bytes` to `path` atomically (a temporary file in the same folder, then replaced),
    // reopens the document from it and marks it saved (pdfcraft `mark_saved`: the undo history
    // is kept, the file's name and path become the document's).
    void saveBytesTo(const std::vector<uint8_t>& bytes, const std::wstring& path);
    // Writes the document to `path` with `options` (save / save as), as saveBytesTo does.
    void saveTo(const std::wstring& path, const SaveOptions& options);
    void saveTo(const std::wstring& path) { saveTo(path, SaveOptions()); }
    // A copy of the working file for crash recovery (pdfcraft `recovery_snapshot`): a full write
    // that keeps the encryption, so a protected document never reaches disk as plaintext.
    std::vector<uint8_t> workingFileBytes() const;
    // Stamps /ModDate now (pdfcraft `SaveOptions::mod_date`): part of every save.
    void touchModificationDate();

    // ---- protection (pdfcraft protection.rs, crypt) ------------------------------------------
    struct Protection {
        bool encrypted = false;
        std::string method;              // "None", "RC4-40", "RC4-128", "AES-128", "AES-256", ...
        int permissions = 0;             // FZ_PERMISSION_* bits granted
        bool ownerUnlocked = false;      // the owner password is known (all rights)
    };
    Protection protection() const;
    // Enter the permissions (owner) password of a document opened with its user password,
    // lifting its restrictions for this session (not an edit). Throws when it is wrong.
    void unlockOwner(const std::string& password);
    // Password protection to apply (pdfcraft engine protection.rs `Protection`: Protect Using
    // Password and its Advanced options). Acrobat's defaults: AES-256, printing and
    // accessibility allowed, no changes, no copying. (MuPDF always encrypts the metadata, so
    // pdfcraft's "except metadata" option is not offered.)
    struct ProtectionSettings {
        enum class Printing : uint8_t { None, Low, High };
        enum class Changes : uint8_t { None, Pages, FillSign, CommentFillSign, AnyExceptExtract };
        std::optional<std::string> openPassword;               // required to open the document
        std::optional<std::string> permissionsPassword;        // required to change security
        Printing printing = Printing::High;                     // "Printing allowed": None / Low (150 dpi) / High
        Changes changes = Changes::None;                       // "Changes allowed"
        bool copy = false;                                     // "Enable copying of text, images, and other content"
        bool accessibility = true;                             // "Enable text access for screen reader devices"
        SaveOptions::Encryption algorithm = SaveOptions::Encryption::Aes_256;   // compatibility level
        // The /P permission bits (ISO 32000-2 Table 22) as Acrobat maps its choices; -1 when
        // nothing is restricted (no permissions password).
        int permissionBits() const;
        // Why the settings can't be applied (pdfcraft `validate`), none when they can.
        static std::optional<std::string> problem(const ProtectionSettings& settings);
    };
    // Protect with passwords and permissions: an edit ("Protect with password") that the next
    // save writes, as a full rewrite. Throws `problem()`'s wording, or when the document's
    // security can't be changed (not opened as owner).
    void protect(const ProtectionSettings& settings);
    // Remove password security: an edit ("Remove security") that the next save writes. Needs
    // the owner password; throws when the document isn't protected.
    void removeSecurity();
    // Document Properties > Security (pdfcraft `SecuritySummary`): the method ("AES, 256-bit"),
    // whether the document was opened with the owner password, the permission bits that apply
    // to others (PDF /P bits), and whether protection set in this session applies (from the
    // Protect step on, written by every following save as a full rewrite; the document in
    // memory is not encrypted, so `owner` is false then). Method "" when not protected.
    struct SecuritySummary { std::string method; bool owner = false; int permissions = 0; bool pending = false; };
    SecuritySummary security() const;
    static const char* const kPermissionNames[];   // "Print", "Copy", "Edit", "Annotate", "Form", "Extract", "Assemble", "Print hi-res"

    // ---- new documents (pdfcraft create) -------------------------------------------------------
    // A blank document of `width` x `height` points with `count` pages (unsaved until a save).
    static std::unique_ptr<Document> blank(double width, double height, int count = 1);
    // A document from PDF bytes (recovery copies, the CLI, tests): unsaved until a save.
    static std::unique_ptr<Document> fromBytes(const std::vector<uint8_t>& bytes, const std::string& password = {});
    // A document showing `bytes` (PNG, JPEG, TIFF, GIF, BMP, JPEG 2000 ...) on one page of the
    // image's size at 72 dpi, upright (EXIF orientation applied).
    static std::unique_ptr<Document> fromImageBytes(const std::vector<uint8_t>& bytes, const std::string& name);
    // A document with one page per image file, in order.
    // Place each image to fill a page sized by its resolution (dpi <= 0 = embedded size).
    enum class ImagePageMode : uint8_t { Image, Fixed };
    struct ImageOptions {
        double dpi = 0.0;                                      // 0 = embedded resolution (or 72 when disabled)
        bool embeddedResolution = true;
        ImagePageMode pageMode = ImagePageMode::Image;
        float fixedWidth = 595.0f, fixedHeight = 842.0f;       // A4 when Fixed
    };
    static std::unique_ptr<Document> fromImages(const std::vector<std::wstring>& paths);
    static std::unique_ptr<Document> fromImages(const std::vector<std::wstring>& paths, const ImageOptions& options);
    // A document with `text` set on pages of `width` x `height` points at `fontSize` (pdfcraft
    // create/src/lib.rs `from_text`: the default font, wrapped on word boundaries).
    static std::unique_ptr<Document> fromText(const std::string& utf8, double fontSize = 12.0,
                                              double width = 612.0, double height = 792.0);
    // "Create PDF from file": any document MuPDF opens (XPS, EPUB, CBZ, images ...) as a PDF
    // with every page rendered? No: a PDF is returned as it is; anything else is converted page
    // by page (pdfcraft `create::from_file`: text via MuPDF's structured text is not kept; the
    // pages are embedded as images at 150 dpi).
    static std::unique_ptr<Document> fromFile(const std::wstring& path, const std::string& password = {});

    // ---- extract / split / combine (pdfcraft organize import.rs combine.rs) -----------------
    std::unique_ptr<Document> extractPages(const std::vector<int>& pages) const;
    enum class SplitKind : uint8_t { PageCount, Before };
    struct SplitBy {
        SplitKind kind = SplitKind::PageCount;
        int count = 1;                     // every N pages
        std::vector<int> before;           // a new part starts at each of these 0-based pages
    };
    static std::vector<std::pair<int, int>> splitRanges(int pageCount, const SplitBy& by);   // [start, end)
    std::vector<std::unique_ptr<Document>> split(const SplitBy& by) const;
    struct CombineSource {
        std::string title;                 // the file's name: one top-level bookmark holds its own
        const Document* document = nullptr;
        std::vector<int> pages;            // empty = every page
    };
    // Combine Files: the sources in order, each under a bookmark titled with its name, field
    // names kept apart (Rename), page labels, attachments and outline carried over.
    static std::unique_ptr<Document> combine(const std::vector<CombineSource>& sources);

    // Encodes a bitmap as PNG (the clipboard's image formats).
    static std::vector<uint8_t> encodePng(const PageBitmap& bitmap);

    // =====================================================================================
    // Review & forms (pdfcraft annot / forms / xfdf; build 28)
    // =====================================================================================
    // An annotation addressed the way the shell holds it: a page and the annotation's index
    // among that page's annotations in pdf_first_annot order (links, popups and widgets
    // included in the numbering, so an index never shifts when a view filters them out).
    struct AnnotRef { int page = -1; int index = -1; };
    enum class AnnotKind : uint8_t {
        Text, FreeText, Line, Arrow, Square, Circle, Polygon, PolyLine, Cloud,
        Highlight, Underline, Squiggly, StrikeOut, Ink, Stamp, Caret, RedactMark
    };
    struct AnnotSpec {
        AnnotKind kind = AnnotKind::Text;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;                 // rect, page points as displayed
        std::vector<std::array<float, 2>> points;             // line ends / polygon / polyline / ink stroke
        std::vector<std::array<float, 4>> rects;              // markup: one rect per quad (displayed)
        std::string contents;                                 // note text / free-text body / stamp caption
        std::string author;
        std::string subject;
        std::string name;                                     // stamp name ("Approved"...) or icon ("Comment")
        float color[3] = { 1.0f, 0.85f, 0.0f };
        bool hasColor = true;
        float opacity = 1.0f;
        float borderWidth = 1.0f;
        double fontSize = 12.0;                               // free text
        int quadding = 0;                                     // 0 left, 1 centre, 2 right (free text)
    };
    struct AnnotDetail {
        AnnotRef ref;
        AnnotationType type = AnnotationType::Other;
        std::string contents, author, subject, name;
        bool open = false;
        float color[3] = { 0, 0, 0 };
        bool hasColor = false;
        float opacity = 1.0f;
        int flags = 0;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        int quadCount = 0;
        bool hidden = false;
        bool locked = false;
    };
    // Every annotation on every page (links/popup/widgets excluded), in document order.
    std::vector<AnnotDetail> annotationDetails() const;
    // Adds one annotation; returns its AnnotRef. Markup kinds use `rects` when given (else the
    // single rect), split into glyph quads where the text layer has glyphs inside each rect.
    AnnotRef addAnnotation(int page, const AnnotSpec& spec);
    void deleteAnnotation(AnnotRef ref);
    void setAnnotationContents(AnnotRef ref, const std::string& text);
    void setAnnotationAuthor(AnnotRef ref, const std::string& text);
    void setAnnotationSubject(AnnotRef ref, const std::string& text);
    void setAnnotationColor(AnnotRef ref, bool has, const float rgb[3]);
    void setAnnotationOpacity(AnnotRef ref, float opacity);
    void setAnnotationHidden(AnnotRef ref, bool hidden);
    // Puts a comment on a layer by setting its /OC to the OCG (clears it when ocgNum < 0);
    // annotationLayer reports the comment's current layer as (num, gen), (0, 0) when none
    // (including an inline /OC dictionary that is not a registered OCG).
    void setAnnotationLayer(AnnotRef ref, int ocgNum, int ocgGen);
    std::pair<int, int> annotationLayer(AnnotRef ref) const;
    // Move and/or resize an annotation to a new rectangle (page points as displayed). Geometry
    // held outside /Rect (quad points, line ends, vertices, ink strokes) is mapped from the old
    // rectangle to the new one; stamps and shapes keep their appearance (scaled into /Rect).
    // Locked annotations refuse. Throws on failure (the undo wrapper reports it).
    void setAnnotationRect(AnnotRef ref, float x0, float y0, float x1, float y1);
    // The standard rubber-stamp names (ISO 32000-2 Table 184) with display label and colour,
    // for the stamp palette and for drawing placed stamps' appearances.
    struct StampStyle { const char* name; const char* label; float rgb[3]; };
    static const StampStyle* standardStamps(int* count);
    // A reply is its own note annotation linked to the original with /IRT (ISO 32000-2).
    AnnotRef addAnnotationReply(AnnotRef parent, const std::string& text, const std::string& author);
    void flattenAnnotations();                                 // bake comments into the pages
    void flattenForms();                                       // bake form widgets into the pages
    std::string exportAnnotationsXfdf() const;
    int importAnnotationsXfdf(const std::string& xfdf);        // returns annotations added
    std::string annotationsSummaryText() const;                // the comment summary (plain text)

    // ---- form fields (pdfcraft forms) ---------------------------------------------------
    enum class FieldKind : uint8_t { Text, CheckBox, Radio, Combo, ListBox, PushButton, Image, Signature, Date };
    struct FieldDetail {
        std::string name, label, type, value;
        int page = -1;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;                  // displayed points, -1 page when off-page
        bool readOnly = false, required = false, multiline = false, password = false;
        bool combo = false, radio = false, multiSelect = false;
        int maxLen = 0;
        std::vector<std::string> options;                      // choice fields
        std::string defaultValue;
    };
    std::vector<FieldDetail> fieldDetails() const;
    // The first widget of the named field (-1 when there is none).
    AnnotRef fieldWidget(const std::string& name) const;
    void setFieldValue(const std::string& name, const std::string& value);
    void setFieldValueAt(AnnotRef widget, const std::string& value);
    void resetField(const std::string& name);
    void clearForm();                                          // every field back to its default
    void setFieldReadOnly(const std::string& name, bool readOnly);
    void setFieldRequired(const std::string& name, bool required);
    void setFieldLabel(const std::string& name, const std::string& label);
    void renameField(const std::string& name, const std::string& newName);
    // Creates a field of `kind` occupying `rect` (displayed points) on `page`; the name is made
    // unique when taken. `options` are the choice/button captions. Returns the final name.
    std::string addField(int page, const std::array<float, 4>& rect, FieldKind kind,
                         const std::string& name, const std::vector<std::string>& options = {});
    // pdfcraft's field detection: a text field where a line ends in a ruled blank (underscores)
    // or carries a "Label:" prompt, named from the label. Returns fields created.
    int detectFormFields();
    // Tab order per page: widget field names in tab order (row = top-to-bottom across rows,
    // column = left-to-right down columns, structure = /StructParents order).
    enum class TabOrderMode : uint8_t { Row, Column, Structure };
    std::vector<std::string> tabOrder(int page, TabOrderMode mode);
    void setTabOrder(int page, const std::vector<std::string>& namesInOrder);
    void setTabOrderFromMode(int page, TabOrderMode mode);
    std::vector<std::string> calculationOrder() const;         // AcroForm /CO field names
    void setCalculationOrder(const std::vector<std::string>& names);
    // Form data exchange (pdfcraft xfdf crate): XFDF, FDF, XML (the FDF XML dialect), CSV and
    // tab-separated text are recognised on import by their content.
    std::string exportFormData(const std::string& format) const;   // "xfdf" | "fdf" | "xml" | "csv" | "tsv"
    int importFormData(const std::vector<uint8_t>& bytes);         // fields set

    // =====================================================================================
    // Redact, sign, Fill & Sign (pdfcraft redact / audit / sign; build 28)
    // =====================================================================================
    struct RedactOptions {
        bool blackBoxes = true;      // paint the redaction box (annot interior colour when false)
        int imageMethod = 1;         // 0 none, 1 pixelize, 2 remove (MuPDF PDF_REDACT_IMAGE_*)
        int lineArt = 1;             // 0 none, 1 remove-if-touched
        bool removeText = true;
    };
    // Marks are Redact annotations (addAnnotation with AnnotKind::RedactMark).
    int applyRedactions(const RedactOptions& options);    // marks applied, returns count
    int applyRedactions() { return applyRedactions(RedactOptions{}); }
    // Removes the Fill & Sign review marks only (matched by the private /PBFillSign key,
    // never by visible text). Returns how many were removed.
    int removeFillSignMarks(const std::string& kind = "");
    void clearRedactionMarks();
    int markRedactionsForText(const std::string& needle, bool caseSensitive, int maxPages = -1);
    void sanitizeDocument();                                   // strip JavaScript, actions, embedded files
    void removeHiddenInformation();                            // metadata, thumbnails, hidden annots, JS
    struct FauxRedaction { int page = -1; float x0 = 0, y0 = 0, x1 = 0, y1 = 0; std::string reason; };
    // Black filled shapes drawn over text that are not redactions (pdfcraft audit).
    std::vector<FauxRedaction> auditFauxRedactions() const;

    struct SignatureInfo {
        std::string name;
        int page = -1;
        bool isSigned = false;
        bool certifying = false;
        std::string signer;          // distinguished name, "" when unsigned/unavailable
        std::string reason, location;
        int64_t date = 0;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    };
    std::vector<SignatureInfo> signatures() const;
    // A signature field occupying `rect` (displayed) on `page`; `certify` marks it for DocMDP
    // certification when signed. Returns the field name (unique-ised).
    std::string addSignatureField(int page, const std::array<float, 4>& rect, const std::string& name, bool certify = false);
    // Signs `fieldName` with a PKCS#12 (.pfx) certificate. Needs the OpenSSL PKCS#7 helper
    // (MuPDF's pkcs7-openssl.c compiled with HAVE_LIBCRYPTO; the release tarball's
    // thirdparty\openssl). Throws a clear error when signing support is not built in.
    void signField(const std::string& fieldName, const std::string& pfxPath, const std::string& pfxPassword,
                   const std::string& reason, const std::string& location);
    void clearSignature(const std::string& fieldName);
    // One line per signature field: digest/certificate verdict (structural checks always;
    // cryptographic checks when the OpenSSL helper is built in).
    std::vector<std::string> validateSignatures() const;
    bool signingSupported() const;
    // Fill & Sign marks (pdfcraft fill_sign): text, check, cross, dot, line and date stamped on
    // a page as free text / ink. `kind` is one of those words.
    AnnotRef addFillSignMark(int page, const std::array<float, 4>& rect, const std::string& kind, const std::string& text);

    // =====================================================================================
    // OCR & measure (pdfcraft ocr / measure; build 28)
    // =====================================================================================
    struct OcrOptions {
        std::string language = "eng";
        std::string dataDir;         // tessdata folder; "" = TESSDATA_PREFIX / MuPDF default
        int dpi = 300;
    };
    // Recognizes every page into a searchable PDF (MuPDF's Tesseract OCR writer). The tessdata
    // folder must hold <language>.traineddata (tools/fetch_tessdata.cmd puts one next to the exe).
    std::unique_ptr<Document> ocrDocument(const OcrOptions& options) const;
    std::unique_ptr<Document> ocrDocument() const { return ocrDocument(OcrOptions{}); }
    // Direct libtesseract recognition: the same engine MuPDF's pdfocr writer uses, called
    // directly so the segmentation mode, resolution and per-word confidences are ours.
    // Words come back in page points (top-left origin, y down) at the requested DPI.
    struct OcrWord {
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        float confidence = 0.0f;                 // 0..100 (Tesseract(-1) when none reported)
        int block = 0, paragraph = 0, line = 0;  // reading-order grouping (estimated)
        std::string text;                        // UTF-8
    };
    struct DirectOcrOptions {
        std::string language = "eng";
        std::string dataDir;                     // tessdata folder; "" = resolved like OcrOptions
        int dpi = 300;
        int pageSegMode = 3;                     // Tesseract PSM: 3 auto, 1 auto+OSD, 6 single block, 11 sparse, 4 single column
    };
    // Recognizes one page with the direct engine (no edit). Throws when no language data
    // is found or Tesseract cannot initialise.
    std::vector<OcrWord> ocrPageDirect(int page, const DirectOcrOptions& options) const;
    // Recognizes one rectangle of a page (page points, same space as ocrPageDirect's words)
    // with the direct engine, for the OCR Verify screen's region re-recognition. Words come
    // back in the same page coordinates (offsets applied).
    std::vector<OcrWord> ocrRegionDirect(int page, float x0, float y0, float x1, float y1, const DirectOcrOptions& options) const;
    // Builds a searchable copy with the direct engine: each page is rendered, recognized
    // and written back with an invisible text layer. `reviewed` (0-based page -> words)
    // replaces recognition for those pages (the OCR Verify screen's corrections).
    std::unique_ptr<Document> ocrDocumentDirect(const DirectOcrOptions& options,
                                                const std::map<int, std::vector<OcrWord>>* reviewed = nullptr) const;
    // Enhances a scanned document page by page (deskew + contrast) as image pages.
    std::unique_ptr<Document> enhanceScannedDocument(int dpi = 300) const;
    // Enhances one camera/scanned image (any format MuPDF reads): grayscale, deskew, contrast.
    // Returns PNG bytes.
    static std::vector<uint8_t> enhanceImageBytes(const std::vector<uint8_t>& imageBytes);
    bool ocrDataAvailable(const OcrOptions& options) const;
    bool ocrDataAvailable() const { return ocrDataAvailable(OcrOptions{}); }

    enum class MeasureKind : uint8_t { Distance, Perimeter, Area, Angle, Radius, Diameter };
    struct MeasureSpec {
        MeasureKind kind = MeasureKind::Distance;
        std::vector<std::array<float, 2>> points;              // displayed points
        // Anisotropic scale: points are scaled by (scaleX, scaleY) / scaleDenominator to
        // reach `unit`. scaleY = 0 resolves to scaleX; area uses scaleX*scaleY*areaFactor.
        // ratioNumerator/ratioDenominator are the legacy same scale (scaleX = ratioNumerator
        // when scaleX still holds its default 1.0 and the ratio was changed).
        double scaleX = 1.0, scaleY = 0.0, scaleDenominator = 1.0, areaFactor = 1.0;
        double ratioNumerator = 1.0, ratioDenominator = 1.0;   // page units per measure unit
        std::string unit = "pt";
    };
    struct MeasurementInfo {
        int page = -1;
        MeasureKind kind = MeasureKind::Distance;
        std::string label;                                     // formatted measurement, e.g. "12.5 in"
        double value = 0.0;                                    // in `unit`
        std::string unit;
        AnnotRef ref;
    };
    AnnotRef addMeasurement(int page, const MeasureSpec& spec);
    std::vector<MeasurementInfo> measurements() const;
    std::string measurementsCsv() const;
    static double measureValue(MeasureKind kind, const std::vector<std::array<float, 2>>& points,
                               double ratioNumerator, double ratioDenominator);
    // Anisotropic reading: scaleX/scaleY per page unit, area multiplied by areaFactor.
    // Angle ignores scale; Radius/Diameter fit a circle to the points (Kasa fit) and
    // require scaleX == scaleY. Throws on too few points / mixed-axis radius.
    static double measureValueScaled(const MeasureSpec& spec);
    // Snap targets for the measure tool: glyph corners and midpoints from the text layer
    // plus annotation vertex/rect points, in page space. Empty when nothing is findable.
    std::vector<std::array<float, 2>> measureSnapTargets(int page) const;
    // Redaction safety audit: finds unapplied marks, and text fully covered by marks.
    struct RedactFinding {
        std::string kind;            // "unapplied-mark" | "covered-text" | "already-covered"
        int page = -1;
        std::array<float, 4> rect = { 0, 0, 0, 0 };
        std::string text;
    };
    std::vector<RedactFinding> auditRedactions() const;

    // =====================================================================================
    // Edit a PDF: content (pdfcraft edit; build 28)
    // =====================================================================================
    struct TextSpec {
        std::string font = "Helv";                             // Base-14 name or a resource name already used
        double size = 12.0;
        float color[3] = { 0, 0, 0 };
        float opacity = 1.0f;
        int align = 0;                                         // 0 left, 1 centre, 2 right (boxes)
    };
    // Text at a displayed point (the baseline's left end), one line.
    void addText(int page, float x, float y, const std::string& text, const TextSpec& spec);
    void addText(int page, float x, float y, const std::string& text) { addText(page, x, y, text, TextSpec{}); }
    // Wrapped text inside a displayed rect; returns the text that did not fit (\"\" when all did).
    std::string addTextBox(int page, const std::array<float, 4>& rect, const std::string& text, const TextSpec& spec);
    std::string addTextBox(int page, const std::array<float, 4>& rect, const std::string& text) { return addTextBox(page, rect, text, TextSpec{}); }
    // An image (encoded bytes MuPDF reads) placed into a displayed rect.
    void addImage(int page, const std::array<float, 4>& rect, const std::vector<uint8_t>& imageBytes, float opacity = 1.0f);
    // Replaces one structured-text line (by index from textLines) with new text: the old glyphs
    // are removed by a redaction and the new text set in the line's place at its size.
    void replaceTextLine(int page, int lineIndex, const std::string& newText);
    // Recolours every glyph inside a displayed rect (remove + rewrite at the new colour).
    int recolorText(int page, const std::array<float, 4>& rect, const float rgb[3]);
    // Images drawn on a page (displayed rects, drawing order) and their editing.
    struct ImagePlacement { int page = -1; int index = -1; float x0 = 0, y0 = 0, x1 = 0, y1 = 0; int width = 0, height = 0; };
    std::vector<ImagePlacement> imagePlacements(int page) const;
    void moveImage(int page, int index, const std::array<float, 4>& newRect);
    void deleteImage(int page, int index);
    // Header & footer / watermark / background / Bates: stamp layers tracked by a marker comment
    // in their own content stream, so update/remove only ever take PDFbin's own stamp.
    struct HeaderFooterSpec {
        std::string headerLeft, headerCenter, headerRight, footerLeft, footerCenter, footerRight;
        // Tokens: {page} {pages} {date} {time} {title} {filename}
        TextSpec text;
        float margin = 36.0f;
        std::vector<int> pages;                                // empty = all
    };
    void applyHeaderFooter(const HeaderFooterSpec& spec);
    void removeHeaderFooter();
    struct WatermarkSpec {
        std::string text;                                      // drawn diagonally when imageBytes empty
        std::vector<uint8_t> imageBytes;
        float opacity = 0.3f;
        double size = 48.0;                                    // text size, points
        float color[3] = { 0.75f, 0.75f, 0.75f };
        std::vector<int> pages;
    };
    void applyWatermark(const WatermarkSpec& spec);
    void removeWatermark();
    struct BackgroundSpec {
        float color[3] = { 1.0f, 1.0f, 1.0f };
        std::vector<uint8_t> imageBytes;                       // stretched over the page when set
        float opacity = 1.0f;
        std::vector<int> pages;
    };
    void applyBackground(const BackgroundSpec& spec);
    void removeBackground();
    struct BatesSpec {
        std::string prefix, suffix;
        int start = 1;
        int digits = 6;
        TextSpec text;
        std::vector<int> pages;
        bool bottomRight = true;
    };
    void applyBates(const BatesSpec& spec);
    void removeBates();
    // Links (pdfcraft edit links): an external URI, or an internal destination page (0-based,
    // -1 with `uri` for external). Rect is displayed points.
    void addLink(int page, const std::array<float, 4>& rect, const std::string& uri, int destPage = -1);
    void removeLinks(int page = -1);                           // -1 = every page
    int createLinksFromUrls();                                 // http/https/mailto found in the text
    struct ReplaceOutcome { int pagesChanged = 0; int replacements = 0; };
    ReplaceOutcome findAndReplace(const std::string& needle, const std::string& replacement,
                                  bool caseSensitive = false, bool wholeWords = false);

    // Reader extras used by several tools (pdfcraft engine document.rs).
    struct SearchEverywhere { int page = -1; SearchHit hit; };
    std::vector<SearchEverywhere> searchDocument(const std::string& needle, bool caseSensitive = false,
                                                 bool wholeWords = false, bool ignoreDiacritics = false) const;
    std::string pageText(int pageIndex) const;
    std::string documentText() const;
    struct WordCount { int pages = 0; int words = 0; int characters = 0; int lines = 0; };
    WordCount wordCount() const;
    static std::string stampMarker(const char* kind);          // internal, shared by stamp removals

    // =====================================================================================
    // JavaScript (pdfcraft js, on MuPDF's MuJS; build 28)
    // =====================================================================================
    bool javaScriptSupported() const;
    // Runs code in the document's JS context (the console). Returns the completion value's text.
    std::string executeJavaScript(const std::string& code);
    struct DocumentScript { std::string name, code; };
    std::vector<DocumentScript> documentScripts() const;
    void addDocumentScript(const std::string& name, const std::string& code);
    void deleteDocumentScript(const std::string& name);
    std::string executeDocumentScript(const std::string& name);

    // =====================================================================================
    // Export, optimize, compare (pdfcraft export / optimize / compare; build 28)
    // =====================================================================================
    std::vector<uint8_t> exportPageImage(int page, const std::string& format, int dpi = 200) const;  // png|jpeg
    struct NamedBytes { std::string name; std::vector<uint8_t> bytes; };
    std::vector<NamedBytes> exportAllImages() const;
    std::string exportText() const;
    std::string exportMarkdown() const;
    std::string exportRtf() const;
    // MuPDF's document writers: "docx", "odt", "xhtml", "html", "svg", "text", "ps".
    std::vector<uint8_t> exportViaWriter(const std::string& format) const;
    std::vector<uint8_t> exportPptx() const;                   // one slide per page (image + text)
    struct OptimizeResult { std::vector<uint8_t> bytes; int64_t before = 0, after = 0; int imagesRewritten = 0; };
    // Reduce/optimize: garbage-collect + recompress at save, images downsampled to `imageDpi`
    // (0 keeps them) and recompressed JPEG when that is smaller.
    OptimizeResult optimizePdf(int imageDpi = 150, bool downsample = true) const;
    struct SpaceEntry { int object = 0; int64_t bytes = 0; std::string kind; };
    std::vector<SpaceEntry> auditSpaceUsage() const;           // largest stream objects first
    struct CompareResult {
        int pagesA = 0, pagesB = 0, differingPages = 0;
        std::vector<int> differing;                            // 0-based page numbers in A
        std::vector<double> pixelDifference;                   // per differing page, % of pixels unlike
        std::vector<std::string> removedLines, addedLines;     // text diff, capped
    };
    CompareResult compareTo(const Document& other) const;
    // Imposition for print (pdfcraft print): n-up sheets / booklet spreads as new pages rendered
    // from the source pages (the print-production route).
    std::unique_ptr<Document> impose(int perSheet, bool booklet) const;

    // =====================================================================================
    // Standards & print production (pdfcraft preflight / print; build 28)
    // =====================================================================================
    struct PdfaIssue { std::string severity, rule, detail; int page = -1; };   // severity: error|warning
    struct PdfaReport {
        bool declared = false;
        int declaredPart = 0;
        std::string declaredConformance;
        std::vector<PdfaIssue> issues;
        int errors() const { int n = 0; for (const auto& i : issues) if (i.severity == "error") ++n; return n; }
        bool passes() const { return errors() == 0; }
    };
    PdfaReport checkPdfA(int part = 2, const std::string& conformance = "B") const;
    // Stamps the PDF/A identification and an OutputIntent (sRGB) so the verify above can pass
    // on the counts MuPDF can control; the caller saves the result to a new file.
    void convertToPdfA(int part = 2, const std::string& conformance = "B");
    // Deep PDF/A verification: the identification rules plus the document-wide object-graph
    // checks (metadata stream, title, language, actions, embedded files, device colour
    // spaces, annotation/widget appearance streams).
    PdfaReport verifyPdfA(int part = 2, const std::string& conformance = "B") const;
    struct PrinterMarksSpec {
        float margin = 36.0f;                                  // grown around every page
        bool cropMarks = true, registration = true, colourBars = true, infoText = true;
        std::vector<int> pages;
    };
    void addPrinterMarks(const PrinterMarksSpec& spec);
    void removePrinterMarks();
    int removePrinterMarkAnnots();
    // Converts a page's colours to CMYK (MuPDF's recolor pass). Returns pages converted.
    int convertColoursToCmyk(const std::vector<int>& pages = {});
    // The same recolor pass to Gray (numComp 1) or RGB (3); 4 is CMYK.
    int convertColours(int numComp, const std::vector<int>& pages = {});
    // Fix-hairlines parameters (build 49; pdfcraft's Hairlines): strokes narrower
    // than `narrowerThan` points (zero-width always) become `width` points.
    struct HairlinesSpec {
        double narrowerThan = 0.216;
        double width = 0.72;
        bool type3 = false;
        bool patterns = false;
    };
    // Strokes the spec would change (pagesHit: target pages among them); -1 invalid.
    int countHairlines(const HairlinesSpec& spec, const std::vector<int>& pages = {}, int* pagesHit = nullptr);
    int fixHairlines(const HairlinesSpec& spec, const std::vector<int>& pages = {});
    int fixHairlines(double minimumPt, const std::vector<int>& pages = {});
    struct PrintReadinessIssue { std::string detail; };
    std::vector<PrintReadinessIssue> printReadiness() const;

    // =====================================================================================
    // Accessibility (pdfcraft a11y; build 28)
    // =====================================================================================
    struct A11yIssue { std::string rule, severity, detail; int page = -1; };
    struct A11yReport { std::vector<A11yIssue> issues; };
    A11yReport checkAccessibility() const;
    int untaggedContentCount() const;                          // images + text lines outside the structure
    void autotagDocument();                                    // MarkInfo/Lang/title + image & field tags
    void tagFormFields();
    void setImageAltText(int page, int imageIndex, const std::string& altText);
    std::string imageAltText(int page, int imageIndex) const;
    struct TagEntry { std::string type; int page = -1; std::string title; int depth = 0; };
    std::vector<TagEntry> structureTree() const;
    // The Tags panel's edits (build 48): set one tag's /S type or /T title by its
    // index in structureTree()'s walk. False when the index or type is invalid.
    bool setTagType(int index, const std::string& type);
    bool setTagTitle(int index, const std::string& title);
    void setReadingOptions(const std::string& language, bool documentTitleShown);

    // =====================================================================================
    // Automation, XFA/PRC, updates (pdfcraft automation / xfa / prc / update; build 28)
    // =====================================================================================
    struct WizardStep { std::string tool, argument; };
    // Runs a wizard / batch script: one log line per step, failures reported not thrown.
    std::vector<std::string> runWizardSteps(const std::vector<WizardStep>& steps, const std::string& workDir);
    struct XfaInfo { bool present = false; std::string datasetsXml; std::vector<std::string> fieldNames;
                     std::vector<std::pair<std::string, int64_t>> packets; };   // (name, decoded bytes), build 50
    XfaInfo xfaInfo() const;
    // The decoded bytes of xfaInfo().packets[index]: false when the index is
    // out of range, the stream is unreadable, or it decodes past 256 MiB.
    bool xfaPacketData(int index, std::string& out) const;
    struct Annot3dInfo { int page = -1; std::string subtype, name, kind; int64_t streamBytes = 0;
                         double rect[4] = { 0, 0, 0, 0 }; bool hasRect = false; };
    std::vector<Annot3dInfo> annots3d() const;
    // The decoded U3D/PRC model bytes of annots3d()[index] (the stream its
    // /3DD names, 3DRef dictionaries followed; build 50): false when the index
    // is out of range, the stream is missing, its /Subtype is neither U3D nor
    // PRC, or it decodes past 256 MiB.
    bool extractModel3d(int index, std::string& bytes) const;
    // Parses a GitHub latest-release JSON body ("tag_name") - the platform half (HTTP fetch)
    // lives in the shell (WinINet) and pdfbin-cli (curl).
    static std::string latestVersionFromReleaseJson(const std::string& json);
    static bool versionIsNewer(const std::string& latest, const std::string& current);
    // MCP (Model Context Protocol) over stdio JSON-RPC, dispatched by pdfbin-cli `mcp`:
    // handles one request line and returns the response line ("" = notification handled).
    std::string mcpHandleRequest(const std::string& jsonLine) const;

    // The engine's handles (engine/impl.h), and the loaders the engine's own translation units
    // share (create.cpp, save.cpp, extract.cpp): not for the shell.
    struct Impl;
    void openBytes(const std::vector<uint8_t>& bytes, const std::string& password = {});
    // Takes over a document MuPDF built (a new pdf_document, a conversion): no file base, so it
    // is never saved incrementally; `unsaved` marks it as belonging nowhere yet. `handle` is an
    // fz_document* (opaque here: the shell never sees MuPDF types).
    void adopt(void* handle, bool unsaved);
private:
    // Whether a save with `options` appends to the file as opened (see saveTo).
    bool isIncrementalWrite(const SaveOptions& options) const;
    // The document written with `options`, garbage collection of 2-3 included (saveBytes).
    std::vector<uint8_t> writeBytes(const SaveOptions& options) const;
    std::unique_ptr<Impl> m_impl;
};

} // namespace pdfbin
