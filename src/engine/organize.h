// Helpers shared by the engine's organize translation units (edit.cpp, pages_import.cpp,
// extract.cpp, outline_edit.cpp, attachments.cpp): pdfcraft `organize/src/lib.rs` basics over
// MuPDF's object API. Nothing outside engine/ includes this header.
//
// Every MuPDF access is one small guarded() call: C++ containers live outside every fz_try
// (the discipline in mupdf_raii.h). Functions that may throw a MuPDF error do so as
// mupdf::Error; `fail()` throws the same type with pdfcraft's wording.
#pragma once
#include "engine/impl.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstring>
#include <ctime>
#include <functional>
#include <optional>
#include <set>
#include <tuple>
#include <unordered_map>
#include <string>
#include <vector>

namespace pdfbin {
// save.cpp: the local time as a PDF date, `D:YYYYMMDDHHmmSS+HH'mm'` (pdfcraft `pdf_date`).
std::string localPdfDate(std::time_t now);
// The object `num` of `doc` as a borrowed pointer (null when there is none): the xref entry
// keeps the object, so pdf_load_object's own reference is given back at once. Valid until the
// object is deleted or the document dropped; the engine's reads never span either.
inline pdf_obj* peekObj(fz_context* c, pdf_document* doc, int num)
{
    pdf_obj* o = pdf_load_object(c, doc, num);
    pdf_drop_obj(c, o);
    return o;
}
// The protection step in force at journal position `position`: the latest one reached at or
// before it (pdfcraft keeps the keys in each history entry).
inline const Document::Impl::ProtectionStep* protectionStepAt(const Document::Impl& impl, int position)
{
    auto it = impl.protectionSteps.upper_bound(position);
    return it == impl.protectionSteps.begin() ? nullptr : &std::prev(it)->second;
}
// The password the next save and a recovery copy work with is the one in force (pdfcraft
// `Keys`): the protection step's, else the file's own.
inline void syncProtectionPassword(Document::Impl& impl, int position)
{
    const Document::Impl::ProtectionStep* step = protectionStepAt(impl, position);
    impl.password = step ? step->password : impl.filePassword;
}

// The process's one MuPDF context (document.cpp), for building a handle before there is a
// Document to adopt it.
mupdf::Context& sharedContext();

// A page source (Extract, Split, Combine, Insert Pages, Replace Pages) must allow its pages to
// be taken out into another file, which keeps none of its protection (pdfcraft `extract_pages`,
// `SourceProblem::NotPermitted`).
void requirePageSource(const Document& source);
}

namespace pdfbin::organize {

using mupdf::Error;
using pdfbin::localPdfDate;
using mupdf::guarded;
using mupdf::guardedIgnore;
using pdfbin::ObjRef;

[[noreturn]] inline void fail(const std::string& message) { throw Error(message); }

inline void checkOpen(const Document::Impl& impl)
{
    if (!impl.doc)
        fail("no document is open");
}

// The keys whose values a page inherits from its page-tree ancestors (pdfcraft INHERITABLE).
inline constexpr const char* const kInheritable[4] = { "Resources", "MediaBox", "CropBox", "Rotate" };

// Adds `o` (a direct object the caller keeps) to the document as a new object; its number.
inline int addObject(fz_context* ctx, pdf_document* doc, pdf_obj* o)
{
    int num = 0;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* ref = pdf_add_object(c, doc, o);
        num = pdf_to_num(c, ref);
        pdf_drop_obj(c, ref);
    });
    return num;
}

// Reserves a new object number (a null object for now) so references to it can be handed out
// before its value exists (pdfcraft `Document::add(Object::Null)`: cycles terminate).
inline int reserveObject(fz_context* ctx, pdf_document* doc)
{
    int num = 0;
    guarded(ctx, [&](fz_context* c) { num = pdf_create_object(c, doc); });
    return num;
}

// Gives reserved object `num` the value `o` (the caller keeps `o`).
inline void setObject(fz_context* ctx, pdf_document* doc, int num, pdf_obj* o)
{
    guarded(ctx, [&](fz_context* c) { pdf_update_object(c, doc, num, o); });
}

