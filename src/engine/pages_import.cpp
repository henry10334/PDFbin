// Copying pages between documents (pdfcraft organize/src/import.rs, import/copy.rs,
// import/fields.rs): the basis of Insert Pages from File, Duplicate, Replace Pages, Combine
// Files, Extract Pages and Split.
//
// A page is deep-copied with everything it references (content streams, resources, fonts,
// images, annotations), renumbered into the destination. Objects shared between the copied
// pages (a font used on every page) are copied once. The copy never follows /Parent from a
// page, so the source page tree does not come along. It rewires what points *back* into the
// document: an annotation's /P points at its new page; link and GoTo destinations that target a
// copied page point at the copy (links to pages that were not copied are dropped); form-field
// widgets keep their field hierarchy and the top-level fields are registered in the destination
// /AcroForm; structure-tree links and article beads are removed; named destinations become
// explicit ones; layers (optional content groups) used by the pages are registered in the
// destination's /OCProperties, keeping their default on/off state.
//
// Discipline (mupdf_raii.h): the copy recursion runs inside one guarded(); its frames hold no
// C++ object with a non-trivial destructor, every copied object is attached to the destination
// the moment it exists, and a refusal is MuPDF's own fz_throw (converted to mupdf::Error by the
// guarded() at the top). The copier's maps live in the Copier, outside every fz_try.
#include "engine/organize.h"
#include "util.h"
#include <algorithm>
#include <cstring>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace pdfbin {

using mupdf::Error;
using mupdf::guarded;
using mupdf::guardedIgnore;
using organize::fail;
using organize::checkOpen;
using organize::ObjRef;
using organize::addObject;
using organize::reserveObject;
using organize::setObject;
using organize::setStreamObject;
using organize::numOf;
using organize::refTo;
using organize::loadObj;
using organize::resolveObj;
using organize::catalog;
using organize::catalogDict;
using organize::pagesRootRef;
using organize::pageNumbers;
using organize::checkedPages;
using organize::hasKey;
using organize::nameOf;
using organize::textOf;
using organize::stringToUtf8;
using organize::putRect;
using organize::rebuildPages;
using organize::namedDest;

namespace {

// Keys that must not be followed when copying: they point back up or across the source
// document, and following them would drag in unrelated objects.
bool skipOnPage(const char* k) { return !std::strcmp(k, "Parent") || !std::strcmp(k, "B") || !std::strcmp(k, "StructParents") || !std::strcmp(k, "Thumb") || !std::strcmp(k, "PieceInfo"); }
bool skipOnAnnot(const char* k) { return !std::strcmp(k, "StructParent") || !std::strcmp(k, "P"); }

// How deep a copy follows references and nested arrays and dictionaries, counted together (#1800).
constexpr int kMaxCopyDepth = 256;

// Keys that stay on the widget when a combined field/widget is split (#1810).
bool widgetKey(const char* k)
{
    static const char* const keys[] = { "Type", "Subtype", "Rect", "P", "AP", "AS", "MK", "BS", "Border", "C", "CA", "F", "H", "R", "NM", "M",
                                        "StructParent", "StructParents", "OC", "Tabs", "A", "Contents", "BM", "Lang", "AF" };
    for (const char* x : keys)
        if (!std::strcmp(k, x))
            return true;
    return false;
}

// A form action's additional-action triggers that belong to the widget (ISO 32000-1 tables 194/196).
bool widgetTrigger(const char* k)
{
    static const char* const keys[] = { "E", "X", "D", "U", "Fo", "Bl", "PO", "PC", "PV", "PI" };
    for (const char* x : keys)
        if (!std::strcmp(k, x))
            return true;
    return false;
}

// A destination value: a direct copy of the source's (an array with the page reference
// replaced), or null when the page it targets was not copied.
struct Copier {
    fz_context* ctx;
    pdf_document* src;
    pdf_document* dst;
    int depth = 0;
    Copier(fz_context* c, pdf_document* s, pdf_document* d) : ctx(c), src(s), dst(d) {}
    std::unordered_map<int, int> map;        // source object number -> its copy
    std::unordered_map<int, int> pages;      // source page -> destination page
    std::vector<int> annots;                 // destination objects that are annotation dictionaries
    std::vector<int> annotSources;           // ... and the source objects they were copied from
    std::vector<int> fields;                 // top-level form fields reached through widgets
    std::vector<std::pair<int, int>> ocgs;   // optional content groups copied: (source, destination)
    // When only some pages are copied: the annotations on them and the fields above each, the
    // only kids a copied field keeps (see fieldsOn). Null keeps every kid.
    const std::set<int>* kept = nullptr;

    // ---- source reads (borrowed objects; null when not there) ----------------------------------
    pdf_obj* srcObj(int num) { return peekObj(ctx, src, num); }
    pdf_obj* res(pdf_obj* o) { return o ? pdf_resolve_indirect(ctx, o) : nullptr; }
    bool isDict(pdf_obj* o) { return o && pdf_is_dict(ctx, o); }
    bool nameIs(pdf_obj* d, const char* k, const char* v)
    {
        pdf_obj* n = d ? pdf_dict_gets(ctx, d, k) : nullptr;
        return n && pdf_is_name(ctx, n) && !std::strcmp(pdf_to_name(ctx, n), v);
    }
    bool contains(pdf_obj* d, const char* k) { return d && pdf_dict_gets(ctx, d, k) != nullptr; }
    // The object number a `/Key` entry refers to (0 when absent or direct).
    int referenceOf(pdf_obj* d, const char* k)
    {
        pdf_obj* v = d ? pdf_dict_gets(ctx, d, k) : nullptr;
        return v && pdf_is_indirect(ctx, v) ? pdf_to_num(ctx, v) : 0;
    }
    // The direct array behind an entry (borrowed), null when not an array.
    pdf_obj* arrayOf(pdf_obj* v) { return v && pdf_is_array(ctx, res(v)) ? res(v) : nullptr; }

    // ---- the copy ----------------------------------------------------------------------------------
    void descend()
    {
        if (depth >= kMaxCopyDepth)
            fz_throw(ctx, FZ_ERROR_LIMIT, "the pages refer to objects nested more than %d levels deep", kMaxCopyDepth);
        ++depth;
    }

    // Copy indirect object `num` (once); its destination number.
    int copyRef(int num)
    {
        auto it = map.find(num);
        if (it != map.end())
            return it->second;
        // Reserve the number first so cycles (field <-> widget) terminate.
        const int fresh = reserveObject(ctx, dst);
        map.emplace(num, fresh);
        pdf_obj* obj = srcObj(num);
        if (nameIs(obj, "Type", "OCG"))
            ocgs.emplace_back(num, fresh);
        copyValueInto(num, fresh, obj, pdf_obj_num_is_stream(ctx, src, num));
        return fresh;
    }

    // Copies source object `srcNum`'s value `o` (a direct object) into reserved destination
    // object `newNum` (pdfcraft `dst.set(new, copied)`), as a stream when the source object is
    // one: its bytes as stored (decoded of nothing, decrypted), its dictionary copied.
    void copyValueInto(int srcNum, int newNum, pdf_obj* o, bool stream)
    {
        if (!o) {
            // A reference to nothing (a free slot): nothing to copy, the destination keeps the
            // null it was reserved with.
            return;
        }
        if (pdf_is_dict(ctx, o)) {
            pdf_obj* d = copyDict(o, newNum, srcNum);
            if (stream) {
                // A stream encrypted in itself (/Crypt) would read as the file elsewhere: refused.
                pdf_obj* filter = pdf_dict_get(ctx, d, PDF_NAME(Filter));
                bool crypt = false;
                const int filters = pdf_is_array(ctx, filter) ? pdf_array_len(ctx, filter) : filter ? 1 : 0;
                for (int i = 0; i < filters && !crypt; ++i) {
                    pdf_obj* f = pdf_is_array(ctx, filter) ? pdf_array_get(ctx, filter, i) : filter;
                    crypt = f && pdf_is_name(ctx, f) && !std::strcmp(pdf_to_name(ctx, f), "Crypt");
                }
                if (crypt) {
                    pdf_drop_obj(ctx, d);
                    fz_throw(ctx, FZ_ERROR_ARGUMENT, "an attached file is encrypted and the document was opened without its password: open it with the password to copy it");
                }
                fz_buffer* raw = pdf_load_raw_stream_number(ctx, src, srcNum);
                setStreamObject(ctx, dst, newNum, d, raw);
                fz_drop_buffer(ctx, raw);
                pdf_drop_obj(ctx, d);
            } else {
                setObject(ctx, dst, newNum, d);
                pdf_drop_obj(ctx, d);
            }
            return;
        }
        if (pdf_is_array(ctx, o)) {
            pdf_obj* a = pdf_new_array(ctx, dst, pdf_array_len(ctx, o));
            const int n = pdf_array_len(ctx, o);
            for (int i = 0; i < n; ++i)
                pdf_array_push_drop(ctx, a, copyValue(pdf_array_get(ctx, o, i)));
            setObject(ctx, dst, newNum, a);
            pdf_drop_obj(ctx, a);
            return;
        }
        setObject(ctx, dst, newNum, o);   // a plain value object (numbers, names, ...)
    }

