#include "engine/organize.h"
#include "util.h"
#include <algorithm>
#include <cmath>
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
using organize::rectOf;
using organize::intersect;
using organize::putRect;
using organize::rebuildPages;
using organize::namedDest;

namespace {

using LabelStyle = Document::LabelStyle;

LabelStyle styleFromName(const std::string& n)
{
    if (n == "D") return LabelStyle::Decimal;
    if (n == "R") return LabelStyle::UpperRoman;
    if (n == "r") return LabelStyle::LowerRoman;
    if (n == "A") return LabelStyle::UpperAlpha;
    if (n == "a") return LabelStyle::LowerAlpha;
    return LabelStyle::None;
}

const char* boxKey(Document::PageBox which)
{
    switch (which) {
    case Document::PageBox::Media: return "MediaBox";
    case Document::PageBox::Crop: return "CropBox";
    case Document::PageBox::Bleed: return "BleedBox";
    case Document::PageBox::Trim: return "TrimBox";
    case Document::PageBox::Art: return "ArtBox";
    }
    return "MediaBox";
}

const char* styleName(LabelStyle style)
{
    switch (style) {
    case LabelStyle::Decimal: return "D";
    case LabelStyle::UpperRoman: return "R";
    case LabelStyle::LowerRoman: return "r";
    case LabelStyle::UpperAlpha: return "A";
    case LabelStyle::LowerAlpha: return "a";
    case LabelStyle::None: return nullptr;
    }
    return nullptr;
}

// ---- destinations and widgets that a deleted page leaves behind (pdfcraft delete_pages) --------

// Whether a destination (an explicit array, or a dictionary whose /D is one) opens one of `gone`.
bool destGoesTo(fz_context* ctx, pdf_obj* dest, const std::set<int>& gone)
{
    bool result = false;
    guarded(ctx, [&](fz_context* c) {
        if (pdf_is_indirect(c, dest))
            dest = pdf_resolve_indirect(c, dest);
        if (pdf_is_dict(c, dest)) {
            pdf_obj* d = pdf_dict_get(c, dest, PDF_NAME(D));
            if (!d)
                return;
            dest = pdf_resolve_indirect(c, d);
        }
        if (!pdf_is_array(c, dest) || pdf_array_len(c, dest) == 0)
            return;
        pdf_obj* first = pdf_array_get(c, dest, 0);
        if (pdf_is_indirect(c, first) && gone.count(pdf_to_num(c, first)))
            result = true;
    });
    return result;
}

// Drops MuPDF's cached optional-content descriptor and rebuilds it from the current
// /OCProperties dictionaries (MuPDF's own invalidation pattern in pdf-layer.c). Needed
// after structural layer edits, and after undo/redo whose journal replay restores the
// dictionaries behind the cache's back. Plain C calls only: call inside guarded().
void refreshLayerConfig(fz_context* c, pdf_document* doc)
{
    pdf_drop_ocg(c, doc);
    doc->ocg = nullptr;
    pdf_select_layer_config(c, doc, -1);
}

void refreshLayerConfigOf(const Document::Impl& impl)
{
    fz_context* ctx = impl.ctx->get();
    pdf_document* doc = pdfOf(impl.doc.get());
    guardedIgnore(ctx, [&](fz_context* c) { refreshLayerConfig(c, doc); });
}

// The catalog's /OCProperties dict, resolved; created when missing and `create`.
// Plain C calls only: call inside guarded().
pdf_obj* layerOcProperties(fz_context* c, pdf_document* doc, bool create)
{
    pdf_obj* root = catalog(c, doc);
    pdf_obj* props = pdf_dict_get(c, root, PDF_NAME(OCProperties));
    if (props && pdf_is_indirect(c, props))
        props = pdf_resolve_indirect(c, props);
    if (props && pdf_is_dict(c, props))
        return props;
    if (!create)
        return nullptr;
    pdf_obj* nd = pdf_new_dict(c, doc, 3);
    pdf_dict_put_drop(c, root, PDF_NAME(OCProperties), nd);
    props = pdf_dict_get(c, root, PDF_NAME(OCProperties));
    if (props && pdf_is_indirect(c, props))
        props = pdf_resolve_indirect(c, props);
    return props;
}

// A dict member of `parent`, resolved; a fresh dict is stored when missing or not a dict.
pdf_obj* layerDictMember(fz_context* c, pdf_document* doc, pdf_obj* parent, const char* key)
{
    pdf_obj* value = pdf_dict_gets(c, parent, key);
    if (value && pdf_is_indirect(c, value))
        value = pdf_resolve_indirect(c, value);
    if (value && pdf_is_dict(c, value))
        return value;
    pdf_obj* nd = pdf_new_dict(c, doc, 4);
    pdf_dict_puts_drop(c, parent, key, nd);
    value = pdf_dict_gets(c, parent, key);
    if (value && pdf_is_indirect(c, value))
        value = pdf_resolve_indirect(c, value);
    return value;
}

// An array member of `parent`, resolved; a fresh array is stored when missing or not an array.
pdf_obj* layerArrayMember(fz_context* c, pdf_document* doc, pdf_obj* parent, const char* key)
{
    pdf_obj* value = pdf_dict_gets(c, parent, key);
    if (value && pdf_is_indirect(c, value))
        value = pdf_resolve_indirect(c, value);
    if (value && pdf_is_array(c, value))
        return value;
    pdf_obj* na = pdf_new_array(c, doc, 4);
    pdf_dict_puts_drop(c, parent, key, na);
    value = pdf_dict_gets(c, parent, key);
    if (value && pdf_is_indirect(c, value))
        value = pdf_resolve_indirect(c, value);
    return value;
}

// Removes references to object `num` from an array in place, recursing into nested arrays
// when `nested` (/Order trees). Indirect arrays on the current path are not re-entered.
void removeOcgFromArray(fz_context* c, pdf_obj* arr, int num, bool nested, std::vector<int>& path)
{
    if (!arr || !pdf_is_array(c, arr))
        return;
    for (int i = pdf_array_len(c, arr) - 1; i >= 0; --i) {
        pdf_obj* item = pdf_array_get(c, arr, i);
        if (pdf_is_indirect(c, item) && pdf_to_num(c, item) == num) {
            pdf_array_delete(c, arr, i);
        } else if (nested) {
            pdf_obj* resolved = pdf_is_indirect(c, item) ? pdf_resolve_indirect(c, item) : item;
            if (pdf_is_array(c, resolved)) {
                const int anum = pdf_is_indirect(c, item) ? pdf_to_num(c, item) : 0;
                if (anum > 0) {
                    if (std::find(path.begin(), path.end(), anum) != path.end())
                        continue;
                    path.push_back(anum);
                    removeOcgFromArray(c, resolved, num, nested, path);
                    path.pop_back();
                } else {
                    removeOcgFromArray(c, resolved, num, nested, path);
                }
            }
        }
    }
}

// Takes one OCG (by object number) out of a layer configuration dict: the /ON, /OFF and
// /Locked lists, the /Order tree, and the /RBGroups (empty groups go; the key goes when
// no group survives). Content that referenced the OCG keeps its (now dangling) /OC.
void cleanConfigOcg(fz_context* c, pdf_document* doc, pdf_obj* config, int num)
{
    (void)doc;
    pdf_obj* on = pdf_dict_get(c, config, PDF_NAME(ON));
    if (on && pdf_is_indirect(c, on))
        on = pdf_resolve_indirect(c, on);
    std::vector<int> path;
    removeOcgFromArray(c, on, num, false, path);
    pdf_obj* off = pdf_dict_get(c, config, PDF_NAME(OFF));
    if (off && pdf_is_indirect(c, off))
        off = pdf_resolve_indirect(c, off);
    removeOcgFromArray(c, off, num, false, path);
    pdf_obj* locked = pdf_dict_get(c, config, PDF_NAME(Locked));
    if (locked && pdf_is_indirect(c, locked))
        locked = pdf_resolve_indirect(c, locked);
    removeOcgFromArray(c, locked, num, false, path);
    pdf_obj* order = pdf_dict_get(c, config, PDF_NAME(Order));
    if (order && pdf_is_indirect(c, order))
        order = pdf_resolve_indirect(c, order);
    removeOcgFromArray(c, order, num, true, path);
    pdf_obj* rb = pdf_dict_get(c, config, PDF_NAME(RBGroups));
    if (rb && pdf_is_indirect(c, rb))
        rb = pdf_resolve_indirect(c, rb);
    if (rb && pdf_is_array(c, rb)) {
        for (int i = pdf_array_len(c, rb) - 1; i >= 0; --i) {
            pdf_obj* group = pdf_array_get(c, rb, i);
            if (group && pdf_is_indirect(c, group))
                group = pdf_resolve_indirect(c, group);
            removeOcgFromArray(c, group, num, false, path);
            if (group && pdf_is_array(c, group) && pdf_array_len(c, group) == 0)
                pdf_array_delete(c, rb, i);
        }
        if (pdf_array_len(c, rb) == 0)
            pdf_dict_del(c, config, PDF_NAME(RBGroups));
    }
}

// A destination or GoTo action that names a dead named destination (its name is in `deadNames`).
bool namesADeadDest(fz_context* ctx, pdf_obj* dest, const std::vector<std::string>& deadNames)
{
    bool result = false;
    guarded(ctx, [&](fz_context* c) {
        if (pdf_is_indirect(c, dest))
            dest = pdf_resolve_indirect(c, dest);
        if (!pdf_is_name(c, dest) && !pdf_is_string(c, dest))
            return;
        const char* s = pdf_is_name(c, dest) ? pdf_to_name(c, dest) : pdf_to_text_string(c, dest);
        for (const std::string& d : deadNames)
            if (d == s)
                result = true;
    });
    return result;
}

// Remove the named destinations that open one of `gone`; returns the removed names.
std::vector<std::string> dropNamedDestinations(fz_context* ctx, pdf_document* doc, const std::set<int>& gone)
{
    std::vector<std::string> dead;
    pdf_obj* root = catalog(ctx, doc);
    // The legacy /Dests dictionary.
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* dests = pdf_dict_get(c, root, PDF_NAME(Dests));
        if (!dests)
            return;
        if (pdf_is_indirect(c, dests))
            dests = pdf_resolve_indirect(c, dests);
        if (!pdf_is_dict(c, dests))
            return;
        std::vector<std::pair<std::string, pdf_obj*>> entries;   // key name -> value
        int n = pdf_dict_len(c, dests);
        for (int i = 0; i < n; ++i)
            entries.emplace_back(pdf_to_name(c, pdf_dict_get_key(c, dests, i)), pdf_dict_get_val(c, dests, i));
        for (const auto& [key, value] : entries)
            if (destGoesTo(c, value, gone))
                dead.push_back(key);
        for (const auto& key : dead)
            pdf_dict_dels(c, dests, key.c_str());
    });
    // The /Names /Dests tree (shallow nodes, walked with a seen set).
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* names = pdf_dict_get(c, root, PDF_NAME(Names));
        if (!names)
            return;
        if (pdf_is_indirect(c, names))
            names = pdf_resolve_indirect(c, names);
        pdf_obj* tree = pdf_dict_get(c, names, PDF_NAME(Dests));
        if (!tree)
            return;
        std::vector<pdf_obj*> stack;
        std::set<int> seen;
        if (pdf_is_indirect(c, tree))
            stack.push_back(tree);
        else if (pdf_is_dict(c, tree))
            stack.push_back(tree);
        while (!stack.empty()) {
            pdf_obj* nodeRef = stack.back();
            stack.pop_back();
            if (pdf_is_indirect(c, nodeRef)) {
                int num = pdf_to_num(c, nodeRef);
                if (!seen.insert(num).second)
                    continue;
            }
            pdf_obj* node = pdf_resolve_indirect(c, nodeRef);
            if (!pdf_is_dict(c, node))
                continue;
            // /Names pairs: drop the ones going to a gone page.
            pdf_obj* pairs = pdf_dict_get(c, node, PDF_NAME(Names));
            if (pdf_is_array(c, pairs)) {
                std::vector<std::string> victims;
                int len = pdf_array_len(c, pairs);
                for (int i = 0; i + 1 < len; i += 2) {
                    pdf_obj* key = pdf_array_get(c, pairs, i);
                    pdf_obj* value = pdf_array_get(c, pairs, i + 1);
                    if (destGoesTo(c, value, gone)) {
                        victims.push_back(pdf_is_string(c, key) ? pdf_to_text_string(c, key) : pdf_to_name(c, key));
                        dead.push_back(victims.back());
                    }
                }
                if (!victims.empty()) {
                    pdf_obj* kept = pdf_new_array(c, doc, len);
                    for (int i = 0; i + 1 < len; i += 2) {
                        pdf_obj* key = pdf_array_get(c, pairs, i);
                        std::string k = pdf_is_string(c, key) ? pdf_to_text_string(c, key) : pdf_to_name(c, key);
                        if (std::find(victims.begin(), victims.end(), k) == victims.end()) {
                            pdf_array_push(c, kept, key);
                            pdf_array_push(c, kept, pdf_array_get(c, pairs, i + 1));
                        }
                    }
                    pdf_dict_put_drop(c, node, PDF_NAME(Names), kept);
                }
            }
            pdf_obj* kids = pdf_dict_get(c, node, PDF_NAME(Kids));
            if (pdf_is_array(c, kids)) {
                int len = pdf_array_len(c, kids);
                for (int i = len - 1; i >= 0; --i)
                    stack.push_back(pdf_array_get(c, kids, i));
            }
        }
    });
    return dead;
}