// Gives reserved object `num` a stream: dictionary `o` (the caller keeps it) and the raw,
// still-encoded bytes `buf` (the caller keeps the reference) - pdfcraft `Object::Stream`.
inline void setStreamObject(fz_context* ctx, pdf_document* doc, int num, pdf_obj* o, fz_buffer* buf)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_update_object(c, doc, num, o);
        pdf_obj* ref = pdf_new_indirect(c, doc, num, 0);
        pdf_update_stream(c, doc, ref, buf, 1);
        pdf_drop_obj(c, ref);
    });
}

// The number of an indirect reference object (0 for a direct object).
inline int numOf(fz_context* ctx, pdf_obj* ref)
{
    int num = 0;
    guarded(ctx, [&](fz_context* c) { num = pdf_is_indirect(c, ref) ? pdf_to_num(c, ref) : 0; });
    return num;
}

// A new reference to object `num` (the caller owns it).
inline ObjRef refTo(fz_context* ctx, pdf_document* doc, int num)
{
    return obj(ctx, [&](fz_context* c) { return pdf_new_indirect(c, doc, num, 0); });
}

// The direct object behind an object number (a new reference, owned by the caller); throws
// pdfcraft's wording when it cannot be loaded.
inline ObjRef loadObj(fz_context* ctx, pdf_document* doc, int num)
{
    // pdf_load_object's reference is the owner's; an object that is itself a reference (a
    // reference to a reference) resolves to another xref entry's object, which is kept in its
    // place and the loaded one given back.
    ObjRef out = obj(ctx, [&](fz_context* c) {
        pdf_obj* loaded = pdf_load_object(c, doc, num);
        pdf_obj* resolved = pdf_resolve_indirect(c, loaded);
        if (resolved != loaded) {
            pdf_keep_obj(c, resolved);
            pdf_drop_obj(c, loaded);
        }
        return resolved;
    });
    if (!out)
        fail("object " + std::to_string(num) + " could not be loaded");
    return out;
}

// The direct object behind `value` (a reference when it is one), owned by the caller.
inline ObjRef resolveObj(fz_context* ctx, pdf_obj* value)
{
    return obj(ctx, [&](fz_context* c) { return value ? pdf_keep_obj(c, pdf_resolve_indirect(c, value)) : nullptr; });
}

// Whether `num` holds a stream (dictionary plus bytes).
inline bool isStreamNumber(fz_context* ctx, pdf_document* doc, int num)
{
    int is = 0;
    guarded(ctx, [&](fz_context* c) { is = pdf_obj_num_is_stream(c, doc, num); });
    return is != 0;
}

// The raw (still encoded) bytes of stream object `num` (owned by the caller).
inline fz_buffer* rawStreamBytes(fz_context* ctx, pdf_document* doc, int num)
{
    fz_buffer* buf = nullptr;
    guarded(ctx, [&](fz_context* c) { buf = pdf_load_raw_stream_number(c, doc, num); });
    return buf;
}

// The catalog (trailer /Root), borrowed from the document; null when there is none.
inline pdf_obj* catalog(fz_context* ctx, pdf_document* doc)
{
    pdf_obj* root = nullptr;
    guarded(ctx, [&](fz_context* c) { root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)); });
    return root;
}

// The catalog as a direct dict (owned by the caller); throws when the document has none.
inline ObjRef catalogDict(fz_context* ctx, pdf_document* doc)
{
    pdf_obj* root = catalog(ctx, doc);
    if (!root)
        fail("the document has no catalog");
    return resolveObj(ctx, root);
}

// The /Pages root as a reference object (made indirect when written inline). Throws outside
// every fz_try when the catalog leads to no page tree.
inline ObjRef pagesRootRef(fz_context* ctx, pdf_document* doc)
{
    pdf_obj* root = catalog(ctx, doc);
    if (!root)
        fail("the document has no catalog");
    bool missing = false;
    guarded(ctx, [&](fz_context* c) { missing = pdf_dict_get(c, root, PDF_NAME(Pages)) == nullptr; });
    if (missing)
        fail("the document has no page tree");
    return obj(ctx, [&](fz_context* c) {
        pdf_obj* pages = pdf_dict_get(c, root, PDF_NAME(Pages));
        if (pdf_is_indirect(c, pages))
            return pdf_keep_obj(c, pages);
        int num = addObject(c, doc, pages);
        pdf_obj* ref = pdf_new_indirect(c, doc, num, 0);
        pdf_dict_put(c, root, PDF_NAME(Pages), ref);
        return ref;
    });
}