    // Copies `o` and returns a new reference to the copy: an indirect reference for an indirect
    // source object, a direct object otherwise. Null when the source is a ResetForm/SubmitForm
    // action naming only fields left behind (pdfcraft `acts_on_none`).
    pdf_obj* copyValue(pdf_obj* o)
    {
        if (!o)
            return pdf_keep_obj(ctx, PDF_NULL);
        if (pdf_is_indirect(ctx, o)) {
            const int num = pdf_to_num(ctx, o);
            if (actsOnNone(o))
                return pdf_keep_obj(ctx, PDF_NULL);
            return pdf_new_indirect(ctx, dst, copyRef(num), 0);
        }
        if (pdf_is_dict(ctx, o) || pdf_is_array(ctx, o)) {
            descend();
            pdf_obj* out = nullptr;
            if (actsOnNone(o))
                out = pdf_keep_obj(ctx, PDF_NULL);
            else if (pdf_is_dict(ctx, o))
                out = copyDict(o, 0);
            else {
                out = pdf_new_array(ctx, dst, pdf_array_len(ctx, o));
                const int n = pdf_array_len(ctx, o);
                for (int i = 0; i < n; ++i)
                    pdf_array_push_drop(ctx, out, copyValue(pdf_array_get(ctx, o, i)));
            }
            --depth;
            return out;
        }
        return pdf_keep_obj(ctx, o);
    }

    // A dictionary of the source as a new dictionary of the destination (`thisNum`: the
    // destination object it will be, for the annotation and field lists; `srcNum` the source
    // object it is copied from, for the annotation fix-ups).
    pdf_obj* copyDict(pdf_obj* d, int thisNum, int srcNum = 0)
    {
        const bool isAnnot = nameIs(d, "Type", "Annot") || (contains(d, "Subtype") && contains(d, "Rect") && !contains(d, "Type"));
        const bool isField = contains(d, "FT") || (contains(d, "T") && contains(d, "Kids"));
        const bool listsFields = nameIs(d, "S", "SubmitForm") || nameIs(d, "S", "ResetForm") || nameIs(d, "S", "Hide");
        pdf_obj* out = pdf_new_dict(ctx, dst, pdf_dict_len(ctx, d));
        const int n = pdf_dict_len(ctx, d);
        for (int i = 0; i < n; ++i) {
            pdf_obj* key = pdf_dict_get_key(ctx, d, i);
            pdf_obj* v = pdf_dict_get_val(ctx, d, i);
            const char* k = pdf_to_name(ctx, key);
            if (isAnnot && skipOnAnnot(k))
                continue;
            // Destinations are rewritten afterwards (they may target pages copied later).
            if (isAnnot && (!std::strcmp(k, "Dest") || !std::strcmp(k, "A"))) {
                pdf_dict_put(ctx, out, key, v);
                continue;
            }
            // A field copied with some of the pages keeps only the kids kept (fieldsOn).
            if (isField && kept && !std::strcmp(k, "Kids")) {
                pdf_obj* list = arrayOf(v);
                pdf_obj* kids = pdf_new_array(ctx, dst, list ? pdf_array_len(ctx, list) : 1);
                if (list) {
                    const int len = pdf_array_len(ctx, list);
                    for (int j = 0; j < len; ++j) {
                        pdf_obj* kid = pdf_array_get(ctx, list, j);
                        if (kid && pdf_is_indirect(ctx, kid) && kept->count(pdf_to_num(ctx, kid)))
                            pdf_array_push_drop(ctx, kids, copyValue(kid));
                    }
                } else if (v && (!pdf_is_indirect(ctx, v) || kept->count(pdf_to_num(ctx, v)))) {
                    pdf_array_push_drop(ctx, kids, copyValue(v));
                }
                pdf_dict_put_drop(ctx, out, key, kids);
                continue;
            }
            // An action lists only the fields on the pages: one left behind would come along
            // with its value. Fields named by text stay.
            if (listsFields && kept && (!std::strcmp(k, "Fields") || !std::strcmp(k, "T"))) {
                pdf_obj* list = arrayOf(v);
                pdf_obj* entries = pdf_new_array(ctx, dst, list ? pdf_array_len(ctx, list) : 1);
                if (list) {
                    const int len = pdf_array_len(ctx, list);
                    for (int j = 0; j < len; ++j) {
                        pdf_obj* e = pdf_array_get(ctx, list, j);
                        if (e && (!pdf_is_indirect(ctx, e) || kept->count(pdf_to_num(ctx, e))))
                            pdf_array_push_drop(ctx, entries, copyValue(e));
                    }
                } else if (v && (!pdf_is_indirect(ctx, v) || kept->count(pdf_to_num(ctx, v)))) {
                    pdf_array_push_drop(ctx, entries, copyValue(v));
                }
                pdf_dict_put_drop(ctx, out, key, entries);
                continue;
            }
            pdf_dict_put_drop(ctx, out, key, copyValue(v));
        }
        if (thisNum) {
            if (isAnnot) {
                annots.push_back(thisNum);
                annotSources.push_back(srcNum);
            }
            // A field (or widget) without a parent is a top-level field.
            if (isField && !contains(d, "Parent"))
                fields.push_back(thisNum);
        }
        return out;
    }

    // Whether `o` is a reset or submit action that names only fields left behind (see `kept`).
    // Its copy would list none, and readers may take an empty list for every field, which is
    // what an omitted one means (ISO 32000-2 12.7.6). So it is not copied, nor are the actions
    // after it, as with a link to a page left behind. A list of fields to leave out
    // (Include/Exclude flag set) loses nothing.
    bool actsOnNone(pdf_obj* o)
    {
        if (!kept)
            return false;
        pdf_obj* action = nullptr;
        if (pdf_is_indirect(ctx, o)) {
            const int num = pdf_to_num(ctx, o);
            if (map.count(num))
                return false;                       // one copied already is not such an action
            action = res(o);
            if (action && !pdf_is_dict(ctx, action))
                action = nullptr;
        } else if (pdf_is_dict(ctx, o)) {
            action = o;
        }
        if (!action || !(nameIs(action, "S", "ResetForm") || nameIs(action, "S", "SubmitForm")))
            return false;
        pdf_obj* flags = res(pdf_dict_gets(ctx, action, "Flags"));
        if (flags && pdf_is_int(ctx, flags) && (pdf_to_int(ctx, flags) & 1))
            return false;
        pdf_obj* v = pdf_dict_gets(ctx, action, "Fields");
        if (!v)
            return false;
        pdf_obj* list = res(v);
        if (!list || pdf_is_array(ctx, list)) {
            const int len = list ? pdf_array_len(ctx, list) : 0;
            if (len == 0)
                return false;
            for (int i = 0; i < len; ++i) {
                pdf_obj* e = pdf_array_get(ctx, list, i);
                if (!e || !pdf_is_indirect(ctx, e) || kept->count(pdf_to_num(ctx, e)))
                    return false;
            }
            return true;
        }
        // A lone entry stands for a list of one.
        return pdf_is_indirect(ctx, v) && !kept->count(pdf_to_num(ctx, v));
    }

