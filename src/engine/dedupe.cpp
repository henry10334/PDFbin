// Merging duplicate resources after pages are copied (pdfcraft organize/src/dedupe.rs).
//
// Combining a document with itself, or inserting pages from a file that uses the same fonts,
// would otherwise store every font, image and colour profile once per source. Here, objects
// that are byte-for-byte the same resource after copying are merged into one, and references
// are rewritten to it.
//
// - Only resource-like objects are merged: streams (font files, images, form XObjects, ICC
//   profiles, functions...), font, font-descriptor, graphics-state, pattern, shading, function
//   and encoding dictionaries, and colour-space arrays. Objects whose identity matters (pages,
//   annotations, form fields, layers, outline items, structure elements) are never merged.
// - Two objects are equal when they are structurally identical with references compared after
//   merging, so a font dictionary merges once its font file has. This runs to a fixpoint. A
//   reference to a plain value (a name, number, boolean or string) compares as that value.
// - Only `candidates` (objects created by the operation) are ever replaced or rewritten.
//   Existing objects can serve as the merge target but are not changed, so an incremental save
//   stays small.
//
// Everything runs inside one guarded(): the recursive walkers hold no C++ object with a
// non-trivial destructor (the work lists are members of the Pruner-like Deduper).
#include "engine/organize.h"
#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace pdfbin {

using mupdf::Error;
using mupdf::guarded;
using organize::fail;
using organize::numOf;
using organize::reserveObject;

using organize::setObject;

namespace {

bool nameIn(const char* n, const char* const* table, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if (!std::strcmp(n, table[i]))
            return true;
    return false;
}

const char* const kResourceTypes[] = { "Font", "FontDescriptor", "ExtGState", "Pattern", "Encoding", "CMap", "Halftone" };
const char* const kColorSpaceFamilies[] = { "ICCBased", "Indexed", "Separation", "DeviceN", "CalRGB", "CalGray", "Lab", "Pattern" };
// Resource dictionary categories whose entries are shareable resources. /Properties is left out on
// purpose: it names optional content groups, whose identity matters.
const char* const kResourceCategories[] = { "ExtGState", "ColorSpace", "Pattern", "Shading", "XObject", "Font" };

// All the containers the algorithm uses are members, built before the one fz_try that runs the
// comparisons: a longjmp past them must not skip a destructor (the discipline in mupdf_raii.h).
struct Deduper {
    fz_context* ctx;
    pdf_document* doc;
    std::vector<int> sorted;                   // the candidates, unique, in number order
    std::unordered_set<int> cand;
    std::vector<int> all;                      // existing objects first, then the candidates
    std::unordered_set<int> listed;            // resource dictionaries and category maps pages list
    std::vector<int> universe;                 // what is worth comparing
    std::unordered_map<int, int> map;          // merged-away object -> the object it stands for
    std::unordered_map<uint64_t, std::vector<int>> buckets;

    pdf_obj* get(int num) { return peekObj(ctx, doc, num); }
    pdf_obj* res(pdf_obj* o) { return o ? pdf_resolve_indirect(ctx, o) : nullptr; }
    bool nameIs(pdf_obj* d, const char* k, const char* v)
    {
        pdf_obj* n = d ? pdf_dict_gets(ctx, d, k) : nullptr;
        return n && pdf_is_name(ctx, n) && !std::strcmp(pdf_to_name(ctx, n), v);
    }
    const char* nameOf(pdf_obj* o) { return o && pdf_is_name(ctx, o) ? pdf_to_name(ctx, o) : nullptr; }

    // Union-find style lookup of the object a reference now stands for.
    int canonOf(int r)
    {
        for (int guard = 0; guard < 100000; ++guard) {
            auto it = map.find(r);
            if (it == map.end())
                return r;
            r = it->second;
        }
        return r;
    }

