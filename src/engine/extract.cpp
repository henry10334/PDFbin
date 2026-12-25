// New documents made from pages: Extract Pages, Split, Combine Files (pdfcraft
// organize/src/import/combine.rs), with what they carry over from their sources: bookmarks
// (carry.rs source_outline / write_outline_level / add_outline, outline.rs relink_and_recount),
// attachments (carry.rs set_attachments), the print standard (pdfx.rs) and page labels
// (labels.cpp). Also the pass that keeps only the XObjects the new pages draw (prune.rs).
//
// A new document is built before it is adopted (and so before its undo journal is enabled):
// nothing here runs inside an operation, and the result has no undo history. Discipline
// (mupdf_raii.h): the pruner's walk runs inside one guarded() and keeps its containers in the
// Pruner; everything else makes one small guarded() call at a time.
#include "engine/organize.h"
#include "util.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <functional>
#include <set>
#include <tuple>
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
using organize::stringBytes;
using organize::putRect;
using organize::rebuildPages;
using organize::namedDest;
using organize::ImportedPages;
using organize::OutlineNode;
using organize::Level;
using organize::Mark;

namespace {

// ============================================================================================
// Outline plumbing (pdfcraft outline.rs)
// ============================================================================================

// One level of bookmarks from `first` (its siblings), each with its children. Cycle- and
// size-safe: at most `budget` bookmarks are read in all, nesting stops at 32 levels.
std::vector<OutlineNode> outlineLevel(fz_context* ctx, pdf_document* src, const std::unordered_map<int, int>& pages, int first, int depth, int& budget)
{
    std::vector<OutlineNode> made;
    if (depth > 32)
        return made;
    std::set<int> seen;
    int cur = first;
    while (cur) {
        if (!seen.insert(cur).second || budget == 0)
            break;
        --budget;
        OutlineNode node;
        int next = 0, firstChild = 0;
        bool ok = false;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* item = peekObj(c, src, cur);
            if (!pdf_is_dict(c, item))
                return;
            ok = true;
            pdf_obj* n = pdf_dict_gets(c, item, "Next");
            next = n && pdf_is_indirect(c, n) ? pdf_to_num(c, n) : 0;
            pdf_obj* f = pdf_dict_gets(c, item, "First");
            firstChild = f && pdf_is_indirect(c, f) ? pdf_to_num(c, f) : 0;
            if (pdf_obj* t = pdf_resolve_indirect(c, pdf_dict_gets(c, item, "Title")); t && pdf_is_string(c, t))
                node.title = stringBytes(c, t);
            if (pdf_obj* col = pdf_resolve_indirect(c, pdf_dict_gets(c, item, "C")); col && pdf_is_array(c, col)) {
                std::vector<double> values;
                const int count = pdf_array_len(c, col);
                for (int i = 0; i < count; ++i)
                    values.push_back(pdf_is_int(c, pdf_array_get(c, col, i)) ? static_cast<double>(pdf_to_int64(c, pdf_array_get(c, col, i))) : pdf_to_real(c, pdf_array_get(c, col, i)));
                node.colour = std::move(values);
            }
            if (pdf_obj* fl = pdf_resolve_indirect(c, pdf_dict_gets(c, item, "F")); fl && pdf_is_int(c, fl))
                node.flags = pdf_to_int64(c, fl);
            pdf_obj* target = pdf_dict_gets(c, item, "Dest");
            if (!target) {
                pdf_obj* a = pdf_resolve_indirect(c, pdf_dict_gets(c, item, "A"));
                pdf_obj* s = a ? pdf_resolve_indirect(c, pdf_dict_gets(c, a, "S")) : nullptr;
                if (s && pdf_is_name(c, s) && !std::strcmp(pdf_to_name(c, s), "GoTo"))
                    target = pdf_dict_gets(c, a, "D");
            }
            // Resolve to an explicit array, then map its page through the copies.
            for (int d = 0; d < 5 && target; ++d) {
                if (pdf_is_indirect(c, target))
                    target = pdf_resolve_indirect(c, target);
                if (pdf_is_name(c, target) || pdf_is_string(c, target)) {
                    const std::string name = pdf_is_name(c, target) ? pdf_to_name(c, target) : pdf_to_text_string(c, target);
                    target = namedDest(c, src, name);
                    continue;
                }
                if (pdf_is_dict(c, target)) {
                    target = pdf_dict_get(c, target, PDF_NAME(D));
                    continue;
                }
                break;
            }
            if (target && pdf_is_array(c, target) && pdf_array_len(c, target) > 0) {
                pdf_obj* firstEntry = pdf_array_get(c, target, 0);
                if (firstEntry && pdf_is_indirect(c, firstEntry)) {
                    auto it = pages.find(pdf_to_num(c, firstEntry));
                    if (it != pages.end())
                        node.dest = organize::readDestination(c, target, it->second).value_or(organize::DestinationValue{});
                }
            }
            pdf_obj* count = pdf_resolve_indirect(c, pdf_dict_gets(c, item, "Count"));
            node.open = count && pdf_is_int(c, count) && pdf_to_int(c, count) > 0;
        });
        if (!ok)
            break;
        cur = next;
        node.children = outlineLevel(ctx, src, pages, firstChild, depth + 1, budget);
        made.push_back(std::move(node));
    }
    return made;
}

// A text string object from raw bytes (kept as the file wrote them: UTF-16 with a BOM, or
// PDFDocEncoding).
pdf_obj* stringFromBytes(fz_context* ctx, const std::string& bytes)
{
    return pdf_new_string(ctx, bytes.data(), bytes.size());
}

// A text string object from UTF-8 text.
pdf_obj* textString(fz_context* ctx, const std::string& utf8)
{
    return pdf_new_text_string(ctx, utf8.c_str());
}


// ============================================================================================
// The print standard (pdfcraft pdfx.rs)
// ============================================================================================

constexpr size_t kMaxDecoded = 64u << 20;      // ICC profiles are a few MB at most

std::string trimCopy(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return s.substr(a, b - a);
}

std::string xmlUnescape(std::string s)
{
    auto rep = [&](const char* from, const char* to) {
        size_t at = 0;
        while ((at = s.find(from, at)) != std::string::npos) {
            s.replace(at, std::strlen(from), to);
            at += std::strlen(to);
        }
    };
    rep("&lt;", "<");
    rep("&gt;", ">");
    rep("&quot;", "\"");
    rep("&apos;", "'");
    rep("&amp;", "&");
    return s;
}

// A simple XMP property, written as an attribute (`pdfxid:GTS_PDFXVersion="PDF/X-4"`) or as an
// element (`<pdfxid:GTS_PDFXVersion>PDF/X-4</pdfxid:GTS_PDFXVersion>`); none when absent or empty.
std::optional<std::string> xmpValue(const std::string& xmp, const std::string& key)
{
    for (char quote : { '"', '\'' }) {
        const std::string attr = key + "=" + quote;
        const size_t i = xmp.find(attr);
        if (i != std::string::npos) {
            const size_t begin = i + attr.size();
            const size_t end = xmp.find(quote, begin);
            std::string v = end == std::string::npos ? std::string() : xmlUnescape(xmp.substr(begin, end - begin));
            if (!v.empty())
                return v;
            return {};
        }
    }
    const std::string open = "<" + key + ">";
    const size_t i = xmp.find(open);
    if (i == std::string::npos)
        return {};
    const size_t begin = i + open.size();
    const size_t end = xmp.find("</" + key + ">", begin);
    if (end == std::string::npos)
        return {};
    std::string v = xmlUnescape(trimCopy(xmp.substr(begin, end - begin)));
    if (v.empty())
        return {};
    return v;
}

// A stream's decoded bytes (within kMaxDecoded), or, when it can't be decoded, its bytes as
// stored: what a comparison of two profiles can still go by.
std::string decodedOrRawStream(fz_context* ctx, pdf_document* doc, int num)
{
    std::string out;
    guarded(ctx, [&](fz_context* c) {
        fz_buffer* buf = nullptr;
        fz_var(buf);
        fz_try(c) {
            buf = pdf_load_stream_number(c, doc, num);
            if (buf && buf->len <= kMaxDecoded)
                out.assign(reinterpret_cast<const char*>(buf->data), buf->len);
        }
        fz_always(c) {
            fz_drop_buffer(c, buf);
        }
        fz_catch(c) {
            fz_buffer* raw = nullptr;
            fz_var(raw);
            fz_try(c) {
                raw = pdf_load_raw_stream_number(c, doc, num);
                if (raw)
                    out.assign(reinterpret_cast<const char*>(raw->data), raw->len);
            }
            fz_always(c) {
                fz_drop_buffer(c, raw);
            }
            fz_catch(c) {
                out.clear();
            }
        }
    });
    return out;
}

// The catalog's XMP metadata, decoded; none when there is none or it can't be decoded.
std::optional<std::string> xmpMetadata(fz_context* ctx, pdf_obj* catalogDict)
{
    std::optional<std::string> out;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* meta = pdf_dict_gets(c, catalogDict, "Metadata");
        if (!meta)
            return;
        if (!pdf_is_stream(c, meta) && !pdf_is_indirect(c, meta))
            return;
        fz_buffer* buf = nullptr;
        fz_try(c) {
            buf = pdf_load_stream(c, meta);
            if (buf && buf->len <= kMaxDecoded)
                out = std::string(reinterpret_cast<const char*>(buf->data), buf->len);
        }
        fz_always(c) {
            fz_drop_buffer(c, buf);
        }
        fz_catch(c) {
            out.reset();
        }
    });
    return out;
}

// `Trapped` as one of its three names, else none.
std::optional<std::string> trappedValue(const std::string& v)
{
    if (v == "True" || v == "False" || v == "Unknown")
        return v;
    return {};
}