    // Map a source destination (explicit array or reference to one) to the destination
    // document; null if it targets a page that was not copied.
    pdf_obj* mapDest(pdf_obj* dest, int depth_)
    {
        if (!dest || depth_ > 4)
            return nullptr;
        dest = res(dest);
        if (!dest)
            return nullptr;
        if (pdf_is_name(ctx, dest) || pdf_is_string(ctx, dest)) {
            const std::string name = pdf_is_name(ctx, dest) ? pdf_to_name(ctx, dest) : pdf_to_text_string(ctx, dest);
            return mapDest(namedDest(ctx, src, name), depth_ + 1);
        }
        if (pdf_is_dict(ctx, dest))
            return mapDest(pdf_dict_get(ctx, dest, PDF_NAME(D)), depth_ + 1);
        if (!pdf_is_array(ctx, dest) || pdf_array_len(ctx, dest) == 0)
            return nullptr;
        pdf_obj* first = pdf_array_get(ctx, dest, 0);
        if (!first || !pdf_is_indirect(ctx, first))
            return nullptr;
        auto it = pages.find(pdf_to_num(ctx, first));
        if (it == pages.end())
            return nullptr;
        pdf_obj* out = pdf_new_array(ctx, dst, pdf_array_len(ctx, dest));
        const int n = pdf_array_len(ctx, dest);
        for (int i = 0; i < n; ++i)
            pdf_array_push_drop(ctx, out, i == 0 ? pdf_new_indirect(ctx, dst, it->second, 0) : pdf_keep_obj(ctx, pdf_array_get(ctx, dest, i)));
        return out;
    }

    // Rewrite /P, /Dest and GoTo actions on copied annotations (pdfcraft `fix_annotations`).
    // The source annotation tells what the copy's /Dest and /A came from: the destination is
    // read from the source, where named destinations resolve, and mapped through the page map.
    void fixAnnotations(const std::unordered_map<int, int>& annotPages)
    {
        for (size_t i = 0; i < annots.size(); ++i) {
            const int a = annots[i];
            const int srcAnnot = annotSources[i];
            pdf_obj* d = peekObj(ctx, dst, a);
            if (!pdf_is_dict(ctx, d))
                continue;
            pdf_obj* sd = peekObj(ctx, src, srcAnnot);
            auto p = annotPages.find(a);
            if (p != annotPages.end())
                pdf_dict_puts_drop(ctx, d, "P", pdf_new_indirect(ctx, dst, p->second, 0));
            // Destinations were copied as they were (the source's /Dest entry): rewrite.
            if (pdf_dict_gets(ctx, d, "Dest")) {
                if (pdf_obj* nd = mapDest(pdf_dict_gets(ctx, sd, "Dest"), 0))
                    pdf_dict_puts_drop(ctx, d, "Dest", nd);
                else
                    pdf_dict_dels(ctx, d, "Dest");
            }
            if (pdf_dict_gets(ctx, d, "A")) {
                pdf_obj* srcA = res(pdf_dict_gets(ctx, sd, "A"));
                if (pdf_is_dict(ctx, srcA) && nameIs(srcA, "S", "GoTo")) {
                    if (pdf_obj* nd = mapDest(pdf_dict_gets(ctx, srcA, "D"), 0)) {
                        pdf_obj* na = pdf_new_dict(ctx, dst, 2);
                        pdf_dict_puts_drop(ctx, na, "S", pdf_new_name(ctx, "GoTo"));
                        pdf_dict_puts_drop(ctx, na, "D", nd);
                        pdf_dict_puts_drop(ctx, d, "A", na);
                    } else {
                        pdf_dict_dels(ctx, d, "A");
                    }
                } else if (actsOnNone(pdf_dict_gets(ctx, sd, "A"))) {
                    pdf_dict_dels(ctx, d, "A");
                }
                // Other actions (URI, Launch, JavaScript...) carry no page references; the copy
                // shares what the first copy of the action brought along (the map).
            }
        }
        annots.clear();
        annotSources.clear();
    }
};

// ---- fields (pdfcraft import/fields.rs) ---------------------------------------------------------

// `prefix.name`, or `name` at the top level.
std::string qualified(const std::string& prefix, const std::string& name)
{
    return prefix.empty() ? name : prefix + "." + name;
}

std::string qualifiedOptional(const std::string& prefix, const std::string& name)
{
    return name.empty() ? prefix : qualified(prefix, name);
}

// The kids of field `num` (their object numbers), in order.
std::vector<int> kidsOf(fz_context* ctx, pdf_document* doc, int num)
{
    std::vector<int> out;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = peekObj(c, doc, num);
        pdf_obj* kids = d ? pdf_resolve_indirect(c, pdf_dict_gets(c, d, "Kids")) : nullptr;
        if (!kids || !pdf_is_array(c, kids))
            return;
        const int n = pdf_array_len(c, kids);
        for (int i = 0; i < n; ++i) {
            pdf_obj* k = pdf_array_get(c, kids, i);
            if (k && pdf_is_indirect(c, k))
                out.push_back(pdf_to_num(c, k));
        }
    });
    return out;
}

// The /T of field `num` as text.
std::string fieldT(fz_context* ctx, pdf_document* doc, int num)
{
    std::string out;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = peekObj(c, doc, num);
        if (d)
            out = textOf(c, d, "T");
    });
    return out;
}

// Record the fully-qualified names of one field tree. Cycle- and depth-safe.
void collectNames(fz_context* ctx, pdf_document* doc, int node, const std::string& prefix, std::set<int>& seen, int depth, std::set<std::string>& out)
{
    if (depth > 32 || !seen.insert(node).second)
        return;
    const std::string name = fieldT(ctx, doc, node);
    const std::string next = qualifiedOptional(prefix, name);
    if (!name.empty())
        out.insert(next);
    for (int kid : kidsOf(ctx, doc, node))
        collectNames(ctx, doc, kid, next, seen, depth + 1, out);
}

// A document's field trees, wherever they are rooted: the /AcroForm /Fields entries, and the
// fields behind widgets on pages (climbed to their root, for forms that never registered them).
std::vector<int> fieldRoots(fz_context* ctx, pdf_document* doc)
{
    std::vector<int> roots;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        pdf_obj* acro = root ? pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(AcroForm))) : nullptr;
        pdf_obj* list = acro ? pdf_resolve_indirect(c, pdf_dict_get(c, acro, PDF_NAME(Fields))) : nullptr;
        if (list && pdf_is_array(c, list)) {
            const int n = pdf_array_len(c, list);
            for (int i = 0; i < n; ++i) {
                pdf_obj* f = pdf_array_get(c, list, i);
                if (f && pdf_is_indirect(c, f))
                    roots.push_back(pdf_to_num(c, f));
            }
        }
    });
    for (int page : pageNumbers(ctx, doc)) {
        std::vector<int> widgets;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* d = peekObj(c, doc, page);
            pdf_obj* annots = d ? pdf_resolve_indirect(c, pdf_dict_gets(c, d, "Annots")) : nullptr;
            if (!annots || !pdf_is_array(c, annots))
                return;
            const int n = pdf_array_len(c, annots);
            for (int i = 0; i < n; ++i) {
                pdf_obj* a = pdf_array_get(c, annots, i);
                pdf_obj* w = a ? pdf_resolve_indirect(c, a) : nullptr;
                if (!w || !pdf_is_dict(c, w))
                    continue;
                pdf_obj* st = pdf_resolve_indirect(c, pdf_dict_gets(c, w, "Subtype"));
                if (!st || !pdf_is_name(c, st) || std::strcmp(pdf_to_name(c, st), "Widget"))
                    continue;
                if (a && pdf_is_indirect(c, a))
                    widgets.push_back(pdf_to_num(c, a));
            }
        });
        for (int w : widgets) {
            // Walk up to the field the widget belongs to, however deep it sits; a widget that
            // is its own field is its own root.
            int root = w, up = 0, parent = 0;
            std::set<int> visited{ w };
            bool ok = true;
            while (ok) {
                guarded(ctx, [&](fz_context* c) {
                    pdf_obj* d = peekObj(c, doc, root);
                    pdf_obj* p = d ? pdf_dict_gets(c, d, "Parent") : nullptr;
                    parent = p && pdf_is_indirect(c, p) ? pdf_to_num(c, p) : 0;
                });
                if (!parent)
                    break;
                if (up >= 32 || !visited.insert(parent).second)
                    break;
                guarded(ctx, [&](fz_context* c) { ok = pdf_is_dict(c, peekObj(c, doc, parent)) != 0; });
                if (!ok)
                    break;
                root = parent;
                ++up;
            }
            roots.push_back(root);
        }
    }
    return roots;
}

// What one planRenames call remembers: the nodes it visited, the incoming tree's own names (so
// an earlier rename does not steal a later sibling's name), and for each colliding name the
// suffix to try next.
struct RenameWalk {
    std::set<int> seen;
    std::set<std::string> reserved;
    std::unordered_map<std::string, uint32_t> next;
};