    bool isResource(pdf_obj* o)
    {
        if (!o)
            return false;
        const int num = pdf_obj_parent_num(ctx, o);
        if (num > 0 && pdf_obj_num_is_stream(ctx, doc, num))
            return !nameIs(o, "Type", "XRef") && !nameIs(o, "Type", "ObjStm");
        if (pdf_is_dict(ctx, o)) {
            const char* t = nameOf(res(pdf_dict_gets(ctx, o, "Type")));
            if (t && (!std::strcmp(t, "XRef") || !std::strcmp(t, "ObjStm")))
                return false;                                       // a stream dictionary of these: not a resource
            if (t && nameIn(t, kResourceTypes, std::size(kResourceTypes)))
                return true;
            return pdf_dict_gets(ctx, o, "ShadingType") || pdf_dict_gets(ctx, o, "FunctionType");
        }
        if (pdf_is_array(ctx, o)) {
            const char* n = nameOf(pdf_array_get(ctx, o, 0));
            return n && nameIn(n, kColorSpaceFamilies, std::size(kColorSpaceFamilies));
        }
        return false;
    }

    // Whether `d` carries annotation, page, field, or structure identity rather than resource data.
    bool isIdentityDict(pdf_obj* d)
    {
        const char* t = nameOf(res(pdf_dict_gets(ctx, d, "Type")));
        if (t && !nameIn(t, kResourceTypes, std::size(kResourceTypes)))
            return true;
        return pdf_dict_gets(ctx, d, "Rect") || pdf_dict_gets(ctx, d, "Popup") || pdf_dict_gets(ctx, d, "IRT") || pdf_dict_gets(ctx, d, "FT") || pdf_dict_gets(ctx, d, "Parent");
    }

    // Whether a category member has the expected resource shape and is not an identity-bearing
    // dictionary such as an annotation or form field.
    bool categoryEntry(const char* category, pdf_obj* value)
    {
        value = res(value);
        if (!value)
            return false;
        if (!std::strcmp(category, "Font") || !std::strcmp(category, "ExtGState"))
            return pdf_is_dict(ctx, value) && !isIdentityDict(value);
        if (!std::strcmp(category, "XObject")) {
            // A stream object's dictionary: a form or image. MuPDF marks streams by number.
            const int num = pdf_obj_parent_num(ctx, value);
            const bool stream = num > 0 && pdf_obj_num_is_stream(ctx, doc, num) != 0;
            return stream && !isIdentityDict(value);
        }
        if (!std::strcmp(category, "Pattern") || !std::strcmp(category, "Shading"))
            return pdf_is_dict(ctx, value) && !isIdentityDict(value);
        if (!std::strcmp(category, "ColorSpace")) {
            if (pdf_is_name(ctx, value)) {
                const char* n = pdf_to_name(ctx, value);
                return !std::strcmp(n, "DeviceGray") || !std::strcmp(n, "DeviceRGB") || !std::strcmp(n, "DeviceCMYK") || !std::strcmp(n, "Pattern");
            }
            if (pdf_is_array(ctx, value)) {
                const char* n = nameOf(pdf_array_get(ctx, value, 0));
                return n && nameIn(n, kColorSpaceFamilies, std::size(kColorSpaceFamilies));
            }
            return false;
        }
        return false;
    }

    // References listed in any /Resources dictionary reachable inside `o` (pages, forms, Type 3
    // fonts, annotation appearances), including the /Resources dictionary itself when indirect.
    // Only direct dictionaries and arrays are followed, as pdfcraft does: a reference is a
    // boundary (a page's /Parent leads back to the page tree otherwise).
    void collectResourceRefs(pdf_obj* o, std::unordered_set<int>& out)
    {
        if (!o || pdf_is_indirect(ctx, o))
            return;
        if (pdf_is_array(ctx, o)) {
            const int n = pdf_array_len(ctx, o);
            for (int i = 0; i < n; ++i)
                collectResourceRefs(pdf_array_get(ctx, o, i), out);
            return;
        }
        if (!pdf_is_dict(ctx, o))
            return;
        const int n = pdf_dict_len(ctx, o);
        for (int i = 0; i < n; ++i) {
            const char* k = pdf_to_name(ctx, pdf_dict_get_key(ctx, o, i));
            pdf_obj* v = pdf_dict_get_val(ctx, o, i);
            if (!std::strcmp(k, "Resources")) {
                if (v && pdf_is_indirect(ctx, v))
                    out.insert(pdf_to_num(ctx, v));
                pdf_obj* resources = res(v);
                if (!pdf_is_dict(ctx, resources))
                    continue;
                for (const char* cat : kResourceCategories) {
                    pdf_obj* entries = res(pdf_dict_gets(ctx, resources, cat));
                    if (!pdf_is_dict(ctx, entries))
                        continue;
                    // A malformed category can point directly at an annotation or list
                    // annotations inside a category map. Only resource-name maps whose members
                    // are non-identity resources are containers.
                    if (isIdentityDict(entries))
                        continue;
                    const int m = pdf_dict_len(ctx, entries);
                    bool entriesAreResources = true;
                    for (int j = 0; j < m && entriesAreResources; ++j)
                        entriesAreResources = categoryEntry(cat, pdf_dict_get_val(ctx, entries, j));
                    if (!entriesAreResources)
                        continue;
                    pdf_obj* catRef = pdf_dict_gets(ctx, resources, cat);
                    if (catRef && pdf_is_indirect(ctx, catRef))
                        out.insert(pdf_to_num(ctx, catRef));
                    for (int j = 0; j < m; ++j) {
                        pdf_obj* e = pdf_dict_get_val(ctx, entries, j);
                        if (e && pdf_is_indirect(ctx, e))
                            out.insert(pdf_to_num(ctx, e));
                    }
                }
            } else if (!pdf_is_indirect(ctx, v) && (pdf_is_dict(ctx, v) || pdf_is_array(ctx, v))) {
                collectResourceRefs(v, out);
            }
        }
    }