// The object numbers of every leaf page in document order (pdfcraft `walk`). A page written
// inline in its parent's /Kids gets a number of its own.
inline std::vector<int> pageNumbers(fz_context* ctx, pdf_document* doc)
{
    std::vector<int> out;
    int count = 0;
    guarded(ctx, [&](fz_context* c) { count = pdf_count_pages(c, doc); });
    for (int i = 0; i < count; ++i) {
        int num = 0;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* page = pdf_lookup_page_obj(c, doc, i);
            if (!pdf_is_indirect(c, page))
                num = addObject(c, doc, page);
            else
                num = pdf_to_num(c, page);
        });
        out.push_back(num);
    }
    return out;
}

// The pages a command names, as a sorted unique set; "page N does not exist" names it 1-based.
inline std::vector<int> checkedPages(fz_context* ctx, pdf_document* doc, const std::vector<int>& pages)
{
    const int count = static_cast<int>(pageNumbers(ctx, doc).size());
    for (int p : pages)
        if (p < 0 || p >= count) {
            if (count == 0)
                fail("the document's page tree lists no pages: the file is damaged");
            fail("page " + std::to_string(static_cast<long long>(p) + 1) + " does not exist");
        }
    std::vector<int> sorted = pages;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    return sorted;
}

// Whether `dict` holds `key` with a non-null value.
inline bool hasKey(fz_context* ctx, pdf_obj* dict, const char* key)
{
    bool found = false;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* v = pdf_dict_gets(c, dict, key);
        found = v != nullptr && !pdf_is_null(c, v);
    });
    return found;
}

// The value of a name entry as text ("" when missing or not a name).
inline std::string nameOf(fz_context* ctx, pdf_obj* dict, const char* key)
{
    std::string out;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* value = pdf_dict_gets(c, dict, key);
        const char* n = value && pdf_is_name(c, value) ? pdf_to_name(c, value) : nullptr;
        if (n)
            out = n;
    });
    return out;
}

// The value of a text-string entry as UTF-8 ("" when missing or not a string): UTF-16BE with a
// BOM decoded, else PDFDocEncoding (MuPDF's `pdf_to_text_string`).
inline std::string textOf(fz_context* ctx, pdf_obj* dict, const char* key)
{
    std::string out;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* value = pdf_dict_gets(c, dict, key);
        if (!value)
            return;
        if (pdf_is_indirect(c, value))
            value = pdf_resolve_indirect(c, value);
        if (!pdf_is_string(c, value))
            return;
        const char* text = pdf_to_text_string(c, value);
        if (text)
            out = text;
    });
    return out;
}

// A text string object as UTF-8 ("" when not a string).
inline std::string stringToUtf8(fz_context* ctx, pdf_obj* value)
{
    std::string out;
    guarded(ctx, [&](fz_context* c) {
        if (pdf_is_indirect(c, value))
            value = pdf_resolve_indirect(c, value);
        if (!pdf_is_string(c, value))
            return;
        const char* text = pdf_to_text_string(c, value);
        if (text)
            out = text;
    });
    return out;
}

// The raw bytes of a string object ("" when not a string).
inline std::string stringBytes(fz_context* ctx, pdf_obj* value)
{
    std::string out;
    guarded(ctx, [&](fz_context* c) {
        if (pdf_is_indirect(c, value))
            value = pdf_resolve_indirect(c, value);
        if (!pdf_is_string(c, value))
            return;
        size_t n = 0;
        const char* s = pdf_to_str_buf(c, value);
        n = pdf_to_str_len(c, value);
        if (s && n)
            out.assign(s, n);
    });
    return out;
}

