// PDFbin - bookmark editing (pdfcraft organize outline.rs): add, rename, move, delete, colour,
// style, page, open state; a generated tree nested by level (New Bookmarks from Structure / from
// Text Styles) and the import of a portable outline tree.
//
// The objects are addressed by number (0 = none): the outline root (/Outlines), items and the
// pages. Every edit runs inside one MuPDF operation (Document::runEdit) so it is one undo step
// and is abandoned whole when something fails. Nothing here recurses.
#include "engine/document.h"
#include "engine/organize.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace pdfbin {

using mupdf::guarded;
using mupdf::guardedIgnore;
using mupdf::PageRef;
using mupdf::STextRef;
using organize::addObject;
using organize::childrenOf;
using organize::fail;
using organize::isOpenItem;
using organize::joinPath;
using organize::namedDest;
using organize::outlineContainer;
using organize::outlineRootNum;
using organize::pageNumbers;
using organize::putOwned;
using organize::recount;
using organize::relink;
using organize::resolveBookmarkPath;
using organize::topLevelBookmarks;

namespace {

constexpr int LIST_DEPTH = 32;            // outline.rs LIST_DEPTH
void appendCodepoint(std::string& out, int cp);
int pageRotationOf(fz_context* ctx, pdf_document* doc, int page);
std::string collapseBlanks(const std::string& s);
int destPageNumber(fz_context* ctx, pdf_document* doc, pdf_obj* dest);
pdf_obj* explicitDest(fz_context* ctx, pdf_document* doc, pdf_obj* dest);
// One heading structure block MuPDF's structured text found on a page: the child-index path of
// its element from the structure root (the position in each parent's /K, as MuPDF numbers it)
// and the text under it.
struct HeadingText {
    std::vector<int> path;
    std::string text;
};
void collectHeadingTexts(fz_context* ctx, pdf_document* doc, int page, std::vector<HeadingText>& out);
constexpr size_t MAX_IMPORT_BOOKMARKS = 100000;

// Walk the outline in listing order: parents before their children, to `maxDepth` levels deep
// (pdfcraft `Visit::step`, `depth < max_depth` descends). `fn(num, path)` is called for every
// item that is a dictionary; a repeated item (a cycle) or a non-dictionary is skipped and does
// not count in the paths.
void walkOutline(fz_context* ctx, pdf_document* doc, int maxDepth, const std::function<void(int, const std::vector<int>&)>& fn)
{
    const int root = outlineRootNum(ctx, doc);
    if (!root)
        return;
    // One entry per open level: the next item to visit (0 = none) and how many were listed.
    struct Frame { int next; size_t listed; std::vector<int> path; };
    std::vector<Frame> stack;
    int enter = 0;
    std::vector<int> enterPath;
    {
        const std::vector<int> top = topLevelBookmarks(ctx, doc);
        enter = top.empty() ? 0 : top.front();
    }
    std::set<int> seen;
    while (enter || !stack.empty()) {
        if (enter) {
            stack.push_back(Frame{ enter, 0, enterPath });
            enter = 0;
            enterPath.clear();
        }
        const size_t depth = stack.size() - 1;
        Frame& level = stack.back();
        if (!level.next) {
            stack.pop_back();
            continue;
        }
        const int r = level.next;
        int after = 0;
        bool isDict = false;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* d = peekObj(c, doc, r);
            if (!pdf_is_dict(c, d))
                return;
            isDict = true;
            pdf_obj* n = pdf_dict_gets(c, d, "Next");
            after = n && pdf_is_indirect(c, n) ? pdf_to_num(c, n) : 0;
            if (static_cast<int>(depth) < maxDepth) {
                pdf_obj* f = pdf_dict_gets(c, d, "First");
                if (f && pdf_is_indirect(c, f))
                    enter = pdf_to_num(c, f);
            }
        });
        level.next = after;
        if (!seen.insert(r).second || !isDict) {
            enter = 0;
            continue;
        }
        std::vector<int> path = level.path;
        path.push_back(static_cast<int>(level.listed));
        ++level.listed;
        fn(r, path);
        if (enter)
            enterPath = path;                 // the children of `r` list under its path
    }
}

// The item's title (outline.rs `title_of`): a text string, or a name as UTF-8; NULs and
// surrounding blanks dropped.
std::string titleOf(fz_context* ctx, pdf_document* doc, int item)
{
    std::string out;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = peekObj(c, doc, item);
        if (!pdf_is_dict(c, d))
            return;
        pdf_obj* t = pdf_dict_gets(c, d, "Title");
        if (pdf_is_string(c, t))
            out = pdf_to_text_string(c, t);
        else if (pdf_is_name(c, t))
            out = pdf_to_name(c, t);
    });
    std::erase(out, '\0');
    const auto blank = [](char ch) { return static_cast<unsigned char>(ch) <= ' '; };
    while (!out.empty() && blank(out.back()))
        out.pop_back();
    size_t begin = 0;
    while (begin < out.size() && blank(out[begin]))
        ++begin;
    if (begin)
        out.erase(0, begin);
    return out;
}

// The item's destination (outline.rs `item_dest`): /Dest when it names a page, else /A /D of a
// GoTo action (or an action without /S).
pdf_obj* itemDest(fz_context* ctx, pdf_document* doc, int item)
{
    pdf_obj* dest = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = peekObj(c, doc, item);
        if (!pdf_is_dict(c, d))
            return;
        pdf_obj* own = explicitDest(c, doc, pdf_dict_gets(c, d, "Dest"));
        if (own && destPageNumber(c, doc, own) >= 0) {
            // /Dest when it names a page (a reference, or a name/string resolving to an explicit
            // destination whose first element is a page this document has).
            dest = own;
            return;
        }
        dest = nullptr;
        pdf_obj* a = pdf_resolve_indirect(c, pdf_dict_gets(c, d, "A"));
        if (!pdf_is_dict(c, a))
            return;
        pdf_obj* s = pdf_resolve_indirect(c, pdf_dict_gets(c, a, "S"));
        if (s && (!pdf_is_name(c, s) || std::strcmp(pdf_to_name(c, s), "GoTo")))
            return;
        dest = pdf_dict_gets(c, a, "D");
    });
    return explicitDest(ctx, doc, dest);
}

// The view an explicit destination array asks for (outline.rs `view_of_explicit`): its type
// name and up to four values after it, each a finite number or none (null, another kind of
// object, or not finite). `kind` is empty when the destination is not an array whose second
// element is a name.
struct DestView {
    std::string kind;
    std::optional<double> values[4];
    int count = 0;                                     // how many elements follow the type (<= 4)
};

DestView viewOfExplicit(fz_context* ctx, pdf_document* doc, pdf_obj* dest)
{
    DestView out;
    guarded(ctx, [&](fz_context* c) {
        for (int depth = 0; depth <= 8 && dest; ++depth) {
            dest = pdf_resolve_indirect(c, dest);
            if (pdf_is_name(c, dest) || pdf_is_string(c, dest)) {
                const std::string name = pdf_is_name(c, dest) ? pdf_to_name(c, dest) : pdf_to_text_string(c, dest);
                dest = namedDest(c, doc, name);
                continue;
            }
            if (pdf_is_dict(c, dest)) {
                dest = pdf_dict_get(c, dest, PDF_NAME(D));
                continue;
            }
            break;
        }
        if (!pdf_is_array(c, dest) || pdf_array_len(c, dest) < 2)
            return;
        pdf_obj* k = pdf_resolve_indirect(c, pdf_array_get(c, dest, 1));
        if (!pdf_is_name(c, k))
            return;
        out.kind = pdf_to_name(c, k);
        const int n = pdf_array_len(c, dest);
        for (int i = 2; i < n && out.count < 4; ++i) {
            pdf_obj* v = pdf_resolve_indirect(c, pdf_array_get(c, dest, i));
            if (pdf_is_number(c, v)) {
                const double d = pdf_to_real(c, v);
                if (std::isfinite(d))
                    out.values[out.count] = d;
            }
            ++out.count;
        }
    });
    return out;
}

// Where an XYZ destination puts the page in the window (nan = the reader keeps its position).
void xyzOf(const DestView& view, float& left, float& top)
{
    left = top = NAN;
    if (view.kind != "XYZ")
        return;
    if (view.count > 0 && view.values[0])
        left = static_cast<float>(*view.values[0]);
    if (view.count > 1 && view.values[1])
        top = static_cast<float>(*view.values[1]);
}