    // The value behind `r` when it is a plain value (name, number, boolean or string): it then
    // means that value wherever it is used, whichever object holds it (#878).
    pdf_obj* plainValue(int r)
    {
        pdf_obj* o = get(r);
        if (o && (pdf_is_bool(ctx, o) || pdf_is_int(ctx, o) || pdf_is_real(ctx, o) || pdf_is_name(ctx, o) || pdf_is_string(ctx, o) || pdf_is_null(ctx, o)))
            return o;
        return nullptr;
    }

    static void mix(uint64_t& h, uint64_t v)
    {
        h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    }

    void hashObj(pdf_obj* o, uint64_t& h)
    {
        if (!o || pdf_is_null(ctx, o)) { mix(h, 0); return; }
        if (pdf_is_bool(ctx, o)) { mix(h, 1); mix(h, pdf_to_bool(ctx, o) ? 1 : 0); return; }
        if (pdf_is_int(ctx, o)) { mix(h, 2); mix(h, static_cast<uint64_t>(pdf_to_int64(ctx, o))); return; }
        if (pdf_is_real(ctx, o)) { mix(h, 3); double d = pdf_to_real(ctx, o); uint64_t bits; std::memcpy(&bits, &d, 8); mix(h, bits); return; }
        if (pdf_is_string(ctx, o)) { mix(h, 4); size_t n = 0; const char* s = pdf_to_str_buf(ctx, o); n = pdf_to_str_len(ctx, o); for (size_t i = 0; i < n; ++i) mix(h, static_cast<unsigned char>(s[i])); return; }
        if (pdf_is_name(ctx, o)) { mix(h, 5); for (const char* p = pdf_to_name(ctx, o); *p; ++p) mix(h, static_cast<unsigned char>(*p)); return; }
        if (pdf_is_array(ctx, o)) {
            mix(h, 6);
            const int n = pdf_array_len(ctx, o);
            mix(h, static_cast<uint64_t>(n));
            for (int i = 0; i < n; ++i)
                hashObj(pdf_array_get(ctx, o, i), h);
            return;
        }
        if (pdf_is_dict(ctx, o)) {
            // Key order does not change meaning: combine per-entry hashes order-independently.
            const int n = pdf_dict_len(ctx, o);
            uint64_t acc = 0;
            for (int i = 0; i < n; ++i) {
                uint64_t eh = 0xcbf29ce484222325ULL;
                for (const char* p = pdf_to_name(ctx, pdf_dict_get_key(ctx, o, i)); *p; ++p)
                    mix(eh, static_cast<unsigned char>(*p));
                hashObj(pdf_dict_get_val(ctx, o, i), eh);
                acc += eh;
            }
            mix(h, 7);
            mix(h, static_cast<uint64_t>(n));
            mix(h, acc);
            return;
        }
        if (pdf_is_indirect(ctx, o)) {
            const int c = canonOf(pdf_to_num(ctx, o));
            if (pdf_obj* pv = plainValue(c)) { hashObj(pv, h); return; }
            mix(h, 9);
            mix(h, static_cast<uint64_t>(c));
            return;
        }
        mix(h, 0xff);
    }