// The XMP packet identifying the document as `version`, with its title and trapping.
std::string pdfxPacket(fz_context* ctx, pdf_document* doc, const organize::PrintStandard& standard, const std::string& version)
{
    std::string props;
    const std::string title = trimCopy(organize::infoText(ctx, doc, "Title"));
    if (!title.empty())
        props += "   <dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">" + organize::xmlEscape(title) + "</rdf:li></rdf:Alt></dc:title>\n";
    if (standard.trapped)
        props += "   <pdf:Trapped>" + *standard.trapped + "</pdf:Trapped>\n";
    props += "   <pdfxid:GTS_PDFXVersion>" + organize::xmlEscape(version) + "</pdfxid:GTS_PDFXVersion>\n";
    if (standard.conformance)
        props += "   <pdfxid:GTS_PDFXConformance>" + organize::xmlEscape(*standard.conformance) + "</pdfxid:GTS_PDFXConformance>\n";
    return "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n\n"
           "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n\n"
           " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n\n"
           "  <rdf:Description rdf:about=\"\"\n"
           "    xmlns:dc=\"http://purl.org/dc/elements/1.1/\"\n"
           "    xmlns:pdf=\"http://ns.adobe.com/pdf/1.3/\"\n"
           "    xmlns:pdfxid=\"http://www.npes.org/pdfx/ns/id/\">\n" +
           props +
           "  </rdf:Description>\n\n"
           " </rdf:RDF>\n\n"
           "</x:xmpmeta>\n\n"
           "<?xpacket end=\"w\"?>";
}

// ============================================================================================
// Unused XObjects (pdfcraft prune.rs)
// ============================================================================================

constexpr int kMaxFormDepth = 8;
constexpr size_t kMaxGlyphResourceWork = 10000;

// The dictionary a set of drawn names belongs to.
struct XKey {
    enum Kind : uint8_t { XObject, Resources, Page } kind;
    int num;
    bool operator<(const XKey& o) const { return kind != o.kind ? kind < o.kind : num < o.num; }
    bool operator==(const XKey& o) const { return kind == o.kind && num == o.num; }
};
struct XKeyHash {
    size_t operator()(const XKey& k) const { return std::hash<int>()(k.num) * 31 + k.kind; }
};
// Who owns the resources currently being walked, for the key drawn names are recorded under.
struct Owner {
    bool isResources;    // an indirect resources object (a page's, or a form XObject's own)
    int num;
    bool operator<(const Owner& o) const { return isResources != o.isResources ? isResources < o.isResources : num < o.num; }
};

// All the containers the pass uses are members, built before the one fz_try that runs the
// walk: a longjmp past them must not skip a destructor (the discipline in mupdf_raii.h).
struct Pruner {
    fz_context* ctx;
    pdf_document* doc;
    Pruner(fz_context* c, pdf_document* d) : ctx(c), doc(d) {}
    std::unordered_map<XKey, std::set<std::string>, XKeyHash> used;
    // Dictionaries whose drawn names can't be known for certain (undecodable content, Type 3
    // glyphs drawing through them). They are left untouched: pruning must never drop an XObject
    // something still draws.
    std::set<XKey> unsure;
    // An overlarge glyph-resource graph is not safe to prune at all, nor is a file with forms
    // nested past kMaxFormDepth: what the forms there draw isn't read, and they may draw it
    // through resources shared with content that was.
    bool glyphBudgetExhausted = false;
    bool tooDeep = false;
    size_t glyphWorkLeft = kMaxGlyphResourceWork;
    std::set<int> glyphSeen;
    std::set<int> glyphFonts;
    std::set<std::pair<int, Owner>> formsSeen;
    std::set<Owner> partlyRead;
    // Scratch: the work lists of the glyph walk, the content of the form at each depth, and the
    // content lexer's tokens.
    std::vector<pdf_obj*> pending;
    std::vector<int> referenced;
    std::vector<std::string> buffers = std::vector<std::string>(static_cast<size_t>(kMaxFormDepth) + 2);
    std::vector<std::string> keys;
    std::string token, firstName;

    bool glyphWork(size_t count)
    {
        if (!glyphBudgetExhausted && glyphWorkLeft >= count) {
            glyphWorkLeft -= count;
            return true;
        }
        glyphBudgetExhausted = true;
        return false;
    }

    // The /XObject dictionary of `resources` (borrowed), with the key its drawn names belong to.
    bool xobjects(pdf_obj* resources, Owner owner, pdf_obj** out, XKey* key)
    {
        pdf_obj* x = pdf_dict_gets(ctx, resources, "XObject");
        if (!x)
            return false;
        if (pdf_is_indirect(ctx, x)) {
            pdf_obj* d = pdf_resolve_indirect(ctx, x);
            if (!pdf_is_dict(ctx, d))
                return false;
            *out = d;
            *key = { XKey::XObject, pdf_to_num(ctx, x) };
            return true;
        }
        pdf_obj* d = pdf_resolve_indirect(ctx, x);
        if (!pdf_is_dict(ctx, d))
            return false;
        *out = d;
        *key = owner.isResources ? XKey{ XKey::Resources, owner.num } : XKey{ XKey::Page, owner.num };
        return true;
    }

    // Mark the /XObject dictionary of `resources` as one not to prune.
    void distrust(pdf_obj* resources, Owner owner)
    {
        pdf_obj* xdict = nullptr;
        XKey key{};
        if (xobjects(resources, owner, &xdict, &key))
            unsure.insert(key);
    }

    // Walk one object's direct children without recursing. Referenced objects go on the
    // `referenced` list, so their borrowed dictionaries stay alive during this pass.
    void protectGlyphTree(pdf_obj* object)
    {
        if (!glyphWork(1))
            return;
        pending.clear();
        pending.push_back(object);
        while (!pending.empty()) {
            pdf_obj* o = pending.back();
            pending.pop_back();
            if (!o)
                continue;
            if (pdf_is_indirect(ctx, o)) {
                const int r = pdf_to_num(ctx, o);
                // A glyph's forms, patterns and soft masks can share either the XObject
                // dictionary itself or a resource owner with content we do interpret.
                unsure.insert({ XKey::XObject, r });
                unsure.insert({ XKey::Resources, r });
                unsure.insert({ XKey::Page, r });
                if (glyphSeen.insert(r).second)
                    referenced.push_back(r);
            } else if (pdf_is_array(ctx, o)) {
                const int n = pdf_array_len(ctx, o);
                if (!glyphWork(static_cast<size_t>(n)))
                    return;
                for (int i = 0; i < n; ++i)
                    pending.push_back(pdf_array_get(ctx, o, i));
            } else if (pdf_is_dict(ctx, o)) {
                const int n = pdf_dict_len(ctx, o);
                if (!glyphWork(static_cast<size_t>(n)))
                    return;
                for (int i = 0; i < n; ++i)
                    pending.push_back(pdf_dict_get_val(ctx, o, i));
            }
        }
    }

    // Glyph programs are not interpreted here. Keep every resource owner reachable from their
    // resource graph, including nested forms, patterns and soft masks. Data bytes are never
    // decoded; references are visited once and all direct children count against the budget.
    void protectGlyphObject(pdf_obj* object)
    {
        referenced.clear();
        protectGlyphTree(object);
        while (!glyphBudgetExhausted && !referenced.empty()) {
            const int r = referenced.back();
            referenced.pop_back();
            protectGlyphTree(peekObj(ctx, doc, r));
        }
    }

    // Type 3 fonts' glyph programs draw through the font's own /Resources (or, without them,
    // through the ones of the content that uses the font): protect every owner they reach.
    void protectType3Resources(pdf_obj* resources, Owner owner)
    {
        if (glyphBudgetExhausted)
            return;
        pdf_obj* fonts = pdf_resolve_indirect(ctx, pdf_dict_gets(ctx, resources, "Font"));
        if (!pdf_is_dict(ctx, fonts))
            return;
        // Bound discovery too, but don't spend the glyph-graph budget repeatedly examining an
        // ordinary shared font catalog on every page of a large document.
        if (pdf_dict_len(ctx, fonts) > static_cast<int>(kMaxGlyphResourceWork)) {
            glyphBudgetExhausted = true;
            return;
        }
        const int n = pdf_dict_len(ctx, fonts);
        for (int i = 0; i < n && !glyphBudgetExhausted; ++i) {
            pdf_obj* font = pdf_dict_get_val(ctx, fonts, i);
            const int fontRef = pdf_is_indirect(ctx, font) ? pdf_to_num(ctx, font) : 0;
            pdf_obj* resolved = pdf_resolve_indirect(ctx, font);
            if (!pdf_is_dict(ctx, resolved) || nameOf(ctx, resolved, "Subtype") != "Type3")
                continue;
            pdf_obj* glyphResources = pdf_dict_gets(ctx, resolved, "Resources");
            if (glyphResources) {
                // An indirect font's explicit resources have one owner regardless of which page
                // uses it.
                if (fontRef && !glyphFonts.insert(fontRef).second)
                    continue;
                protectGlyphObject(glyphResources);
            } else {
                distrust(resources, owner);
                // This root dictionary is already owned by the content caller. Only its
                // referenced descendants can share additional owners elsewhere in the file.
                const int m = pdf_dict_len(ctx, resources);
                for (int j = 0; j < m && !glyphBudgetExhausted; ++j)
                    protectGlyphObject(pdf_dict_get_val(ctx, resources, j));
            }
        }
    }

    // Content lexer: skip a literal string at `p`.
    static const char* skipString(const char* p, const char* end)
    {
        int nest = 0;
        ++p;
        while (p < end) {
            if (*p == '\\') {
                p += 2;
                continue;
            }
            if (*p == '(') {
                ++nest;
            } else if (*p == ')') {
                if (nest == 0)
                    return p + 1;
                --nest;
            }
            ++p;
        }
        return end;
    }