// A rectangle entry as (x0 y0 x1 y1), normalised; none when it is not four numbers or empty.
inline std::optional<std::array<double, 4>> rectOf(fz_context* ctx, pdf_obj* value)
{
    if (!value)
        return {};
    double v[4] = { 0, 0, 0, 0 };
    bool ok = true;
    guarded(ctx, [&](fz_context* c) {
        if (pdf_is_indirect(c, value))
            value = pdf_resolve_indirect(c, value);
        if (!pdf_is_array(c, value) || pdf_array_len(c, value) != 4) {
            ok = false;
            return;
        }
        for (int i = 0; i < 4; ++i) {
            pdf_obj* item = pdf_array_get(c, value, i);
            if (pdf_is_int(c, item))
                v[i] = pdf_to_int(c, item);
            else if (pdf_is_real(c, item))
                v[i] = pdf_to_real(c, item);
            else
                ok = false;
        }
    });
    if (!ok)
        return {};
    std::array<double, 4> r = { std::min(v[0], v[2]), std::min(v[1], v[3]), std::max(v[0], v[2]), std::max(v[1], v[3]) };
    if (r[2] - r[0] <= 0.0 || r[3] - r[1] <= 0.0)
        return {};
    return r;
}

inline std::array<double, 4> intersect(const std::array<double, 4>& a, const std::array<double, 4>& b)
{
    return { std::max(a[0], b[0]), std::max(a[1], b[1]), std::min(a[2], b[2]), std::min(a[3], b[3]) };
}

inline void putRect(fz_context* ctx, pdf_document* doc, pdf_obj* dict, const char* key, const std::array<double, 4>& r)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* arr = pdf_new_array(c, doc, 4);
        for (double x : r)
            pdf_array_push_real(c, arr, static_cast<float>(x));
        pdf_dict_puts_drop(c, dict, key, arr);
    });
}

// Rebuild the page tree as one flat /Pages node with `order` as its kids, the inheritable
// attributes (Resources, MediaBox, CropBox, Rotate) pushed down onto each page first (pdfcraft
// `rebuild`): intermediate nodes become unreachable and a full save drops them.
inline void rebuildPages(fz_context* ctx, pdf_document* doc, const std::vector<int>& order)
{
    ObjRef root = pagesRootRef(ctx, doc);
    const int rootNum = numOf(ctx, root.get());
    ObjRef rootDict = loadObj(ctx, doc, rootNum);
    for (int num : order) {
        ObjRef pageRef = refTo(ctx, doc, num);
        // What the page inherits from its ancestors now, before the tree changes.
        for (int k = 0; k < 4; ++k) {
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* key = k == 0 ? PDF_NAME(Resources) : k == 1 ? PDF_NAME(MediaBox) : k == 2 ? PDF_NAME(CropBox) : PDF_NAME(Rotate);
                if (pdf_dict_get(c, pageRef.get(), key))
                    return;                                     // its own wins
                pdf_obj* v = pdf_dict_get_inheritable(c, pageRef.get(), key);
                if (v)
                    pdf_dict_put(c, pageRef.get(), key, v);     // a new reference to the ancestor's value
            });
        }
        guarded(ctx, [&](fz_context* c) { pdf_dict_put(c, pageRef.get(), PDF_NAME(Parent), root.get()); });
    }
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* kids = pdf_new_array(c, doc, static_cast<int>(order.size()));
        for (int num : order)
            pdf_array_push_drop(c, kids, pdf_new_indirect(c, doc, num, 0));
        pdf_dict_put(c, rootDict.get(), PDF_NAME(Type), PDF_NAME(Pages));
        pdf_dict_put_drop(c, rootDict.get(), PDF_NAME(Kids), kids);
        pdf_dict_put_int(c, rootDict.get(), PDF_NAME(Count), static_cast<int>(order.size()));
        // Attributes now live on the pages; leaving them here would be harmless but misleading.
        for (const char* key : kInheritable)
            pdf_dict_dels(c, rootDict.get(), key);
        pdf_dict_del(c, rootDict.get(), PDF_NAME(Parent));
    });
}