    // The raw bytes of a stream object (as stored); throws when not a stream.
    fz_buffer* streamBytes(int num)
    {
        if (num <= 0 || !pdf_obj_num_is_stream(ctx, doc, num))
            return nullptr;
        return pdf_load_raw_stream_number(ctx, doc, num);
    }

    bool eqObj(pdf_obj* a, pdf_obj* b)
    {
        // Plain values behind references compare as the values (as hashObj hashes them).
        if (a && pdf_is_indirect(ctx, a)) {
            if (pdf_obj* pv = plainValue(canonOf(pdf_to_num(ctx, a))))
                a = pv;
        }
        if (b && pdf_is_indirect(ctx, b)) {
            if (pdf_obj* pv = plainValue(canonOf(pdf_to_num(ctx, b))))
                b = pv;
        }
        if (!a || !b)
            return a == b;
        if (pdf_is_indirect(ctx, a) && pdf_is_indirect(ctx, b))
            return canonOf(pdf_to_num(ctx, a)) == canonOf(pdf_to_num(ctx, b));
        if (pdf_is_real(ctx, a) && pdf_is_real(ctx, b))
            return pdf_to_real(ctx, a) == pdf_to_real(ctx, b);
        if (pdf_is_array(ctx, a) && pdf_is_array(ctx, b)) {
            const int n = pdf_array_len(ctx, a);
            if (n != pdf_array_len(ctx, b))
                return false;
            for (int i = 0; i < n; ++i)
                if (!eqObj(pdf_array_get(ctx, a, i), pdf_array_get(ctx, b, i)))
                    return false;
            return true;
        }
        if (pdf_is_dict(ctx, a) && pdf_is_dict(ctx, b)) {
            if (pdf_dict_len(ctx, a) != pdf_dict_len(ctx, b))
                return false;
            // Streams compare by their bytes too. (The dictionaries of stream objects are the
            // loaded objects themselves; the numbers are the parent numbers.)
            const int na = pdf_obj_parent_num(ctx, a), nb = pdf_obj_parent_num(ctx, b);
            const bool sa = na > 0 && pdf_obj_num_is_stream(ctx, doc, na) != 0, sb = nb > 0 && pdf_obj_num_is_stream(ctx, doc, nb) != 0;
            if (sa != sb)
                return false;
            if (sa) {
                fz_buffer* ba = streamBytes(na);
                fz_buffer* bb = nullptr;
                fz_var(ba);
                fz_var(bb);
                fz_try(ctx)
                    bb = streamBytes(nb);
                fz_always(ctx) {
                    /* dropped below, after the comparison, outside the try */
                }
                fz_catch(ctx) {
                    fz_drop_buffer(ctx, ba);
                    fz_rethrow(ctx);
                }
                const bool same = ba && bb && ba->len == bb->len && std::memcmp(ba->data, bb->data, ba->len) == 0;
                fz_drop_buffer(ctx, ba);
                fz_drop_buffer(ctx, bb);
                if (!same)
                    return false;
            }
            const int n = pdf_dict_len(ctx, a);
            for (int i = 0; i < n; ++i) {
                pdf_obj* key = pdf_dict_get_key(ctx, a, i);
                pdf_obj* w = pdf_dict_get(ctx, b, key);
                if (!w || !eqObj(pdf_dict_get_val(ctx, a, i), w))
                    return false;
            }
            return true;
        }
        return pdf_objcmp_deep(ctx, a, b) == 0;
    }

    pdf_obj* rewrite(pdf_obj* o)
    {
        if (!o)
            return nullptr;
        if (pdf_is_indirect(ctx, o))
            return pdf_new_indirect(ctx, doc, canonOf(pdf_to_num(ctx, o)), 0);
        if (pdf_is_array(ctx, o)) {
            pdf_obj* out = pdf_new_array(ctx, doc, pdf_array_len(ctx, o));
            const int n = pdf_array_len(ctx, o);
            for (int i = 0; i < n; ++i)
                pdf_array_push_drop(ctx, out, rewrite(pdf_array_get(ctx, o, i)));
            return out;
        }
        if (pdf_is_dict(ctx, o)) {
            pdf_obj* out = pdf_new_dict(ctx, doc, pdf_dict_len(ctx, o));
            const int n = pdf_dict_len(ctx, o);
            for (int i = 0; i < n; ++i)
                pdf_dict_put_drop(ctx, out, pdf_dict_get_key(ctx, o, i), rewrite(pdf_dict_get_val(ctx, o, i)));
            return out;
        }
        return pdf_keep_obj(ctx, o);
    }