    // Content lexer: skip a composite object starting at `p` (`[`, `<<`, `<`): balanced, with
    // the strings inside it skipped whole.
    static const char* skipComposite(const char* p, const char* end)
    {
        const char open = *p;
        if (open == '<' && p + 1 < end && p[1] == '<') {
            int depth = 0;
            while (p + 1 < end) {
                if (p[0] == '<' && p[1] == '<') {
                    ++depth;
                    p += 2;
                    continue;
                }
                if (p[0] == '>' && p[1] == '>') {
                    --depth;
                    p += 2;
                    if (depth == 0)
                        return p;
                    continue;
                }
                if (*p == '(')
                    p = skipString(p, end);
                else if (*p == '<')
                    p = skipComposite(p, end);
                else
                    ++p;
            }
            return end;
        }
        if (open == '<') {
            ++p;
            while (p < end && *p != '>')
                ++p;
            return p < end ? p + 1 : end;
        }
        if (open == '[') {
            int depth = 0;
            while (p < end) {
                const char ch = *p;
                if (ch == '[')
                    ++depth;
                else if (ch == ']') {
                    --depth;
                    if (depth == 0)
                        return p + 1;
                } else if (ch == '(')
                    p = skipString(p, end) - 1;
                else if (ch == '<')
                    p = skipComposite(p, end) - 1;
                ++p;
            }
            return end;
        }
        return p + 1 < end ? p + 1 : end;
    }

    static bool isWs(char ch) { return ch == '\0' || ch == '\t' || ch == '\n' || ch == '\f' || ch == '\r' || ch == ' '; }
    static bool isDelim(char ch) { return ch == '(' || ch == ')' || ch == '<' || ch == '>' || ch == '[' || ch == ']' || ch == '{' || ch == '}' || ch == '/' || ch == '%'; }

    // Content lexer: whether `at` starts a whitespace-delimited `BI` keyword.
    static bool startsInlineImage(const std::string& data, size_t at)
    {
        if (data.compare(at, 2, "BI") != 0)
            return false;
        if (at > 0 && !isWs(data[at - 1]) && !isDelim(data[at - 1]))
            return false;
        return at + 2 >= data.size() || isWs(data[at + 2]) || isDelim(data[at + 2]);
    }

    // Content lexer: the position just after the keyword `EI` ending the inline image whose
    // data starts at `begin`, where a candidate `EI` followed by binary bytes before the next
    // `EI` lies inside the (compressed) data unless another inline image starts first (as the
    // renderer's tokenizer ends it). `end` when there is none.
    static size_t inlineImageEnd(const std::string& data, size_t begin)
    {
        size_t pos = begin;
        while (true) {
            const size_t cand = data.find("EI", pos);
            if (cand == std::string::npos)
                return data.size();
            const bool candOk = (cand == 0 || isWs(data[cand - 1]) || isDelim(data[cand - 1])) && (cand + 2 >= data.size() || isWs(data[cand + 2]) || isDelim(data[cand + 2]));
            const size_t candEnd = cand + 2;
            if (!candOk) {
                pos = candEnd;
                continue;
            }
            size_t next = candEnd;
            size_t nextStart = std::string::npos;
            while (true) {
                next = data.find("EI", next);
                if (next == std::string::npos)
                    break;
                const bool ok = (next == 0 || isWs(data[next - 1]) || isDelim(data[next - 1])) && (next + 2 >= data.size() || isWs(data[next + 2]) || isDelim(data[next + 2]));
                if (ok) {
                    nextStart = next;
                    break;
                }
                next += 2;
            }
            const size_t limit = nextStart == std::string::npos ? data.size() : nextStart;
            bool binary = false, startsImage = false;
            for (size_t i = candEnd; i < limit; ++i) {
                if (static_cast<unsigned char>(data[i]) >= 0x80) {
                    binary = true;
                    break;
                }
                if (data[i] == 'B' && startsInlineImage(data, i)) {
                    startsImage = true;
                    break;
                }
            }
            if (binary && !startsImage) {
                pos = candEnd;
                continue;
            }
            return candEnd;
        }
    }

    // Record every XObject name `data` draws with `Do`, descending into form XObjects.
    void content(const std::string& data, pdf_obj* resources, Owner owner, int depth)
    {
        protectType3Resources(resources, owner);
        pdf_obj* xdict = nullptr;
        XKey key{};
        if (!xobjects(resources, owner, &xdict, &key))
            return;
        if (depth > kMaxFormDepth) {
            tooDeep = true;
            return;
        }
        const char* p = data.data();
        const char* end = p + data.size();
        bool haveFirst = false;
        while (p < end) {
            const unsigned char ch = static_cast<unsigned char>(*p);
            if (isWs(static_cast<char>(ch))) {
                ++p;
                continue;
            }
            if (ch == '%') {                                   // a comment runs to the end of the line
                while (p < end && *p != '\n' && *p != '\r')
                    ++p;
                continue;
            }
            if (ch == '(' || ch == '[' || ch == '<') {         // a string, an array, a dictionary
                p = skipComposite(p, end);
                // A composite operand: the operator's first operand is this, not a name.
                if (!haveFirst) {
                    haveFirst = true;
                    firstName.clear();
                }
                continue;
            }
            if (ch == ')' || ch == '>' || ch == ']' || ch == '{' || ch == '}') {
                ++p;                                           // a stray delimiter: nothing draws it
                continue;
            }
            // A token: a name, a number, a keyword.
            const bool isName = ch == '/';
            const char* start = p;
            if (isName)
                ++p;
            while (p < end && !isWs(*p) && !isDelim(static_cast<unsigned char>(*p)))
                ++p;
            token.assign(start, static_cast<size_t>(p - start));
            if (isName) {
                if (!haveFirst) {
                    firstName = token;
                    haveFirst = true;
                }
                continue;
            }
            const bool number = !token.empty() && (std::isdigit(static_cast<unsigned char>(token[0])) || token[0] == '+' || token[0] == '-' || token[0] == '.');
            if (number || token == "true" || token == "false" || token == "null") {
                if (!haveFirst) {
                    firstName.clear();
                    haveFirst = true;
                }
                continue;
            }
            // An operator. `Do` draws the XObject named by its first operand.
            if (token == "Do") {
                if (!firstName.empty())
                    used[key].insert(firstName);
                form(xdict, firstName, resources, owner, depth);
            } else if (token == "BI") {
                // An inline image: its parameters up to `ID`, then the data (which may hold
                // anything, `Do` included) up to the `EI` that ends it.
                const char* q = p;
                size_t dataBegin = data.size();
                while (q < end) {
                    if (isWs(*q)) {
                        ++q;
                        continue;
                    }
                    if (*q == '%') {
                        while (q < end && *q != '\n' && *q != '\r')
                            ++q;
                        continue;
                    }
                    if (*q == '(' || *q == '[' || *q == '<') {
                        q = skipComposite(q, end);
                        continue;
                    }
                    const bool nameParam = *q == '/';
                    const char* ks = q;
                    if (nameParam)
                        ++q;
                    while (q < end && !isWs(*q) && !isDelim(static_cast<unsigned char>(*q)))
                        ++q;
                    if (!nameParam && q - ks == 2 && ks[0] == 'I' && ks[1] == 'D') {
                        // One whitespace byte separates `ID` from the data.
                        while (q < end && isWs(*q))
                            ++q;
                        if (q < end)
                            ++q;
                        dataBegin = static_cast<size_t>(q - data.data());
                        break;
                    }
                }
                if (dataBegin >= data.size())
                    break;
                p = data.data() + inlineImageEnd(data, dataBegin);
            }
            haveFirst = false;
            firstName.clear();
        }
    }

    // For content that can't be read whole (damaged partway, or not decoding at all): what it
    // draws is unknown, so its /XObject dictionary is kept whole, and every form there is read
    // as drawn, which also reads every form the part before any damage draws. A form whose
    // resources are shared keeps what it draws from them too.
    void unread(pdf_obj* resources, Owner owner, int depth)
    {
        protectType3Resources(resources, owner);
        pdf_obj* xdict = nullptr;
        XKey key{};
        if (!xobjects(resources, owner, &xdict, &key))
            return;
        unsure.insert(key);
        if (depth > kMaxFormDepth) {
            tooDeep = true;
            return;
        }
        if (!partlyRead.insert(owner).second)
            return;
        keys = dictKeys(xdict);
        for (const std::string& n : keys)
            form(xdict, n, resources, owner, depth);
    }

    std::vector<std::string> dictKeys(pdf_obj* dict)
    {
        std::vector<std::string> out;
        const int n = pdf_is_dict(ctx, dict) ? pdf_dict_len(ctx, dict) : 0;
        for (int i = 0; i < n; ++i)
            out.emplace_back(pdf_to_name(ctx, pdf_dict_get_key(ctx, dict, i)));
        return out;
    }

    // Record what the XObject `name` of `xobjects` draws when it is a form, drawn from content
    // with `resources`.
    void form(pdf_obj* xobjects, const std::string& name, pdf_obj* resources, Owner owner, int depth)
    {
        pdf_obj* v = pdf_dict_gets(ctx, xobjects, name.c_str());
        if (!v || !pdf_is_indirect(ctx, v))
            return;
        const int r = pdf_to_num(ctx, v);
        pdf_obj* s = peekObj(ctx, doc, r);
        // A /Subtype given by reference reads as no form here, as wherever the workspace tells
        // forms from images: resolving it is a change across all of them.
        if (!pdf_is_dict(ctx, s) || nameOf(ctx, s, "Subtype") != "Form")
            return;
        pdf_obj* inner = nullptr;
        Owner innerOwner{};
        pdf_obj* res = pdf_dict_gets(ctx, s, "Resources");
        if (res) {
            if (pdf_is_indirect(ctx, res)) {
                const int rr = pdf_to_num(ctx, res);
                pdf_obj* d = peekObj(ctx, doc, rr);
                if (!pdf_is_dict(ctx, d))
                    return;
                inner = d;
                innerOwner = { true, rr };
            } else {
                pdf_obj* d = pdf_resolve_indirect(ctx, res);
                if (!pdf_is_dict(ctx, d))
                    return;
                // The form carries its resources inline: filter them on the form itself.
                inner = d;
                innerOwner = { true, r };
            }
        } else {
            // A form without its own resources draws against the ones it was invoked with.
            inner = resources;
            innerOwner = owner;
        }
        if (!formsSeen.insert({ r, innerOwner }).second)
            return;
        std::string& data = buffers[static_cast<size_t>(depth) + 1];
        bool whole = false;
        fz_buffer* buf = nullptr;
        fz_var(buf);
        fz_try(ctx) {
            buf = pdf_load_stream_number(ctx, doc, r);
            data.assign(reinterpret_cast<const char*>(buf->data), buf->len);
            whole = true;
        }
        fz_always(ctx) {
            fz_drop_buffer(ctx, buf);
        }
        fz_catch(ctx) {
            whole = false;
        }
        if (whole)
            content(data, inner, innerOwner, depth + 1);
        else
            unread(inner, innerOwner, depth + 1);
    }