// Looks a name up in the catalog's /Names /Dests tree (the first entry of a name wins; nodes
// deeper than 32 are skipped), then in the catalog's /Dests dictionary (pdfcraft outline.rs
// `Targets::named`); the destination value (an array, or a ref to one), borrowed; null when absent.
inline pdf_obj* namedDest(fz_context* ctx, pdf_document* doc, const std::string& name)
{
    pdf_obj* result = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = catalog(c, doc);
        if (!root)
            return;
        pdf_obj* names = pdf_dict_get(c, root, PDF_NAME(Names));
        if (names && pdf_is_indirect(c, names))
            names = pdf_resolve_indirect(c, names);
        pdf_obj* tree = pdf_is_dict(c, names) ? pdf_dict_get(c, names, PDF_NAME(Dests)) : nullptr;
        // Nodes still to read, with their depth. Kids go on the stack in reverse, so they are
        // read in order.
        std::vector<std::pair<pdf_obj*, int>> stack;
        if (tree)
            stack.emplace_back(tree, 0);
        std::set<int> seen;
        while (!stack.empty() && !result) {
            auto [nodeRef, depth] = stack.back();
            stack.pop_back();
            if (depth > 32)
                continue;
            if (pdf_is_indirect(c, nodeRef) && !seen.insert(pdf_to_num(c, nodeRef)).second)
                continue;
            pdf_obj* node = pdf_resolve_indirect(c, nodeRef);
            if (!pdf_is_dict(c, node))
                continue;
            pdf_obj* pairs = pdf_dict_get(c, node, PDF_NAME(Names));
            if (pdf_is_array(c, pairs)) {
                int len = pdf_array_len(c, pairs);
                for (int i = 0; i + 1 < len && !result; i += 2) {
                    pdf_obj* key = pdf_array_get(c, pairs, i);
                    const std::string k = pdf_is_string(c, key) ? pdf_to_text_string(c, key) : pdf_is_name(c, key) ? pdf_to_name(c, key) : "";
                    if (k == name)
                        result = pdf_array_get(c, pairs, i + 1);
                }
                if (result)
                    break;
            }
            pdf_obj* kids = pdf_dict_get(c, node, PDF_NAME(Kids));
            if (pdf_is_array(c, kids)) {
                int len = pdf_array_len(c, kids);
                for (int i = len - 1; i >= 0; --i)
                    stack.emplace_back(pdf_array_get(c, kids, i), depth + 1);
            }
        }
        if (result)
            return;
        pdf_obj* dests = pdf_dict_get(c, root, PDF_NAME(Dests));
        if (dests && pdf_is_indirect(c, dests))
            dests = pdf_resolve_indirect(c, dests);
        if (pdf_is_dict(c, dests))
            result = pdf_dict_gets(c, dests, name.c_str());
    });
    return result;
}

// The keys of `dict` in its own order.
inline std::vector<std::string> dictKeys(fz_context* ctx, pdf_obj* dict)
{
    std::vector<std::string> keys;
    guarded(ctx, [&](fz_context* c) {
        int n = pdf_is_dict(c, dict) ? pdf_dict_len(c, dict) : 0;
        for (int i = 0; i < n; ++i)
            keys.emplace_back(pdf_to_name(c, pdf_dict_get_key(c, dict, i)));
    });
    return keys;
}

// ============================================================================================
// What the page import (pages_import.cpp), the resource dedupe (dedupe.cpp), the label carrying
// (labels.cpp) and the extract/split/combine builders (extract.cpp) share. Declared here, defined
// in their translation units.
// ============================================================================================

using LabelRange = Document::LabelRange;
using LabelStyle = Document::LabelStyle;

// What importPagesMapped copied.
struct ImportedPages {
    std::vector<int> pages;                                   // the new pages, in order
    std::unordered_map<int, int> pageMap;                     // source page -> destination page
    std::unordered_map<int, int> objects;                     // every source object copied -> its copy
    std::vector<std::pair<std::string, std::string>> renamedFields;   // old -> new field name
};

// Copy pages `srcPages` (0-based, in the given order) of `src` into `dst`, inserting them at
// `at`, resolving field-name collisions per `conflicts` (pdfcraft import_pages_mapped). The
// caller is inside an operation on `dst` (or `dst` has no journal). Throws mupdf::Error.
ImportedPages importPagesMapped(fz_context* ctx, pdf_document* dst, pdf_document* src, const std::vector<int>& srcPages, int at, Document::FieldConflicts conflicts);
// importPagesMapped, then resources identical to ones already in `dst` are shared rather than
// stored twice (pdfcraft import_pages_with).
ImportedPages importPagesWith(fz_context* ctx, pdf_document* dst, pdf_document* src, const std::vector<int>& srcPages, int at, Document::FieldConflicts conflicts);

// Merge duplicate resources among `candidates` (pdfcraft dedupe_resources); how many objects
// were removed. `indexExisting`: existing objects may serve as merge targets.
size_t dedupeResources(fz_context* ctx, pdf_document* doc, const std::vector<int>& candidates, bool indexExisting);