struct PlannedRename { int node; std::string newT, oldName, newName; };

// Walk field trees `roots` in `doc` and plan the renames that would keep every name separate
// from `taken`: each node's fully-qualified name joins `taken` (so a later field of the same
// import collides with an earlier one), and a node already taken is renamed to the first free
// variant of its own /T. Read-only.
void planRenamesUnder(fz_context* ctx, pdf_document* doc, int node, const std::string& prefix, std::set<std::string>& taken, RenameWalk& walk, int depth, std::vector<PlannedRename>& planned)
{
    if (depth > 32 || !walk.seen.insert(node).second)
        return;
    bool isDict = false;
    guarded(ctx, [&](fz_context* c) { isDict = pdf_is_dict(c, peekObj(c, doc, node)) != 0; });
    if (!isDict)
        return;
    std::string name = fieldT(ctx, doc, node);
    if (!name.empty()) {
        const std::string fqn = qualified(prefix, name);
        if (taken.count(fqn)) {
            // `taken` only grows, so every suffix below the last one handed out for this name is
            // still taken: resume there instead of at 1.
            uint32_t n = 1;
            if (auto it = walk.next.find(fqn); it != walk.next.end())
                n = it->second;
            std::string variant, candidate;
            for (;;) {
                variant = name + "-" + std::to_string(n);
                candidate = qualified(prefix, variant);
                if (!taken.count(candidate) && !walk.reserved.count(candidate))
                    break;
                ++n;
            }
            walk.next[fqn] = n + 1;
            planned.push_back({ node, variant, fqn, candidate });
            taken.insert(candidate);
            name = variant;
        } else {
            taken.insert(fqn);
        }
    }
    const std::string next = qualifiedOptional(prefix, name);
    for (int kid : kidsOf(ctx, doc, node))
        planRenamesUnder(ctx, doc, kid, next, taken, walk, depth + 1, planned);
}

std::vector<PlannedRename> planRenames(fz_context* ctx, pdf_document* doc, const std::vector<int>& roots, std::set<std::string>& taken)
{
    RenameWalk walk;
    for (int root : roots)
        collectNames(ctx, doc, root, "", walk.seen, 0, walk.reserved);
    walk.seen.clear();
    std::vector<PlannedRename> planned;
    for (int root : roots)
        planRenamesUnder(ctx, doc, root, "", taken, walk, 0, planned);
    return planned;
}

// The field names in use in `doc`: every name in its form, and every name hanging only off a
// page's widgets - a field the form never lists still owns its name.
std::set<std::string> takenFieldNames(fz_context* ctx, pdf_document* doc)
{
    std::set<std::string> taken;
    std::set<int> seen;
    for (int root : fieldRoots(ctx, doc))
        collectNames(ctx, doc, root, "", seen, 0, taken);
    return taken;
}

// Rename the top-level fields about to be registered in `dst` whose fully-qualified names are
// already taken, so each imported field stays its own field. Returns what was renamed (old ->
// new fully-qualified name), in order.
std::vector<std::pair<std::string, std::string>> resolveFieldConflicts(fz_context* ctx, pdf_document* dst, const std::vector<int>& fields)
{
    std::set<std::string> taken = takenFieldNames(ctx, dst);
    std::vector<PlannedRename> planned = planRenames(ctx, dst, fields, taken);
    std::vector<std::pair<std::string, std::string>> renamed;
    for (const PlannedRename& p : planned) {
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* d = pdf_keep_obj(c, peekObj(c, dst, p.node));
            pdf_dict_puts_drop(ctx, d, "T", pdf_new_text_string(c, p.newT.c_str()));
            pdf_drop_obj(c, d);
        });
        renamed.emplace_back(p.oldName, p.newName);
    }
    return renamed;
}

// Add `kid` to `field`'s /Kids, in the array object itself when /Kids is one, so the field keeps
// its other widgets.
void addKid(fz_context* ctx, pdf_document* dst, int field, int kid)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* fd = pdf_keep_obj(c, peekObj(c, dst, field));
        pdf_obj* k = fd ? pdf_dict_gets(c, fd, "Kids") : nullptr;
        if (k && pdf_is_indirect(c, k)) {
            pdf_obj* list = pdf_keep_obj(c, pdf_resolve_indirect(c, k));
            if (pdf_is_array(c, list))
                pdf_array_push_drop(c, list, pdf_new_indirect(c, dst, kid, 0));
            pdf_drop_obj(c, list);
        } else if (fd && pdf_is_dict(c, fd)) {
            pdf_obj* kids = pdf_is_array(c, k) ? pdf_copy_array(c, k) : pdf_new_array(c, dst, 1);
            pdf_array_push_drop(c, kids, pdf_new_indirect(c, dst, kid, 0));
            pdf_dict_puts_drop(ctx, fd, "Kids", kids);
        }
        pdf_drop_obj(c, fd);
    });
}

// Take `kid` out of field `field`'s /Kids (direct or held in an array object of its own). Only an
// array is rewritten: /Kids pointing at anything else (a font, in a hostile file) is left as it is.
void removeKid(fz_context* ctx, pdf_document* dst, int field, int kid)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* fd = pdf_keep_obj(c, peekObj(c, dst, field));
        pdf_obj* k = fd ? pdf_dict_gets(c, fd, "Kids") : nullptr;
        if (k && pdf_is_indirect(c, k)) {
            pdf_obj* list = pdf_keep_obj(c, pdf_resolve_indirect(c, k));
            if (pdf_is_array(c, list)) {
                pdf_obj* kept = pdf_new_array(c, dst, pdf_array_len(c, list));
                const int n = pdf_array_len(c, list);
                for (int i = 0; i < n; ++i) {
                    pdf_obj* x = pdf_array_get(c, list, i);
                    if (!(x && pdf_is_indirect(c, x) && pdf_to_num(c, x) == kid))
                        pdf_array_push(c, kept, x);
                }
                setObject(c, dst, pdf_to_num(c, k), kept);
                pdf_drop_obj(c, kept);
            }
            pdf_drop_obj(c, list);
        } else if (fd && pdf_is_dict(c, fd) && k && pdf_is_array(c, k)) {
            pdf_obj* kept = pdf_new_array(c, dst, pdf_array_len(c, k));
            const int n = pdf_array_len(c, k);
            for (int i = 0; i < n; ++i) {
                pdf_obj* x = pdf_array_get(c, k, i);
                if (!(x && pdf_is_indirect(c, x) && pdf_to_num(c, x) == kid))
                    pdf_array_push(c, kept, x);
            }
            pdf_dict_puts_drop(ctx, fd, "Kids", kept);
        }
        pdf_drop_obj(c, fd);
    });
}

// Partition a combined field/widget dictionary into (field keys, widget keys), including the
// two additional-action namespaces (ISO 32000-1 tables 194/196). Both results are new
// dictionaries (the caller owns them); `src` resolves /AA.
void fieldAndWidget(fz_context* ctx, pdf_document* src, pdf_obj* d, pdf_obj** fieldOut, pdf_obj** widgetOut)
{
    pdf_obj* field = pdf_new_dict(ctx, src, 8);
    pdf_obj* child = pdf_new_dict(ctx, src, 8);
    const int n = pdf_dict_len(ctx, d);
    for (int i = 0; i < n; ++i) {
        pdf_obj* key = pdf_dict_get_key(ctx, d, i);
        pdf_obj* v = pdf_dict_get_val(ctx, d, i);
        const char* k = pdf_to_name(ctx, key);
        if (!std::strcmp(k, "AA")) {
            pdf_obj* actions = pdf_resolve_indirect(ctx, v);
            if (!pdf_is_dict(ctx, actions))
                continue;
            pdf_obj* fieldActions = pdf_new_dict(ctx, src, 2);
            pdf_obj* widgetActions = pdf_new_dict(ctx, src, 2);
            const int m = pdf_dict_len(ctx, actions);
            for (int j = 0; j < m; ++j) {
                pdf_obj* trigger = pdf_dict_get_key(ctx, actions, j);
                pdf_obj* action = pdf_dict_get_val(ctx, actions, j);
                pdf_dict_put(ctx, widgetTrigger(pdf_to_name(ctx, trigger)) ? widgetActions : fieldActions, trigger, action);
            }
            if (pdf_dict_len(ctx, fieldActions) > 0)
                pdf_dict_put(ctx, field, key, fieldActions);
            if (pdf_dict_len(ctx, widgetActions) > 0)
                pdf_dict_put(ctx, child, key, widgetActions);
            pdf_drop_obj(ctx, fieldActions);
            pdf_drop_obj(ctx, widgetActions);
        } else if (widgetKey(k)) {
            pdf_dict_put(ctx, child, key, v);
        } else {
            pdf_dict_put(ctx, field, key, v);
        }
    }
    *fieldOut = field;
    *widgetOut = child;
}