    bool containsRef(pdf_obj* o)
    {
        if (!o)
            return false;
        if (pdf_is_indirect(ctx, o))
            return map.count(pdf_to_num(ctx, o)) != 0;
        if (pdf_is_array(ctx, o)) {
            const int n = pdf_array_len(ctx, o);
            for (int i = 0; i < n; ++i)
                if (containsRef(pdf_array_get(ctx, o, i)))
                    return true;
            return false;
        }
        if (pdf_is_dict(ctx, o)) {
            const int n = pdf_dict_len(ctx, o);
            for (int i = 0; i < n; ++i)
                if (containsRef(pdf_dict_get_val(ctx, o, i)))
                    return true;
        }
        return false;
    }
};

} // namespace

namespace organize {

// Merge duplicate resources among `candidates` (into each other or into equal objects already in
// `doc`), rewrite references inside `candidates`, and free the merged-away objects. When
// `indexExisting` is false, only candidates are compared (a brand-new document). Returns how
// many objects were removed. Throws mupdf::Error on a MuPDF failure.
size_t dedupeResources(fz_context* ctx, pdf_document* doc, const std::vector<int>& candidates, bool indexExisting)
{
    Deduper d;
    d.ctx = ctx;
    d.doc = doc;
    d.sorted = candidates;
    std::sort(d.sorted.begin(), d.sorted.end());
    // A repeated candidate must not merge into itself: that would cycle the lookup and free
    // the canonical object.
    d.sorted.erase(std::unique(d.sorted.begin(), d.sorted.end()), d.sorted.end());
    d.cand.insert(d.sorted.begin(), d.sorted.end());
    size_t removed = 0;
    guarded(ctx, [&](fz_context* c) {
        // Existing objects first, so candidates merge into them rather than the reverse.
        if (indexExisting) {
            const int len = pdf_xref_len(c, doc);
            for (int num = 1; num < len; ++num) {
                if (d.cand.count(num))
                    continue;
                pdf_xref_entry* e = pdf_get_xref_entry_no_change(c, doc, num);
                if (e && e->type == 'n')
                    d.all.push_back(num);
            }
        }
        d.all.insert(d.all.end(), d.sorted.begin(), d.sorted.end());
        // The objects worth comparing: resources, and the resource dictionaries and category
        // maps pages list (so a reference to one follows its merge).
        for (int num : d.all) {
            pdf_obj* o = peekObj(c, doc, num);
            if (o)
                d.collectResourceRefs(o, d.listed);
        }
        for (int num : d.all) {
            pdf_obj* o = peekObj(c, doc, num);
            if (!o)
                continue;
            const bool stream = pdf_obj_num_is_stream(c, doc, num) != 0;
            if (d.isResource(o) || stream || (d.listed.count(num) && !pdf_is_null(c, o)))
                d.universe.push_back(num);
        }
        // A fixpoint: each round can make referring objects equal. Depth is small in practice.
        for (int round = 0; round < 16; ++round) {
            d.buckets.clear();
            size_t merged = 0;
            for (int r : d.universe) {
                if (d.map.count(r))
                    continue;
                pdf_obj* o = peekObj(c, doc, r);
                uint64_t h = 0xcbf29ce484222325ULL;
                d.hashObj(o, h);
                std::vector<int>& bucket = d.buckets[h];
                int target = 0;
                for (int j : bucket) {
                    if (d.eqObj(o, peekObj(c, doc, j))) {
                        target = j;
                        break;
                    }
                }
                if (target && d.cand.count(r)) {
                    d.map[r] = target;
                    ++merged;
                } else if (!target) {
                    bucket.push_back(r);
                }
            }
            if (merged == 0)
                break;
        }
        if (d.map.empty())
            return;
        for (int r : d.sorted) {
            if (d.map.count(r))
                continue;
            pdf_obj* o = peekObj(c, doc, r);
            if (o && d.containsRef(o)) {
                pdf_obj* n = d.rewrite(o);
                setObject(c, doc, r, n);
                pdf_drop_obj(c, n);
            }
        }
        for (const auto& [from, to] : d.map) {
            (void)to;
            pdf_delete_object(c, doc, from);
        }
        removed = d.map.size();
    });
    return removed;
}

} // namespace organize
} // namespace pdfbin