// Copy `value` (of `src`) into `dst` with every object it refers to, each once, reusing the copies
// listed in `map` (source -> destination), so an object the copied pages already brought along is
// not stored twice (pdfcraft import/copy.rs `copy_object`). Returns the destination value as a
// new direct object or a new indirect reference (the caller owns it).
pdf_obj* copyObject(fz_context* ctx, pdf_document* src, pdf_document* dst, pdf_obj* value, const std::unordered_map<int, int>& map);

// ---- page labels (pdfcraft labels.rs) ------------------------------------------------------

// The page-label ranges of `doc` written to its catalog (empty: /PageLabels removed), after
// validating every range and every effective label (pdfcraft set_page_label_ranges). The caller
// is inside an operation.
void writePageLabelRanges(fz_context* ctx, pdf_document* doc, const std::vector<LabelRange>& ranges);
// Whether every effective label of `ranges` (sorted by start) fits in 1024 bytes and no number
// overflows over `pages` pages (pdfcraft check_spans); throws mupdf::Error otherwise.
void checkLabelSpans(const std::vector<LabelRange>& ranges, int pages);
// After pages `deleted` (0-based, sorted) are gone, move the label ranges with the pages they
// label (pdfcraft drop_deleted_pages). A tree that can't be read is left as it is.
void dropDeletedPages(fz_context* ctx, pdf_document* doc, const std::vector<int>& deleted);
// Appends to `out` the label ranges `pages` of `src` carry at `dstStart`, and sets `hasLabels`
// when `src` has /PageLabels (pdfcraft collect_page_labels).
void collectPageLabels(fz_context* ctx, pdf_document* src, const std::vector<int>& pages, int dstStart, std::vector<LabelRange>& out, bool& hasLabels);
// Writes the collected ranges when at least one source carried /PageLabels (pdfcraft
// finish_page_labels).
void finishPageLabels(fz_context* ctx, pdf_document* dst, const std::vector<LabelRange>& ranges, bool hasLabels);

// ---- bookmarks carried from a source (pdfcraft carry.rs, outline.rs) ------------------------

// A copied explicit destination: the page reference (a destination page number) and the rest of
// the array as plain values (a name, an integer, a real, a null or a string).
struct DestinationValue {
    int page = 0;
    struct Entry {
        enum Kind : uint8_t { Name, Int, Real, Null, String } kind;
        std::string text;        // Name, String (raw bytes)
        int64_t integer = 0;     // Int
        double real = 0.0;       // Real
    };
    std::vector<Entry> rest;
};
// Reads an explicit destination array, its first entry (a page reference) replaced by `page`;
// none when `dest` is not one.
std::optional<DestinationValue> readDestination(fz_context* ctx, pdf_obj* dest, int page);
// Writes `dest` as a new array object (the caller owns it).
pdf_obj* writeDestination(fz_context* ctx, pdf_document* dst, const DestinationValue& dest);

// One of a source's bookmarks, read and ready to write (pdfcraft carry.rs OutlineNode): its
// title (raw bytes), colour and flags, its destination in the result (none when the page it
// points at was not copied), whether it is open, and its own bookmarks.
struct OutlineNode {
    std::optional<std::string> title;
    std::optional<std::vector<double>> colour;
    std::optional<int64_t> flags;
    bool hasDest = false;
    DestinationValue dest;
    bool open = false;
    std::vector<OutlineNode> children;
};
// What one level of writeOutlineLevel made: its first and last item and how many items it has.
struct Level { int first = 0, last = 0; size_t count = 0; bool ok = false; };
// A source's entry in the combined outline: its title, its first page in the result, and its own
// bookmarks (read from the source when it was added).
struct Mark { std::string title; int page = 0; std::vector<OutlineNode> outline; };