// Bookmarks and the links on the kept pages that go to a deleted page lose that destination, as
// does the catalog's /OpenAction.
void dropDestinationsTo(fz_context* ctx, pdf_document* doc, const std::set<int>& gone, const std::vector<int>& keep)
{
    const std::vector<std::string> deadNames = dropNamedDestinations(ctx, doc, gone);
    std::vector<pdf_obj*> holders;   // outline items and link annotations
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* outlines = pdf_dict_get(c, catalog(c, doc), PDF_NAME(Outlines));
        if (pdf_is_indirect(c, outlines))
            outlines = pdf_resolve_indirect(c, outlines);
        if (!pdf_is_dict(c, outlines))
            return;
        std::vector<pdf_obj*> stack;
        pdf_obj* first = pdf_dict_get(c, outlines, PDF_NAME(First));
        if (first)
            stack.push_back(first);
        std::set<int> seen;
        while (!stack.empty()) {
            pdf_obj* item = stack.back();
            stack.pop_back();
            if (pdf_is_indirect(c, item) && !seen.insert(pdf_to_num(c, item)).second)
                continue;
            pdf_obj* d = pdf_resolve_indirect(c, item);
            if (!pdf_is_dict(c, d))
                continue;
            holders.push_back(item);
            if (pdf_obj* next = pdf_dict_get(c, d, PDF_NAME(Next)))
                stack.push_back(next);
            if (pdf_obj* child = pdf_dict_get(c, d, PDF_NAME(First)))
                stack.push_back(child);
        }
    });
    for (int num : keep) {
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* page = pdf_resolve_indirect(c, peekObj(c, doc, num));
            pdf_obj* annots = pdf_dict_get(c, page, PDF_NAME(Annots));
            if (pdf_is_indirect(c, annots))
                annots = pdf_resolve_indirect(c, annots);
            if (!pdf_is_array(c, annots))
                return;
            int len = pdf_array_len(c, annots);
            for (int i = 0; i < len; ++i) {
                pdf_obj* a = pdf_array_get(c, annots, i);
                pdf_obj* d = pdf_resolve_indirect(c, a);
                if (pdf_is_dict(c, d) && pdf_name_eq(c, pdf_dict_get(c, d, PDF_NAME(Subtype)), PDF_NAME(Link)))
                    holders.push_back(a);
            }
        });
    }
    for (pdf_obj* holder : holders) {
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* d = pdf_resolve_indirect(c, holder);
            pdf_obj* dest = pdf_dict_get(c, d, PDF_NAME(Dest));
            if (dest && (destGoesTo(c, dest, gone) || namesADeadDest(c, dest, deadNames)))
                pdf_dict_del(c, d, PDF_NAME(Dest));
            pdf_obj* action = pdf_dict_get(c, d, PDF_NAME(A));
            if (action && pdf_is_indirect(c, action))
                action = pdf_resolve_indirect(c, action);
            if (pdf_is_dict(c, action) && pdf_name_eq(c, pdf_dict_get(c, action, PDF_NAME(S)), PDF_NAME(GoTo))) {
                pdf_obj* target = pdf_dict_get(c, action, PDF_NAME(D));
                if (target && (destGoesTo(c, target, gone) || namesADeadDest(c, target, deadNames)))
                    pdf_dict_del(c, d, PDF_NAME(A));
            }
        });
    }
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = catalog(c, doc);
        pdf_obj* open = pdf_dict_gets(c, root, "OpenAction");
        if (!open)
            return;
        pdf_obj* resolved = pdf_resolve_indirect(c, open);
        bool drops = false;
        if (pdf_is_dict(c, resolved)) {
            if (pdf_name_eq(c, pdf_dict_get(c, resolved, PDF_NAME(S)), PDF_NAME(GoTo))) {
                pdf_obj* d = pdf_dict_get(c, resolved, PDF_NAME(D));
                drops = d && (destGoesTo(c, d, gone) || namesADeadDest(c, d, deadNames));
            }
        } else {
            drops = destGoesTo(c, resolved, gone) || namesADeadDest(c, resolved, deadNames);
        }
        if (drops)
            pdf_dict_dels(c, root, "OpenAction");
    });
}

// Take the widgets of the deleted pages out of the form: out of their field's /Kids, or out of
// /AcroForm /Fields when they are fields themselves; a field left without kids goes too.
void dropWidgets(fz_context* ctx, pdf_document* doc, const std::vector<int>& gonePages)
{
    std::vector<int> widgets;
    for (int num : gonePages) {
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* page = pdf_resolve_indirect(c, peekObj(c, doc, num));
            pdf_obj* annots = pdf_dict_get(c, page, PDF_NAME(Annots));
            if (pdf_is_indirect(c, annots))
                annots = pdf_resolve_indirect(c, annots);
            if (!pdf_is_array(c, annots))
                return;
            int len = pdf_array_len(c, annots);
            for (int i = 0; i < len; ++i) {
                pdf_obj* a = pdf_array_get(c, annots, i);
                pdf_obj* d = pdf_resolve_indirect(c, a);
                if (pdf_is_indirect(c, a) && pdf_is_dict(c, d) && pdf_name_eq(c, pdf_dict_get(c, d, PDF_NAME(Subtype)), PDF_NAME(Widget)))
                    widgets.push_back(pdf_to_num(c, a));
            }
        });
    }
    std::set<int> seen;
    while (!widgets.empty()) {
        int w = widgets.back();
        widgets.pop_back();
        if (!seen.insert(w).second)
            continue;
        pdf_obj* wDict = nullptr;
        guarded(ctx, [&](fz_context* c) { wDict = pdf_resolve_indirect(c, peekObj(c, doc, w)); });
        // Unlink `w` from a list array (in place), true when the list held it.
        auto unlink = [&](fz_context* c, pdf_obj* list) {
            if (!pdf_is_array(c, list))
                return false;
            int len = pdf_array_len(c, list);
            for (int i = 0; i < len; ++i) {
                pdf_obj* item = pdf_array_get(c, list, i);
                if (pdf_is_indirect(c, item) && pdf_to_num(c, item) == w) {
                    pdf_array_delete(c, list, i);
                    return true;
                }
            }
            return false;
        };
        int parentNum = -1;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* parent = pdf_dict_get(c, wDict, PDF_NAME(Parent));
            if (parent && pdf_is_indirect(c, parent))
                parentNum = pdf_to_num(c, parent);
        });
        if (parentNum >= 0) {
            bool removed = false, empty = false;
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* parentDict = pdf_resolve_indirect(c, peekObj(c, doc, parentNum));
                pdf_obj* kids = pdf_dict_get(c, parentDict, PDF_NAME(Kids));
                if (pdf_is_indirect(c, kids))
                    kids = pdf_resolve_indirect(c, kids);
                if ((removed = unlink(c, kids)))
                    empty = pdf_array_len(c, kids) == 0;
            });
            if (removed && empty)
                widgets.push_back(parentNum);
            continue;
        }
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* form = pdf_dict_get(c, catalog(c, doc), PDF_NAME(AcroForm));
            if (pdf_is_indirect(c, form))
                form = pdf_resolve_indirect(c, form);
            if (!pdf_is_dict(c, form))
                return;
            pdf_obj* fields = pdf_dict_get(c, form, PDF_NAME(Fields));
            if (pdf_is_indirect(c, fields))
                fields = pdf_resolve_indirect(c, fields);
            unlink(c, fields);
        });
    }
}