    // Remove from dictionary `xd` every entry `names` lacks; how many were removed.
    size_t dropUnused(pdf_obj* xd, const std::set<std::string>& names)
    {
        keys.clear();
        const int n = pdf_dict_len(ctx, xd);
        for (int i = 0; i < n; ++i) {
            const std::string k = pdf_to_name(ctx, pdf_dict_get_key(ctx, xd, i));
            if (!names.count(k))
                keys.push_back(k);
        }
        for (const std::string& k : keys)
            pdf_dict_dels(ctx, xd, k.c_str());
        return keys.size();
    }

    // Filter the dictionary `key` names to `names`.
    size_t filterAt(const XKey& key, const std::set<std::string>& names)
    {
        if (key.kind == XKey::XObject) {
            pdf_obj* d = peekObj(ctx, doc, key.num);
            return pdf_is_dict(ctx, d) ? dropUnused(d, names) : 0;
        }
        if (key.kind == XKey::Resources) {
            pdf_obj* d = peekObj(ctx, doc, key.num);
            if (!pdf_is_dict(ctx, d))
                return 0;
            pdf_obj* x = pdf_dict_gets(ctx, d, "XObject");
            if (!x || pdf_is_indirect(ctx, x))
                return 0;                                    // recorded as XObject(r) instead
            pdf_obj* xd = pdf_resolve_indirect(ctx, x);
            return pdf_is_dict(ctx, xd) ? dropUnused(xd, names) : 0;
        }
        // Page: the resources are inline on the page.
        pdf_obj* pd = peekObj(ctx, doc, key.num);
        if (!pdf_is_dict(ctx, pd))
            return 0;
        pdf_obj* res = pdf_dict_gets(ctx, pd, "Resources");
        if (!res || pdf_is_indirect(ctx, res))
            return 0;                                        // recorded as Resources(r) instead
        pdf_obj* rd = pdf_resolve_indirect(ctx, res);
        if (!pdf_is_dict(ctx, rd))
            return 0;
        pdf_obj* x = pdf_dict_gets(ctx, rd, "XObject");
        if (!x || pdf_is_indirect(ctx, x))
            return 0;
        pdf_obj* xd = pdf_resolve_indirect(ctx, x);
        return pdf_is_dict(ctx, xd) ? dropUnused(xd, names) : 0;
    }
};

// The page's content, concatenated (/Contents may be one stream or an array) with a space
// between pieces as the renderer joins them, decoded; none when a stream can't be decoded:
// the page may draw names that can't be seen.
bool contentBytes(fz_context* ctx, pdf_obj* page, std::string& out)
{
    out.clear();
    bool ok = true;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* contents = pdf_dict_gets(c, page, "Contents");
        if (!contents)
            return;
        pdf_obj* list = pdf_resolve_indirect(c, contents);
        const int n = pdf_is_array(c, list) ? pdf_array_len(c, list) : 1;
        for (int i = 0; i < n; ++i) {
            pdf_obj* part = pdf_is_array(c, list) ? pdf_array_get(c, list, i) : contents;
            fz_buffer* buf = nullptr;
            fz_var(buf);
            fz_try(c) {
                buf = pdf_load_stream(c, part);
                if (buf) {
                    out.append(reinterpret_cast<const char*>(buf->data), buf->len);
                    out.push_back(' ');
                }
            }
            fz_always(c) {
                fz_drop_buffer(c, buf);
            }
            fz_catch(c) {
                ok = false;
            }
        }
    });
    return ok;
}


// What building a document from pages produced: the document, and the fields whose names were
// changed to keep colliding ones separate (old -> new fully-qualified name), in order.
struct Built {
    std::unique_ptr<Document> document;
    std::vector<std::pair<std::string, std::string>> renamedFields;
};

// A new document containing copies of `pages` from `src` (pdfcraft extract_pages): document
// information, the print standard the source declares, and the bookmarks that go to the copied
// pages come along.
Built extractPagesOf(fz_context* ctx, pdf_document* src, const std::vector<int>& pages)
{
    fz_document* handle = organize::newDocumentHandle(ctx);
    try {
        pdf_document* out = pdfOf(handle);
        std::vector<organize::LabelRange> labels;
        bool hasLabels = false;
        organize::collectPageLabels(ctx, src, pages, 0, labels, hasLabels);
        // One source: nothing to deduplicate. Its fields keep their names (a source with two
        // same-named field roots stays one field, as it was), so Extract and Split never rename.
        ImportedPages imported = organize::importPagesMapped(ctx, out, src, pages, 0, Document::FieldConflicts::Merge);
        organize::finishPageLabels(ctx, out, labels, hasLabels);
        // The bookmarks of these pages come along, mapped to the copies (#4020).
        std::vector<OutlineNode> outline = organize::sourceOutline(ctx, src, imported.pageMap);
        if (!outline.empty()) {
            const int root = organize::outlineContainer(ctx, out);
            const Level level = organize::writeOutlineLevel(ctx, out, root, outline);
            if (level.ok) {
                guarded(ctx, [&](fz_context* c) {
                    pdf_obj* d = peekObj(c, out, root);
                    pdf_dict_puts_drop(ctx, d, "First", pdf_new_indirect(c, out, level.first, 0));
                    pdf_dict_puts_drop(ctx, d, "Last", pdf_new_indirect(c, out, level.last, 0));
                });
                organize::relinkAndRecount(ctx, out, root, organize::topLevelBookmarks(ctx, out));
            }
        }
        // Document information (title, author...) is carried over; the XMP packet written below
        // repeats the title.
        for (const char* key : { "Title", "Author", "Subject", "Keywords" }) {
            const std::string v = organize::infoText(ctx, src, key);
            if (!v.empty())
                organize::setInfoEntry(ctx, out, key, v);
        }
        // The print standard the source declares (PDF/X: its output intents and identification).
        organize::PrintStandardHandle standard;
        standard.standard = organize::printStandardOf(ctx, src);
        standard.map = imported.objects;
        standard.source = src;
        organize::carryPrintStandard(ctx, out, standard);
        // The pages share their source's resource dictionary, so the part would otherwise carry
        // every XObject the source lists - images and all (#204). Keep only what they draw.
        organize::pruneUnusedXobjects(ctx, out);
    } catch (...) {
        organize::dropHandle(ctx, handle);
        throw;
    }
    Built built;
    built.document = organize::adoptNew(handle);
    return built;
}

// Combine Files one source at a time (pdfcraft Combiner): each source's pages are copied into
// the result and only what the rest of the combine needs is kept - its bookmarks (read and
// mapped to the copied pages), its attachments (copied), and its document only when it declares
// output intents.
struct Combiner {
    fz_context* ctx;
    fz_document* handle;
    pdf_document* out;
    std::vector<Mark> marks;
    std::vector<organize::AttachmentEntry> attachments;
    std::vector<organize::LabelRange> labels;
    bool hasLabels = false;
    // The first source's print standard, and what its pages brought along.
    organize::PrintStandardHandle standard;
    bool haveStandard = false;
    // Whether every source so far declares the first source's print standard.
    bool agreed = true;
    Document::FieldConflicts conflicts = Document::FieldConflicts::Rename;
    std::vector<std::pair<std::string, std::string>> renamedFields;

    Combiner(fz_context* c) : ctx(c), handle(organize::newDocumentHandle(c)), out(pdfOf(handle)) {}

    // Add `pages` (0-based, in that order; empty for all of them) of `src` after the pages added
    // so far, under a bookmark titled `title`.
    void add(const std::string& title, pdf_document* src, std::vector<int> pages)
    {
        const std::vector<int> all = pageNumbers(ctx, src);
        const int n = static_cast<int>(all.size());
        if (pages.empty())
            for (int i = 0; i < n; ++i)
                pages.push_back(i);
        for (int i : pages)
            if (i < 0 || i >= n)
                fail("page " + std::to_string(static_cast<long long>(i) + 1) + " does not exist");
        const int at = static_cast<int>(pageNumbers(ctx, out).size());
        std::vector<organize::LabelRange> labelsNow = labels;
        bool hasLabelsNow = hasLabels;
        organize::collectPageLabels(ctx, src, pages, at, labelsNow, hasLabelsNow);
        ImportedPages imported = organize::importPagesMapped(ctx, out, src, pages, at, conflicts);
        labels = std::move(labelsNow);
        hasLabels = hasLabelsNow;
        renamedFields.insert(renamedFields.end(), imported.renamedFields.begin(), imported.renamedFields.end());
        if (!imported.pages.empty())
            marks.push_back(Mark{ title, imported.pages.front(), organize::sourceOutline(ctx, src, imported.pageMap) });
        // Attachments belong to the whole file: they come along with all of its pages, not with a
        // selection of them.
        if (std::set<int>(pages.begin(), pages.end()).size() == static_cast<size_t>(n))
            organize::collectAttachments(ctx, src, out, attachments);
        organize::PrintStandard declared = organize::printStandardOf(ctx, src);
        if (haveStandard) {
            agreed = agreed && standard.standard.sameAs(declared);
        } else {
            standard.standard = declared;
            standard.map = imported.objects;
            standard.source = declared.hasIntents ? src : nullptr;
            haveStandard = true;
        }
    }