// The bookmarks of `src`, with destinations mapped through `pages` (source page -> copied page).
// Of some of the pages, only the bookmarks that lead to a copied page and those above them come
// along (pdfcraft carry.rs source_outline).
std::vector<OutlineNode> sourceOutline(fz_context* ctx, pdf_document* src, const std::unordered_map<int, int>& pages);
// Write `nodes` as one level under `parent` (pdfcraft write_outline_level).
Level writeOutlineLevel(fz_context* ctx, pdf_document* dst, int parent, const std::vector<OutlineNode>& nodes);
// Replace the outline with one bookmark per source (pdfcraft add_outline).
void addOutline(fz_context* ctx, pdf_document* dst, const std::vector<Mark>& marks);
// Add a file's bookmark (titled with the file's name, holding its own, collapsed) to the top
// level of `doc`'s outline, before the first top-level bookmark that points at page `after`
// (0-based) or later (pdfcraft insert_file_bookmark).
void insertFileBookmark(fz_context* ctx, pdf_document* doc, const Mark& mark, size_t after);
// The outline plumbing (pdfcraft outline.rs): the /Outlines root's number (0 when none; an
// inline root is made indirect), the children of an item or the root in order (cycle-safe), a
// dictionary entry set only when it changes (the value becomes the dictionary's; null removes),
// the relinking that makes `kids` the children of `parent` in order, the recomputation of every
// /Count, and the page a bookmark's destination opens (-1 when none in this document).
int outlineRootNum(fz_context* ctx, pdf_document* doc);
std::vector<int> childrenOf(fz_context* ctx, pdf_document* doc, int parent);
void putOwned(fz_context* ctx, pdf_document* doc, int num, const char* key, pdf_obj* value);
void relink(fz_context* ctx, pdf_document* doc, int parent, const std::vector<int>& kids);
void recount(fz_context* ctx, pdf_document* doc);
int bookmarkPage(fz_context* ctx, pdf_document* doc, int item);
// The outline plumbing: the top-level bookmarks' numbers, the container that holds them (the
// outline root, created if needed), and the relinking with every /Count recomputed.
std::vector<int> topLevelBookmarks(fz_context* ctx, pdf_document* doc);
int outlineContainer(fz_context* ctx, pdf_document* doc);
void relinkAndRecount(fz_context* ctx, pdf_document* doc, int parent, const std::vector<int>& kids);
// The object of the bookmark at `path` (child indices from the top level) and its parent's
// (the outline root for a top-level bookmark); throws "there is no bookmark at [...]".
std::pair<int, int> resolveBookmarkPath(fz_context* ctx, pdf_document* doc, const std::vector<int>& path);
// A path as the error messages write it: "[1, 2]".
std::string joinPath(const std::vector<int>& path);
// Whether an outline item is shown expanded (a positive /Count).
bool isOpenItem(fz_context* ctx, pdf_document* doc, int node);

// ---- attachments (pdfcraft attachments.rs, carry.rs) -----------------------------------------

// An attachment: the name-tree key as raw bytes and the file specification's object number.
struct AttachmentEntry { std::string key; int value = 0; };
// The document's attachments (pdfcraft attachments.rs `entries`). A value stored inline is made
// an object of its own, so the entry can name it.
std::vector<AttachmentEntry> attachmentEntries(fz_context* ctx, pdf_document* doc);
// A name-tree key as text: UTF-16 with either byte-order mark, else PDFDocEncoding (carry.rs
// key_text); the key of a new attachment as `PdfString::text` writes it (printable ASCII as
// is, else UTF-16BE with a mark).
std::string keyText(fz_context* ctx, const std::string& key);
std::string keyBytesOf(fz_context* ctx, const std::string& text);
// The /EmbeddedFiles name tree of `doc` (borrowed), null when there is none.
pdf_obj* embeddedFilesTree(fz_context* ctx, pdf_document* doc);
// All (key bytes, value) pairs of a name tree, in order, each node read once, nesting at most
// 32 (pdfcraft name_tree_entries).
void nameTreeEntries(fz_context* ctx, pdf_obj* tree, std::vector<std::pair<std::string, pdf_obj*>>& out);
// Copy a source's document-level attachments into `dst`, appending to `out` (pdfcraft
// collect_attachments).
void collectAttachments(fz_context* ctx, pdf_document* src, pdf_document* dst, std::vector<AttachmentEntry>& out);
// Write attachments as a flat, sorted /EmbeddedFiles name tree; duplicate names get " (2)"...
// when `uniquify` (pdfcraft set_attachments / set_attachments_exact).
void setAttachments(fz_context* ctx, pdf_document* doc, const std::vector<AttachmentEntry>& entries, bool uniquify);
// Insert Pages from File: the file's attachments come along, after the document's own (pdfcraft
// insert_file_pages).
void mergeCatalogAttachments(fz_context* ctx, pdf_document* dst, pdf_document* src);