// The destination (an explicit array or a name) of a /GoTo action or /Dest, as a page number.
std::optional<int> destPage(fz_context* ctx, pdf_document* doc, pdf_obj* dest)
{
    int page = -1;
    guarded(ctx, [&](fz_context* c) {
        for (int depth = 0; depth < 8 && dest; ++depth) {
            if (pdf_is_indirect(c, dest))
                dest = pdf_resolve_indirect(c, dest);
            if (pdf_is_name(c, dest) || pdf_is_string(c, dest)) {
                const char* n = pdf_is_name(c, dest) ? pdf_to_name(c, dest) : pdf_to_text_string(c, dest);
                dest = namedDest(c, doc, n);
                continue;
            }
            if (pdf_is_dict(c, dest)) {
                dest = pdf_dict_get(c, dest, PDF_NAME(D));
                continue;
            }
            if (pdf_is_array(c, dest) && pdf_array_len(c, dest) > 0) {
                pdf_obj* first = pdf_array_get(c, dest, 0);
                if (pdf_is_indirect(c, first))
                    page = pdf_lookup_page_number(c, doc, first);   // -1 when not a page of this tree
                else if (pdf_is_int(c, first))
                    page = pdf_to_int(c, first);
                return;
            }
            return;
        }
    });
    if (page < 0)
        return {};
    return page;
}

// Roman (pdfcraft cos page_labels `roman`) and alphabetic (1 = A, 27 = AA) numerals.
std::string romanNumeral(uint64_t n)
{
    static const std::pair<uint64_t, const char*> table[] = {
        { 1000, "M" }, { 900, "CM" }, { 500, "D" }, { 400, "CD" }, { 100, "C" }, { 90, "XC" }, { 50, "L" },
        { 40, "XL" }, { 10, "X" }, { 9, "IX" }, { 5, "V" }, { 4, "IV" }, { 1, "I" } };
    std::string out;
    for (const auto& [value, letters] : table)
        while (n >= value) {
            out += letters;
            n -= value;
        }
    return out;
}

std::string alphaNumeral(uint64_t n)
{
    std::string out;
    while (n > 0) {
        n -= 1;
        out.insert(out.begin(), static_cast<char>('a' + n % 26));
        n /= 26;
    }
    return out;
}

bool isStandardInfoKey(const std::string& key)
{
    static const char* const standard[] = { "Title", "Author", "Subject", "Keywords", "Creator", "Producer", "CreationDate", "ModDate", "Trapped" };
    for (const char* k : standard)
        if (key == k)
            return true;
    return false;
}

} // namespace

// =========================================================================================
// The edit session
// =========================================================================================

void Document::runEdit(const char* label, const std::function<void()>& edit)
{
    checkOpen(*m_impl);
    // Nested in another edit (Replace pages deleting its temporary copies): part of that step.
    // MuPDF counts a nested operation within the outermost one, and the journal can't be read
    // while an operation is open ("Can't undo/redo during an operation").
    if (m_impl->editNesting > 0) {
        edit();
        return;
    }
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const char* title = label;
    const int before = undoState().position;
    guarded(ctx, [&](fz_context* c) { pdf_begin_operation(c, doc, title ? title : "Edit"); });
    struct Nesting {
        int& count;
        explicit Nesting(int& n) : count(n) { ++count; }
        ~Nesting() { --count; }
    } nesting(m_impl->editNesting);
    try {
        edit();
    } catch (...) {
        guardedIgnore(ctx, [&](fz_context* c) { pdf_abandon_operation(c, doc); });
        throw;
    }
    guarded(ctx, [&](fz_context* c) { pdf_end_operation(c, doc); });
    // Every edit step can change what a page says: the cached text layers are stale.
    m_impl->textCache.clear();
    // A step past an undone one leaves no future to return to (pdfcraft history), for the
    // protection steps kept beside the journal too.
    m_impl->protectionSteps.erase(m_impl->protectionSteps.upper_bound(before), m_impl->protectionSteps.end());
}

void Document::runEdit(const char* label, Right right, const std::function<void()>& edit)
{
    checkOpen(*m_impl);
    if (!allows(right)) {
        const char* what = "changes to the document";
        switch (right) {
        case Right::Assemble: what = "page changes"; break;
        case Right::AssembleAndCopy: what = allows(Right::Assemble) ? "copying text and images" : "page changes"; break;
        case Right::Annotate: what = "comments"; break;
        case Right::FillForms: what = "filling in form fields"; break;
        case Right::Security: what = "changing security"; break;
        case Right::ExtractPages: what = "copying pages"; break;
        case Right::Modify: break;
        }
        fail(std::string("the document's security settings don't allow ") + what + "; open it with the owner password to make this change");
    }
    runEdit(label, edit);
}



Document::UndoState Document::undoState() const
{
    UndoState state;
    if (!isOpen())
        return state;
    int steps = 0;
    guarded(m_impl->ctx->get(), [&](fz_context* c) { state.position = pdf_undoredo_state(c, pdfOf(m_impl->doc.get()), &steps); });
    state.steps = steps;
    return state;
}

bool Document::canUndo() const
{
    if (!isOpen())
        return false;
    int ok = 0;
    guarded(m_impl->ctx->get(), [&](fz_context* c) { ok = pdf_can_undo(c, pdfOf(m_impl->doc.get())); });
    return ok != 0;
}

bool Document::canRedo() const
{
    if (!isOpen())
        return false;
    int ok = 0;
    guarded(m_impl->ctx->get(), [&](fz_context* c) { ok = pdf_can_redo(c, pdfOf(m_impl->doc.get())); });
    return ok != 0;
}

static std::string stepTitle(fz_context* ctx, pdf_document* doc, int step)
{
    std::string title;
    const char* raw = nullptr;
    guarded(ctx, [&](fz_context* c) { raw = pdf_undoredo_step(c, doc, step); });
    if (raw)
        title = raw;
    return title;
}

std::string Document::undoLabel() const
{
    if (!isOpen())
        return {};
    const UndoState state = undoState();
    if (state.position <= 0)
        return {};
    return stepTitle(m_impl->ctx->get(), pdfOf(m_impl->doc.get()), state.position - 1);
}

std::string Document::redoLabel() const
{
    if (!isOpen())
        return {};
    const UndoState state = undoState();
    if (state.position >= state.steps)
        return {};
    return stepTitle(m_impl->ctx->get(), pdfOf(m_impl->doc.get()), state.position);
}

void Document::undo()
{
    if (!canUndo())
        fail("nothing to undo");
    guarded(m_impl->ctx->get(), [&](fz_context* c) { pdf_undo(c, pdfOf(m_impl->doc.get())); });
    refreshLayerConfigOf(*m_impl);   // the journal restored dicts behind MuPDF's layer cache
    m_impl->textCache.clear();
    syncProtectionPassword(*m_impl, undoState().position);
}

void Document::redo()
{
    if (!canRedo())
        fail("nothing to redo");
    guarded(m_impl->ctx->get(), [&](fz_context* c) { pdf_redo(c, pdfOf(m_impl->doc.get())); });
    refreshLayerConfigOf(*m_impl);
    m_impl->textCache.clear();
    syncProtectionPassword(*m_impl, undoState().position);
}

bool Document::isDirty() const
{
    if (!isOpen())
        return false;
    if (m_impl->unsavedFile)
        return true;
    return undoState().position != m_impl->savedPosition;
}

bool Document::isUnsavedFile() const noexcept { return m_impl->unsavedFile; }
void Document::setUnsavedFile(bool unsaved) noexcept { m_impl->unsavedFile = unsaved; }
void Document::markSaved() noexcept
{
    if (isOpen())
        m_impl->savedPosition = undoState().position;
    m_impl->unsavedFile = false;
    // The saved file opens with the passwords it was saved with (pdfcraft `saved_keys`).
    m_impl->filePassword = m_impl->password;
    // The protection steps at or below the saved position are in the file now.
    for (auto& [position, step] : m_impl->protectionSteps)
        if (position <= m_impl->savedPosition)
            step.written = true;
}

// =========================================================================================
// Pages
// =========================================================================================

void Document::rotatePages(const std::vector<int>& pages, int degrees)
{
    if (degrees % 90 != 0)
        fail("rotation must be a multiple of 90 degrees");
    runEdit(pages.size() == 1 ? "Rotate page" : "Rotate pages", Right::Assemble, [&] {
        const std::vector<int> sorted = checkedPages(m_impl->ctx->get(), pdfOf(m_impl->doc.get()), pages);
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const int delta = ((degrees % 360) + 360) % 360;
        for (int i : sorted) {
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* page = pdf_lookup_page_obj(c, doc, i);
                pdf_obj* pageDict = pdf_resolve_indirect(c, page);
                int current = 0;
                if (pdf_obj* r = pdf_dict_get_inheritable(c, page, PDF_NAME(Rotate)); r && !pdf_is_null(c, r))
                    current = pdf_to_int(c, r);
                const int now = ((current % 360) + 360) % 360;
                pdf_dict_put_int(c, pageDict, PDF_NAME(Rotate), (now + delta) % 360);
            });
        }
    });
}