    // The combined document: the pages as added, the print standard of the first source when
    // every source declares the same one, shared resources stored once, then the bookmarks and
    // attachments.
    Built finish()
    {
        try {
            if (haveStandard && agreed)
                organize::carryPrintStandard(ctx, out, standard);
            // Sources often share fonts, images and profiles (or are the same file): store them once.
            std::vector<int> all;
            int len = 0;
            guarded(ctx, [&](fz_context* c) { len = pdf_xref_len(c, out); });
            for (int num = 1; num < len; ++num)
                all.push_back(num);
            organize::dedupeResources(ctx, out, all, false);
            organize::finishPageLabels(ctx, out, labels, hasLabels);
            organize::addOutline(ctx, out, marks);
            organize::setAttachments(ctx, out, attachments, true);
        } catch (...) {
            organize::dropHandle(ctx, handle);
            throw;
        }
        Built built;
        built.document = organize::adoptNew(handle);
        built.renamedFields = renamedFields;
        return built;
    }
};

} // namespace

// ============================================================================================
// organize: bookmarks, attachments, the print standard, pruning
// ============================================================================================

namespace organize {

// ============================================================================================
// New documents (pdfcraft Document::new_empty)
// ============================================================================================

// A new, empty PDF document from MuPDF, without its catalog /Info quirk (MuPDF writes an /Info
// with its own Producer into the catalog; PDFbin keeps the document information in the trailer).
fz_document* newDocumentHandle(fz_context* ctx)
{
    fz_document* handle = nullptr;
    guarded(ctx, [&](fz_context* c) {
        handle = &pdf_create_document(c)->super;
        pdf_document* doc = pdfOf(handle);
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        pdf_dict_del(c, root, PDF_NAME(Info));
        pdf_dict_del(c, root, PDF_NAME(Version));
    });
    return handle;
}

// Wraps a handle MuPDF built as a Document (unsaved: it belongs nowhere until a save).
std::unique_ptr<Document> adoptNew(fz_document* handle)
{
    std::unique_ptr<Document> out(new Document());
    out->adopt(handle, true);
    return out;
}

// Drop a handle on an error.
void dropHandle(fz_context* ctx, fz_document* handle)
{
    guardedIgnore(ctx, [&](fz_context* c) { fz_drop_document(c, handle); });
}

// ============================================================================================
// Attachments (pdfcraft carry.rs key_text / append_in_encoding)
// ============================================================================================

bool isUtf16Key(const std::string& key)
{
    return key.size() >= 2 && ((static_cast<unsigned char>(key[0]) == 0xfe && static_cast<unsigned char>(key[1]) == 0xff) || (static_cast<unsigned char>(key[0]) == 0xff && static_cast<unsigned char>(key[1]) == 0xfe));
}

// A name-tree key as text: UTF-16 with either byte-order mark, else PDFDocEncoding.
std::string keyText(fz_context* ctx, const std::string& key)
{
    if (isUtf16Key(key)) {
        std::wstring w;
        const bool be = static_cast<unsigned char>(key[0]) == 0xfe;
        for (size_t i = 2; i + 1 < key.size(); i += 2) {
            const unsigned char a = static_cast<unsigned char>(key[i]), b = static_cast<unsigned char>(key[i + 1]);
            w.push_back(static_cast<wchar_t>(be ? (a << 8) | b : (b << 8) | a));
        }
        return util::wideToUtf8(w);
    }
    std::string out;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* s = pdf_new_string(c, key.data(), key.size());
        const char* t = pdf_to_text_string(c, s);
        if (t)
            out = t;
        pdf_drop_obj(c, s);
    });
    return out;
}

// Appends `suffix` (ASCII) to `key` in the key's own encoding: a UTF-16 key (either byte order)
// gets the suffix as UTF-16 in that order, so a name with an accent never gets ASCII bytes
// appended to it; any other key gets the bytes.
void appendInEncoding(std::string& key, const std::string& suffix)
{
    if (isUtf16Key(key)) {
        // A leftover last byte is not a unit (readers leave it out when decoding). Drop it so the
        // suffix stays aligned, then append in the key's byte order.
        if (key.size() % 2 == 1)
            key.pop_back();
        const bool be = static_cast<unsigned char>(key[0]) == 0xfe;
        const std::wstring w = util::utf8ToWide(suffix);
        for (wchar_t ch : w) {
            const unsigned char hi = static_cast<unsigned char>((static_cast<unsigned>(ch) >> 8) & 0xff), lo = static_cast<unsigned char>(static_cast<unsigned>(ch) & 0xff);
            key.push_back(be ? static_cast<char>(hi) : static_cast<char>(lo));
            key.push_back(be ? static_cast<char>(lo) : static_cast<char>(hi));
        }
        return;
    }
    key += suffix;
}

// The bytes of a name-tree key for `text`, as pdfcraft `PdfString::text` writes a text string:
// printable ASCII (and tab, newline, return) as is, else UTF-16BE with a mark.
std::string keyBytesOf(fz_context* ctx, const std::string& text)
{
    std::string out;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* s = pdf_new_text_string(c, text.c_str());
        out.assign(pdf_to_str_buf(c, s), pdf_to_str_len(c, s));
        pdf_drop_obj(c, s);
    });
    return out;
}

// `s` as XML text: markup escaped, and characters XML 1.0 does not allow left out.
std::string xmlEscape(const std::string& s)
{
    std::string out;
    for (unsigned char ch : s) {
        if (ch < 0x20 && ch != '\t' && ch != '\n' && ch != '\r')
            continue;
        switch (ch) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out.push_back(static_cast<char>(ch));
        }
    }
    // U+FFFE and U+FFFF (EF BF BE / EF BF BF as UTF-8) are not allowed in XML 1.0.
    for (const char* bad : { "\xEF\xBF\xBE", "\xEF\xBF\xBF" }) {
        size_t at = 0;
        while ((at = out.find(bad, at)) != std::string::npos)
            out.erase(at, 3);
    }
    return out;
}




// The /Outlines root's number (made indirect when written inline); 0 when there is none.
int outlineRootNum(fz_context* ctx, pdf_document* doc)
{
    int num = 0;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        pdf_obj* outlines = root ? pdf_dict_get(c, root, PDF_NAME(Outlines)) : nullptr;
        if (!outlines)
            return;
        if (pdf_is_indirect(c, outlines)) {
            num = pdf_to_num(c, outlines);
            return;
        }
        if (!pdf_is_dict(c, outlines))
            return;
        num = addObject(c, doc, outlines);
        pdf_dict_put_drop(c, root, PDF_NAME(Outlines), pdf_new_indirect(c, doc, num, 0));
    });
    return num;
}

// The children of `parent` (an item or the outline root), in order. Cycle-safe.
std::vector<int> childrenOf(fz_context* ctx, pdf_document* doc, int parent, std::set<int>& seen)
{
    std::vector<int> out;
    seen.insert(parent);
    int next = 0;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = peekObj(c, doc, parent);
        pdf_obj* first = d ? pdf_dict_gets(c, d, "First") : nullptr;
        next = first && pdf_is_indirect(c, first) ? pdf_to_num(c, first) : 0;
    });
    while (next) {
        if (!seen.insert(next).second)
            break;
        bool isDict = false;
        int after = 0;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* item = peekObj(c, doc, next);
            if (!pdf_is_dict(c, item))
                return;
            isDict = true;
            pdf_obj* n = pdf_dict_gets(c, item, "Next");
            after = n && pdf_is_indirect(c, n) ? pdf_to_num(c, n) : 0;
        });
        if (!isDict)
            break;
        out.push_back(next);
        next = after;
    }
    return out;
}

// Set `key` on the dictionary of object `num` to `value`, which the dictionary comes to own
// (dropped here when the entry already holds it); remove the entry with a null `value`.
void putOwned(fz_context* ctx, pdf_document* doc, int num, const char* key, pdf_obj* value)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = peekObj(c, doc, num);
        if (!pdf_is_dict(c, d)) {
            pdf_drop_obj(c, value);
            return;
        }
        if (!value) {
            pdf_dict_dels(c, d, key);
            return;
        }
        pdf_obj* current = pdf_dict_gets(c, d, key);
        if (current && pdf_objcmp_deep(c, current, value) == 0) {
            pdf_drop_obj(c, value);
            return;
        }
        pdf_dict_puts_drop(c, d, key, value);
    });
}

// Make `kids` the children of `parent`, in order: rewires /Parent, /Prev, /Next, /First and /Last.
void relink(fz_context* ctx, pdf_document* doc, int parent, const std::vector<int>& kids)
{
    for (size_t i = 0; i < kids.size(); ++i) {
        guarded(ctx, [&](fz_context* c) {
            putOwned(c, doc, kids[i], "Parent", pdf_new_indirect(c, doc, parent, 0));
            putOwned(c, doc, kids[i], "Prev", i > 0 ? pdf_new_indirect(c, doc, kids[i - 1], 0) : nullptr);
            putOwned(c, doc, kids[i], "Next", i + 1 < kids.size() ? pdf_new_indirect(c, doc, kids[i + 1], 0) : nullptr);
        });
    }
    guarded(ctx, [&](fz_context* c) {
        putOwned(c, doc, parent, "First", kids.empty() ? nullptr : pdf_new_indirect(c, doc, kids.front(), 0));
        putOwned(c, doc, parent, "Last", kids.empty() ? nullptr : pdf_new_indirect(c, doc, kids.back(), 0));
    });
}

// Whether the item at `node` is shown expanded (a positive /Count).
bool isOpenItem(fz_context* ctx, pdf_document* doc, int node)
{
    bool open = false;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = peekObj(c, doc, node);
        pdf_obj* count = d ? pdf_dict_gets(c, d, "Count") : nullptr;
        open = count && pdf_is_int(c, count) && pdf_to_int(c, count) > 0;
    });
    return open;
}