// PdfCraft patch (#1810): split a widget that doubles as its own field into a parent field
// holding the field keys (name, value, flags...) and a widget child holding the annotation keys
// (rectangle, appearance, page). The parent takes the widget's place among the top-level fields.
void splitOwnField(fz_context* ctx, pdf_document* dst, std::vector<int>& fields, int widget)
{
    pdf_obj* d = pdf_keep_obj(ctx, peekObj(ctx, dst, widget));
    if (!pdf_is_dict(ctx, d)) {
        pdf_drop_obj(ctx, d);
        return;
    }
    pdf_obj* field = nullptr, *child = nullptr;
    fieldAndWidget(ctx, dst, d, &field, &child);
    pdf_drop_obj(ctx, d);
    const int parent = reserveObject(ctx, dst);
    pdf_obj* kids = pdf_new_array(ctx, dst, 1);
    pdf_array_push_drop(ctx, kids, pdf_new_indirect(ctx, dst, widget, 0));
    pdf_dict_puts_drop(ctx, field, "Kids", kids);
    pdf_dict_puts_drop(ctx, child, "Parent", pdf_new_indirect(ctx, dst, parent, 0));
    setObject(ctx, dst, parent, field);
    setObject(ctx, dst, widget, child);
    pdf_drop_obj(ctx, field);
    pdf_drop_obj(ctx, child);
    for (int& f : fields)
        if (f == widget)
            f = parent;
}

// Add top-level fields to the destination's /AcroForm /Fields (creating the form if needed).
void registerFields(fz_context* ctx, pdf_document* dst, const std::vector<int>& fields)
{
    if (fields.empty())
        return;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, dst), PDF_NAME(Root));
        pdf_obj* acro = pdf_dict_get(c, root, PDF_NAME(AcroForm));
        const bool indirect = acro && pdf_is_indirect(c, acro);
        pdf_obj* form = acro ? pdf_resolve_indirect(c, acro) : nullptr;
        if (!pdf_is_dict(c, form))
            form = pdf_new_dict(c, dst, 2);
        pdf_obj* list = pdf_dict_gets(c, form, "Fields");
        list = list ? pdf_resolve_indirect(c, list) : nullptr;
        pdf_obj* merged = pdf_is_array(c, list) ? pdf_copy_array(c, list) : pdf_new_array(c, dst, static_cast<int>(fields.size()));
        std::set<int> listed;
        const int n = pdf_array_len(c, merged);
        for (int i = 0; i < n; ++i) {
            pdf_obj* f = pdf_array_get(c, merged, i);
            if (f && pdf_is_indirect(c, f))
                listed.insert(pdf_to_num(c, f));
        }
        for (int f : fields)
            if (listed.insert(f).second)
                pdf_array_push_drop(c, merged, pdf_new_indirect(c, dst, f, 0));
        pdf_dict_puts_drop(ctx, form, "Fields", merged);
        if (indirect)
            setObject(c, dst, pdf_to_num(c, acro), form);
        else
            pdf_dict_put_drop(c, root, PDF_NAME(AcroForm), pdf_add_object_drop(c, dst, form));
    });
}

// Register copied optional content groups in the destination's /OCProperties, keeping each
// layer's default visibility from the source.
void registerLayers(fz_context* ctx, pdf_document* dst, pdf_document* src, const std::vector<std::pair<int, int>>& ocgs)
{
    if (ocgs.empty())
        return;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* srcRoot = pdf_dict_get(c, pdf_trailer(c, src), PDF_NAME(Root));
        pdf_obj* srcProps = srcRoot ? pdf_resolve_indirect(c, pdf_dict_get(c, srcRoot, PDF_NAME(OCProperties))) : nullptr;
        pdf_obj* srcConfig = pdf_is_dict(c, srcProps) ? pdf_resolve_indirect(c, pdf_dict_get(c, srcProps, PDF_NAME(D))) : nullptr;
        auto list = [&](pdf_obj* d, const char* k) -> pdf_obj* {
            pdf_obj* v = d ? pdf_dict_gets(c, d, k) : nullptr;
            v = v ? pdf_resolve_indirect(c, v) : nullptr;
            return pdf_is_array(c, v) ? v : nullptr;
        };
        pdf_obj* srcOn = list(srcConfig, "ON"), *srcOff = list(srcConfig, "OFF");
        auto containsRef = [&](pdf_obj* arr, int num) {
            if (!arr)
                return false;
            const int n = pdf_array_len(c, arr);
            for (int i = 0; i < n; ++i) {
                pdf_obj* x = pdf_array_get(c, arr, i);
                if (x && pdf_is_indirect(c, x) && pdf_to_num(c, x) == num)
                    return true;
            }
            return false;
        };
        // With /BaseState /OFF, a layer is hidden unless /ON lists it (8.11.4.3, Table 101).
        const bool baseOff = srcConfig && nameOf(c, srcConfig, "BaseState") == "OFF";
        auto hidden = [&](int num) { return containsRef(srcOff, num) || (baseOff && !containsRef(srcOn, num)); };

        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, dst), PDF_NAME(Root));
        pdf_obj* props = pdf_dict_get(c, root, PDF_NAME(OCProperties));
        const bool indirect = props && pdf_is_indirect(c, props);
        pdf_obj* propsDict = props ? pdf_resolve_indirect(c, props) : nullptr;
        if (!pdf_is_dict(c, propsDict))
            propsDict = pdf_new_dict(c, dst, 2);
        pdf_obj* all = list(propsDict, "OCGs");
        pdf_obj* allOut = all ? pdf_copy_array(c, all) : pdf_new_array(c, dst, static_cast<int>(ocgs.size()));
        pdf_obj* config = nullptr;
        pdf_obj* configIn = pdf_dict_get(c, propsDict, PDF_NAME(D));
        configIn = configIn ? pdf_resolve_indirect(c, configIn) : nullptr;
        config = pdf_is_dict(c, configIn) ? configIn : pdf_new_dict(c, dst, 4);
        pdf_obj* on = list(config, "ON"), *off = list(config, "OFF"), *order = list(config, "Order");
        pdf_obj* onOut = on ? pdf_copy_array(c, on) : pdf_new_array(c, dst, 4);
        pdf_obj* offOut = off ? pdf_copy_array(c, off) : pdf_new_array(c, dst, 4);
        pdf_obj* orderOut = order ? pdf_copy_array(c, order) : pdf_new_array(c, dst, 4);
        for (const auto& [from, to] : ocgs) {
            if (containsRef(allOut, to))
                continue;
            pdf_array_push_drop(c, allOut, pdf_new_indirect(c, dst, to, 0));
            pdf_array_push_drop(c, orderOut, pdf_new_indirect(c, dst, to, 0));
            pdf_array_push(c, hidden(from) ? offOut : onOut, pdf_new_indirect(c, dst, to, 0));
        }
        pdf_dict_puts_drop(ctx, propsDict, "OCGs", allOut);
        pdf_dict_puts_drop(ctx, config, "ON", onOut);
        pdf_dict_puts_drop(ctx, config, "OFF", offOut);
        pdf_dict_puts_drop(ctx, config, "Order", orderOut);
        pdf_dict_put_drop(ctx, propsDict, PDF_NAME(D), config);
        if (indirect)
            setObject(c, dst, pdf_to_num(c, props), propsDict);
        else
            pdf_dict_put_drop(c, root, PDF_NAME(OCProperties), pdf_add_object_drop(c, dst, propsDict));
    });
}