void Document::deletePages(const std::vector<int>& pages)
{
    runEdit(pages.size() == 1 ? "Delete page" : "Delete pages", Right::Assemble, [&] {
        const std::vector<int> sorted = checkedPages(m_impl->ctx->get(), pdfOf(m_impl->doc.get()), pages);
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const std::vector<int> all = pageNumbers(ctx, doc);
        std::vector<int> keep;
        std::set<int> gone;
        for (size_t i = 0; i < all.size(); ++i) {
            if (std::binary_search(sorted.begin(), sorted.end(), static_cast<int>(i)))
                gone.insert(all[i]);
            else
                keep.push_back(all[i]);
        }
        if (keep.empty())
            fail("a document must keep at least one page");
        rebuildPages(ctx, doc, keep);
        dropWidgets(ctx, doc, std::vector<int>(gone.begin(), gone.end()));
        dropDestinationsTo(ctx, doc, gone, keep);
        // The label ranges move with the pages they label (pdfcraft drop_deleted_pages); a
        // tree that can't be read is left as it is: the delete still goes ahead.
        try {
            organize::dropDeletedPages(ctx, doc, sorted);
        } catch (const Error&) {
        }
    });
}

void Document::movePages(const std::vector<int>& pages, int to)
{
    runEdit(pages.size() == 1 ? "Move page" : "Move pages", Right::Assemble, [&] {
        const std::vector<int> sorted = checkedPages(m_impl->ctx->get(), pdfOf(m_impl->doc.get()), pages);
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const std::vector<int> all = pageNumbers(ctx, doc);
        std::vector<int> moving, rest;
        for (size_t i = 0; i < all.size(); ++i) {
            if (std::binary_search(sorted.begin(), sorted.end(), static_cast<int>(i)))
                moving.push_back(all[i]);
            else
                rest.push_back(all[i]);
        }
        const size_t at = std::min<size_t>(std::max(0, to), rest.size());
        rest.insert(rest.begin() + static_cast<std::ptrdiff_t>(at), moving.begin(), moving.end());
        rebuildPages(ctx, doc, rest);
    });
}

void Document::reversePages(const std::vector<int>& pages)
{
    runEdit("Reverse pages", Right::Assemble, [&] {
        const std::vector<int> sorted = checkedPages(m_impl->ctx->get(), pdfOf(m_impl->doc.get()), pages);
        if (sorted.size() < 2)
            fail("reversing needs at least two pages");
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        std::vector<int> all = pageNumbers(ctx, doc);
        std::vector<int> pagesInOrder;
        for (int i : sorted)
            pagesInOrder.push_back(all[static_cast<size_t>(i)]);
        std::reverse(pagesInOrder.begin(), pagesInOrder.end());
        for (size_t k = 0; k < sorted.size(); ++k)
            all[static_cast<size_t>(sorted[k])] = pagesInOrder[k];
        rebuildPages(ctx, doc, all);
    });
}

void Document::insertBlankPage(int at, double width, double height)
{
    runEdit("Insert blank page", Right::Assemble, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        if (!(width > 0.0) || !(height > 0.0))
            fail("invalid page size");
        int num = 0;
        const ObjRef root = pagesRootRef(ctx, doc);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* page = pdf_new_dict(c, doc, 4);
            pdf_dict_put(c, page, PDF_NAME(Type), PDF_NAME(Page));
            pdf_dict_put(c, page, PDF_NAME(Parent), root.get());
            putRect(c, doc, page, "MediaBox", { 0.0, 0.0, width, height });
            pdf_dict_put_drop(c, page, PDF_NAME(Resources), pdf_new_dict(c, doc, 0));
            num = addObject(c, doc, page);
            pdf_drop_obj(c, page);
        });
        std::vector<int> all = pageNumbers(ctx, doc);
        const size_t index = std::min<size_t>(std::max(0, at), all.size());
        all.insert(all.begin() + static_cast<std::ptrdiff_t>(index), num);
        rebuildPages(ctx, doc, all);
    });
}

// =========================================================================================
// Page boxes
// =========================================================================================

std::vector<Document::PageBoxes> Document::pageBoxes() const
{
    std::vector<PageBoxes> out;
    if (!isOpen())
        return out;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const std::vector<int> pages = pageNumbers(ctx, doc);
    for (int num : pages) {
        PageBoxes boxes;
        auto read = [&](const char* key, bool inherit) -> std::optional<std::array<double, 4>> {
            pdf_obj* value = nullptr;
            guarded(ctx, [&](fz_context* c) {
                ObjRef pageRef = refTo(c, doc, num);
                pdf_obj* k = PDF_NAME(MediaBox);
                if (std::strcmp(key, "CropBox") == 0) k = PDF_NAME(CropBox);
                else if (std::strcmp(key, "BleedBox") == 0) k = PDF_NAME(BleedBox);
                else if (std::strcmp(key, "TrimBox") == 0) k = PDF_NAME(TrimBox);
                else if (std::strcmp(key, "ArtBox") == 0) k = PDF_NAME(ArtBox);
                value = inherit ? pdf_dict_get_inheritable(c, pageRef.get(), k) : pdf_dict_get(c, pageRef.get(), k);
            });
            return rectOf(ctx, value);
        };
        auto media = read("MediaBox", true);
        if (!media)
            media = std::array<double, 4>{ 0.0, 0.0, 612.0, 792.0 };
        auto crop = read("CropBox", true);
        if (crop) {
            const std::array<double, 4> clipped = intersect(*crop, *media);
            crop = clipped[2] > clipped[0] && clipped[3] > clipped[1] ? std::optional<std::array<double, 4>>(clipped) : std::nullopt;
        }
        boxes.media = *media;
        boxes.crop = crop.value_or(*media);
        auto child = [&](const char* key) {
            auto r = read(key, false);
            if (!r)
                return boxes.crop;
            const std::array<double, 4> clipped = intersect(*r, *media);
            return clipped[2] > clipped[0] && clipped[3] > clipped[1] ? clipped : boxes.crop;
        };
        boxes.bleed = child("BleedBox");
        boxes.trim = child("TrimBox");
        boxes.art = child("ArtBox");
        out.push_back(boxes);
    }
    return out;
}

std::vector<Document::PageBoxDefined> Document::pageBoxesDefined() const
{
    std::vector<PageBoxDefined> out;
    if (!isOpen())
        return out;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const std::vector<int> pages = pageNumbers(ctx, doc);
    for (int num : pages) {
        PageBoxDefined defined;
        guarded(ctx, [&](fz_context* c) {
            ObjRef pageRef = refTo(c, doc, num);
            pdf_obj* page = pageRef.get();
            defined.media = pdf_dict_get(c, page, PDF_NAME(MediaBox)) != nullptr;
            defined.crop = pdf_dict_get(c, page, PDF_NAME(CropBox)) != nullptr;
            defined.bleed = pdf_dict_get(c, page, PDF_NAME(BleedBox)) != nullptr;
            defined.trim = pdf_dict_get(c, page, PDF_NAME(TrimBox)) != nullptr;
            defined.art = pdf_dict_get(c, page, PDF_NAME(ArtBox)) != nullptr;
        });
        out.push_back(defined);
    }
    return out;
}

void Document::setPageBox(const std::vector<int>& pages, PageBox which, const BoxSpec& spec)
{
    runEdit(which == PageBox::Crop ? (pages.size() == 1 ? "Crop page" : "Crop pages") : "Set page boxes", Right::Assemble, [&] {
        const std::vector<int> sorted = checkedPages(m_impl->ctx->get(), pdfOf(m_impl->doc.get()), pages);
        if (which == PageBox::Media && spec.kind == BoxSpec::Kind::Remove)
            fail("the media box can't be removed");
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const std::vector<int> all = pageNumbers(ctx, doc);
        const std::vector<PageBoxes> boxes = pageBoxes();
        // Plan first, so a refusal changes nothing.
        std::vector<std::pair<int, std::optional<std::array<double, 4>>>> plan;
        for (int i : sorted) {
            const std::array<double, 4> media = boxes[static_cast<size_t>(i)].media;
            std::optional<std::array<double, 4>> rect;
            if (spec.kind == BoxSpec::Kind::Rect) {
                for (double x : spec.v)
                    if (!std::isfinite(x))
                        fail("the rectangle is not a number");
                std::array<double, 4> r = { std::min(spec.v[0], spec.v[2]), std::min(spec.v[1], spec.v[3]), std::max(spec.v[0], spec.v[2]), std::max(spec.v[1], spec.v[3]) };
                rect = which == PageBox::Media ? r : intersect(r, media);
            } else if (spec.kind == BoxSpec::Kind::Margins) {
                for (double x : spec.v)
                    if (!std::isfinite(x) || x < 0.0)
                        fail("margins must be zero or more");
                rect = std::array<double, 4>{ media[0] + spec.v[0], media[1] + spec.v[1], media[2] - spec.v[2], media[3] - spec.v[3] };
            }
            if (rect) {
                const double w = (*rect)[2] - (*rect)[0], h = (*rect)[3] - (*rect)[1];
                if (!std::isfinite(w) || !std::isfinite(h))
                    fail("the rectangle is not a number");
                if (w < 1.0 || h < 1.0)
                    fail("page " + std::to_string(static_cast<long long>(i) + 1) + " would be smaller than a point");
            }
            plan.emplace_back(all[static_cast<size_t>(i)], rect);
        }
        const char* key = boxKey(which);
        for (const auto& [num, rect] : plan) {
            ObjRef page = loadObj(ctx, doc, num);
            if (rect)
                putRect(ctx, doc, page.get(), key, *rect);
            else
                guarded(ctx, [&](fz_context* c) { pdf_dict_dels(c, page.get(), key); });
        }
        if (spec.kind == BoxSpec::Kind::Remove && which == PageBox::Crop) {
            // A page inheriting a CropBox from an ancestor shows the media box when its own is
            // removed: write the media box in its place.
            for (size_t k = 0; k < plan.size(); ++k) {
                ObjRef pageRef = refTo(ctx, doc, plan[k].first);
                pdf_obj* inherited = nullptr;
                guarded(ctx, [&](fz_context* c) { inherited = pdf_dict_get_inheritable(c, pageRef.get(), PDF_NAME(CropBox)); });
                if (rectOf(ctx, inherited))
                    putRect(ctx, doc, pageRef.get(), "CropBox", boxes[static_cast<size_t>(sorted[k])].media);
            }
        }
    });
}

// =========================================================================================
// Transitions
// =========================================================================================