// Recompute every /Count (12.3.3: open items count their visible descendants, closed items the
// negative of what opening them would show; the root counts all visible items). Iterative.
void recount(fz_context* ctx, pdf_document* doc)
{
    const int root = outlineRootNum(ctx, doc);
    if (!root)
        return;
    std::set<int> seen{ root };
    struct Counting { int node; std::vector<int> kids; size_t next = 0; int64_t visible = 0; bool isRoot; };
    std::vector<Counting> stack;
    stack.push_back({ root, childrenOf(ctx, doc, root, seen), 0, 0, true });
    while (!stack.empty()) {
        Counting& top = stack.back();
        if (top.next < top.kids.size()) {
            const int kid = top.kids[top.next++];
            std::vector<int> kids = childrenOf(ctx, doc, kid, seen);
            stack.push_back({ kid, std::move(kids), 0, 0, false });
            continue;
        }
        const Counting done = std::move(stack.back());
        stack.pop_back();
        const bool open = done.isRoot || isOpenItem(ctx, doc, done.node);
        guarded(ctx, [&](fz_context* c) {
            if (done.kids.empty())
                putOwned(c, doc, done.node, "Count", nullptr);
            else
                putOwned(c, doc, done.node, "Count", pdf_new_int(c, open ? done.visible : -done.visible));
        });
        if (!stack.empty())
            stack.back().visible += 1 + (open ? done.visible : 0);
    }
}

// The page a bookmark's destination opens (0-based), or -1.
int bookmarkPage(fz_context* ctx, pdf_document* doc, int item)
{
    int page = -1;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = peekObj(c, doc, item);
        if (!pdf_is_dict(c, d))
            return;
        pdf_obj* dest = pdf_dict_gets(c, d, "Dest");
        if (!dest) {
            pdf_obj* a = pdf_resolve_indirect(c, pdf_dict_gets(c, d, "A"));
            if (!pdf_is_dict(c, a))
                return;
            pdf_obj* s = pdf_resolve_indirect(c, pdf_dict_gets(c, a, "S"));
            if (!s || !pdf_is_name(c, s) || std::strcmp(pdf_to_name(c, s), "GoTo"))
                return;
            dest = pdf_dict_gets(c, a, "D");
        }
        for (int depth = 0; depth < 8 && dest; ++depth) {
            if (pdf_is_indirect(c, dest))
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
            if (pdf_is_array(c, dest)) {
                pdf_obj* first = pdf_array_get(c, dest, 0);
                if (first && pdf_is_indirect(c, first)) {
                    const int index = pdf_lookup_page_number(c, doc, first);
                    if (index >= 0)
                        page = index;
                }
                return;
            }
            return;
        }
    });
    return page;
}

// The children of `parent`, in order. Cycle-safe.
std::vector<int> childrenOf(fz_context* ctx, pdf_document* doc, int parent)
{
    std::set<int> seen{ parent };
    return childrenOf(ctx, doc, parent, seen);
}

// A path as the error messages write it: "[1, 2]".
std::string joinPath(const std::vector<int>& path)
{
    std::string out = "[";
    for (size_t i = 0; i < path.size(); ++i) {
        if (i)
            out += ", ";
        out += std::to_string(path[i]);
    }
    return out + "]";
}

// The object of the bookmark at `path` (child indices from the top level) and its parent's
// (the outline root for a top-level bookmark); throws when there is none.
std::pair<int, int> resolveBookmarkPath(fz_context* ctx, pdf_document* doc, const std::vector<int>& path)
{
    auto noSuch = [&]() { fail("there is no bookmark at [" + joinPath(path) + "]"); };
    const int root = outlineRootNum(ctx, doc);
    if (!root)
        noSuch();
    if (path.empty())
        noSuch();
    int parent = root;
    std::set<int> seen{ root };
    for (size_t depth = 0; depth < path.size(); ++depth) {
        const std::vector<int> kids = childrenOf(ctx, doc, parent);
        if (path[depth] < 0 || static_cast<size_t>(path[depth]) >= kids.size())
            noSuch();
        const int r = kids[static_cast<size_t>(path[depth])];
        if (depth + 1 == path.size())
            return { r, parent };
        parent = r;
    }
    noSuch();
}

std::vector<int> topLevelBookmarks(fz_context* ctx, pdf_document* doc)
{
    const int root = outlineRootNum(ctx, doc);
    if (!root)
        return {};
    std::set<int> seen{ root };
    return childrenOf(ctx, doc, root, seen);
}

int outlineContainer(fz_context* ctx, pdf_document* doc)
{
    int root = outlineRootNum(ctx, doc);
    if (root)
        return root;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* o = pdf_new_dict(c, doc, 1);
        pdf_dict_puts_drop(ctx, o, "Type", pdf_new_name(c, "Outlines"));
        root = addObject(c, doc, o);
        pdf_drop_obj(c, o);
        pdf_obj* cat = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        pdf_dict_put_drop(c, cat, PDF_NAME(Outlines), pdf_new_indirect(c, doc, root, 0));
    });
    return root;
}

void relinkAndRecount(fz_context* ctx, pdf_document* doc, int parent, const std::vector<int>& kids)
{
    relink(ctx, doc, parent, kids);
    recount(ctx, doc);
}

std::optional<DestinationValue> readDestination(fz_context* ctx, pdf_obj* dest, int page)
{
    DestinationValue out;
    bool ok = false;
    guarded(ctx, [&](fz_context* c) {
        dest = pdf_resolve_indirect(c, dest);
        if (!pdf_is_array(c, dest) || pdf_array_len(c, dest) == 0)
            return;
        pdf_obj* first = pdf_array_get(c, dest, 0);
        if (!first || !pdf_is_indirect(c, first))
            return;
        ok = true;
        out.page = page;
        const int n = pdf_array_len(c, dest);
        for (int i = 1; i < n; ++i) {
            pdf_obj* v = pdf_array_get(c, dest, i);
            DestinationValue::Entry e;
            if (pdf_is_name(c, v)) {
                e.kind = DestinationValue::Entry::Name;
                e.text = pdf_to_name(c, v);
            } else if (pdf_is_int(c, v)) {
                e.kind = DestinationValue::Entry::Int;
                e.integer = pdf_to_int64(c, v);
            } else if (pdf_is_real(c, v)) {
                e.kind = DestinationValue::Entry::Real;
                e.real = pdf_to_real(c, v);
            } else if (pdf_is_string(c, v)) {
                e.kind = DestinationValue::Entry::String;
                e.text = stringBytes(c, v);
            } else {
                e.kind = DestinationValue::Entry::Null;
            }
            out.rest.push_back(std::move(e));
        }
    });
    if (!ok)
        return {};
    return out;
}

pdf_obj* writeDestination(fz_context* ctx, pdf_document* dst, const DestinationValue& dest)
{
    pdf_obj* out = nullptr;
    guarded(ctx, [&](fz_context* c) {
        out = pdf_new_array(c, dst, 1 + static_cast<int>(dest.rest.size()));
        pdf_array_push_drop(c, out, pdf_new_indirect(c, dst, dest.page, 0));
        for (const DestinationValue::Entry& e : dest.rest) {
            switch (e.kind) {
            case DestinationValue::Entry::Name: pdf_array_push_name(c, out, e.text.c_str()); break;
            case DestinationValue::Entry::Int: pdf_array_push_int(c, out, e.integer); break;
            case DestinationValue::Entry::Real: pdf_array_push_real(c, out, e.real); break;
            case DestinationValue::Entry::String: pdf_array_push_string(c, out, e.text.data(), e.text.size()); break;
            case DestinationValue::Entry::Null: pdf_array_push(c, out, PDF_NULL); break;
            }
        }
    });
    return out;
}

// The bookmarks of `src`, with destinations mapped through `pages` (source page -> copied page).
// Of some of the pages, only the bookmarks that lead to a copied page and those above them come
// along: the others would carry their titles along into a file without their pages.
std::vector<OutlineNode> sourceOutline(fz_context* ctx, pdf_document* src, const std::unordered_map<int, int>& pages)
{
    int first = 0;
    int count = 0;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, src), PDF_NAME(Root));
        pdf_obj* outlines = root ? pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(Outlines))) : nullptr;
        pdf_obj* f = outlines ? pdf_dict_gets(c, outlines, "First") : nullptr;
        first = f && pdf_is_indirect(c, f) ? pdf_to_num(c, f) : 0;
        count = pdf_count_pages(c, src);
    });
    const bool whole = pages.size() >= static_cast<size_t>(std::max(0, count));
    int budget = 10000;
    std::vector<OutlineNode> outline = outlineLevel(ctx, src, pages, first, 0, budget);
    if (whole)
        return outline;
    std::function<bool(OutlineNode&)> keep = [&](OutlineNode& n) {
        n.children.erase(std::remove_if(n.children.begin(), n.children.end(), [&](OutlineNode& ch) { return !keep(ch); }), n.children.end());
        return n.hasDest || !n.children.empty();
    };
    std::vector<OutlineNode> kept;
    for (OutlineNode& n : outline)
        if (keep(n))
            kept.push_back(std::move(n));
    return kept;
}

// Write `nodes` as one level under `parent`: each bookmark is created, then its children, depth
// first and in order.
Level writeOutlineLevel(fz_context* ctx, pdf_document* dst, int parent, const std::vector<OutlineNode>& nodes)
{
    std::vector<int> made;
    for (const OutlineNode& node : nodes) {
        const int fresh = reserveObject(ctx, dst);
        // The children first, so they can be linked before the item is written as it always was.
        const Level inner = writeOutlineLevel(ctx, dst, fresh, node.children);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* d = pdf_new_dict(c, dst, 8);
            if (node.title)
                pdf_dict_puts_drop(ctx, d, "Title", stringFromBytes(c, *node.title));
            if (node.colour) {
                pdf_obj* col = pdf_new_array(c, dst, static_cast<int>(node.colour->size()));
                for (double x : *node.colour)
                    pdf_array_push_real(c, col, x);
                pdf_dict_puts_drop(ctx, d, "C", col);
            }
            if (node.flags)
                pdf_dict_put_int(c, d, PDF_NAME(F), *node.flags);
            if (node.hasDest)
                pdf_dict_puts_drop(ctx, d, "Dest", writeDestination(c, dst, node.dest));
            pdf_dict_puts_drop(ctx, d, "Parent", pdf_new_indirect(c, dst, parent, 0));
            if (!made.empty()) {
                pdf_dict_puts_drop(ctx, d, "Prev", pdf_new_indirect(c, dst, made.back(), 0));
                pdf_obj* prev = peekObj(c, dst, made.back());
                if (pdf_is_dict(c, prev))
                    pdf_dict_puts_drop(ctx, prev, "Next", pdf_new_indirect(c, dst, fresh, 0));
            }
            if (inner.ok) {
                pdf_dict_puts_drop(ctx, d, "First", pdf_new_indirect(c, dst, inner.first, 0));
                pdf_dict_puts_drop(ctx, d, "Last", pdf_new_indirect(c, dst, inner.last, 0));
                // Keep the source's open/closed state.
                pdf_dict_put_int(c, d, PDF_NAME(Count), node.open ? static_cast<int64_t>(inner.count) : -static_cast<int64_t>(inner.count));
            }
            setObject(c, dst, fresh, d);
            pdf_drop_obj(c, d);
        });
        made.push_back(fresh);
    }
    Level level;
    if (!made.empty()) {
        level.ok = true;
        level.first = made.front();
        level.last = made.back();
        level.count = made.size();
    }
    return level;
}