// The explicit destination array `dest` stands for (outline.rs `explicit_dest`): an array is
// itself, a dictionary its /D, a name or string the named destination (looked up at most four
// deep); null when there is none.
pdf_obj* explicitDest(fz_context* ctx, pdf_document* doc, pdf_obj* dest)
{
    pdf_obj* out = nullptr;
    guarded(ctx, [&](fz_context* c) {
        for (int depth = 0; depth <= 8 && dest; ++depth) {
            dest = pdf_resolve_indirect(c, dest);
            if (pdf_is_array(c, dest)) {
                out = dest;
                return;
            }
            if (pdf_is_name(c, dest) || pdf_is_string(c, dest)) {
                const std::string name = pdf_is_name(c, dest) ? pdf_to_name(c, dest) : pdf_to_text_string(c, dest);
                dest = namedDest(c, doc, name);
                continue;
            }
            if (pdf_is_dict(c, dest)) {
                dest = pdf_dict_get(c, dest, PDF_NAME(D));
                continue;
            }
            return;
        }
    });
    return out;
}

// A new dictionary object {Title (title)}; returns its number.
int newItem(fz_context* ctx, pdf_document* doc, const std::string& title)
{
    int num = 0;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = pdf_new_dict(c, doc, 4);
        pdf_dict_puts_drop(c, d, "Title", pdf_new_text_string(c, title.c_str()));
        num = addObject(c, doc, d);
        pdf_drop_obj(c, d);
    });
    return num;
}

// `/XYZ left top null` on page object `page` (outline.rs `go_to_at`): nan keeps the reader's
// position in that direction. Caller drops.
pdf_obj* goToAt(fz_context* ctx, pdf_document* doc, int page, double left, double top)
{
    pdf_obj* dest = nullptr;
    guarded(ctx, [&](fz_context* c) {
        dest = pdf_new_array(c, doc, 5);
        pdf_array_push_drop(c, dest, pdf_new_indirect(c, doc, page, 0));
        pdf_array_push_drop(c, dest, pdf_new_name(c, "XYZ"));
        pdf_array_push_drop(c, dest, std::isfinite(left) ? pdf_new_real(c, static_cast<float>(left)) : PDF_NULL);
        pdf_array_push_drop(c, dest, std::isfinite(top) ? pdf_new_real(c, static_cast<float>(top)) : PDF_NULL);
        pdf_array_push_drop(c, dest, PDF_NULL);
    });
    return dest;
}

// The object number of page `page` (0-based); throws pdfcraft's "page N does not exist".
int pageObjectAt(fz_context* ctx, pdf_document* doc, int page)
{
    const std::vector<int> pages = pageNumbers(ctx, doc);
    if (page < 0 || static_cast<size_t>(page) >= pages.size())
        fail("page " + std::to_string(static_cast<long long>(page) + 1) + " does not exist");
    return pages[static_cast<size_t>(page)];
}

// A destination on `page` at (`left`, `top`) (outline.rs `destination_at`); throws on a
// non-finite coordinate or a page the document lacks. Caller drops.
pdf_obj* destinationAt(fz_context* ctx, pdf_document* doc, int page, double left, double top)
{
    // nan means "left out" (the reader keeps its position); an infinity is refused.
    if (std::isinf(left) || std::isinf(top))
        fail("the position is not finite");
    return goToAt(ctx, doc, pageObjectAt(ctx, doc, page), left, top);
}

// Open `parent` (an item, not the root) so a bookmark just added or moved into it shows
// (outline.rs `show_children`): only the sign of /Count matters, recount() sets the value.
void showChildren(fz_context* ctx, pdf_document* doc, int parent, const std::vector<int>& parentPath)
{
    if (parentPath.empty())
        return;
    int count = 0;
    bool none = false;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = peekObj(c, doc, parent);
        pdf_obj* k = d ? pdf_dict_gets(c, d, "Count") : nullptr;
        if (!pdf_is_int(c, k)) {
            none = true;
            return;
        }
        count = pdf_to_int(c, k);
    });
    if (!none && count > 0)
        return;
    guarded(ctx, [&](fz_context* c) { putOwned(c, doc, parent, "Count", pdf_new_int(c, 1)); });
}

// The page a destination array's first element names (outline.rs `page_of_explicit`): a page
// reference, or a page number some producers write in a remote-style destination; -1.
int destPageNumber(fz_context* ctx, pdf_document* doc, pdf_obj* dest)
{
    int page = -1;
    const int64_t count = static_cast<int64_t>(pageNumbers(ctx, doc).size());
    guarded(ctx, [&](fz_context* c) {
        for (int depth = 0; depth <= 8 && dest; ++depth) {
            dest = pdf_resolve_indirect(c, dest);
            if (pdf_is_name(c, dest) || pdf_is_string(c, dest)) {
                const std::string name = pdf_is_name(c, dest) ? pdf_to_name(c, dest) : pdf_to_text_string(c, dest);
                dest = namedDest(c, doc, name);
                continue;
            }
            if (pdf_is_dict(c, dest)) {
                dest = pdf_dict_get(c, dest, PDF_NAME(D));
                continue;
            }
            break;
        }
        if (!pdf_is_array(c, dest) || pdf_array_len(c, dest) == 0)
            return;
        pdf_obj* first = pdf_array_get(c, dest, 0);
        if (pdf_is_indirect(c, first)) {
            page = pdf_lookup_page_number(c, doc, first);
            return;
        }
        if (pdf_is_int(c, first)) {
            const int64_t n = pdf_to_int64(c, first);
            if (n >= 0 && n < count)
                page = static_cast<int>(n);
        }
    });
    return page;
}

// A plain integer object; caller drops (or hands to putOwned).
pdf_obj* intObj(fz_context* ctx, int value)
{
    pdf_obj* out = nullptr;
    guarded(ctx, [&](fz_context* c) { out = pdf_new_int(c, value); });
    return out;
}


// ---- text styles (pdfcraft text_style_bookmarks.rs) -----------------------------------------

constexpr size_t MAX_TEXT_PAGES = 5000;         // the most pages read for styles
constexpr size_t MAX_BOOKMARKS = 10000;         // the most bookmarks made at once
constexpr size_t MAX_TITLE_CHARS = 300;         // the longest bookmark title kept, in characters
constexpr size_t SAMPLE_CHARS = 60;             // the longest sample shown for a style
constexpr size_t MAX_STYLES = 200;              // the most styles listed
constexpr double SIZE_TOLERANCE = 0.25;         // how far apart two sizes may be and still be one style

// Whether `a` is `b`'s style: sizes within a quarter point match.
bool styleMatches(const Document::TextStyle& a, const Document::TextStyle& b)
{
    return a.font == b.font && a.bold == b.bold && a.italic == b.italic
        && std::fabs(static_cast<double>(a.size) - b.size) <= SIZE_TOLERANCE;
}

// `name` without a subset tag: six capital letters and a `+` (9.9.2).
std::string withoutSubsetTag(const char* name)
{
    const std::string s = name ? name : "";
    const size_t plus = s.find('+');
    if (plus == 6 && s.size() > 7) {
        bool upper = true;
        for (int i = 0; i < 6; ++i)
            if (!(s[static_cast<size_t>(i)] >= 'A' && s[static_cast<size_t>(i)] <= 'Z'))
                upper = false;
        if (upper)
            return s.substr(7);
    }
    return s;
}

// Counts code points of a UTF-8 string (pdfcraft `chars().count()`), stopping at `limit`.
size_t countChars(const std::string& s, size_t limit)
{
    size_t n = 0;
    for (unsigned char ch : s) {
        if ((ch & 0xC0) != 0x80) {
            if (++n > limit)
                return n;
        }
    }
    return n;
}

// The first `limit` characters of `s` (whole code points).
std::string firstChars(const std::string& s, size_t limit)
{
    size_t n = 0, i = 0;
    while (i < s.size()) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
            if (n == limit)
                break;
            ++n;
        }
        ++i;
    }
    return s.substr(0, i);
}

// Whitespace runs collapsed to one space, blanks at the ends dropped (pdfcraft
// `split_whitespace().join(" ")`).
std::string collapseBlanks(const std::string& s)
{
    std::string out;
    bool pendingSpace = false;
    auto isSpace = [](unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; };
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (isSpace(c)) {
            if (!out.empty())
                pendingSpace = true;
            continue;
        }
        if (pendingSpace) {
            out += ' ';
            pendingSpace = false;
        }
        out += static_cast<char>(c);
    }
    return out;
}