Document::PageTransition Document::pageTransition(int pageIndex) const
{
    PageTransition out;
    if (!isOpen())
        return out;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* page = pdf_lookup_page_obj(c, doc, pageIndex);
        pdf_obj* trans = pdf_dict_get(c, page, PDF_NAME(Trans));
        if (pdf_is_indirect(c, trans))
            trans = pdf_resolve_indirect(c, trans);
        if (pdf_is_dict(c, trans)) {
            Transition t;
            t.style = nameOf(c, trans, "S");
            t.duration = pdf_dict_get_real_default(c, trans, PDF_NAME(D), 1.0f);
            if (pdf_dict_get(c, trans, PDF_NAME(Dm)) && pdf_name_eq(c, pdf_dict_get(c, trans, PDF_NAME(Dm)), PDF_NAME(V)))
                t.horizontal = false;
            if (pdf_dict_get(c, trans, PDF_NAME(M)) && pdf_name_eq(c, pdf_dict_get(c, trans, PDF_NAME(M)), PDF_NAME(O)))
                t.inward = false;
            if (pdf_obj* di = pdf_dict_get(c, trans, PDF_NAME(Di))) {
                if (pdf_is_int(c, di))
                    t.direction = pdf_to_int(c, di);
                else
                    t.direction = std::nullopt;
            } else {
                t.direction = std::nullopt;
            }
            t.scale = 1.0f;
            if (pdf_obj* ss = pdf_dict_gets(c, trans, "SS"); ss && (pdf_is_real(c, ss) || pdf_is_int(c, ss)))
                t.scale = pdf_to_real(c, ss);
            if (t.scale <= 0.0f)
                t.scale = 1.0f;
            t.opaque = pdf_dict_get_bool(c, trans, PDF_NAME(B)) != 0;
            out.transition = t;
        }
        if (pdf_obj* dur = pdf_dict_get(c, page, PDF_NAME(Dur))) {
            if (pdf_is_real(c, dur) || pdf_is_int(c, dur))
                out.display = pdf_to_real(c, dur);
        }
    });
    return out;
}

void Document::setTransition(const std::vector<int>& pages, const PageTransition& spec)
{
    runEdit("Set page transitions", Right::Assemble, [&] {
        static const char* const styles[] = { "Split", "Blinds", "Box", "Wipe", "Dissolve", "Glitter", "R", "Fly", "Push", "Cover", "Uncover", "Fade" };
        static const int directions[] = { 0, 90, 180, 270, 315 };
        if (spec.transition) {
            const Transition& t = *spec.transition;
            bool known = false;
            for (const char* s : styles)
                known = known || t.style == s;
            if (!known)
                fail("unknown transition style \"" + t.style + "\"; one of Split, Blinds, Box, Wipe, Dissolve, Glitter, R, Fly, Push, Cover, Uncover, Fade");
            if (!(std::isfinite(t.duration) && t.duration >= 0.0f))
                fail("the transition duration must be zero or more seconds");
            if (t.direction) {
                bool ok = false;
                for (int d : directions)
                    ok = ok || *t.direction == d;
                if (!ok)
                    fail("the direction must be one of 0, 90, 180, 270, 315 degrees");
            }
            if (!(std::isfinite(t.scale) && t.scale > 0.0f))
                fail("the Fly scale must be more than zero");
        }
        if (spec.display && !(std::isfinite(*spec.display) && *spec.display >= 0.0f))
            fail("the display time must be zero or more seconds");
        const std::vector<int> sorted = checkedPages(m_impl->ctx->get(), pdfOf(m_impl->doc.get()), pages);
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const std::vector<int> all = pageNumbers(ctx, doc);
        for (int i : sorted) {
            ObjRef page = loadObj(ctx, doc, all[static_cast<size_t>(i)]);
            guarded(ctx, [&](fz_context* c) {
                if (spec.transition) {
                    const Transition& t = *spec.transition;
                    pdf_obj* d = pdf_new_dict(c, doc, 6);
                    pdf_dict_put(c, d, PDF_NAME(Type), PDF_NAME(Trans));
                    pdf_dict_put_name(c, d, PDF_NAME(S), t.style.c_str());
                    if (t.duration != 1.0f)
                        pdf_dict_put_real(c, d, PDF_NAME(D), t.duration);
                    if ((t.style == "Split" || t.style == "Blinds") && !t.horizontal)
                        pdf_dict_put(c, d, PDF_NAME(Dm), PDF_NAME(V));
                    if ((t.style == "Split" || t.style == "Box" || t.style == "Fly") && !t.inward)
                        pdf_dict_put(c, d, PDF_NAME(M), PDF_NAME(O));
                    if (t.style == "Wipe" || t.style == "Glitter" || t.style == "Fly" || t.style == "Cover" || t.style == "Uncover" || t.style == "Push") {
                        if (!t.direction && t.style == "Fly")
                            pdf_dict_put(c, d, PDF_NAME(Di), PDF_NAME(None));
                        else if (t.direction && *t.direction != 0)
                            pdf_dict_put_int(c, d, PDF_NAME(Di), *t.direction);
                    }
                    if (t.style == "Fly") {
                        if (t.scale != 1.0f)
                            pdf_dict_puts_drop(c, d, "SS", pdf_new_real(c, t.scale));
                        if (t.opaque)
                            pdf_dict_put_bool(c, d, PDF_NAME(B), 1);
                    }
                    pdf_dict_put_drop(c, page.get(), PDF_NAME(Trans), d);
                } else {
                    pdf_dict_del(c, page.get(), PDF_NAME(Trans));
                }
                if (spec.display)
                    pdf_dict_put_real(c, page.get(), PDF_NAME(Dur), *spec.display);
                else
                    pdf_dict_del(c, page.get(), PDF_NAME(Dur));
            });
        }
    });
}

// =========================================================================================
// Page labels
// =========================================================================================

std::string Document::formatLabel(LabelStyle style, uint32_t n)
{
    switch (style) {
    case LabelStyle::Decimal: return std::to_string(n);
    case LabelStyle::UpperRoman: return romanNumeral(n);
    case LabelStyle::LowerRoman: {
        std::string s = romanNumeral(n);
        for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    }
    case LabelStyle::UpperAlpha: return alphaNumeral(n);
    case LabelStyle::LowerAlpha: {
        std::string s = alphaNumeral(n);
        for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return s;
    }
    case LabelStyle::None: return {};
    }
    return {};
}

std::vector<Document::LabelRange> Document::pageLabelRanges() const
{
    std::vector<LabelRange> out;
    if (!isOpen())
        return out;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* tree = pdf_dict_get(c, catalog(c, doc), PDF_NAME(PageLabels));
        if (!tree)
            return;
        std::vector<pdf_obj*> stack{ tree };
        std::set<int> seen;
        int work = 1 << 20;
        while (!stack.empty() && work-- > 0) {
            pdf_obj* nodeRef = stack.back();
            stack.pop_back();
            if (pdf_is_indirect(c, nodeRef) && !seen.insert(pdf_to_num(c, nodeRef)).second)
                continue;
            pdf_obj* node = pdf_resolve_indirect(c, nodeRef);
            if (!pdf_is_dict(c, node))
                continue;
            pdf_obj* nums = pdf_dict_get(c, node, PDF_NAME(Nums));
            if (pdf_is_indirect(c, nums))
                nums = pdf_resolve_indirect(c, nums);
            if (pdf_is_array(c, nums)) {
                int len = pdf_array_len(c, nums);
                for (int i = 0; i + 1 < len; i += 2) {
                    pdf_obj* startObj = pdf_array_get(c, nums, i);
                    if (!pdf_is_int(c, startObj))
                        continue;
                    pdf_obj* spec = pdf_resolve_indirect(c, pdf_array_get(c, nums, i + 1));
                    if (!pdf_is_dict(c, spec))
                        continue;
                    LabelRange r;
                    r.start = pdf_to_int(c, startObj);
                    r.prefix = stringToUtf8(c, pdf_dict_get(c, spec, PDF_NAME(P)));
                    r.style = styleFromName(nameOf(c, spec, "S"));
                    long long first = pdf_dict_get_int64(c, spec, PDF_NAME(St));
                    if (first < 1)
                        first = 1;
                    r.first = static_cast<uint32_t>(std::min<long long>(first, r.style == LabelStyle::None ? 0xFFFFFFFFLL : 0xFFFFFFFFLL));
                    out.push_back(r);
                }
            }
            pdf_obj* kids = pdf_dict_get(c, node, PDF_NAME(Kids));
            if (pdf_is_array(c, kids)) {
                int len = pdf_array_len(c, kids);
                for (int i = len - 1; i >= 0; --i)
                    stack.push_back(pdf_array_get(c, kids, i));
            }
        }
    });
    std::sort(out.begin(), out.end(), [](const LabelRange& a, const LabelRange& b) { return a.start < b.start; });
    std::vector<LabelRange> unique;
    for (const LabelRange& r : out) {
        if (!unique.empty() && unique.back().start == r.start)
            unique.back() = r;
        else
            unique.push_back(r);
    }
    return unique;
}

void Document::setPageLabelRanges(const std::vector<LabelRange>& ranges)
{
    runEdit("Number pages", Right::Assemble, [&] { organize::writePageLabelRanges(m_impl->ctx->get(), pdfOf(m_impl->doc.get()), ranges); });
}

namespace {

uint32_t rangeNumber(const Document::LabelRange& r, int page)
{
    if (r.style == Document::LabelStyle::None)
        return r.first;                                   // /St is ignored without a numbering style
    const long long offset = static_cast<long long>(page) - r.start;
    if (offset < 0)
        return r.first;
    return static_cast<uint32_t>(std::min<long long>(static_cast<long long>(r.first) + offset, 0xFFFFFFFFLL));
}

// Ranges that continue the previous one (same style, prefix and numbering) are one range.
void pushMergedRange(std::vector<Document::LabelRange>& merged, const Document::LabelRange& r)
{
    if (!merged.empty()) {
        const Document::LabelRange& p = merged.back();
        const bool continues = p.style == r.style && p.prefix == r.prefix &&
            (r.style == Document::LabelStyle::None ? p.first == r.first : rangeNumber(p, r.start) == r.first);
        if (continues)
            return;
    }
    merged.push_back(r);
}

} // namespace