// The annotations on `pages` and, above each widget among them, its fields up to the top one.
// A field copied with those pages keeps only these kids.
std::set<int> fieldsOn(fz_context* ctx, pdf_document* src, const std::unordered_map<int, int>& pages)
{
    std::set<int> kept;
    for (const auto& [page, _] : pages) {
        std::vector<int> annots;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* d = peekObj(c, src, page);
            pdf_obj* list = d ? pdf_resolve_indirect(c, pdf_dict_gets(c, d, "Annots")) : nullptr;
            if (!pdf_is_array(c, list))
                return;
            const int n = pdf_array_len(c, list);
            for (int i = 0; i < n; ++i) {
                pdf_obj* a = pdf_array_get(c, list, i);
                int at = a && pdf_is_indirect(c, a) ? pdf_to_num(c, a) : 0;
                if (!at) {
                    pdf_obj* w = a ? pdf_resolve_indirect(c, a) : nullptr;
                    pdf_obj* p = w ? pdf_dict_gets(c, w, "Parent") : nullptr;
                    at = p && pdf_is_indirect(c, p) ? pdf_to_num(c, p) : 0;
                }
                if (at)
                    annots.push_back(at);
            }
        });
        for (int at : annots) {
            // Up the field tree, as deep as a copy may go, and once.
            for (int i = 0; i < kMaxCopyDepth && at && kept.insert(at).second; ++i) {
                int parent = 0;
                guarded(ctx, [&](fz_context* c) {
                    pdf_obj* d = peekObj(c, src, at);
                    pdf_obj* p = d ? pdf_dict_gets(c, d, "Parent") : nullptr;
                    parent = p && pdf_is_indirect(c, p) ? pdf_to_num(c, p) : 0;
                });
                at = parent;
            }
        }
    }
    return kept;
}

// A page's /Resources with the names that only its page-tree ancestors list, as a new direct
// object (the caller owns it); null when they add nothing to the dictionary it would have anyway.
// Readers look a resource name up the page and then up the tree, so a page that lists its font
// but inherits its images still shows them. A copy hangs from another tree, so it must list them
// itself or it draws nothing of them (#1628). The page's entry wins over an ancestor's, and a
// nearer ancestor's over a farther one's.
pdf_obj* resourcesWithAncestors(fz_context* ctx, pdf_document* src, pdf_obj* page)
{
    pdf_obj* merged = pdf_is_dict(ctx, pdf_resolve_indirect(ctx, pdf_dict_gets(ctx, page, "Resources"))) ? pdf_keep_obj(ctx, pdf_resolve_indirect(ctx, pdf_dict_gets(ctx, page, "Resources"))) : nullptr;
    bool added = false;
    std::set<int> seen;
    int parent = organize::numOf(ctx, pdf_dict_gets(ctx, page, "Parent"));
    while (parent && seen.insert(parent).second && seen.size() <= 256) {
        pdf_obj* node = peekObj(ctx, src, parent);
        if (!pdf_is_dict(ctx, node))
            break;
        pdf_obj* p = pdf_dict_gets(ctx, node, "Parent");
        parent = organize::numOf(ctx, p);
        pdf_obj* theirs = pdf_resolve_indirect(ctx, pdf_dict_gets(ctx, node, "Resources"));
        if (!pdf_is_dict(ctx, theirs))
            continue;
        if (!pdf_is_dict(ctx, merged)) {
            merged = pdf_keep_obj(ctx, theirs);
            continue;
        }
        const int n = pdf_dict_len(ctx, theirs);
        for (int i = 0; i < n; ++i) {
            pdf_obj* category = pdf_dict_get_key(ctx, theirs, i);
            pdf_obj* entries = pdf_resolve_indirect(ctx, pdf_dict_get_val(ctx, theirs, i));
            pdf_obj* mineCat = pdf_resolve_indirect(ctx, pdf_dict_get(ctx, merged, category));
            if (!pdf_dict_get(ctx, merged, category)) {
                pdf_dict_put(ctx, merged, category, entries);        // a reference to the ancestor's
                added = true;
            } else if (pdf_is_dict(ctx, mineCat) && pdf_is_dict(ctx, entries)) {
                const int before = pdf_dict_len(ctx, mineCat);
                pdf_obj* names = pdf_copy_dict(ctx, mineCat);
                const int m = pdf_dict_len(ctx, entries);
                for (int j = 0; j < m; ++j)
                    if (!pdf_dict_get(ctx, names, pdf_dict_get_key(ctx, entries, j)))
                        pdf_dict_put(ctx, names, pdf_dict_get_key(ctx, entries, j), pdf_dict_get_val(ctx, entries, j));
                if (pdf_dict_len(ctx, names) > before) {
                    pdf_dict_put(ctx, merged, category, names);
                    added = true;
                }
                pdf_drop_obj(ctx, names);
            }
            // /ProcSet and the like: the page's own value stands.
        }
    }
    if (!added) {
        pdf_drop_obj(ctx, merged);
        return nullptr;
    }
    return merged;
}

// What importPagesMapped copied (organize.h ImportedPages).
using Imported = organize::ImportedPages;

// The inner page copy, inside one guarded(): builds page `newNum` from source page `page`
// (pdfcraft import_pages_mapped's loop body). `own`: a second copier for a repeated page's own
// annotations (shares the page map and the kept set), or null.
void copyPageInto(Copier& c, int page, int newNum, bool repeat, Copier* own, std::unordered_map<int, int>& annotPages, pdf_obj* inherited)
{
    fz_context* ctx = c.ctx;
    pdf_document* src = c.src, *dst = c.dst;
    pdf_obj* srcDict = peekObj(ctx, src, page);
    pdf_obj* resources = resourcesWithAncestors(ctx, src, srcDict);
    pdf_obj* d = pdf_new_dict(ctx, dst, pdf_dict_len(ctx, srcDict) + 4);
    const int n = pdf_dict_len(ctx, srcDict);
    for (int i = 0; i < n; ++i) {
        pdf_obj* key = pdf_dict_get_key(ctx, srcDict, i);
        pdf_obj* v = pdf_dict_get_val(ctx, srcDict, i);
        const char* k = pdf_to_name(ctx, key);
        if (skipOnPage(k) || (!std::strcmp(k, "Resources") && resources))
            continue;
        if (!std::strcmp(k, "Annots")) {
            pdf_obj* list = pdf_resolve_indirect(ctx, v);
            list = pdf_is_array(ctx, list) ? list : nullptr;
            pdf_obj* out = pdf_new_array(ctx, dst, list ? pdf_array_len(ctx, list) : 0);
            const int len = list ? pdf_array_len(ctx, list) : 0;
            for (int j = 0; j < len; ++j) {
                pdf_obj* a = pdf_array_get(ctx, list, j);
                pdf_obj* resolved = pdf_resolve_indirect(ctx, a);
                const bool isWidget = resolved && pdf_is_dict(ctx, resolved) && c.nameIs(resolved, "Subtype", "Widget");
                const int parent = isWidget ? c.referenceOf(resolved, "Parent") : 0;
                // On a repeated page a form field's widget becomes one more widget of the same
                // field (copied already with the page's first copy): one field, one value, shown
                // on both pages (#1429).
                if (repeat && parent) {
                    auto copied = c.map.find(parent);
                    if (copied != c.map.end()) {
                        const int r = reserveObject(ctx, dst);
                        c.copyValueInto(0, r, resolved, false);
                        addKid(ctx, dst, copied->second, r);
                        annotPages[r] = newNum;
                        pdf_array_push_drop(ctx, out, pdf_new_indirect(ctx, dst, r, 0));
                        continue;
                    }
                }
                // A widget that is its own field (no parent to hang a second widget on): on its
                // first copy it is split into a parent field and a widget child (#1810); every
                // later copy of the page gets one more widget child of that field.
                const bool ownField = isWidget && !c.contains(resolved, "Parent");
                if (ownField && a && pdf_is_indirect(ctx, a)) {
                    auto first = c.map.find(pdf_to_num(ctx, a));
                    int firstParent = 0;
                    if (first != c.map.end())
                        firstParent = c.referenceOf(peekObj(ctx, dst, first->second), "Parent");
                    if (firstParent) {
                        const int copiedNum = reserveObject(ctx, dst);
                        c.copyValueInto(0, copiedNum, resolved, false);
                        pdf_obj* cd = peekObj(ctx, dst, copiedNum);
                        pdf_obj* fieldPart = nullptr, *widgetPart = nullptr;
                        fieldAndWidget(ctx, dst, cd, &fieldPart, &widgetPart);
                        pdf_dict_puts_drop(ctx, widgetPart, "Parent", pdf_new_indirect(ctx, dst, firstParent, 0));
                        // The new widget is not a field root of its own.
                        c.fields.erase(std::remove(c.fields.begin(), c.fields.end(), copiedNum), c.fields.end());
                        setObject(ctx, dst, copiedNum, widgetPart);
                        pdf_drop_obj(ctx, fieldPart);
                        pdf_drop_obj(ctx, widgetPart);
                        addKid(ctx, dst, firstParent, copiedNum);
                        annotPages[copiedNum] = newNum;
                        pdf_array_push_drop(ctx, out, pdf_new_indirect(ctx, dst, copiedNum, 0));
                        continue;
                    }
                }
                Copier& annots = ownField ? c : (own ? *own : c);
                // Direct (inline) annotation dictionaries become indirect objects, so every
                // copied annotation can be fixed up the same way.
                int r = 0;
                if (a && pdf_is_indirect(ctx, a)) {
                    r = annots.copyRef(pdf_to_num(ctx, a));
                } else if (a && pdf_is_dict(ctx, a)) {
                    r = reserveObject(ctx, dst);
                    annots.copyValueInto(0, r, resolved, false);
                } else {
                    continue;
                }
                if (ownField && std::find(c.fields.begin(), c.fields.end(), r) != c.fields.end())
                    splitOwnField(ctx, dst, c.fields, r);
                annotPages[r] = newNum;
                pdf_array_push_drop(ctx, out, pdf_new_indirect(ctx, dst, r, 0));
            }
            pdf_dict_puts_drop(ctx, d, "Annots", out);
            continue;
        }
        pdf_dict_put_drop(ctx, d, key, c.copyValue(v));
    }
    if (resources) {
        pdf_dict_puts_drop(ctx, d, "Resources", c.copyValue(resources));
        pdf_drop_obj(ctx, resources);
    }
    for (const char* k : organize::kInheritable) {
        if (!pdf_dict_gets(ctx, d, k)) {
            if (pdf_obj* v = pdf_dict_gets(ctx, inherited, k))
                pdf_dict_puts_drop(ctx, d, k, c.copyValue(v));
        }
    }
    pdf_dict_puts_drop(ctx, d, "Type", pdf_new_name(ctx, "Page"));
    pdf_dict_puts_drop(ctx, d, "Parent", pdf_new_indirect(ctx, dst, organize::numOf(ctx, pagesRootRef(ctx, dst).get()), 0));
    setObject(ctx, dst, newNum, d);
    pdf_drop_obj(ctx, d);
    // The repeat's own annotations are fixed up, its fields and layers registered, with the rest.
    if (own) {
        c.annots.insert(c.annots.end(), own->annots.begin(), own->annots.end());
        c.annotSources.insert(c.annotSources.end(), own->annotSources.begin(), own->annotSources.end());
        c.fields.insert(c.fields.end(), own->fields.begin(), own->fields.end());
        c.ocgs.insert(c.ocgs.end(), own->ocgs.begin(), own->ocgs.end());
    }
}