// One line of text in reading order (pdfcraft `Line`): its page, text, style, its box as displayed
// (page space, y down) and the /XYZ anchor (user space) that puts its top as displayed at the top
// of the window.
struct TextLineInfo {
    int page = 0;
    std::string text;
    Document::TextStyle style;
    float top = 0, bottom = 0, left = 0, right = 0;    // page space (y down): top < bottom
    double anchorLeft = NAN, anchorTop = NAN;          // user space; nan = keep the reader's
};

// The text lines of the first MAX_TEXT_PAGES pages, each page's in reading order (down the page,
// then along each row from the left; rows compared at a tenth of a point), and how many pages'
// text was read. Whitespace-only text, or text whose size can't be read, is left out.
std::pair<std::vector<TextLineInfo>, size_t> readTextLines(fz_context* ctx, pdf_document* doc)
{
    std::vector<TextLineInfo> out;
    size_t read = 0;
    int count = 0;
    guarded(ctx, [&](fz_context* c) { count = pdf_count_pages(c, doc); });
    const int pages = std::min(count, static_cast<int>(MAX_TEXT_PAGES));
    for (int page = 0; page < pages; ++page) {
        // A page whose text can't be read (its content past the decode allowance, say) is
        // skipped and not counted.
        PageRef pageRef;
        STextRef textRef;
        fz_matrix ctm{};
        try {
            pdf_page* raw = nullptr;
            guarded(ctx, [&](fz_context* c) { raw = pdf_load_page(c, doc, page); });
            pageRef = PageRef(ctx, &raw->super);
            guarded(ctx, [&](fz_context* c) {
                fz_rect box{};
                pdf_page_transform(c, raw, &box, &ctm);
            });
            fz_stext_options options{};
            options.flags = FZ_STEXT_PRESERVE_LIGATURES | FZ_STEXT_PRESERVE_WHITESPACE;
            guarded(ctx, [&](fz_context* c) {
                fz_stext_page* text = fz_new_stext_page_from_page(c, &raw->super, &options);
                textRef = STextRef(ctx, text);
            });
        } catch (const std::exception&) {
            continue;
        }
        if (!pageRef || !textRef)
            continue;
        const fz_stext_page* text = textRef.get();
        ++read;
        const int rotation = pageRotationOf(ctx, doc, page);
        const fz_matrix inverse = fz_invert_matrix(ctm);
        std::vector<TextLineInfo> onPage;
        for (const fz_stext_block* b = text->first_block; b; b = b->next) {
            if (b->type != FZ_STEXT_BLOCK_TEXT)
                continue;
            for (const fz_stext_line* l = b->u.t.first_line; l; l = l->next) {
                std::string raw2;
                const fz_stext_char* first = l->first_char;
                float size = 0;
                bool bold = false, italic = false, any = false;
                std::string fontName;
                for (const fz_stext_char* ch = first; ch; ch = ch->next) {
                    appendCodepoint(raw2, ch->c);
                    if (!any) {
                        any = true;
                        size = ch->size;
                        bold = (ch->flags & FZ_STEXT_BOLD) != 0 || (ch->font && fz_font_is_bold(ctx, ch->font));
                        italic = ch->font && fz_font_is_italic(ctx, ch->font);
                        fontName = ch->font ? withoutSubsetTag(fz_font_name(ctx, ch->font)) : std::string();
                    }
                }
                const std::string textStr = collapseBlanks(raw2);
                const fz_rect r = l->bbox;
                if (textStr.empty() || !std::isfinite(size) || size <= 0.0f
                    || !std::isfinite(r.x0) || !std::isfinite(r.y0) || !std::isfinite(r.x1) || !std::isfinite(r.y1))
                    continue;
                TextLineInfo line;
                line.page = page;
                line.text = textStr;
                line.style.font = fontName;
                line.style.size = static_cast<float>(std::round(static_cast<double>(size) * 10.0) / 10.0);
                line.style.bold = bold;
                line.style.italic = italic;
                line.top = r.y0;
                line.bottom = r.y1;
                line.left = r.x0;
                line.right = r.x1;
                // The top of the line as displayed, in user space: the top edge's centre point
                // mapped back. Which coordinate of it the /XYZ needs depends on the rotation
                // (pdfcraft `displayed`): 0 and 180 take the user-space y, 90 and 270 the x.
                const fz_point user = fz_transform_point(fz_make_point((r.x0 + r.x1) * 0.5f, r.y0), inverse);
                if (rotation == 90 || rotation == 270)
                    line.anchorLeft = user.x;
                else
                    line.anchorTop = user.y;
                onPage.push_back(std::move(line));
            }
        }
        std::stable_sort(onPage.begin(), onPage.end(), [](const TextLineInfo& a, const TextLineInfo& b) {
            const double ta = std::round(static_cast<double>(a.top) * 10.0);
            const double tb = std::round(static_cast<double>(b.top) * 10.0);
            if (ta != tb)
                return ta < tb;
            return a.left < b.left;
        });
        for (auto& l : onPage)
            out.push_back(std::move(l));
    }
    return { std::move(out), read };
}

// The page's /Rotate (0, 90, 180, 270).
int pageRotationOf(fz_context* ctx, pdf_document* doc, int page)
{
    int rot = 0;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* obj = pdf_lookup_page_obj(c, doc, page);
        rot = obj ? pdf_dict_get_inheritable_int(c, obj, PDF_NAME(Rotate)) : 0;
    });
    return rot;
}

// Whether this line goes on with a heading whose last line is `above` (pdfcraft `Line::continues`):
// on the same page, on the next row down, close below it and under it. A line on the same row, or
// in another column, starts a heading of its own. (`top`/`bottom` are y-down here.)
bool lineContinues(const TextLineInfo& self, const TextLineInfo& above)
{
    const double size = self.style.size;
    const bool under = self.left < above.right && above.left < self.right;
    return self.page == above.page
        && self.top > above.top + size * 0.5              // self.top < above.top - size*0.5 (y up)
        && (self.top - above.bottom) < size * 0.6         // above.bottom - self.top < size*0.6
        && under;
}

// ---- structure (pdfcraft a11y headings.rs) --------------------------------------------------

constexpr size_t MAX_HEADINGS = 10000;
constexpr size_t MAX_VISITS = 1000000;
constexpr size_t MAX_STRUCT_DEPTH = 256;
constexpr size_t MAX_TITLE_STRUCT = 256;
constexpr size_t MAX_TITLE_SOURCE_BYTES = 32u << 20;

// The structure walker's state; the containers live here, not in the recursion.
struct StructWalker {
    fz_context* ctx;
    pdf_document* doc;
    pdf_obj* roleMap = nullptr;
    std::unordered_map<int, int> pageIndex;          // page object number -> index
    std::set<int> seen;
    size_t visits = 0;
    size_t titleLeft = MAX_TITLE_SOURCE_BYTES;
    bool declined = false;
    bool cut = false;
    bool full = false;
    // Per page: the text under each heading structure block MuPDF's structured text found, in
    // document order (what the element's marked content shows).
    std::map<int, std::vector<HeadingText>> headingTexts;
    std::map<int, std::vector<bool>> headingUsed;  // per page: which texts a heading took
    std::map<int, size_t> nextTextSlot;            // per page: headings met so far (the fallback order)
    std::vector<OutlineEntry> out;
};