namespace organize {

// The label ranges of `doc` written to its catalog, after validating every range and every
// effective label before changing any object (pdfcraft set_page_label_ranges). The caller is
// inside an operation on `doc`.
void writePageLabelRanges(fz_context* ctx, pdf_document* doc, const std::vector<LabelRange>& ranges)
{
    pdfbin::ObjRef root = pdfbin::obj(ctx, [&](fz_context* c) { return pdf_keep_obj(c, pdf_resolve_indirect(c, pdfbin::catalog(c, doc))); });
    if (ranges.empty()) {
        pdfbin::guarded(ctx, [&](fz_context* c) { pdf_dict_del(c, root.get(), PDF_NAME(PageLabels)); });
        return;
    }
    if (ranges.size() >= 200000u)
        fail("Page labels could not be processed: the number tree has too many entries");
    std::vector<LabelRange> sorted = ranges;
    std::sort(sorted.begin(), sorted.end(), [](const LabelRange& a, const LabelRange& b) { return a.start < b.start; });
    for (size_t i = 1; i < sorted.size(); ++i)
        if (sorted[i - 1].start == sorted[i].start)
            fail("Page labels could not be processed: range start pages must be unique");
    for (const LabelRange& r : sorted) {
        if (r.first == 0 || r.start < 0)
            fail("Page labels could not be processed: range starts and first numbers must be valid positive PDF integers");
        if (r.prefix.size() > 1024)
            fail("Page labels could not be processed: a prefix exceeds 1024 UTF-8 bytes");
        if (Document::formatLabel(r.style, rangeNumber(r, r.start)).size() > 1024 - r.prefix.size())
            fail("Page labels could not be processed: a label exceeds 1024 UTF-8 bytes");
    }
    int pages = 0;
    pdfbin::guarded(ctx, [&](fz_context* c) { pages = pdf_count_pages(c, doc); });
    checkLabelSpans(sorted, pages);
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* nums = pdf_new_array(c, doc, static_cast<int>(sorted.size() * 2));
        for (const LabelRange& r : sorted) {
            pdf_array_push_int(c, nums, r.start);
            pdf_obj* spec = pdf_new_dict(c, doc, 3);
            if (const char* s = pdfbin::styleName(r.style))
                pdf_dict_put_name(c, spec, PDF_NAME(S), s);
            if (!r.prefix.empty())
                pdf_dict_put_text_string(c, spec, PDF_NAME(P), r.prefix.c_str());
            if (r.first != 1)
                pdf_dict_put_int(c, spec, PDF_NAME(St), static_cast<int>(r.first));
            // Indirect, as Acrobat writes them: a direct dictionary is valid too, but some
            // readers (pdfannots2json, through unipdf) skip it and show physical page numbers.
            pdf_array_push_drop(c, nums, pdf_add_object_drop(c, doc, spec));
        }
        pdf_obj* tree = pdf_new_dict(c, doc, 1);
        pdf_dict_put_drop(c, tree, PDF_NAME(Nums), nums);
        pdf_dict_put_drop(c, root.get(), PDF_NAME(PageLabels), pdf_add_object_drop(c, doc, tree));
    });
}

} // namespace organize


void Document::numberPages(int from, int to, LabelStyle style, const std::string& prefix, uint32_t first)
{
    runEdit("Number pages", Right::Assemble, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        int n = 0;
        guarded(ctx, [&](fz_context* c) { n = pdf_count_pages(c, doc); });
        if (to >= n)
            fail("page " + std::to_string(static_cast<long long>(to) + 1) + " does not exist");
        if (from > to || from < 0)
            fail("page " + std::to_string(static_cast<long long>(from) + 1) + " does not exist");
        std::vector<LabelRange> old = pageLabelRanges();
        if (old.empty() || old.front().start > 0)
            old.insert(old.begin(), LabelRange{ 0, LabelStyle::Decimal, "", 1 });
        auto at = [&](int page) {
            for (auto it = old.rbegin(); it != old.rend(); ++it)
                if (it->start <= page)
                    return *it;
            return LabelRange{ 0, LabelStyle::Decimal, "", 1 };
        };
        std::vector<LabelRange> ranges;
        for (const LabelRange& r : old)
            if (r.start < from)
                ranges.push_back(r);
        ranges.push_back(LabelRange{ from, style, prefix, std::max<uint32_t>(first, 1) });
        if (to + 1 < n) {
            LabelRange r = at(to + 1);
            r.first = rangeNumber(r, to + 1);
            r.start = to + 1;
            ranges.push_back(r);
            for (const LabelRange& later : old)
                if (later.start > to + 1)
                    ranges.push_back(later);
        }
        std::vector<LabelRange> merged;
        for (const LabelRange& r : ranges)
            pushMergedRange(merged, r);
        if (merged.size() == 1 && merged[0].start == 0 && merged[0].style == LabelStyle::Decimal && merged[0].prefix.empty() && merged[0].first == 1)
            merged.clear();
        // Written within this step (setPageLabelRanges would open an operation of its own).
        organize::writePageLabelRanges(ctx, doc, merged);
    });
}

// =========================================================================================
// Document information
// =========================================================================================

std::vector<std::pair<std::string, std::string>> Document::customInfo() const
{
    std::vector<std::pair<std::string, std::string>> out;
    if (!isOpen())
        return out;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* info = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Info));
        if (!info)
            info = pdf_dict_get(c, catalog(c, doc), PDF_NAME(Info));
        if (!info)
            return;
        if (pdf_is_indirect(c, info))
            info = pdf_resolve_indirect(c, info);
        if (!pdf_is_dict(c, info))
            return;
        int n = pdf_dict_len(c, info);
        for (int i = 0; i < n && out.size() < 256; ++i) {
            std::string key = pdf_to_name(c, pdf_dict_get_key(c, info, i));
            if (isStandardInfoKey(key))
                continue;
            pdf_obj* v = pdf_resolve_indirect(c, pdf_dict_get_val(c, info, i));
            if (!pdf_is_string(c, v))
                continue;
            std::string text = pdf_to_text_string(c, v);
            const auto notPad = [](char ch) { return ch != '\0' && !std::isspace(static_cast<unsigned char>(ch)); };
            size_t b = 0, e = text.size();
            while (b < e && !notPad(text[b])) ++b;
            while (e > b && !notPad(text[e - 1])) --e;
            if (e > b)
                out.emplace_back(key, text.substr(b, e - b));
        }
    });
    return out;
}

std::optional<std::string> Document::customKeyProblem(const std::string& name)
{
    if (name.empty())
        return std::string("a custom property needs a name");
    if (isStandardInfoKey(name))
        return name + " is a standard document property, not a custom one";
    if (name.size() > 127)
        return "a custom property name is at most 127 bytes";
    for (unsigned char ch : name)
        if (std::isspace(ch) || std::iscntrl(ch) || std::strchr("()<>[]{}/%#", ch))
            return "a custom property name can't contain '" + std::string(1, static_cast<char>(ch)) + "'";
    return {};
}

std::string Document::info(const std::string& key) const
{
    if (!isOpen())
        return {};
    return organize::infoValue(m_impl->ctx->get(), pdfOf(m_impl->doc.get()), key).value_or("");
}

void Document::setInfo(const std::string& key, const std::string& value)
{
    if (!isStandardInfoKey(key)) {
        if (auto problem = customKeyProblem(key))
            fail(*problem);
    }
    const std::string label = key == "Title" ? "Change Title" : key == "Author" ? "Change Author" : key == "Subject" ? "Change Subject" : key == "Keywords" ? "Change Keywords" : "Change " + key;
    runEdit(label.c_str(), Right::Modify, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        std::string trimmed = value;
        while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) trimmed.erase(trimmed.begin());
        while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) trimmed.pop_back();
        const char* k = key.c_str();
        const char* v = trimmed.c_str();
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* trailer = pdf_trailer(c, doc);
            pdf_obj* info = pdf_dict_get(c, trailer, PDF_NAME(Info));
            if (!info)
                info = pdf_dict_get(c, catalog(c, doc), PDF_NAME(Info));
            if (info && pdf_is_indirect(c, info)) {
                pdf_obj* d = pdf_resolve_indirect(c, info);
                if (pdf_is_dict(c, d)) {
                    if (trimmed.empty())
                        pdf_dict_dels(c, d, k);
                    else
                        pdf_dict_puts_drop(c, d, k, pdf_new_text_string(c, v));
                    return;
                }
            }
            // Removing a key the direct dictionary lacks writes nothing (pdfcraft set_info_entry).
            if (trimmed.empty() && (!pdf_is_dict(c, info) || !pdf_dict_gets(c, info, k)))
                return;
            pdf_obj* d = pdf_is_dict(c, info) ? info : pdf_new_dict(c, doc, 4);
            if (trimmed.empty())
                pdf_dict_dels(c, d, k);
            else
                pdf_dict_puts_drop(c, d, k, pdf_new_text_string(c, v));
            pdf_dict_put_drop(c, trailer, PDF_NAME(Info), pdf_add_object_drop(c, doc, d));
        });
        organize::syncXmpInfo(ctx, doc, key, trimmed);
    });
}

std::optional<std::string> Document::xmpPacket() const
{
    if (!isOpen())
        return std::nullopt;
    return organize::xmpPacket(m_impl->ctx->get(), pdfOf(m_impl->doc.get()));
}

void Document::removeStandardId(Standard standard)
{
    const bool pdfa = standard == Standard::PdfA;
    const std::vector<std::string> props = pdfa
        ? std::vector<std::string>{ "pdfaid:part", "pdfaid:conformance", "pdfaid:amd", "pdfaid:rev" }
        : std::vector<std::string>{ "pdfxid:GTS_PDFXVersion", "pdfxid:GTS_PDFXConformance" };
    const std::vector<std::string> keys = pdfa
        ? std::vector<std::string>{}
        : std::vector<std::string>{ "GTS_PDFXVersion", "GTS_PDFXConformance" };
    runEdit(pdfa ? "Remove PDF/A identification" : "Remove PDF/X identification", Right::Modify, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        bool removed = organize::removeXmpProperties(ctx, doc, props);
        for (const std::string& key : keys) {
            bool present = false;
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* info = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Info)));
                if (!pdf_is_dict(c, info))
                    info = pdf_dict_get(c, catalog(c, doc), PDF_NAME(Info));
                present = pdf_is_dict(c, info) && pdf_dict_gets(c, info, key.c_str()) != nullptr;
            });
            if (!present)
                continue;
            organize::setInfoEntry(ctx, doc, key.c_str(), std::string());
            removed = true;
        }
        if (!removed)
            fail(pdfa ? "the document doesn't declare PDF/A" : "the document doesn't declare PDF/X");
        // The information entries' custom-property copies go with them.
        organize::removeXmpCustomProperties(ctx, doc, keys);
    });
}