// Replace the outline with one bookmark per source (title -> its first page), each holding a
// collapsed copy of that source's own bookmarks with destinations mapped to the copied pages.
void addOutline(fz_context* ctx, pdf_document* dst, const std::vector<Mark>& marks)
{
    if (marks.empty())
        return;
    const int outlines = reserveObject(ctx, dst);
    std::vector<int> items;
    for (size_t i = 0; i < marks.size(); ++i)
        items.push_back(reserveObject(ctx, dst));
    for (size_t i = 0; i < marks.size(); ++i) {
        const Mark& mark = marks[i];
        const int r = items[i];
        // The children first (their object numbers come out as they always did).
        const Level inner = writeOutlineLevel(ctx, dst, r, mark.outline);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* d = pdf_new_dict(c, dst, 8);
            pdf_dict_puts_drop(ctx, d, "Title", textString(c, mark.title));
            pdf_dict_puts_drop(ctx, d, "Parent", pdf_new_indirect(c, dst, outlines, 0));
            pdf_obj* dest = pdf_new_array(c, dst, 2);
            pdf_array_push_drop(ctx, dest, pdf_new_indirect(c, dst, mark.page, 0));
            pdf_array_push_name(c, dest, "Fit");
            pdf_dict_puts_drop(ctx, d, "Dest", dest);
            if (i > 0)
                pdf_dict_puts_drop(ctx, d, "Prev", pdf_new_indirect(c, dst, items[i - 1], 0));
            if (i + 1 < items.size())
                pdf_dict_puts_drop(ctx, d, "Next", pdf_new_indirect(c, dst, items[i + 1], 0));
            if (inner.ok) {
                pdf_dict_puts_drop(ctx, d, "First", pdf_new_indirect(c, dst, inner.first, 0));
                pdf_dict_puts_drop(ctx, d, "Last", pdf_new_indirect(c, dst, inner.last, 0));
                pdf_dict_put_int(c, d, PDF_NAME(Count), -static_cast<int64_t>(inner.count));   // collapsed
            }
            setObject(c, dst, r, d);
            pdf_drop_obj(c, d);
        });
    }
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* o = pdf_new_dict(c, dst, 4);
        pdf_dict_puts_drop(ctx, o, "Type", pdf_new_name(c, "Outlines"));
        pdf_dict_puts_drop(ctx, o, "First", pdf_new_indirect(c, dst, items.front(), 0));
        pdf_dict_puts_drop(ctx, o, "Last", pdf_new_indirect(c, dst, items.back(), 0));
        pdf_dict_put_int(c, o, PDF_NAME(Count), static_cast<int64_t>(items.size()));
        setObject(c, dst, outlines, o);
        pdf_drop_obj(c, o);
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, dst), PDF_NAME(Root));
        pdf_dict_puts_drop(ctx, root, "Outlines", pdf_new_indirect(c, dst, outlines, 0));
        pdf_dict_puts_drop(ctx, root, "PageMode", pdf_new_name(c, "UseOutlines"));
    });
}

// Add a file's bookmark (titled with the file's name, holding its own, collapsed) to the top
// level of `doc`'s outline, before the first top-level bookmark that points at page `after`
// (0-based) or later.
void insertFileBookmark(fz_context* ctx, pdf_document* doc, const Mark& mark, size_t after)
{
    const std::vector<int> top = topLevelBookmarks(ctx, doc);
    size_t index = top.size();
    for (size_t i = 0; i < top.size(); ++i) {
        const int p = bookmarkPage(ctx, doc, top[i]);
        if (p >= 0 && static_cast<size_t>(p) >= after) {
            index = i;
            break;
        }
    }
    const int root = outlineContainer(ctx, doc);
    const int item = reserveObject(ctx, doc);
    const Level inner = writeOutlineLevel(ctx, doc, item, mark.outline);
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* d = pdf_new_dict(c, doc, 6);
        pdf_dict_puts_drop(ctx, d, "Title", textString(c, mark.title));
        pdf_obj* dest = pdf_new_array(c, doc, 2);
        pdf_array_push_drop(ctx, dest, pdf_new_indirect(c, doc, mark.page, 0));
        pdf_array_push_name(c, dest, "Fit");
        pdf_dict_puts_drop(ctx, d, "Dest", dest);
        if (inner.ok) {
            pdf_dict_puts_drop(ctx, d, "First", pdf_new_indirect(c, doc, inner.first, 0));
            pdf_dict_puts_drop(ctx, d, "Last", pdf_new_indirect(c, doc, inner.last, 0));
            pdf_dict_put_int(c, d, PDF_NAME(Count), -static_cast<int64_t>(inner.count));   // collapsed
        }
        setObject(c, doc, item, d);
        pdf_drop_obj(c, d);
    });
    std::vector<int> topNow = topLevelBookmarks(ctx, doc);
    topNow.insert(topNow.begin() + static_cast<std::ptrdiff_t>(std::min(index, topNow.size())), item);
    relinkAndRecount(ctx, doc, root, topNow);
}

// Write attachments as a flat, sorted /EmbeddedFiles name tree, optionally renaming duplicate
// keys.
void setAttachments(fz_context* ctx, pdf_document* doc, const std::vector<AttachmentEntry>& source, bool uniquify)
{
    if (source.empty())
        return;
    std::vector<AttachmentEntry> entries = source;
    // Names are compared and numbered as text, and a renamed key keeps the encoding it came in:
    // " (2)" is appended as UTF-16 to a UTF-16 key (either byte order) and as bytes to a
    // PDFDocEncoding one, so a name with an accent or Chinese letters never gets ASCII bytes
    // appended to it and the rest of the key stays byte for byte as the file wrote it.
    if (uniquify) {
        std::set<std::string> reserved;
        for (const AttachmentEntry& e : entries)
            reserved.insert(keyText(ctx, e.key));
        std::set<std::string> seen;
        for (AttachmentEntry& e : entries) {
            const std::string base = keyText(ctx, e.key);
            if (seen.insert(base).second)
                continue;
            for (int n = 2;; ++n) {
                const std::string suffix = " (" + std::to_string(n) + ")";
                const std::string text = base + suffix;
                if (!reserved.count(text) && seen.insert(text).second) {
                    appendInEncoding(e.key, suffix);
                    break;
                }
            }
        }
    }
    std::sort(entries.begin(), entries.end(), [](const AttachmentEntry& a, const AttachmentEntry& b) { return a.key < b.key; });
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* names = pdf_new_array(c, doc, static_cast<int>(entries.size() * 2));
        for (const AttachmentEntry& e : entries) {
            pdf_array_push_string(c, names, e.key.data(), e.key.size());
            pdf_array_push_drop(c, names, pdf_new_indirect(c, doc, e.value, 0));
        }
        pdf_obj* tree = pdf_new_dict(c, doc, 1);
        pdf_dict_puts_drop(c, tree, "Names", names);
        const int treeNum = addObject(c, doc, tree);
        pdf_drop_obj(c, tree);
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        // /Names may be an indirect dictionary (Acrobat writes it so): update it where it is, so
        // its other trees (/Dests, /JavaScript...) stay.
        pdf_obj* namesDict = pdf_dict_gets(c, root, "Names");
        if (namesDict && pdf_is_indirect(c, namesDict) && pdf_is_dict(c, pdf_resolve_indirect(c, namesDict))) {
            pdf_dict_puts_drop(c, pdf_resolve_indirect(c, namesDict), "EmbeddedFiles", pdf_new_indirect(c, doc, treeNum, 0));
            return;
        }
        pdf_obj* n = namesDict && pdf_is_dict(c, namesDict) ? pdf_copy_dict(c, namesDict) : pdf_new_dict(c, doc, 1);
        pdf_dict_puts_drop(c, n, "EmbeddedFiles", pdf_new_indirect(c, doc, treeNum, 0));
        pdf_dict_puts_drop(c, root, "Names", n);
    });
}

// Insert Pages from File: the file's attachments come along, after the document's own.
void mergeCatalogAttachments(fz_context* ctx, pdf_document* dst, pdf_document* src)
{
    std::vector<AttachmentEntry> incoming;
    collectAttachments(ctx, src, dst, incoming);
    if (incoming.empty())
        return;
    std::vector<AttachmentEntry> attachments = attachmentEntries(ctx, dst);
    attachments.insert(attachments.end(), incoming.begin(), incoming.end());
    setAttachments(ctx, dst, attachments, true);
}