// One code point as UTF-8 (document.cpp has the same for its text layer).
void appendCodepoint(std::string& out, int cp)
{
    if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        cp = 0xFFFD;
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Whether `k` may be visited (bounded depth and size, each object once). A depth or size limit
// only skips `k`, and is reported in `cut`.
bool structEnter(StructWalker& w, pdf_obj* k, size_t depth)
{
    ++w.visits;
    if (depth > MAX_STRUCT_DEPTH || w.visits > MAX_VISITS) {
        w.cut = true;
        return false;
    }
    if (w.full)
        return false;
    if (pdf_is_indirect(w.ctx, k)) {
        const int num = pdf_to_num(w.ctx, k);
        if (!w.seen.insert(num).second)
            return false;
    }
    return true;
}

// The dictionary of the element `k` (a reference or an inline dictionary) when it has /S, with
// its object number (0 when inline, which can't be referenced).
std::pair<int, pdf_obj*> elementOf(fz_context* ctx, pdf_document* /*doc*/, pdf_obj* k)
{
    pdf_obj* d = nullptr;
    if (pdf_is_indirect(ctx, k))
        d = pdf_resolve_indirect(ctx, k);
    else if (pdf_is_dict(ctx, k))
        d = k;
    if (!pdf_is_dict(ctx, d) || !pdf_dict_gets(ctx, d, "S"))
        return { 0, nullptr };
    return { pdf_is_indirect(ctx, k) ? pdf_to_num(ctx, k) : 0, d };
}

// The text of a string object as UTF-8 (pdfcraft `PdfString::to_text`): MuPDF's
// pdf_to_text_string decodes PDFDocEncoding / UTF-16BE with BOM as the spec says.
std::string stringText(fz_context* ctx, pdf_obj* s)
{
    return s && pdf_is_string(ctx, s) ? pdf_to_text_string(ctx, s) : std::string();
}

// The non-blank text of the string `key` holds (pdfcraft `Walker::attr`), charged against the
// title allowance by the longer of its raw and decoded size; a string whose worst case does not
// fit is never decoded and marks the heading as declined.
std::optional<std::string> structAttr(StructWalker& w, pdf_obj* d, const char* key)
{
    pdf_obj* o = pdf_dict_gets(w.ctx, d, key);
    if (!o)
        return std::nullopt;
    o = pdf_resolve_indirect(w.ctx, o);
    if (!pdf_is_string(w.ctx, o))
        return std::nullopt;
    const size_t raw = static_cast<size_t>(pdf_to_str_len(w.ctx, o));
    if (raw > w.titleLeft / 3) {
        w.declined = true;
        return std::nullopt;
    }
    const std::string text = pdf_to_text_string(w.ctx, o);
    w.titleLeft -= std::max(text.size(), raw);
    std::string collapsed = collapseBlanks(text);
    if (collapsed.empty())
        return std::nullopt;
    return collapsed;
}

// The marked content under `k`: (page object number or 0, MCID) pairs in order.
void structMarks(StructWalker& w, pdf_obj* k, int pg, size_t depth, std::vector<std::pair<int, int64_t>>& out)
{
    if (!structEnter(w, k, depth))
        return;
    fz_context* ctx = w.ctx;
    if (pdf_is_int(ctx, k)) {
        out.emplace_back(pg, pdf_to_int64(ctx, k));
        return;
    }
    if (pdf_is_array(ctx, k)) {
        const int n = pdf_array_len(ctx, k);
        for (int i = 0; i < n; ++i)
            structMarks(w, pdf_array_get(ctx, k, i), pg, depth + 1, out);
        return;
    }
    if (pdf_is_dict(ctx, k) || pdf_is_indirect(ctx, k)) {
        pdf_obj* m = pdf_resolve_indirect(ctx, k);
        if (!pdf_is_dict(ctx, m))
            return;
        pdf_obj* ty = pdf_dict_gets(ctx, m, "Type");
        if (ty && pdf_is_name(ctx, ty) && !std::strcmp(pdf_to_name(ctx, ty), "MCR")) {
            pdf_obj* n = pdf_dict_gets(ctx, m, "MCID");
            if (pdf_is_int(ctx, n)) {
                pdf_obj* p = pdf_dict_gets(ctx, m, "Pg");
                const int pnum = p && pdf_is_indirect(ctx, p) ? pdf_to_num(ctx, p) : pg;
                out.emplace_back(pnum, pdf_to_int64(ctx, n));
            }
            return;
        }
        if (!pdf_dict_gets(ctx, m, "S"))
            return;
        pdf_obj* kids = pdf_dict_gets(ctx, m, "K");
        if (!kids)
            return;
        pdf_obj* p = pdf_dict_gets(ctx, m, "Pg");
        const int pnum = p && pdf_is_indirect(ctx, p) ? pdf_to_num(ctx, p) : pg;
        structMarks(w, kids, pnum, depth + 1, out);
    }
}

// The standard structure type of an element's /S through the /RoleMap (pdfcraft a11y `standard`):
// up to twelve hops, stopping at a standard type (MuPDF's `pdf_structure_type` knows them) or
// when the map has no other name for it.
std::string standardRole(fz_context* ctx, pdf_obj* roleMap, pdf_obj* d)
{
    pdf_obj* s = pdf_resolve_indirect(ctx, pdf_dict_gets(ctx, d, "S"));
    if (!pdf_is_name(ctx, s))
        return {};
    std::string name = pdf_to_name(ctx, s);
    for (int hops = 0; hops < 12; ++hops) {
        bool standard = false;
        pdf_obj* mapped = nullptr;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* tag = pdf_new_name(c, name.c_str());
            fz_try(c)
            {
                standard = pdf_structure_type(c, nullptr, tag) != FZ_STRUCTURE_INVALID;
                if (!standard)
                    mapped = pdf_resolve_indirect(c, pdf_dict_get(c, roleMap, tag));
            }
            fz_always(c)
            {
                pdf_drop_obj(c, tag);
            }
            fz_catch(c)
            {
                fz_rethrow(c);
            }
        });
        if (standard || !pdf_is_name(ctx, mapped))
            break;
        const std::string next = pdf_to_name(ctx, mapped);
        if (next == name)
            break;
        name = next;
    }
    return name;
}

// The heading element `d`: its page, and its title from /ActualText, else the text its marked
// content shows (as MuPDF's structured text found it on the page, in order), else /Alt, else /T.
void structHeading(StructWalker& w, int element, pdf_obj* d, int pg, int level, size_t depth, const std::vector<int>& path)
{
    std::vector<std::pair<int, int64_t>> marks;
    pdf_obj* kids = pdf_dict_gets(w.ctx, d, "K");
    if (kids)
        structMarks(w, kids, pg, depth + 1, marks);
    int pageNum = -1;
    if (pg) {
        auto it = w.pageIndex.find(pg);
        if (it != w.pageIndex.end())
            pageNum = it->second;
    }
    if (pageNum < 0) {
        for (const auto& m : marks) {
            if (!m.first)
                continue;
            auto it = w.pageIndex.find(m.first);
            if (it != w.pageIndex.end()) {
                pageNum = it->second;
                break;
            }
        }
    }
    if (pageNum < 0)
        return;
    w.declined = false;
    std::optional<std::string> title = structAttr(w, d, "ActualText");
    if (!title) {
        // The marked text, as MuPDF's structured text found it on the page: the heading block
        // whose element has this element's child-index path, else the next one in order (a
        // packet whose parent tree disagrees with /K). The page's text is read once, the first
        // time a heading on it needs it.
        if (!w.headingTexts.count(pageNum)) {
            collectHeadingTexts(w.ctx, w.doc, pageNum, w.headingTexts[pageNum]);
            w.headingUsed[pageNum].assign(w.headingTexts[pageNum].size(), false);
        }
        auto& texts = w.headingTexts[pageNum];
        auto& used = w.headingUsed[pageNum];
        std::optional<std::string> marked;
        for (size_t i = 0; i < texts.size(); ++i) {
            if (!used[i] && texts[i].path == path) {
                used[i] = true;
                marked = texts[i].text;
                break;
            }
        }
        if (!marked) {
            size_t& slot = w.nextTextSlot[pageNum];
            while (slot < texts.size() && used[slot])
                ++slot;
            if (slot < texts.size()) {
                used[slot] = true;
                marked = texts[slot].text;
            }
        }
        if (marked)
            title = marked;
        else {
            title = structAttr(w, d, "Alt");
            if (!title)
                title = structAttr(w, d, "T");
        }
    }
    if (!title) {
        // A title the allowance turned away is a heading left out, not one without text.
        w.cut = w.cut || w.declined;
        return;
    }
    std::string t = firstChars(*title, MAX_TITLE_STRUCT);
    OutlineEntry e;
    e.depth = std::max(level - 1, 0);
    e.title = t;
    e.page = pageNum;
    e.element = element;
    e.left = NAN;
    e.top = NAN;
    w.out.push_back(std::move(e));
}