// =========================================================================================
// Layers
// =========================================================================================

void Document::setLayerVisible(int index, bool visible)
{
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    int selected = -1, locked = 0, count = 0;
    guarded(ctx, [&](fz_context* c) { count = pdf_count_layer_config_ui(c, doc); });
    if (index < 0 || index >= count)
        fail("no such layer");
    guarded(ctx, [&](fz_context* c) {
        pdf_layer_config_ui info;
        pdf_layer_config_ui_info(c, doc, index, &info);
        selected = info.selected;
        locked = info.locked;
    });
    if (locked || selected == (visible ? 1 : 0))
        return;
    guarded(ctx, [&](fz_context* c) {
        if (visible)
            pdf_select_layer_config_ui(c, doc, index);
        else
            pdf_deselect_layer_config_ui(c, doc, index);
    });
    m_impl->textCache.clear();
}

void Document::setLayerDefaultState()
{
    runEdit("Change layer defaults", Right::Modify, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        guarded(ctx, [&](fz_context* c) { pdf_set_layer_config_as_default(c, doc); });
    });
    // MuPDF's write also clears /Locked and /AS in /D: rebuild the descriptor so the
    // panel's lock flags and states match the file (states are unchanged by construction).
    refreshLayerConfigOf(*m_impl);
}

int Document::createLayer(const std::string& name, bool visible)
{
    checkOpen(*m_impl);
    if (name.empty())
        fail("the layer name is empty");
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    int num = 0;
    runEdit("Add layer", Right::Modify, [&] {
        num = organize::reserveObject(ctx, doc);
        pdf_obj* dict = nullptr;
        guarded(ctx, [&](fz_context* c) {
            dict = pdf_new_dict(c, doc, 3);
            pdf_dict_put_name(c, dict, PDF_NAME(Type), "OCG");
            pdf_dict_put_drop(c, dict, PDF_NAME(Name), pdf_new_text_string(c, name.c_str()));
        });
        organize::setObject(ctx, doc, num, dict);
        guarded(ctx, [&](fz_context* c) {
            pdf_drop_obj(c, dict);
            pdf_obj* props = layerOcProperties(c, doc, true);
            pdf_obj* d = layerDictMember(c, doc, props, "D");
            if (!pdf_dict_get(c, d, PDF_NAME(BaseState)))
                pdf_dict_put_name(c, d, PDF_NAME(BaseState), "ON");
            // /Order first, seeded from the existing /OCGs when absent so layers that were
            // unreachable in the panel stay reachable; the new layer goes last everywhere.
            pdf_obj* order = pdf_dict_get(c, d, PDF_NAME(Order));
            if (order && pdf_is_indirect(c, order))
                order = pdf_resolve_indirect(c, order);
            if (!order || !pdf_is_array(c, order)) {
                order = layerArrayMember(c, doc, d, "Order");
                pdf_obj* ocgs = pdf_dict_get(c, props, PDF_NAME(OCGs));
                if (ocgs && pdf_is_indirect(c, ocgs))
                    ocgs = pdf_resolve_indirect(c, ocgs);
                if (ocgs && pdf_is_array(c, ocgs)) {
                    for (int i = 0; i < pdf_array_len(c, ocgs); ++i)
                        pdf_array_push(c, order, pdf_array_get(c, ocgs, i));
                }
            }
            pdf_array_push_drop(c, order, pdf_new_indirect(c, doc, num, 0));
            pdf_array_push_drop(c, layerArrayMember(c, doc, props, "OCGs"), pdf_new_indirect(c, doc, num, 0));
            pdf_array_push_drop(c, layerArrayMember(c, doc, d, visible ? "ON" : "OFF"),
                                pdf_new_indirect(c, doc, num, 0));
        });
    });
    refreshLayerConfigOf(*m_impl);
    return num;
}

void Document::renameLayer(int ocgNum, int ocgGen, const std::string& name)
{
    checkOpen(*m_impl);
    if (name.empty())
        fail("the layer name is empty");
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    pdf_obj* dict = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* ref = pdf_new_indirect(c, doc, ocgNum, ocgGen);
        dict = pdf_resolve_indirect(c, ref);
        pdf_drop_obj(c, ref);
    });
    if (!dict)
        fail("the layer was not found");
    runEdit("Rename layer", Right::Modify, [&] {
        guarded(ctx, [&](fz_context* c) {
            pdf_dict_put_drop(c, dict, PDF_NAME(Name), pdf_new_text_string(c, name.c_str()));
        });
    });
    refreshLayerConfigOf(*m_impl);
}

void Document::setLayerLocked(int ocgNum, int ocgGen, bool locked)
{
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    runEdit(locked ? "Lock layer" : "Unlock layer", Right::Modify, [&] {
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* props = layerOcProperties(c, doc, false);
            if (!props)
                fail("the document has no layers");
            pdf_obj* d = layerDictMember(c, doc, props, "D");
            if (locked) {
                pdf_obj* arr = layerArrayMember(c, doc, d, "Locked");
                bool present = false;
                for (int i = 0; i < pdf_array_len(c, arr); ++i) {
                    pdf_obj* item = pdf_array_get(c, arr, i);
                    if (pdf_is_indirect(c, item) && pdf_to_num(c, item) == ocgNum)
                        present = true;
                }
                if (!present)
                    pdf_array_push_drop(c, arr, pdf_new_indirect(c, doc, ocgNum, ocgGen));
            } else {
                pdf_obj* arr = pdf_dict_get(c, d, PDF_NAME(Locked));
                if (arr && pdf_is_indirect(c, arr))
                    arr = pdf_resolve_indirect(c, arr);
                std::vector<int> path;
                removeOcgFromArray(c, arr, ocgNum, false, path);
            }
        });
    });
    refreshLayerConfigOf(*m_impl);
}

void Document::deleteLayer(int ocgNum, int ocgGen)
{
    (void)ocgGen;
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    runEdit("Delete layer", Right::Modify, [&] {
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* props = layerOcProperties(c, doc, false);
            if (!props)
                fail("the document has no layers");
            pdf_obj* ocgs = pdf_dict_get(c, props, PDF_NAME(OCGs));
            if (ocgs && pdf_is_indirect(c, ocgs))
                ocgs = pdf_resolve_indirect(c, ocgs);
            std::vector<int> path;
            removeOcgFromArray(c, ocgs, ocgNum, false, path);
            // Every configuration that lists the OCG (the default /D and any /Configs):
            // state lists, /Order tree, /RBGroups.
            pdf_obj* d = pdf_dict_get(c, props, PDF_NAME(D));
            if (d && pdf_is_indirect(c, d))
                d = pdf_resolve_indirect(c, d);
            if (d && pdf_is_dict(c, d))
                cleanConfigOcg(c, doc, d, ocgNum);
            pdf_obj* configs = pdf_dict_get(c, props, PDF_NAME(Configs));
            if (configs && pdf_is_indirect(c, configs))
                configs = pdf_resolve_indirect(c, configs);
            if (configs && pdf_is_array(c, configs)) {
                for (int i = 0; i < pdf_array_len(c, configs); ++i) {
                    pdf_obj* config = pdf_array_get(c, configs, i);
                    if (config && pdf_is_indirect(c, config))
                        config = pdf_resolve_indirect(c, config);
                    if (config && pdf_is_dict(c, config))
                        cleanConfigOcg(c, doc, config, ocgNum);
                }
            }
        });
    });
    refreshLayerConfigOf(*m_impl);
}

// =========================================================================================
// The initial view
// =========================================================================================