// ---- the print standard (pdfcraft pdfx.rs) ---------------------------------------------------

// What a document declares about the print standard it meets.
struct PrintStandard {
    bool hasIntents = false;                                        // the catalog has /OutputIntents
    std::vector<std::tuple<std::string, std::string, std::string>> conditions;   // (type, condition id, profile bytes)
    std::optional<std::string> version;             // GTS_PDFXVersion
    std::optional<std::string> conformance;         // GTS_PDFXConformance
    std::optional<std::string> trapped;             // /Trapped: True, False or Unknown
    bool xmp = false;                               // the document has XMP metadata
    bool sameAs(const PrintStandard& other) const
    {
        return conditions == other.conditions && version == other.version && conformance == other.conformance && trapped == other.trapped;
    }
};
// The first source's print standard, with what its pages brought along and the source itself
// (kept only for its output intents, which are copied from it).
struct PrintStandardHandle {
    PrintStandard standard;
    std::unordered_map<int, int> map;   // the source objects the copied pages brought along
    pdf_document* source = nullptr;     // null: none needed (or kept)
};
PrintStandard printStandardOf(fz_context* ctx, pdf_document* doc);
// Give `dst` the print standard `handle` declares (pdfcraft pdfx.rs `carry`).
void carryPrintStandard(fz_context* ctx, pdf_document* dst, const PrintStandardHandle& handle);

// Drop the page-resource entries the document's pages never draw (pdfcraft
// prune_unused_xobjects); how many were removed.
size_t pruneUnusedXobjects(fz_context* ctx, pdf_document* doc);

// The /Info entry `key` of `doc` as text ("" when absent or not a string or name).
std::string infoText(fz_context* ctx, pdf_document* doc, const char* key);
// `s` as XML text (pdfcraft pdfx.rs `esc`): markup escaped, control characters (but tab, newline,
// carriage return) and U+FFFE/U+FFFF left out.
std::string xmlEscape(const std::string& s);
// The value of a document-information entry as text: /Info (where it is not blank), else the XMP
// packet (pdfcraft lib.rs `info`); none when neither says.
std::optional<std::string> infoValue(fz_context* ctx, pdf_document* doc, const std::string& key);
// The XMP packet's value for the document-information key `key`, for files that state their title
// only there (pdfcraft xmp.rs `info_value`); none for keys XMP doesn't mirror, files without a
// packet, packets that can't be read safely, and empty values.
std::optional<std::string> xmpInfoValue(fz_context* ctx, pdf_document* doc, const std::string& key);
// After the information entry `key` became `value` (empty: removed), make the catalog's XMP
// packet say the same (pdfcraft xmp.rs `sync_info`); whether the packet changed.
bool syncXmpInfo(fz_context* ctx, pdf_document* doc, const std::string& key, const std::string& value);
// New documents (pdfcraft Document::new_empty): a handle without MuPDF's catalog /Info quirk, a
// Document wrapping such a handle (unsaved: it belongs nowhere until a save), and the way to drop
// a handle on an error.
fz_document* newDocumentHandle(fz_context* ctx);
std::unique_ptr<Document> adoptNew(fz_document* handle);
void dropHandle(fz_context* ctx, fz_document* handle);
// Remove every occurrence of the properties `names` from the XMP packet; whether any was there.
bool removeXmpProperties(fz_context* ctx, pdf_document* doc, const std::vector<std::string>& names);
// The document's XMP packet as UTF-8 text; none without one.
std::optional<std::string> xmpPacket(fz_context* ctx, pdf_document* doc);
// Remove the pdfx: copies of the custom properties `keys` (unless the packet binds pdfx to another
// namespace); whether any was there.
bool removeXmpCustomProperties(fz_context* ctx, pdf_document* doc, const std::vector<std::string>& keys);
// Sets (or removes, with an empty value) a document-information entry without touching any XMP
// packet (pdfcraft set_info_entry).
void setInfoEntry(fz_context* ctx, pdf_document* doc, const char* key, const std::string& text);

} // namespace pdfbin::organize