// The element tree (pdfcraft `Walker::walk`): headings become entries; Sect/Part/Art deepen a
// plain H's level; everything else is walked into.
void structWalk(StructWalker& w, pdf_obj* k, int pg, int sections, size_t depth, const std::vector<int>& path)
{
    if (!structEnter(w, k, depth))
        return;
    fz_context* ctx = w.ctx;
    if (pdf_is_array(ctx, k)) {
        const int n = pdf_array_len(ctx, k);
        for (int i = 0; i < n; ++i) {
            std::vector<int> child = path;
            child.push_back(i);
            structWalk(w, pdf_array_get(ctx, k, i), pg, sections, depth + 1, child);
        }
        return;
    }
    const auto [element, d] = elementOf(ctx, w.doc, k);
    if (!d)
        return;
    pdf_obj* p = pdf_dict_gets(ctx, d, "Pg");
    if (p && pdf_is_indirect(ctx, p))
        pg = pdf_to_num(ctx, p);
    const std::string ty = standardRole(ctx, w.roleMap, d);
    int level = 0;
    if (ty.size() == 2 && ty[0] == 'H' && ty[1] >= '1' && ty[1] <= '6')
        level = ty[1] - '0';
    else if (ty == "H")
        level = std::max(sections, 1);
    if (level) {
        if (w.out.size() >= MAX_HEADINGS) {
            w.cut = true;
            w.full = true;
            return;
        }
        structHeading(w, element, d, pg, static_cast<int>(level), depth, path);
        return;
    }
    if (ty == "Sect" || ty == "Part" || ty == "Art")
        ++sections;
    pdf_obj* kids = pdf_dict_gets(ctx, d, "K");
    if (kids) {
        // A single child (K not an array) sits at index 0 (MuPDF `get_struct_index`).
        std::vector<int> child = path;
        child.push_back(0);
        structWalk(w, kids, pg, sections, depth + 1, child);
    }
}

// The heading structure blocks of `page` with their text (MuPDF's structured text with the
// structure collected: the blocks in a struct block's range are its content, nested elements'
// included, as the element's /K holds the inner element), in content order. The page's blocks form
// one chain in which each struct block's children are the range first_block..last_block.
void collectHeadingTexts(fz_context* ctx, pdf_document* doc, int page, std::vector<HeadingText>& out)
{
    // A page whose text can't be read has no heading text.
    PageRef pageRef;
    STextRef textRef;
    try {
        pdf_page* raw = nullptr;
        guarded(ctx, [&](fz_context* c) { raw = pdf_load_page(c, doc, page); });
        pageRef = PageRef(ctx, &raw->super);
        fz_stext_options options{};
        options.flags = FZ_STEXT_PRESERVE_LIGATURES | FZ_STEXT_COLLECT_STRUCTURE;
        guarded(ctx, [&](fz_context* c) {
            fz_stext_page* text = fz_new_stext_page_from_page(c, &raw->super, &options);
            textRef = STextRef(ctx, text);
        });
    } catch (const std::exception&) {
        return;
    }
    if (!textRef)
        return;
    const fz_stext_page* text = textRef.get();
    const auto isHeading = [](const fz_stext_struct* s) {
        return s && (s->standard == FZ_STRUCTURE_H || (s->standard >= FZ_STRUCTURE_H1 && s->standard <= FZ_STRUCTURE_H6));
    };
    // The blocks of a struct's range (first_block..last_block) form a chain; a nested struct
    // block in it has its own range, the segment of the chain after it. Each struct block is
    // met once, in its parent's chain; its text is every text block of its range, nested
    // content included (as the element's /K holds the inner element).
    std::function<void(const fz_stext_block*, const fz_stext_block*, size_t)> walk = [&](const fz_stext_block* first, const fz_stext_block* last, size_t depth) {
        if (depth > 256)
            return;
        for (const fz_stext_block* b = first; b; b = b->next) {
            if (b->type == FZ_STEXT_BLOCK_STRUCT && b->u.s.down) {
                const fz_stext_struct* str = b->u.s.down;
                if (str->first_block)
                    walk(str->first_block, str->last_block, depth + 1);
                if (!isHeading(str))
                    continue;
                std::string gathered;
                for (const fz_stext_block* t = str->first_block; t; t = t->next) {
                    if (t->type == FZ_STEXT_BLOCK_TEXT) {
                        for (const fz_stext_line* l = t->u.t.first_line; l; l = l->next)
                            for (const fz_stext_char* ch = l->first_char; ch; ch = ch->next)
                                appendCodepoint(gathered, ch->c);
                        gathered += ' ';
                    }
                    if (t == str->last_block)
                        break;
                }
                HeadingText h;
                h.text = collapseBlanks(gathered);
                // The element's path: its index, then each ancestor's (through the parent structs).
                for (const fz_stext_struct* s = str; s; s = s->parent) {
                    if (!s->up)
                        break;
                    h.path.push_back(s->up->u.s.index);
                }
                std::reverse(h.path.begin(), h.path.end());
                if (!h.text.empty())
                    out.push_back(std::move(h));
            }
            if (b == last)
                break;
        }
    };
    walk(text->first_block, nullptr, 0);
}

// ---- portable outline (pdfcraft outline_io.rs) ---------------------------------------------

// The destination types (Table 149) and how many numbers follow each.
const struct { const char* kind; size_t arity; } VIEWS[] = {
    { "XYZ", 3 }, { "Fit", 0 }, { "FitH", 1 }, { "FitV", 1 }, { "FitR", 4 }, { "FitB", 0 }, { "FitBH", 1 }, { "FitBV", 1 },
};

// How many values a view of destination type `kind` takes, or -1 for a type that is not one of them.
int viewArity(const std::string& kind)
{
    for (const auto& v : VIEWS)
        if (kind == v.kind)
            return static_cast<int>(v.arity);
    return -1;
}

// A destination's view as `importBookmarks` takes it: a known type with exactly its number of
// values (extra ones dropped, missing ones nan). An unknown type, or a FitR missing one of its
// four values (the rectangle can't be kept), gives none.
std::optional<std::pair<std::string, std::vector<double>>> portableView(const std::string& kind, std::vector<double> values)
{
    const int arity = viewArity(kind);
    if (arity < 0)
        return std::nullopt;
    values.resize(static_cast<size_t>(arity), NAN);
    if (kind == "FitR") {
        for (double v : values)
            if (!std::isfinite(v))
                return std::nullopt;
    }
    return std::make_pair(kind, std::move(values));
}

// A known type with its number of values, each finite; /FitR needs all four.
bool viewIsValid(const std::string& kind, const std::vector<double>& values)
{
    if (viewArity(kind) != static_cast<int>(values.size()))
        return false;
    for (double v : values)
        if (!std::isfinite(v))
            return false;
    return true;
}

// The nodes of `nodes` whose page `pageCount` pages don't have, as paths into `nodes` (0-based
// child indices), in tree order. `importBookmarks` keeps these without a destination.
void collectUnmapped(const std::vector<Document::PortableOutline>& nodes, int pageCount, std::vector<int>& path, std::vector<std::vector<int>>& out)
{
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        path.push_back(static_cast<int>(i));
        if (node.page >= pageCount)
            out.push_back(path);
        collectUnmapped(node.children, pageCount, path, out);
        path.pop_back();
    }
}

// Call `fn` with each node's path and the node, parents first. Iterative.
void visitNodes(const std::vector<Document::PortableOutline>& nodes, const std::function<void(const std::vector<int>&, const Document::PortableOutline&)>& fn)
{
    struct Frame { const std::vector<Document::PortableOutline>* list; size_t next; };
    std::vector<Frame> stack{ Frame{ &nodes, 0 } };
    std::vector<int> path;
    while (!stack.empty()) {
        Frame& level = stack.back();
        if (level.next >= level.list->size()) {
            stack.pop_back();
            continue;
        }
        const auto& node = (*level.list)[level.next++];
        path.resize(std::min(path.size(), stack.size() - 1));
        path.push_back(static_cast<int>(level.next - 1));
        fn(path, node);
        if (!node.children.empty())
            stack.push_back(Frame{ &node.children, 0 });
    }
}

// Check every node before anything is written: depth (counting the `base` levels above the
// tree), count, colour and view.
void checkNodes(const std::vector<Document::PortableOutline>& nodes, size_t base)
{
    std::optional<std::string> problem;
    size_t count = 0;
    bool tooMany = false;
    visitNodes(nodes, [&](const std::vector<int>& path, const Document::PortableOutline& node) {
        if (++count > MAX_IMPORT_BOOKMARKS) {
            tooMany = true;
            return;
        }
        if (problem)
            return;
        if (base + path.size() > static_cast<size_t>(LIST_DEPTH) + 1) {
            problem = "bookmarks may not nest deeper than " + std::to_string(LIST_DEPTH + 1) + " levels";
            return;
        }
        if (node.hasColor) {
            for (int i = 0; i < 3; ++i)
                if (!(node.color[i] >= 0.0f && node.color[i] <= 1.0f)) {
                    problem = "a bookmark colour component is outside 0 to 1";
                    return;
                }
        }
        if (node.view && !viewIsValid(*node.view, node.viewValues))
            problem = "bookmark " + joinPath(path) + " has an unknown destination type";
    });
    if (tooMany)
        fail("the outline has more than " + std::to_string(MAX_IMPORT_BOOKMARKS) + " bookmarks");
    if (problem)
        fail(*problem);
}