Document::InitialView Document::initialView() const
{
    InitialView v;
    if (!isOpen())
        return v;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = catalog(c, doc);
        const std::string mode = nameOf(c, root, "PageMode");
        if (mode == "UseOutlines") v.navigation = Navigation::Bookmarks;
        else if (mode == "UseThumbs") v.navigation = Navigation::Pages;
        else if (mode == "UseAttachments") v.navigation = Navigation::Attachments;
        else if (mode == "UseOC") v.navigation = Navigation::Layers;
        v.fullScreen = mode == "FullScreen";
        const std::string layout = nameOf(c, root, "PageLayout");
        if (layout == "SinglePage") v.layout = Layout::SinglePage;
        else if (layout == "OneColumn") v.layout = Layout::SinglePageContinuous;
        else if (layout == "TwoPageLeft") v.layout = Layout::TwoUp;
        else if (layout == "TwoColumnLeft") v.layout = Layout::TwoUpContinuous;
        else if (layout == "TwoPageRight") v.layout = Layout::TwoUpCoverPage;
        else if (layout == "TwoColumnRight") v.layout = Layout::TwoUpContinuousCoverPage;
        v.language = stringToUtf8(c, pdf_dict_get(c, root, PDF_NAME(Lang)));
        pdf_obj* vp = pdf_dict_gets(c, root, "ViewerPreferences");
        if (vp && pdf_is_indirect(c, vp))
            vp = pdf_resolve_indirect(c, vp);
        if (pdf_is_dict(c, vp)) {
            auto flag = [&](const char* k) { pdf_obj* f = pdf_dict_gets(c, vp, k); return f && pdf_to_bool(c, f) != 0; };
            v.fitWindow = flag("FitWindow");
            v.centerWindow = flag("CenterWindow");
            v.displayTitle = flag("DisplayDocTitle");
            v.hideMenubar = flag("HideMenubar");
            v.hideToolbar = flag("HideToolbar");
            v.hideWindowUI = flag("HideWindowUI");
            v.rightToLeft = nameOf(c, vp, "Direction") == "R2L";
            if (v.fullScreen) {
                const std::string nfs = nameOf(c, vp, "NonFullScreenPageMode");
                if (nfs == "UseOutlines") v.nonFullScreen = Navigation::Bookmarks;
                else if (nfs == "UseThumbs") v.nonFullScreen = Navigation::Pages;
                else if (nfs == "UseOC") v.nonFullScreen = Navigation::Layers;
            }
        }
        pdf_obj* open = pdf_dict_gets(c, root, "OpenAction");
        pdf_obj* dest = nullptr;
        if (open) {
            pdf_obj* resolved = pdf_resolve_indirect(c, open);
            if (pdf_is_dict(c, resolved)) {
                if (pdf_name_eq(c, pdf_dict_get(c, resolved, PDF_NAME(S)), PDF_NAME(GoTo)))
                    dest = pdf_dict_get(c, resolved, PDF_NAME(D));
            } else if (pdf_is_array(c, open) || pdf_is_name(c, open) || pdf_is_string(c, open)) {
                dest = open;
            }
        }
        if (dest) {
            if (auto page = destPage(c, doc, dest))
                v.page = *page;
            for (int depth = 0; depth < 8 && dest; ++depth) {
                if (pdf_is_indirect(c, dest)) { dest = pdf_resolve_indirect(c, dest); continue; }
                if (pdf_is_name(c, dest) || pdf_is_string(c, dest)) { dest = namedDest(c, doc, pdf_is_name(c, dest) ? pdf_to_name(c, dest) : pdf_to_text_string(c, dest)); continue; }
                break;
            }
            if (pdf_is_array(c, dest) && pdf_array_len(c, dest) >= 2) {
                const std::string kind = pdf_is_name(c, pdf_array_get(c, dest, 1)) ? pdf_to_name(c, pdf_array_get(c, dest, 1)) : "";
                if (kind == "Fit") v.magnification = { MagnificationKind::FitPage, 100.0 };
                else if (kind == "FitH") v.magnification = { MagnificationKind::FitWidth, 100.0 };
                else if (kind == "FitV") v.magnification = { MagnificationKind::FitHeight, 100.0 };
                else if (kind == "FitB" || kind == "FitBH" || kind == "FitBV") v.magnification = { MagnificationKind::FitVisible, 100.0 };
                else if (kind == "XYZ" && pdf_array_len(c, dest) >= 5) {
                    pdf_obj* z = pdf_array_get(c, dest, 4);
                    if ((pdf_is_real(c, z) || pdf_is_int(c, z)) && pdf_to_real(c, z) > 0.0) {
                        const double zoom = pdf_to_real(c, z);
                        if (std::abs(zoom - 1.0) < 1e-6)
                            v.magnification = { MagnificationKind::ActualSize, 100.0 };
                        else
                            v.magnification = { MagnificationKind::Percent, zoom * 100.0 };
                    }
                }
            }
        }
    });
    return v;
}

bool Document::displaysDocTitle() const
{
    return initialView().displayTitle;
}

void Document::setInitialView(const InitialView& v)
{
    runEdit("Change initial view", Right::Modify, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const std::vector<int> pages = pageNumbers(ctx, doc);
        if (v.page < 0 || v.page >= static_cast<int>(pages.size()))
            fail("page " + std::to_string(static_cast<long long>(v.page) + 1) + " does not exist");
        const int pageRefNum = pages[static_cast<size_t>(v.page)];
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* root = pdf_resolve_indirect(c, catalog(c, doc));
            pdf_obj* vp = pdf_dict_gets(c, root, "ViewerPreferences");
            if (vp && pdf_is_indirect(c, vp))
                vp = pdf_resolve_indirect(c, vp);
            if (!pdf_is_dict(c, vp))
                vp = pdf_new_dict(c, doc, 6);
            struct Flag { const char* key; bool on; };
            for (const Flag& f : { Flag{ "FitWindow", v.fitWindow }, Flag{ "CenterWindow", v.centerWindow }, Flag{ "DisplayDocTitle", v.displayTitle },
                                   Flag{ "HideMenubar", v.hideMenubar }, Flag{ "HideToolbar", v.hideToolbar }, Flag{ "HideWindowUI", v.hideWindowUI } }) {
                if (f.on)
                    pdf_dict_puts(c, vp, f.key, PDF_TRUE);
                else
                    pdf_dict_dels(c, vp, f.key);
            }
            if (v.rightToLeft)
                pdf_dict_puts_drop(c, vp, "Direction", pdf_new_name(c, "R2L"));
            else
                pdf_dict_dels(c, vp, "Direction");
            if (v.fitWindow || v.centerWindow || v.displayTitle || v.hideMenubar || v.hideToolbar || v.hideWindowUI || v.rightToLeft)
                pdf_dict_puts_drop(c, root, "ViewerPreferences", pdf_add_object_drop(c, doc, vp));
            else
                pdf_dict_dels(c, root, "ViewerPreferences");

            // The open destination (pdfcraft `set_initial_view`): one only where the view asks
            // for a page or a magnification.
            pdf_obj* dest = nullptr;
            ObjRef pageRef = refTo(c, doc, pageRefNum);
            auto xyz = [&](double z) {
                pdf_obj* d = pdf_new_array(c, doc, 5);
                pdf_array_push(c, d, pageRef.get());
                pdf_array_push(c, d, PDF_NAME(XYZ));
                pdf_array_push(c, d, PDF_NULL);
                pdf_array_push(c, d, PDF_NULL);
                if (z > 0.0)
                    pdf_array_push_real(c, d, static_cast<float>(z));
                else
                    pdf_array_push(c, d, PDF_NULL);
                return d;
            };
            switch (v.magnification.kind) {
            case MagnificationKind::Default:
                if (v.page != 0)
                    dest = xyz(0.0);
                break;
            case MagnificationKind::ActualSize: dest = xyz(1.0); break;
            case MagnificationKind::Percent: dest = xyz(std::clamp(v.magnification.percent / 100.0, 0.01, 64.0)); break;
            case MagnificationKind::FitPage:
                dest = pdf_new_array(c, doc, 2);
                pdf_array_push(c, dest, pageRef.get());
                pdf_array_push(c, dest, PDF_NAME(Fit));
                break;
            case MagnificationKind::FitWidth:
            case MagnificationKind::FitHeight:
                dest = pdf_new_array(c, doc, 3);
                pdf_array_push(c, dest, pageRef.get());
                pdf_array_push(c, dest, v.magnification.kind == MagnificationKind::FitWidth ? PDF_NAME(FitH) : PDF_NAME(FitV));
                pdf_array_push(c, dest, PDF_NULL);
                break;
            case MagnificationKind::FitVisible:
                dest = pdf_new_array(c, doc, 2);
                pdf_array_push(c, dest, pageRef.get());
                pdf_array_push(c, dest, PDF_NAME(FitB));
                break;
            }
            // An /OpenAction that is not a destination (another action) stays; a destination one is replaced or removed.
            pdf_obj* open = pdf_dict_gets(c, root, "OpenAction");
            bool openIsDest = true;
            if (open) {
                pdf_obj* resolved = pdf_resolve_indirect(c, open);
                if (pdf_is_dict(c, resolved))
                    openIsDest = pdf_name_eq(c, pdf_dict_get(c, resolved, PDF_NAME(S)), PDF_NAME(GoTo));
                else
                    openIsDest = pdf_is_array(c, resolved) || pdf_is_name(c, resolved) || pdf_is_string(c, resolved);
            }
            if (openIsDest) {
                if (dest)
                    pdf_dict_puts_drop(c, root, "OpenAction", pdf_add_object_drop(c, doc, dest));
                else
                    pdf_dict_dels(c, root, "OpenAction");
            }
            const char* mode = nullptr;
            if (v.fullScreen)
                mode = "FullScreen";
            else
                switch (v.navigation) {
                case Navigation::PageOnly: mode = nullptr; break;
                case Navigation::Bookmarks: mode = "UseOutlines"; break;
                case Navigation::Pages: mode = "UseThumbs"; break;
                case Navigation::Attachments: mode = "UseAttachments"; break;
                case Navigation::Layers: mode = "UseOC"; break;
                }
            if (mode)
                pdf_dict_puts_drop(c, root, "PageMode", pdf_new_name(c, mode));
            else
                pdf_dict_dels(c, root, "PageMode");
            // The mode in effect when the viewer leaves full-screen (only meaningful with
            // /FullScreen, but stored as chosen).
            const char* nfsMode = nullptr;
            switch (v.nonFullScreen) {
            case Navigation::PageOnly: nfsMode = nullptr; break;
            case Navigation::Bookmarks: nfsMode = "UseOutlines"; break;
            case Navigation::Pages: nfsMode = "UseThumbs"; break;
            case Navigation::Attachments: nfsMode = "UseAttachments"; break;
            case Navigation::Layers: nfsMode = "UseOC"; break;
            }
            if (nfsMode)
                pdf_dict_puts_drop(c, root, "NonFullScreenPageMode", pdf_new_name(c, nfsMode));
            else
                pdf_dict_dels(c, root, "NonFullScreenPageMode");
            const char* layout = nullptr;
            switch (v.layout) {
            case Layout::Default: layout = nullptr; break;
            case Layout::SinglePage: layout = "SinglePage"; break;
            case Layout::SinglePageContinuous: layout = "OneColumn"; break;
            case Layout::TwoUp: layout = "TwoPageLeft"; break;
            case Layout::TwoUpContinuous: layout = "TwoColumnLeft"; break;
            case Layout::TwoUpCoverPage: layout = "TwoPageRight"; break;
            case Layout::TwoUpContinuousCoverPage: layout = "TwoColumnRight"; break;
            }
            if (layout)
                pdf_dict_puts_drop(c, root, "PageLayout", pdf_new_name(c, layout));
            else
                pdf_dict_dels(c, root, "PageLayout");
            if (!v.language.empty())
                pdf_dict_put_text_string(c, root, PDF_NAME(Lang), v.language.c_str());
            else
                pdf_dict_del(c, root, PDF_NAME(Lang));
        });
    });
}

} // namespace pdfbin