// Copy pages `srcPages` (0-based, in the given order) of `src` into `dst`, inserting them at
// position `at`, resolving field-name collisions per `conflicts`. Throws outside every fz_try.
} // namespace

namespace organize {

ImportedPages importPagesMapped(fz_context* ctx, pdf_document* dst, pdf_document* src, const std::vector<int>& srcPages, int at, Document::FieldConflicts conflicts)
{
    const std::vector<int> source = pageNumbers(ctx, src);
    for (int i : srcPages)
        if (i < 0 || i >= static_cast<int>(source.size()))
            fail("page " + std::to_string(static_cast<long long>(i) + 1) + " does not exist");
    const std::vector<int> existing = pageNumbers(ctx, dst);
    Copier c{ ctx, src, dst };
    std::set<int> kept;
    std::vector<std::pair<int, int>> targets;        // (source page, destination page)
    {
        // Allocate every destination page first, so destinations between copied pages resolve.
        std::vector<int> wanted;
        for (int i : srcPages)
            wanted.push_back(source[static_cast<size_t>(i)]);
        guarded(ctx, [&](fz_context*) {
            for (int page : wanted) {
                auto n = c.pages.find(page);
                int newNum = n != c.pages.end() ? n->second : reserveObject(ctx, dst);   // the same page requested twice gets a second copy below
                c.pages[page] = newNum;
                targets.emplace_back(page, newNum);
            }
            // Of some of the pages, a field keeps only the kids that lead to a widget on them.
            if (std::set<int>(wanted.begin(), wanted.end()).size() < source.size()) {
                kept = fieldsOn(ctx, src, c.pages);
                c.kept = &kept;
            }
        });
    }
    std::unordered_map<int, int> annotPages;
    std::vector<int> newPages;
    std::set<int> done;
    // The inherited attributes of each source page (as `walk` reports them), built before the copy.
    std::vector<ObjRef> inherited;
    for (const auto& [page, newNum] : targets) {
        const bool repeat = done.count(page) != 0;
        const int target = repeat ? reserveObject(ctx, dst) : newNum;
        pdf_obj* attrs = nullptr;
        // A page listed twice: a second, independent page object sharing resources, and with
        // copies of its own annotations. `own` copies those with its own object map.
        Copier own{ ctx, src, dst };
        guarded(ctx, [&](fz_context*) {
            own.pages = c.pages;
            own.kept = c.kept;
            // The inheritable attributes, read before the copy: the nearest node that sets each.
            attrs = pdf_new_dict(ctx, dst, 4);
            for (const char* k : organize::kInheritable) {
                pdf_obj* pageDict = peekObj(ctx, src, page);
                if (pdf_dict_gets(ctx, pageDict, k))
                    continue;                                  // its own: nothing to push down
                pdf_obj* key = pdf_new_name(ctx, k);
                if (pdf_obj* v = pdf_dict_get_inheritable(ctx, pageDict, key))
                    pdf_dict_put(ctx, attrs, key, v);
                pdf_drop_obj(ctx, key);
            }
            copyPageInto(repeat ? own : c, page, target, repeat, repeat ? &own : nullptr, annotPages, attrs);
            pdf_drop_obj(ctx, attrs);
        });
        done.insert(page);
        newPages.push_back(target);
    }
    c.fixAnnotations(annotPages);
    Imported imported;
    if (conflicts == Document::FieldConflicts::Rename)
        imported.renamedFields = resolveFieldConflicts(ctx, dst, c.fields);
    registerFields(ctx, dst, c.fields);
    registerLayers(ctx, dst, src, c.ocgs);
    std::vector<int> order = existing;
    at = std::min<int>(at, static_cast<int>(order.size()));
    order.insert(order.begin() + at, newPages.begin(), newPages.end());
    rebuildPages(ctx, dst, order);
    imported.pages = newPages;
    imported.pageMap = c.pages;
    imported.objects = c.map;
    return imported;
}

// Copy pages `srcPages` of `src` into `dst` at `at`: importPagesMapped, then resources identical to
// ones already in `dst` are shared rather than stored twice (pdfcraft import_pages_with).
ImportedPages importPagesWith(fz_context* ctx, pdf_document* dst, pdf_document* src, const std::vector<int>& srcPages, int at, Document::FieldConflicts conflicts)
{
    ImportedPages imported = importPagesMapped(ctx, dst, src, srcPages, at, conflicts);
    std::vector<int> created;
    for (const auto& [s, d] : imported.objects)
        created.push_back(d);
    for (int p : imported.pages)
        created.push_back(p);
    dedupeResources(ctx, dst, created, true);
    return imported;
}

// Copy `value` (of `src`) into `dst` with every object it refers to, each once, reusing the copies
// listed in `map` (pdfcraft import/copy.rs `copy_object`). The caller owns the result: an
// indirect reference for an indirect source object, a direct object otherwise.
pdf_obj* copyObject(fz_context* ctx, pdf_document* src, pdf_document* dst, pdf_obj* value, const std::unordered_map<int, int>& map)
{
    Copier c{ ctx, src, dst };
    c.map = map;
    pdf_obj* out = nullptr;
    guarded(ctx, [&](fz_context*) { out = c.copyValue(value); });
    return out;
}

// All (key bytes, value) pairs of a name tree, in order, each node read once, nesting at most
// 32 (pdfcraft name_tree_entries).
void nameTreeEntries(fz_context* ctx, pdf_obj* tree, std::vector<std::pair<std::string, pdf_obj*>>& out)
{
    struct Work { pdf_obj* node; int depth; };
    std::vector<Work> work{ { tree, 0 } };
    std::set<int> seen;
    while (!work.empty()) {
        const Work w = work.back();
        work.pop_back();
        if (w.depth > 32)
            continue;
        pdf_obj* node = w.node;
        if (pdf_is_indirect(ctx, node) && !seen.insert(pdf_to_num(ctx, node)).second)
            continue;
        node = pdf_resolve_indirect(ctx, node);
        if (!pdf_is_dict(ctx, node))
            continue;
        std::vector<std::pair<std::string, pdf_obj*>> pairs;
        std::vector<pdf_obj*> kids;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* names = pdf_resolve_indirect(c, pdf_dict_gets(c, node, "Names"));
            if (pdf_is_array(c, names)) {
                const int len = pdf_array_len(c, names);
                for (int i = 0; i + 1 < len; i += 2) {
                    pdf_obj* k = pdf_resolve_indirect(c, pdf_array_get(c, names, i));
                    if (!pdf_is_string(c, k))
                        continue;
                    pairs.emplace_back(std::string(pdf_to_str_buf(c, k), pdf_to_str_len(c, k)), pdf_array_get(c, names, i + 1));
                }
            }
            pdf_obj* k = pdf_resolve_indirect(c, pdf_dict_gets(c, node, "Kids"));
            if (pdf_is_array(c, k)) {
                const int len = pdf_array_len(c, k);
                for (int i = len - 1; i >= 0; --i)
                    kids.push_back(pdf_array_get(c, k, i));
            }
        });
        out.insert(out.end(), pairs.begin(), pairs.end());
        for (pdf_obj* kid : kids)
            work.push_back({ kid, w.depth + 1 });
    }
}