// The item's own entries (outline_io `item_dict`); the links and /Count's value come from
// relink() and recount() (only the sign of the /Count written here matters: it keeps the open
// state). Returns the new item's object number.
int writeItem(fz_context* ctx, pdf_document* doc, const Document::PortableOutline& node, const std::vector<int>& pages)
{
    int num = 0;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = pdf_new_dict(c, doc, 6);
        pdf_dict_puts_drop(c, d, "Title", pdf_new_text_string(c, node.title.c_str()));
        if (node.page >= 0 && static_cast<size_t>(node.page) < pages.size()) {
            const std::string kind = node.view ? *node.view : "XYZ";
            std::vector<double> values = node.view ? node.viewValues : std::vector<double>{ NAN, NAN, NAN };
            if (auto p = portableView(kind, values))
                values = p->second;
            pdf_obj* dest = pdf_new_array(c, doc, 2 + static_cast<int>(values.size()));
            pdf_array_push_drop(c, dest, pdf_new_indirect(c, doc, pages[static_cast<size_t>(node.page)], 0));
            pdf_array_push_drop(c, dest, pdf_new_name(c, kind.c_str()));
            for (double v : values)
                pdf_array_push_drop(c, dest, std::isfinite(v) ? pdf_new_real(c, static_cast<float>(v)) : PDF_NULL);
            pdf_dict_puts_drop(c, d, "Dest", dest);
        }
        if (node.hasColor && !(node.color[0] == 0 && node.color[1] == 0 && node.color[2] == 0)) {
            pdf_obj* arr = pdf_new_array(c, doc, 3);
            for (int i = 0; i < 3; ++i)
                pdf_array_push_drop(c, arr, pdf_new_real(c, node.color[i]));
            pdf_dict_puts_drop(c, d, "C", arr);
        }
        const int flags = (node.italic ? 1 : 0) | (node.bold ? 2 : 0);
        if (flags)
            pdf_dict_puts_drop(c, d, "F", pdf_new_int(c, flags));
        if (!node.children.empty())
            pdf_dict_puts_drop(c, d, "Count", pdf_new_int(c, node.open ? 1 : -1));
        num = addObject(c, doc, d);
        pdf_drop_obj(c, d);
    });
    return num;
}

// Add one item per node, linked under each other, and return the top-level items in order.
std::vector<int> writeNodes(fz_context* ctx, pdf_document* doc, const std::vector<int>& pages, const std::vector<Document::PortableOutline>& nodes)
{
    // Each written item with its children's items once they are written.
    std::vector<std::pair<int, std::vector<int>>> written;
    std::vector<int> top;
    // (the nodes of one level, the next to write, the index in `written` of their parent)
    struct Frame { const std::vector<Document::PortableOutline>* list; size_t next; int parent; };
    std::vector<Frame> stack{ Frame{ &nodes, 0, -1 } };
    while (!stack.empty()) {
        Frame& level = stack.back();
        if (level.next >= level.list->size()) {
            stack.pop_back();
            continue;
        }
        const auto& node = (*level.list)[level.next++];
        const int item = writeItem(ctx, doc, node, pages);
        if (level.parent >= 0)
            written[static_cast<size_t>(level.parent)].second.push_back(item);
        else
            top.push_back(item);
        const int me = static_cast<int>(written.size());
        written.emplace_back(item, std::vector<int>{});
        if (!node.children.empty())
            stack.push_back(Frame{ &node.children, 0, me });
    }
    for (const auto& [item, kids] : written)
        relink(ctx, doc, item, kids);
    return top;
}

// The view of an explicit destination as a portable view, when it names a known type.
std::optional<std::pair<std::string, std::vector<double>>> portableViewOf(fz_context* ctx, pdf_document* doc, pdf_obj* dest)
{
    const DestView v = viewOfExplicit(ctx, doc, dest);
    if (v.kind.empty())
        return std::nullopt;
    std::vector<double> values(static_cast<size_t>(v.count), NAN);
    for (int i = 0; i < v.count; ++i)
        if (v.values[i])
            values[static_cast<size_t>(i)] = *v.values[i];
    return portableView(v.kind, std::move(values));
}

// The bookmark at `path` (if any) has children: a /First entry.
bool hasChildren(fz_context* ctx, pdf_document* doc, int item)
{
    bool has = false;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = peekObj(c, doc, item);
        has = d && pdf_is_dict(c, d) && pdf_dict_gets(c, d, "First") != nullptr;
    });
    return has;
}

} // namespace

// =========================================================================================
// Document members: the bookmark list and the single-bookmark edits
// =========================================================================================

// Whether `s` is blank (only whitespace): pdfcraft `title.trim().is_empty()`.
bool isBlank(const std::string& s)
{
    for (unsigned char ch : s)
        if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r' && ch != '\f' && ch != '\v' && ch != 0xc2 && ch != 0xa0)
            return false;
    return true;
}

namespace {

// Every bookmark in listing order with its object number, to `maxDepth` levels deep (pdfcraft
// `describe` for each item `Visit` yields).
void listBookmarks(fz_context* ctx, pdf_document* doc, int maxDepth, std::vector<std::pair<int, Bookmark>>& out)
{
    walkOutline(ctx, doc, maxDepth, [&](int num, const std::vector<int>& path) {
        Bookmark b;
        b.path = path;
        b.title = titleOf(ctx, doc, num);
        b.open = isOpenItem(ctx, doc, num);
        pdf_obj* dest = itemDest(ctx, doc, num);
        if (dest) {
            b.page = destPageNumber(ctx, doc, dest);
            // The view only counts when the destination names a page (outline.rs `describe`).
            if (b.page >= 0)
                xyzOf(viewOfExplicit(ctx, doc, dest), b.left, b.top);
        }
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* d = peekObj(c, doc, num);
            if (!pdf_is_dict(c, d))
                return;
            pdf_obj* col = pdf_resolve_indirect(c, pdf_dict_gets(c, d, "C"));
            if (pdf_is_array(c, col) && pdf_array_len(c, col) == 3) {
                float rgb[3] = { 0, 0, 0 };
                bool ok = true;
                for (int i = 0; i < 3; ++i) {
                    pdf_obj* v = pdf_resolve_indirect(c, pdf_array_get(c, col, i));
                    if (!pdf_is_number(c, v)) { ok = false; break; }
                    rgb[i] = std::clamp(static_cast<float>(pdf_to_real(c, v)), 0.0f, 1.0f);
                }
                if (ok && !(rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 0)) {
                    b.hasColor = true;
                    std::memcpy(b.color, rgb, sizeof rgb);
                }
            }
            pdf_obj* f = pdf_resolve_indirect(c, pdf_dict_gets(c, d, "F"));
            if (pdf_is_int(c, f)) {
                const int flags = pdf_to_int(c, f);
                b.italic = (flags & 1) != 0;
                b.bold = (flags & 2) != 0;
            }
        });
        b.childCount = static_cast<int>(childrenOf(ctx, doc, num).size());
        out.emplace_back(num, std::move(b));
    });
}

} // namespace

std::vector<Bookmark> Document::bookmarks() const
{
    std::vector<Bookmark> out;
    if (!isOpen())
        return out;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    std::vector<std::pair<int, Bookmark>> all;
    listBookmarks(ctx, doc, LIST_DEPTH, all);
    for (auto& [num, b] : all)
        out.push_back(std::move(b));
    return out;
}

std::vector<int> Document::addBookmark(const std::vector<int>& parent, int index, const std::string& title, int page, double left, double top)
{
    std::vector<int> result;
    runEdit("Add bookmark", Right::Assemble, [&] {
        if (isBlank(title))
            fail("the title is empty");
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        pdf_obj* dest = destinationAt(ctx, doc, page, left, top);
        const int holder = parent.empty() ? outlineContainer(ctx, doc) : resolveBookmarkPath(ctx, doc, parent).first;
        std::vector<int> kids = childrenOf(ctx, doc, holder);
        const int item = newItem(ctx, doc, title);
        putOwned(ctx, doc, item, "Dest", dest);
        const int at = std::clamp(index, 0, static_cast<int>(kids.size()));
        kids.insert(kids.begin() + at, item);
        relink(ctx, doc, holder, kids);
        showChildren(ctx, doc, holder, parent);
        recount(ctx, doc);
        result = parent;
        result.push_back(at);
    });
    return result;
}