// What `doc` declares about the print standard it meets.
PrintStandard printStandardOf(fz_context* ctx, pdf_document* doc)
{
    PrintStandard out;
    ObjRef cat = catalogDict(ctx, doc);
    const std::optional<std::string> xmp = xmpMetadata(ctx, cat.get());
    out.xmp = xmp.has_value();
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* intents = pdf_dict_gets(c, cat.get(), "OutputIntents");
        out.hasIntents = intents != nullptr;
        pdf_obj* list = intents ? pdf_resolve_indirect(c, intents) : nullptr;
        if (!pdf_is_array(c, list))
            return;
        const int n = pdf_array_len(c, list);
        for (int i = 0; i < n; ++i) {
            pdf_obj* oi = pdf_resolve_indirect(c, pdf_array_get(c, list, i));
            std::string kind = pdf_is_dict(c, oi) ? nameOf(c, oi, "S") : std::string();
            std::string id;
            if (pdf_obj* v = pdf_dict_gets(c, oi, "OutputConditionIdentifier"); v && pdf_is_string(c, v = pdf_resolve_indirect(c, v)))
                id = stringBytes(c, v);
            std::string profile;
            pdf_obj* p = pdf_dict_gets(c, oi, "DestOutputProfile");
            const int pnum = organize::numOf(c, p);
            if (pnum > 0 && pdf_obj_num_is_stream(c, doc, pnum))
                profile = decodedOrRawStream(c, doc, pnum);
            out.conditions.emplace_back(kind, id, profile);
        }
    });
    auto declared = [&](const char* infoKey, const char* xmpKey) -> std::optional<std::string> {
        const std::string t = trimCopy(infoText(ctx, doc, infoKey));
        if (!t.empty())
            return t;
        return xmp ? xmpValue(*xmp, xmpKey) : std::optional<std::string>();
    };
    out.version = declared("GTS_PDFXVersion", "pdfxid:GTS_PDFXVersion");
    out.conformance = declared("GTS_PDFXConformance", "pdfxid:GTS_PDFXConformance");
    // The document information's /Trapped (a name, or a string in older files).
    std::optional<std::string> trapped;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* info = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Info)));
        pdf_obj* v = pdf_is_dict(c, info) ? pdf_resolve_indirect(c, pdf_dict_gets(c, info, "Trapped")) : nullptr;
        if (v && pdf_is_name(c, v))
            trapped = trappedValue(pdf_to_name(c, v));
        else if (v && pdf_is_string(c, v))
            trapped = trappedValue(stringBytes(c, v));
    });
    if (!trapped && xmp)
        trapped = trappedValue(xmpValue(*xmp, "pdf:Trapped").value_or(""));
    out.trapped = trapped;
    return out;
}

// Give `dst` the print standard `handle` declares: its output intents, copied with their
// profiles (through what the pages already brought along), and, for PDF/X, the document
// information entries and the XMP metadata that identify it. The source's packet is not
// copied: it can also claim standards the new document no longer meets.
void carryPrintStandard(fz_context* ctx, pdf_document* dst, const PrintStandardHandle& handle)
{
    const PrintStandard& s = handle.standard;
    if (s.hasIntents) {
        if (!handle.source)
            fail("the output intents' source document was not kept");
        pdf_document* src = handle.source;
        pdf_obj* copied = nullptr;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* intents = pdf_dict_gets(c, pdf_dict_get(c, pdf_trailer(c, src), PDF_NAME(Root)), "OutputIntents");
            copied = copyObject(c, src, dst, intents, handle.map);
            pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, dst), PDF_NAME(Root));
            pdf_dict_puts_drop(ctx, root, "OutputIntents", copied);
        });
    }
    if (!s.version)
        return;
    setInfoEntry(ctx, dst, "GTS_PDFXVersion", *s.version);
    if (s.conformance)
        setInfoEntry(ctx, dst, "GTS_PDFXConformance", *s.conformance);
    if (s.trapped) {
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* info = pdf_trailer(c, dst);
            pdf_dict_puts_drop(ctx, info, "Trapped", pdf_new_name(c, s.trapped->c_str()));
        });
    }
    if (s.xmp) {
        const std::string packet = pdfxPacket(ctx, dst, s, *s.version);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* md = pdf_new_dict(c, dst, 2);
            pdf_dict_puts_drop(ctx, md, "Type", pdf_new_name(c, "Metadata"));
            pdf_dict_puts_drop(ctx, md, "Subtype", pdf_new_name(c, "XML"));
            // Uncompressed, so other tools can find it.
            fz_buffer* buf = fz_new_buffer_from_copied_data(c, reinterpret_cast<const unsigned char*>(packet.data()), packet.size());
            const int num = reserveObject(c, dst);
            setStreamObject(c, dst, num, md, buf);
            fz_drop_buffer(c, buf);
            pdf_drop_obj(c, md);
            pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, dst), PDF_NAME(Root));
            pdf_dict_puts_drop(ctx, root, "Metadata", pdf_new_indirect(c, dst, num, 0));
        });
    }
}

// The /Info entry `key` of `doc` as text ("" when absent, or not a string or a name).
std::string infoText(fz_context* ctx, pdf_document* doc, const char* key)
{
    std::string out;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* info = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Info)));
        if (!pdf_is_dict(c, info))
            info = pdf_dict_get(c, catalog(c, doc), PDF_NAME(Info));   // where MuPDF puts it in a new document
        pdf_obj* v = pdf_is_dict(c, info) ? pdf_resolve_indirect(c, pdf_dict_gets(c, info, key)) : nullptr;
        if (v && pdf_is_string(c, v))
            out = pdf_to_text_string(c, v);
        else if (v && pdf_is_name(c, v))
            out = pdf_to_name(c, v);
    });
    return out;
}

// Sets (or removes, with an empty value) a document-information entry as a text string, without
// touching any XMP packet.
void setInfoEntry(fz_context* ctx, pdf_document* doc, const char* key, const std::string& text)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* trailer = pdf_trailer(c, doc);
        pdf_obj* info = pdf_dict_get(c, trailer, PDF_NAME(Info));
        if (!pdf_is_dict(c, info)) {
            pdf_obj* d = pdf_new_dict(c, doc, 4);
            pdf_dict_put_drop(c, trailer, PDF_NAME(Info), pdf_add_object_drop(c, doc, d));
            info = pdf_dict_get(c, trailer, PDF_NAME(Info));
            info = pdf_resolve_indirect(c, info);
        }
        if (text.empty())
            pdf_dict_dels(c, info, key);
        else
            pdf_dict_puts_drop(c, info, key, textString(c, text));
    });
}

// Drop the page-resource entries the document's pages never draw; how many were removed.
size_t pruneUnusedXobjects(fz_context* ctx, pdf_document* doc)
{
    const std::vector<int> pages = pageNumbers(ctx, doc);
    Pruner p{ ctx, doc };
    size_t removed = 0;
    guarded(ctx, [&](fz_context* c) {
        for (int page : pages) {
            pdf_obj* pageDict = peekObj(c, doc, page);
            if (!pdf_is_dict(c, pageDict))
                continue;
            // The page's effective resources (inherited ones included), with their owner.
            pdf_obj* res = pdf_dict_get_inheritable(c, pageDict, PDF_NAME(Resources));
            if (!res)
                continue;
            pdf_obj* resDict = nullptr;
            Owner owner{};
            if (pdf_is_indirect(c, res)) {
                const int r = pdf_to_num(c, res);
                pdf_obj* d = peekObj(c, doc, r);
                if (!pdf_is_dict(c, d))
                    continue;
                resDict = d;
                owner = { true, r };
            } else if (pdf_is_dict(c, res)) {
                resDict = res;
                owner = { false, page };
            } else {
                continue;
            }
            pdf_obj* contents = pdf_dict_gets(c, pageDict, "Contents");
            if (!contents)
                continue;
            std::string& data = p.buffers[0];
            if (!contentBytes(c, pageDict, data))
                p.unread(resDict, owner, 0);
            else if (!data.empty())
                p.content(data, resDict, owner, 0);
        }
        if (p.glyphBudgetExhausted || p.tooDeep)
            return;
        for (const auto& [key, names] : p.used) {
            if (!p.unsure.count(key))
                removed += p.filterAt(key, names);
        }
    });
    return removed;
}

} // namespace organize

// ============================================================================================
// Document members
// ============================================================================================

std::unique_ptr<Document> Document::extractPages(const std::vector<int>& pages) const
{
    checkOpen(*m_impl);
    if (!allows(Right::ExtractPages))
        fail("the document's security settings don't allow extracting pages; open it with the owner password to make this change");
    fz_context* ctx = m_impl->ctx->get();
    return extractPagesOf(ctx, pdfOf(m_impl->doc.get()), pages).document;
}

std::vector<std::pair<int, int>> Document::splitRanges(int pageCount, const SplitBy& by)
{
    std::vector<int> cuts;
    if (by.kind == SplitKind::PageCount) {
        const int64_t n = std::max(by.count, 1);
        for (int64_t i = 1; i * n < pageCount; ++i)
            cuts.push_back(static_cast<int>(i * n));
    } else {
        for (int c : by.before)
            if (c > 0 && c < pageCount)
                cuts.push_back(c);
    }
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    std::vector<std::pair<int, int>> ranges;
    int start = 0;
    for (int c : cuts) {
        if (c > start) {
            ranges.emplace_back(start, c);
            start = c;
        }
    }
    if (pageCount > start)
        ranges.emplace_back(start, pageCount);
    return ranges;
}

std::vector<std::unique_ptr<Document>> Document::split(const SplitBy& by) const
{
    checkOpen(*m_impl);
    if (!allows(Right::ExtractPages))
        fail("the document's security settings don't allow splitting the document; open it with the owner password to make this change");
    fz_context* ctx = m_impl->ctx->get();
    const int n = pageCount();
    std::vector<std::unique_ptr<Document>> out;
    for (const auto& [start, end] : splitRanges(n, by)) {
        std::vector<int> pages;
        for (int i = start; i < end; ++i)
            pages.push_back(i);
        out.push_back(extractPagesOf(ctx, pdfOf(m_impl->doc.get()), pages).document);
    }
    return out;
}

std::unique_ptr<Document> Document::combine(const std::vector<CombineSource>& sources)
{
    // Every open document shares the one engine context.
    fz_context* ctx = nullptr;
    for (const CombineSource& source : sources) {
        if (!source.document || !source.document->isOpen())
            fail("no document is open");
        requirePageSource(*source.document);
        if (!ctx)
            ctx = source.document->m_impl->ctx->get();
    }
    if (!ctx)
        fail("no document is open");
    Combiner combiner(ctx);
    for (const CombineSource& source : sources)
        combiner.add(source.title, pdfOf(source.document->m_impl->doc.get()), source.pages);
    return combiner.finish().document;
}

} // namespace pdfbin