// The /EmbeddedFiles name tree of `doc` (borrowed), null when there is none.
pdf_obj* embeddedFilesTree(fz_context* ctx, pdf_document* doc)
{
    pdf_obj* tree = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        pdf_obj* names = root ? pdf_resolve_indirect(c, pdf_dict_gets(c, root, "Names")) : nullptr;
        tree = pdf_is_dict(c, names) ? pdf_dict_gets(c, names, "EmbeddedFiles") : nullptr;
    });
    return tree;
}

// The document's attachments. A value stored inline is made an object of its own, so the entry
// can name it.
std::vector<AttachmentEntry> attachmentEntries(fz_context* ctx, pdf_document* doc)
{
    std::vector<AttachmentEntry> out;
    pdf_obj* tree = embeddedFilesTree(ctx, doc);
    if (!tree)
        return out;
    std::vector<std::pair<std::string, pdf_obj*>> pairs;
    nameTreeEntries(ctx, tree, pairs);
    for (auto& [key, value] : pairs) {
        AttachmentEntry e;
        e.key = key;
        if (pdf_is_indirect(ctx, value)) {
            e.value = pdf_to_num(ctx, value);
        } else if (pdf_is_dict(ctx, value)) {
            guarded(ctx, [&](fz_context* c) { e.value = addObject(c, doc, value); });
        } else {
            continue;
        }
        out.push_back(std::move(e));
    }
    return out;
}

// Copy a source's document-level attachments into `dst`, appending to `out`: one copier for them
// all, so a file specification two names share is stored once.
void collectAttachments(fz_context* ctx, pdf_document* src, pdf_document* dst, std::vector<AttachmentEntry>& out)
{
    pdf_obj* tree = embeddedFilesTree(ctx, src);
    if (!tree)
        return;
    std::vector<std::pair<std::string, pdf_obj*>> pairs;
    nameTreeEntries(ctx, tree, pairs);
    if (pairs.empty())
        return;
    Copier c{ ctx, src, dst };
    for (const auto& [key, value] : pairs) {
        pdf_obj* copy = nullptr;
        guarded(ctx, [&](fz_context*) { copy = c.copyValue(value); });
        AttachmentEntry e;
        e.key = key;
        if (copy && pdf_is_indirect(ctx, copy))
            e.value = pdf_to_num(ctx, copy);
        else if (copy && pdf_is_dict(ctx, copy))
            guarded(ctx, [&](fz_context* cc) { e.value = addObject(cc, dst, copy); });
        pdf_drop_obj(ctx, copy);
        out.push_back(std::move(e));
    }
}

} // namespace organize

// =========================================================================================
// Document members
// =========================================================================================

Document::ImportOutcome Document::insertPagesFrom(const Document& srcDoc, const std::vector<int>& srcPages, int at, FieldConflicts conflicts, const std::string& title)
{
    checkOpen(*m_impl);
    requirePageSource(srcDoc);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* dst = pdfOf(m_impl->doc.get());
    Document::ImportOutcome outcome;
    const std::string label = "Insert pages from " + title;
    runEdit(title.empty() ? "Insert page(s)" : label.c_str(), Right::Assemble, [&] {
        pdf_document* src = pdfOf(srcDoc.m_impl->doc.get());
        const size_t before = pageNumbers(ctx, dst).size();
        organize::ImportedPages imported = organize::importPagesWith(ctx, dst, src, srcPages, at, conflicts);
        // The inserted file's bookmarks come along under one new bookmark titled with the file's
        // name at its first inserted page, among the top-level bookmarks where the pages went:
        // after the pages before them (pdfcraft insert_file_pages). A file without bookmarks
        // gets none.
        const std::vector<organize::OutlineNode> outline = organize::sourceOutline(ctx, src, imported.pageMap);
        if (!title.empty() && !imported.pages.empty() && !outline.empty()) {
            const size_t n = imported.pages.size();
            const size_t after = static_cast<size_t>(std::min<int>(at, static_cast<int>(before))) + n;
            organize::insertFileBookmark(ctx, dst, organize::Mark{ title, imported.pages.front(), outline }, after);
        }
        if (!imported.pages.empty())
            organize::mergeCatalogAttachments(ctx, dst, src);
        outcome.pages = imported.pages;
        outcome.renamedFields = imported.renamedFields;
    });
    return outcome;
}

void Document::duplicatePages(const std::vector<int>& pages, int at)
{
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const std::vector<int> sorted = checkedPages(ctx, doc, pages);
    if (sorted.empty())
        return;
    const int last = sorted.back();
    const int position = at < 0 ? last + 1 : at;
    // Copies of the document's own pages: fields keep their names (Merge), as Acrobat's
    // Duplicate Page does.
    runEdit("Duplicate page(s)", Right::Assemble, [&] {
        // A document copied into itself: the copier reads the source and writes the destination
        // through one pdf_document, which is what pdfcraft does with a clone.
        organize::importPagesWith(ctx, doc, doc, sorted, position, FieldConflicts::Merge);
    });
}

void Document::replacePages(const std::vector<int>& pages, const Document& src, const std::vector<int>& srcPages)
{
    checkOpen(*m_impl);
    requirePageSource(src);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const std::vector<int> targets = checkedPages(ctx, doc, pages);
    if (targets.size() != srcPages.size() || targets.empty())
        fail(std::to_string(srcPages.size()) + " pages can't replace " + std::to_string(targets.size()));
    runEdit("Replace page(s)", Right::Assemble, [&] {
        const size_t n = pageNumbers(ctx, doc).size();
        Imported imported = organize::importPagesWith(ctx, doc, pdfOf(src.m_impl->doc.get()), srcPages, static_cast<int>(n), FieldConflicts::Merge);
        // As in Acrobat, only what the page shows changes (contents, resources and page boxes);
        // the original pages' links, comments, form widgets and the bookmarks pointing at them stay.
        static const char* const shown[] = { "Contents", "Resources", "MediaBox", "CropBox", "BleedBox", "TrimBox", "ArtBox", "Rotate" };
        // The targets are page positions; the copies went in at the end, so they still hold.
        const std::vector<int> all = pageNumbers(ctx, doc);
        for (size_t i = 0; i < targets.size(); ++i) {
            ObjRef from = loadObj(ctx, doc, imported.pages[i]);
            ObjRef to = loadObj(ctx, doc, all[static_cast<size_t>(targets[i])]);
            // With everything the copy inherits pushed onto it by the import (rebuild), the copy's
            // own entries are its effective ones.
            for (const char* k : shown) {
                pdf_obj* v = pdf_dict_gets(ctx, from.get(), k);
                if (v)
                    pdf_dict_puts(ctx, to.get(), k, v);
                else
                    pdf_dict_dels(ctx, to.get(), k);
            }
        }
        // Drop the temporary copies (always the last pages now), within this same step.
        std::vector<int> gone;
        for (size_t i = n; i < n + imported.pages.size(); ++i)
            gone.push_back(static_cast<int>(i));
        deletePages(gone);
    });
}

} // namespace pdfbin