void Document::renameBookmark(const std::vector<int>& path, const std::string& title)
{
    runEdit("Rename bookmark", Right::Assemble, [&] {
        if (isBlank(title))
            fail("the title is empty");
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const int item = resolveBookmarkPath(ctx, doc, path).first;
        guarded(ctx, [&](fz_context* c) { putOwned(c, doc, item, "Title", pdf_new_text_string(c, title.c_str())); });
    });
}

void Document::deleteBookmark(const std::vector<int>& path)
{
    runEdit("Delete bookmark", Right::Assemble, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const auto [item, parent] = resolveBookmarkPath(ctx, doc, path);
        std::vector<int> kids = childrenOf(ctx, doc, parent);
        std::erase(kids, item);
        relink(ctx, doc, parent, kids);
        recount(ctx, doc);
    });
}

std::vector<int> Document::moveBookmark(const std::vector<int>& from, const std::vector<int>& toParent, int index)
{
    std::vector<int> result;
    runEdit("Move bookmark", Right::Assemble, [&] {
        // `to_parent.starts_with(from)`: the bookmark would become its own ancestor.
        if (toParent.size() >= from.size() && std::equal(from.begin(), from.end(), toParent.begin()))
            fail("a bookmark can't be moved under itself");
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const auto [item, oldParent] = resolveBookmarkPath(ctx, doc, from);
        // Validate the target before touching the old parent, so an error leaves the outline intact.
        const int parent = toParent.empty() ? outlineContainer(ctx, doc) : resolveBookmarkPath(ctx, doc, toParent).first;
        std::vector<int> old = childrenOf(ctx, doc, oldParent);
        std::erase(old, item);
        relink(ctx, doc, oldParent, old);
        // Removing `from` shifts its later siblings: adjust a target path that runs through them.
        std::vector<int> target = toParent;
        const size_t depth = from.size() - 1;
        if (target.size() > depth && std::equal(from.begin(), from.begin() + static_cast<std::ptrdiff_t>(depth), target.begin())
            && target[depth] > from[depth]) {
            --target[depth];
        }
        std::vector<int> kids = childrenOf(ctx, doc, parent);
        const int at = std::clamp(index, 0, static_cast<int>(kids.size()));
        kids.insert(kids.begin() + at, item);
        relink(ctx, doc, parent, kids);
        if (parent != oldParent)
            showChildren(ctx, doc, parent, target);
        recount(ctx, doc);
        target.push_back(at);
        result = target;
    });
    return result;
}

void Document::setBookmarkPage(const std::vector<int>& path, int page)
{
    runEdit("Set bookmark page", Right::Assemble, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        pdf_obj* dest = destinationAt(ctx, doc, page, NAN, NAN);
        const int item = resolveBookmarkPath(ctx, doc, path).first;
        putOwned(ctx, doc, item, "Dest", dest);
        // `/Dest` and `/A` must not both be present (12.3.3).
        putOwned(ctx, doc, item, "A", nullptr);
    });
}

void Document::setBookmarkColor(const std::vector<int>& path, bool has, const float rgb[3])
{
    runEdit("Set bookmark colour", Right::Assemble, [&] {
        if (has)
            for (int i = 0; i < 3; ++i)
                if (!(rgb[i] >= 0.0f && rgb[i] <= 1.0f))
                    fail("a colour component is outside 0 to 1");
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const int item = resolveBookmarkPath(ctx, doc, path).first;
        if (!has || (rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 0)) {
            putOwned(ctx, doc, item, "C", nullptr);
            return;
        }
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* arr = pdf_new_array(c, doc, 3);
            for (int i = 0; i < 3; ++i)
                pdf_array_push_drop(c, arr, pdf_new_real(c, rgb[i]));
            putOwned(c, doc, item, "C", arr);
        });
    });
}

void Document::setBookmarkStyle(const std::vector<int>& path, const std::optional<bool>& bold, const std::optional<bool>& italic)
{
    runEdit("Set bookmark style", Right::Assemble, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const int item = resolveBookmarkPath(ctx, doc, path).first;
        int old = 0;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* d = peekObj(c, doc, item);
            pdf_obj* f = d ? pdf_resolve_indirect(c, pdf_dict_gets(c, d, "F")) : nullptr;
            if (pdf_is_int(c, f))
                old = pdf_to_int(c, f);
        });
        int flags = old;
        if (italic.has_value())
            flags = *italic ? (flags | 1) : (flags & ~1);
        if (bold.has_value())
            flags = *bold ? (flags | 2) : (flags & ~2);
        putOwned(ctx, doc, item, "F", flags ? intObj(ctx, flags) : nullptr);
    });
}

void Document::setBookmarkOpen(const std::vector<int>& path, bool open)
{
    runEdit("Expand or collapse bookmark", Right::Assemble, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const int item = resolveBookmarkPath(ctx, doc, path).first;
        int count = 0;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* d = peekObj(c, doc, item);
            pdf_obj* k = d ? pdf_dict_gets(c, d, "Count") : nullptr;
            if (pdf_is_int(c, k))
                count = pdf_to_int(c, k);
        });
        if (count != 0 && (count > 0) != open) {
            putOwned(ctx, doc, item, "Count", intObj(ctx, -count));
            recount(ctx, doc);
        }
    });
}


// ---- generated trees ----------------------------------------------------------------------

std::vector<int> Document::addBookmarkTree(const std::string& parentTitle, const std::vector<OutlineEntry>& entries)
{
    std::vector<int> result{ 0 };
    runEdit("New bookmarks", Right::Assemble, [&] {
        if (entries.empty())
            fail("there are no bookmarks to add");
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const std::vector<int> pages = pageNumbers(ctx, doc);
        std::vector<int> targets(entries.size());
        for (size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].page < 0 || static_cast<size_t>(entries[i].page) >= pages.size())
                fail("page " + std::to_string(static_cast<long long>(entries[i].page) + 1) + " does not exist");
            targets[i] = pages[static_cast<size_t>(entries[i].page)];
        }
        const int parent = newItem(ctx, doc, parentTitle);
        // (depth, item, its children so far); the bottom is the new parent.
        struct Open { int depth; int item; std::vector<int> kids; };
        std::vector<Open> stack{ Open{ 0, parent, {} } };
        std::vector<std::pair<int, std::vector<int>>> done;
        for (size_t i = 0; i < entries.size(); ++i) {
            const OutlineEntry& e = entries[i];
            const int item = newItem(ctx, doc, e.title);
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* dest = goToAt(c, doc, targets[i], e.left, e.top);
                putOwned(c, doc, item, "Dest", dest);
                if (e.element > 0)
                    putOwned(c, doc, item, "SE", pdf_new_indirect(c, doc, e.element, 0));
            });
            while (stack.size() > 1 && stack.back().depth >= e.depth) {
                done.emplace_back(stack.back().item, std::move(stack.back().kids));
                stack.pop_back();
            }
            stack.back().kids.push_back(item);
            stack.push_back(Open{ e.depth, item, {} });
        }
        for (auto it = stack.rbegin(); it != stack.rend(); ++it)
            done.emplace_back(it->item, std::move(it->kids));
        for (const auto& [item, kids] : done) {
            relink(ctx, doc, item, kids);
            if (!kids.empty() && item != parent)
                putOwned(ctx, doc, item, "Count", intObj(ctx, 1));
        }
        const int root = outlineContainer(ctx, doc);
        std::vector<int> top = topLevelBookmarks(ctx, doc);
        top.insert(top.begin(), parent);
        relink(ctx, doc, root, top);
        putOwned(ctx, doc, parent, "Count", intObj(ctx, 1));
        recount(ctx, doc);
    });
    return result;
}

std::vector<OutlineEntry> Document::structureEntries(bool* truncated) const
{
    if (truncated)
        *truncated = false;
    std::vector<OutlineEntry> out;
    if (!isOpen())
        return out;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    pdf_obj* root = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* cat = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        root = cat ? pdf_resolve_indirect(c, pdf_dict_get(c, cat, PDF_NAME(StructTreeRoot))) : nullptr;
    });
    if (!root || !pdf_is_dict(ctx, root))
        return out;
    StructWalker w{};
    w.ctx = ctx;
    w.doc = doc;
    guarded(ctx, [&](fz_context* c) { w.roleMap = pdf_dict_get(c, root, PDF_NAME(RoleMap)); });
    const std::vector<int> pages = pageNumbers(ctx, doc);
    for (size_t i = 0; i < pages.size(); ++i)
        w.pageIndex[pages[i]] = static_cast<int>(i);
    pdf_obj* k = nullptr;
    guarded(ctx, [&](fz_context* c) { k = pdf_dict_get(c, root, PDF_NAME(K)); });
    if (!k)
        return out;
    structWalk(w, k, 0, 0, 0, {});
    if (truncated)
        *truncated = w.cut;
    return std::move(w.out);
}

bool Document::bookmarksFromStructure()
{
    bool truncated = false;
    const std::vector<OutlineEntry> entries = structureEntries(&truncated);
    if (entries.empty())
        return false;
    addBookmarkTree("Untitled", entries);
    return true;
}

std::vector<Document::TextStyleUse> Document::textStyles() const
{
    std::vector<TextStyleUse> uses;
    if (!isOpen())
        return uses;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const auto [lines, read] = readTextLines(ctx, doc);
    (void)read;
    // The styles by font, weight, slant and size in quarter points, so a line is matched against
    // the few styles near its size rather than every style found. A size matches within a
    // quarter point: the bucket's neighbours are looked at too.
    std::map<std::tuple<std::string, bool, bool, long long>, std::vector<size_t>> index;
    std::vector<std::optional<int>> lastPage;
    const auto bucket = [](double size) { return static_cast<long long>(std::floor(size / SIZE_TOLERANCE)); };
    for (const auto& line : lines) {
        const auto key = [&](long long b) { return std::make_tuple(line.style.font, line.style.bold, line.style.italic, b); };
        const long long b = bucket(line.style.size);
        std::optional<size_t> found;
        for (long long bb : { b - 1, b, b + 1 }) {
            auto it = index.find(key(bb));
            if (it == index.end())
                continue;
            for (size_t i : it->second) {
                if (styleMatches(uses[i].style, line.style)) {
                    found = i;
                    break;
                }
            }
            if (found)
                break;
        }
        if (found) {
            TextStyleUse& u = uses[*found];
            u.lines += 1;
            if (!lastPage[*found].has_value() || *lastPage[*found] != line.page) {
                u.pages += 1;
                lastPage[*found] = line.page;
            }
            continue;
        }
        TextStyleUse u;
        u.style = line.style;
        u.lines = 1;
        u.pages = 1;
        u.sample = firstChars(line.text, SAMPLE_CHARS);
        index[key(b)].push_back(uses.size());
        lastPage.push_back(line.page);
        uses.push_back(std::move(u));
    }
    std::stable_sort(uses.begin(), uses.end(), [](const TextStyleUse& a, const TextStyleUse& b) {
        if (a.style.size != b.style.size)
            return a.style.size > b.style.size;
        return a.lines > b.lines;
    });
    if (uses.size() > MAX_STYLES)
        uses.resize(MAX_STYLES);
    return uses;
}

std::vector<OutlineEntry> Document::textStyleEntries(const std::vector<TextStyle>& levels) const
{
    std::vector<OutlineEntry> entries;
    if (!isOpen())
        return entries;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    // Each line goes to the first level whose style it is in: a style given again, or one within
    // the size tolerance of an earlier level's, would leave its level empty.
    for (size_t i = 0; i < levels.size(); ++i) {
        for (size_t j = i + 1; j < levels.size(); ++j) {
            if (styleMatches(levels[i], levels[j]))
                fail("bookmark levels " + std::to_string(i + 1) + " and " + std::to_string(j + 1)
                     + " have the same text style: choose a different one for each level");
        }
    }
    const auto [lines, read] = readTextLines(ctx, doc);
    (void)read;
    // The heading the previous line belonged to: its level and its last line.
    std::optional<std::pair<size_t, TextLineInfo>> open;
    for (const auto& line : lines) {
        std::optional<size_t> level;
        for (size_t i = 0; i < levels.size(); ++i)
            if (styleMatches(levels[i], line.style)) {
                level = i;
                break;
            }
        if (!level) {
            open.reset();
            continue;
        }
        const bool continues = open && open->first == *level && lineContinues(line, open->second);
        if (continues) {
            OutlineEntry& e = entries.back();
            if (countChars(e.title, MAX_TITLE_CHARS) < MAX_TITLE_CHARS) {
                e.title += ' ';
                e.title += line.text;
                e.title = firstChars(e.title, MAX_TITLE_CHARS);
            }
        } else {
            if (entries.size() >= MAX_BOOKMARKS)
                break;
            OutlineEntry e;
            e.depth = static_cast<int>(std::min(*level, static_cast<size_t>(254)));
            e.title = firstChars(line.text, MAX_TITLE_CHARS);
            e.page = line.page;
            e.element = 0;
            e.left = static_cast<float>(line.anchorLeft);
            e.top = static_cast<float>(line.anchorTop);
            entries.push_back(std::move(e));
        }
        open = std::make_pair(*level, line);
    }
    return entries;
}

int Document::bookmarksFromTextStyles(const std::vector<TextStyle>& levels)
{
    if (levels.empty())
        fail("choose a text style for at least one bookmark level");
    const std::vector<OutlineEntry> entries = textStyleEntries(levels);
    if (entries.empty())
        fail("no text is set in the chosen styles");
    addBookmarkTree("Untitled", entries);
    return static_cast<int>(entries.size());
}

Document::OutlineTree Document::outlineTree(const std::vector<int>& path) const
{
    OutlineTree tree;
    if (!isOpen())
        return tree;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    std::vector<std::pair<int, Bookmark>> all;
    listBookmarks(ctx, doc, LIST_DEPTH, all);
    // A whole outline's top level sits at depth 0; a subtree's root is the bookmark at `path`.
    const size_t base = std::max<size_t>(path.size(), 1);
    std::vector<std::pair<size_t, PortableOutline>> open;
    auto close = [&]() {
        if (open.empty())
            return;
        auto [depth, node] = std::move(open.back());
        open.pop_back();
        if (!open.empty())
            open.back().second.children.push_back(std::move(node));
        else
            tree.nodes.push_back(std::move(node));
    };
    for (const auto& [num, b] : all) {
        if (b.path.empty() || b.path.size() < path.size() || !std::equal(path.begin(), path.end(), b.path.begin()))
            continue;
        const size_t depth = b.path.size() - base;
        if (b.path.size() > static_cast<size_t>(LIST_DEPTH) && hasChildren(ctx, doc, num))
            tree.truncated = true;
        while (!open.empty() && open.back().first >= depth)
            close();
        PortableOutline node;
        node.title = b.title;
        node.page = b.page;
        node.open = b.open;
        node.hasColor = b.hasColor;
        std::memcpy(node.color, b.color, sizeof node.color);
        node.italic = b.italic;
        node.bold = b.bold;
        if (b.page >= 0) {
            if (auto v = portableViewOf(ctx, doc, itemDest(ctx, doc, num))) {
                node.view = v->first;
                node.viewValues = v->second;
            }
        }
        open.emplace_back(depth, std::move(node));
    }
    while (!open.empty())
        close();
    if (!path.empty() && tree.nodes.empty())
        fail("there is no bookmark at [" + joinPath(path) + "]");
    return tree;
}

std::vector<int> Document::importBookmarks(const std::vector<int>& parent, int index, const std::vector<PortableOutline>& nodes, bool replace)
{
    std::vector<int> result;
    runEdit("Import bookmarks", Right::Assemble, [&] {
        if (nodes.empty())
            fail("there are no bookmarks to import");
        if (replace && !parent.empty())
            fail("replace applies to the whole outline: leave the parent out");
        checkNodes(nodes, parent.size());
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const std::vector<int> pages = pageNumbers(ctx, doc);
        const int holder = parent.empty() ? outlineContainer(ctx, doc) : resolveBookmarkPath(ctx, doc, parent).first;
        const std::vector<int> top = writeNodes(ctx, doc, pages, nodes);
        std::vector<int> kids = replace ? std::vector<int>{} : childrenOf(ctx, doc, holder);
        const int at = std::clamp(index, 0, static_cast<int>(kids.size()));
        kids.insert(kids.begin() + at, top.begin(), top.end());
        relink(ctx, doc, holder, kids);
        showChildren(ctx, doc, holder, parent);
        recount(ctx, doc);
        result = parent;
        result.push_back(at);
    });
    return result;
}

// The nodes of `nodes` whose page `pageCount` pages don't have, as paths into `nodes`.
std::vector<std::vector<int>> unmappedBookmarks(const std::vector<Document::PortableOutline>& nodes, int pageCount)
{
    std::vector<std::vector<int>> out;
    std::vector<int> path;
    collectUnmapped(nodes, pageCount, path, out);
    return out;
}

} // namespace pdfbin
