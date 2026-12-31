// Review & forms (pdfcraft annot / forms / xfdf; build 28, milestone M3 engine).
//
// Comments: every annotation kind pdfcraft's comment tools make, created through MuPDF's
// annotation API (pdf_create_annot + setters + pdf_update_annot) inside one undo step;
// properties, replies (/IRT), stamps, flatten (pdf_bake_document), and XFDF exchange.
// Forms: field listing with rects/flags/options, filling (pdf_set_annot_field_value, which
// runs the field's JavaScript), reset/clear, creating the ten field kinds (the signature
// widget pattern from MuPDF's pdf_create_signature_widget, generalised), detection from
// ruled blanks/labels, tab order (row/column/structure written as /Tabs), calculation order
// (/CO), and XFDF/FDF/XML/CSV/TSV data import/export.
//
// Annotation indices everywhere are pdf_first_annot order on the page (AnnotRef).
// Coordinates are page points as displayed (fitz space, y down) - the space MuPDF's
// annotation API also uses, so no conversion happens in this file.
#include "engine/organize.h"
#include "engine/pagewrite.h"
#include "util.h"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <set>
#include <sstream>

namespace pdfbin {

using mupdf::Error;
using mupdf::guarded;
using pagewrite::annotAt;

static void makeStampAppearance(fz_context* c, pdf_document* doc, pdf_annot* annot, const std::string& name, const float fallbackRgb[3]);
using pagewrite::annotCountOn;
using pagewrite::loadPageRaw;
using organize::fail;

namespace {

void checkOpenImpl(const Document::Impl& impl)
{
    if (!impl.doc)
        fail("no document is open");
}

fz_context* ctxOf(const Document::Impl& impl) { return impl.ctx->get(); }
pdf_document* docOf(const Document::Impl& impl) { return pdfOf(impl.doc.get()); }

enum pdf_annot_type mupdfType(Document::AnnotKind kind)
{
    switch (kind) {
    case Document::AnnotKind::Text: return PDF_ANNOT_TEXT;
    case Document::AnnotKind::FreeText: return PDF_ANNOT_FREE_TEXT;
    case Document::AnnotKind::Line: return PDF_ANNOT_LINE;
    case Document::AnnotKind::Arrow: return PDF_ANNOT_LINE;
    case Document::AnnotKind::Square: return PDF_ANNOT_SQUARE;
    case Document::AnnotKind::Circle: return PDF_ANNOT_CIRCLE;
    case Document::AnnotKind::Polygon: return PDF_ANNOT_POLYGON;
    case Document::AnnotKind::PolyLine: return PDF_ANNOT_POLY_LINE;
    case Document::AnnotKind::Cloud: return PDF_ANNOT_POLYGON;
    case Document::AnnotKind::Highlight: return PDF_ANNOT_HIGHLIGHT;
    case Document::AnnotKind::Underline: return PDF_ANNOT_UNDERLINE;
    case Document::AnnotKind::Squiggly: return PDF_ANNOT_SQUIGGLY;
    case Document::AnnotKind::StrikeOut: return PDF_ANNOT_STRIKE_OUT;
    case Document::AnnotKind::Ink: return PDF_ANNOT_INK;
    case Document::AnnotKind::Stamp: return PDF_ANNOT_STAMP;
    case Document::AnnotKind::Caret: return PDF_ANNOT_CARET;
    case Document::AnnotKind::RedactMark: return PDF_ANNOT_REDACT;
    }
    return PDF_ANNOT_TEXT;
}

enum pdf_annot_type pdfAnnotTypeOf(AnnotationType t)
{
    switch (t) {
    case AnnotationType::Text: return PDF_ANNOT_TEXT;
    case AnnotationType::FreeText: return PDF_ANNOT_FREE_TEXT;
    case AnnotationType::Line: return PDF_ANNOT_LINE;
    case AnnotationType::Square: return PDF_ANNOT_SQUARE;
    case AnnotationType::Circle: return PDF_ANNOT_CIRCLE;
    case AnnotationType::Polygon: return PDF_ANNOT_POLYGON;
    case AnnotationType::PolyLine: return PDF_ANNOT_POLY_LINE;
    case AnnotationType::Highlight: return PDF_ANNOT_HIGHLIGHT;
    case AnnotationType::Underline: return PDF_ANNOT_UNDERLINE;
    case AnnotationType::Squiggly: return PDF_ANNOT_SQUIGGLY;
    case AnnotationType::StrikeOut: return PDF_ANNOT_STRIKE_OUT;
    case AnnotationType::Redact: return PDF_ANNOT_REDACT;
    case AnnotationType::Stamp: return PDF_ANNOT_STAMP;
    case AnnotationType::Caret: return PDF_ANNOT_CARET;
    case AnnotationType::Ink: return PDF_ANNOT_INK;
    case AnnotationType::FileAttachment: return PDF_ANNOT_FILE_ATTACHMENT;
    default: return PDF_ANNOT_TEXT;
    }
}

const char* subtypeName(Document::AnnotKind kind)
{
    switch (kind) {
    case Document::AnnotKind::Text: return "text";
    case Document::AnnotKind::FreeText: return "freetext";
    case Document::AnnotKind::Line:
    case Document::AnnotKind::Arrow: return "line";
    case Document::AnnotKind::Square: return "square";
    case Document::AnnotKind::Circle: return "circle";
    case Document::AnnotKind::Polygon: return "polygon";
    case Document::AnnotKind::PolyLine: return "polyline";
    case Document::AnnotKind::Cloud: return "polygon";
    case Document::AnnotKind::Highlight: return "highlight";
    case Document::AnnotKind::Underline: return "underline";
    case Document::AnnotKind::Squiggly: return "squiggly";
    case Document::AnnotKind::StrikeOut: return "strikeout";
    case Document::AnnotKind::Ink: return "ink";
    case Document::AnnotKind::Stamp: return "stamp";
    case Document::AnnotKind::Caret: return "caret";
    case Document::AnnotKind::RedactMark: return "redact";
    }
    return "text";
}

bool isMarkup(Document::AnnotKind kind)
{
    return kind == Document::AnnotKind::Highlight || kind == Document::AnnotKind::Underline ||
           kind == Document::AnnotKind::Squiggly || kind == Document::AnnotKind::StrikeOut;
}

Document::AnnotKind kindFromType(enum pdf_annot_type t)
{
    switch (t) {
    case PDF_ANNOT_TEXT: return Document::AnnotKind::Text;
    case PDF_ANNOT_FREE_TEXT: return Document::AnnotKind::FreeText;
    case PDF_ANNOT_LINE: return Document::AnnotKind::Line;
    case PDF_ANNOT_SQUARE: return Document::AnnotKind::Square;
    case PDF_ANNOT_CIRCLE: return Document::AnnotKind::Circle;
    case PDF_ANNOT_POLYGON: return Document::AnnotKind::Polygon;
    case PDF_ANNOT_POLY_LINE: return Document::AnnotKind::PolyLine;
    case PDF_ANNOT_HIGHLIGHT: return Document::AnnotKind::Highlight;
    case PDF_ANNOT_UNDERLINE: return Document::AnnotKind::Underline;
    case PDF_ANNOT_SQUIGGLY: return Document::AnnotKind::Squiggly;
    case PDF_ANNOT_STRIKE_OUT: return Document::AnnotKind::StrikeOut;
    case PDF_ANNOT_INK: return Document::AnnotKind::Ink;
    case PDF_ANNOT_STAMP: return Document::AnnotKind::Stamp;
    case PDF_ANNOT_CARET: return Document::AnnotKind::Caret;
    case PDF_ANNOT_REDACT: return Document::AnnotKind::RedactMark;
    }
    return Document::AnnotKind::Text;
}

// The annot at `ref` on `page` (loaded by the caller), borrowed.
pdf_page* pageOfRef(fz_context* ctx, pdf_document* doc, Document::AnnotRef ref, mupdf::PageRef& keep)
{
    pdf_page* raw = loadPageRaw(ctx, doc, ref.page);
    keep = mupdf::PageRef(ctx, &raw->super);
    return raw;
}

// Finds a field object by fully-qualified name in the AcroForm /Fields tree (borrowed).
pdf_obj* findFieldObj(fz_context* ctx, pdf_obj* fields, const std::string& prefix, const std::string& wanted)
{
    pdf_obj* found = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* list = fields ? pdf_resolve_indirect(c, fields) : nullptr;
        if (!list || !pdf_is_array(c, list))
            return;
        const int n = pdf_array_len(c, list);
        for (int i = 0; i < n && !found; ++i) {
            pdf_obj* field = pdf_resolve_indirect(c, pdf_array_get(c, list, i));
            if (!field || !pdf_is_dict(c, field))
                continue;
            std::string part;
            if (pdf_obj* t = pdf_dict_get(c, field, PDF_NAME(T))) {
                const char* s = pdf_to_text_string(c, t);
                if (s)
                    part = s;
            }
            const std::string full = prefix.empty() ? part : prefix + "." + part;
            if (full == wanted) {
                found = field;
                return;
            }
            found = findFieldObj(c, pdf_dict_get(c, field, PDF_NAME(Kids)), full, wanted);
        }
    });
    return found;
}

pdf_obj* acroFormFields(fz_context* ctx, pdf_document* doc)
{
    pdf_obj* fields = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        pdf_obj* form = root ? pdf_dict_get(c, root, PDF_NAME(AcroForm)) : nullptr;
        fields = form ? pdf_dict_get(c, pdf_resolve_indirect(c, form), PDF_NAME(Fields)) : nullptr;
    });
    return fields;
}

pdf_obj* findFieldByName(fz_context* ctx, pdf_document* doc, const std::string& name)
{
    return findFieldObj(ctx, acroFormFields(ctx, doc), "", name);
}

// Every fully-qualified field name (for uniqueness checks), in tree order.
void collectFieldNames(fz_context* ctx, pdf_obj* fields, const std::string& prefix, std::set<std::string>& out)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* list = fields ? pdf_resolve_indirect(c, fields) : nullptr;
        if (!list || !pdf_is_array(c, list))
            return;
        const int n = pdf_array_len(c, list);
        for (int i = 0; i < n; ++i) {
            pdf_obj* field = pdf_resolve_indirect(c, pdf_array_get(c, list, i));
            if (!field || !pdf_is_dict(c, field))
                continue;
            std::string part;
            if (pdf_obj* t = pdf_dict_get(c, field, PDF_NAME(T))) {
                const char* s = pdf_to_text_string(c, t);
                if (s)
                    part = s;
            }
            const std::string full = prefix.empty() ? part : prefix + "." + part;
            if (!part.empty())
                out.insert(full);
            collectFieldNames(c, pdf_dict_get(c, field, PDF_NAME(Kids)), full, out);
        }
    });
}

std::string uniqueFieldName(fz_context* ctx, pdf_document* doc, const std::string& wanted)
{
    std::set<std::string> taken;
    collectFieldNames(ctx, acroFormFields(ctx, doc), "", taken);
    std::string base = wanted.empty() ? std::string("Field") : wanted;
    if (!taken.count(base))
        return base;
    for (int i = 2;; ++i) {
        std::string cand = base + "_" + std::to_string(i);
        if (!taken.count(cand))
            return cand;
    }
}

// The AcroForm dictionary (created on the catalog when missing) and its /Fields array
// (resolved). Both borrowed from the document.
pdf_obj* ensureFieldsArray(fz_context* ctx, pdf_document* doc)
{
    pdf_obj* fields = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        if (!root)
            fail("the document has no catalog");
        pdf_obj* form = pdf_dict_get(c, root, PDF_NAME(AcroForm));
        if (!form) {
            pdf_obj* nd = pdf_new_dict(c, doc, 1);
            pdf_dict_put_drop(c, root, PDF_NAME(AcroForm), nd);
            form = pdf_dict_get(c, root, PDF_NAME(AcroForm));
        }
        pdf_obj* formDict = pdf_resolve_indirect(c, form);
        fields = pdf_dict_get(c, formDict, PDF_NAME(Fields));
        if (!fields) {
            pdf_obj* arr = pdf_new_array(c, doc, 1);
            pdf_dict_put_drop(c, formDict, PDF_NAME(Fields), arr);
            fields = pdf_dict_get(c, formDict, PDF_NAME(Fields));
        }
    });
    pdf_obj* resolved = nullptr;
    guarded(ctx, [&](fz_context* c) { resolved = pdf_resolve_indirect(c, fields); });
    return resolved;
}

std::string xmlEscapeText(const std::string& s)
{
    std::string out;
    for (char ch : s) {
        switch (ch) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out.push_back(ch); break;
        }
    }
    return out;
}

// Minimal XML attribute/text reader for XFDF (we generate XFDF and read back the subset our
// own and Acrobat's exporters write: <annot .../> elements and <field>. text).
struct XmlTag {
    std::string name;
    std::map<std::string, std::string> attrs;
    std::string text;      // raw inner text for leaf elements
    bool selfClosing = false;
};

std::string xmlUnescape(const std::string& s)
{
    std::string out;
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '&') {
            size_t semi = s.find(';', i);
            if (semi != std::string::npos && semi - i <= 10) {
                const std::string ent = s.substr(i + 1, semi - i - 1);
                if (ent == "amp") { out.push_back('&'); i = semi + 1; continue; }
                if (ent == "lt") { out.push_back('<'); i = semi + 1; continue; }
                if (ent == "gt") { out.push_back('>'); i = semi + 1; continue; }
                if (ent == "quot") { out.push_back('"'); i = semi + 1; continue; }
                if (ent == "apos") { out.push_back('\''); i = semi + 1; continue; }
                // Numeric character references (&#65; / &#x41;): emit UTF-8.
                if (!ent.empty() && ent[0] == '#') {
                    long cp = 0;
                    try {
                        cp = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X')
                                 ? std::stol(ent.substr(2), nullptr, 16)
                                 : std::stol(ent.substr(1), nullptr, 10);
                    } catch (...) { cp = 0; }
                    if (cp > 0 && cp < 0x110000) {
                        if (cp < 0x80) out.push_back(static_cast<char>(cp));
                        else if (cp < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else if (cp < 0x10000) {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        i = semi + 1;
                        continue;
                    }
                }
            }
        }
        out.push_back(s[i]);
        ++i;
    }
    return out;
}

std::vector<XmlTag> xmlTags(const std::string& xml, const std::string& wanted)
{
    std::vector<XmlTag> out;
    size_t i = 0;
    while (i < xml.size()) {
        size_t lt = xml.find('<', i);
        if (lt == std::string::npos)
            break;
        if (xml.compare(lt, 4, "<!--") == 0) {
            size_t end = xml.find("-->", lt);
            i = end == std::string::npos ? xml.size() : end + 3;
            continue;
        }
        if (xml.compare(lt, 9, "<![CDATA[") == 0) {
            size_t end = xml.find("]]>", lt);
            i = end == std::string::npos ? xml.size() : end + 3;
            continue;
        }
        size_t gt = xml.find('>', lt);
        if (gt == std::string::npos)
            break;
        const std::string inside = xml.substr(lt + 1, gt - lt - 1);
        i = gt + 1;
        if (inside.empty() || inside[0] == '/' || inside[0] == '?' || inside[0] == '!')
            continue;
        XmlTag tag;
        std::string body = inside;
        if (!body.empty() && body.back() == '/') {
            tag.selfClosing = true;
            body.pop_back();
        }
        size_t sp = body.find_first_of(" \t\r\n");
        tag.name = sp == std::string::npos ? body : body.substr(0, sp);
        if (sp != std::string::npos) {
            size_t p = sp;
            while (p < body.size()) {
                while (p < body.size() && std::isspace(static_cast<unsigned char>(body[p])))
                    ++p;
                if (p >= body.size())
                    break;
                size_t eq = body.find('=', p);
                if (eq == std::string::npos)
                    break;
                std::string key = body.substr(p, eq - p);
                size_t q = eq + 1;
                while (q < body.size() && std::isspace(static_cast<unsigned char>(body[q])))
                    ++q;
                if (q >= body.size() || (body[q] != '"' && body[q] != '\''))
                    break;
                const char quote = body[q];
                size_t endq = body.find(quote, q + 1);
                if (endq == std::string::npos)
                    break;
                tag.attrs[key] = xmlUnescape(body.substr(q + 1, endq - q - 1));
                p = endq + 1;
            }
        }
        if (!tag.selfClosing) {
            const std::string close = "</" + tag.name + ">";
            size_t end = xml.find(close, i);
            if (end != std::string::npos)
                tag.text = xmlUnescape(xml.substr(i, end - i));
        }
        if (tag.name == wanted)
            out.push_back(std::move(tag));
    }
    return out;
}

std::map<std::string, std::string> parseFlatData(const std::string& text)
{
    // CSV/TSV "name,value" rows and "name\tvalue" rows (pdfcraft xfdf data files).
    std::map<std::string, std::string> out;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const bool tab = line.find('\t') != std::string::npos;
        const size_t sep = tab ? line.find('\t') : line.find(',');
        if (sep == std::string::npos || sep == 0)
            continue;
        auto unquote = [](std::string s) {
            if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
                std::string r;
                for (size_t i = 1; i + 1 < s.size(); ++i) {
                    if (s[i] == '"' && s[i + 1] == '"') { r.push_back('"'); ++i; }
                    else r.push_back(s[i]);
                }
                return r;
            }
            return s;
        };
        out[unquote(line.substr(0, sep))] = unquote(line.substr(sep + 1));
    }
    return out;
}

} // namespace

// ============================================================================================
// Annotations (pdfcraft annot)
// ============================================================================================

std::vector<Document::AnnotDetail> Document::annotationDetails() const
{
    std::vector<AnnotDetail> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        pdf_page* page = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &page->super);
        int index = 0;
        for (pdf_annot* annot = nullptr;; ++index) {
            guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, page); });
            if (!annot)
                break;
            // Read one annotation; skip links/popups/widgets from the returned list (their
            // index still counts, matching AnnotRef numbering).
            bool skip = false;
            AnnotDetail d;
            d.ref = AnnotRef{ p, index };
            guarded(ctx, [&](fz_context* c) {
                const enum pdf_annot_type t = pdf_annot_type(c, annot);
                if (t == PDF_ANNOT_LINK || t == PDF_ANNOT_POPUP || t == PDF_ANNOT_WIDGET) {
                    skip = true;
                    return;
                }
                switch (t) {
                case PDF_ANNOT_TEXT: d.type = AnnotationType::Text; break;
                case PDF_ANNOT_FREE_TEXT: d.type = AnnotationType::FreeText; break;
                case PDF_ANNOT_LINE: d.type = AnnotationType::Line; break;
                case PDF_ANNOT_SQUARE: d.type = AnnotationType::Square; break;
                case PDF_ANNOT_CIRCLE: d.type = AnnotationType::Circle; break;
                case PDF_ANNOT_POLYGON: d.type = AnnotationType::Polygon; break;
                case PDF_ANNOT_POLY_LINE: d.type = AnnotationType::PolyLine; break;
                case PDF_ANNOT_HIGHLIGHT: d.type = AnnotationType::Highlight; break;
                case PDF_ANNOT_UNDERLINE: d.type = AnnotationType::Underline; break;
                case PDF_ANNOT_SQUIGGLY: d.type = AnnotationType::Squiggly; break;
                case PDF_ANNOT_STRIKE_OUT: d.type = AnnotationType::StrikeOut; break;
                case PDF_ANNOT_REDACT: d.type = AnnotationType::Redact; break;
                case PDF_ANNOT_STAMP: d.type = AnnotationType::Stamp; break;
                case PDF_ANNOT_CARET: d.type = AnnotationType::Caret; break;
                case PDF_ANNOT_INK: d.type = AnnotationType::Ink; break;
                case PDF_ANNOT_FILE_ATTACHMENT: d.type = AnnotationType::FileAttachment; break;
                default: d.type = AnnotationType::Other; break;
                }
                if (const char* s = pdf_annot_contents(c, annot)) d.contents = s;
                if (const char* s = pdf_annot_author(c, annot)) d.author = s;
                if (const char* s = pdf_annot_subject(c, annot)) d.subject = s;
                if (const char* s = pdf_annot_name(c, annot)) d.name = s;
                d.open = pdf_annot_is_open(c, annot) != 0;
                d.flags = pdf_annot_flags(c, annot);
                d.hidden = (d.flags & PDF_ANNOT_IS_HIDDEN) != 0;
                d.locked = (d.flags & PDF_ANNOT_IS_LOCKED) != 0;
                d.opacity = pdf_annot_opacity(c, annot);
                int n = 0;
                float col[4] = { 0, 0, 0, 0 };
                pdf_annot_color(c, annot, &n, col);
                if (n >= 3) {
                    d.hasColor = true;
                    d.color[0] = col[0]; d.color[1] = col[1]; d.color[2] = col[2];
                } else if (n == 1) {
                    d.hasColor = true;
                    d.color[0] = d.color[1] = d.color[2] = col[0];
                }
                const fz_rect r = pdf_bound_annot(c, annot);
                d.x0 = r.x0; d.y0 = r.y0; d.x1 = r.x1; d.y1 = r.y1;
                if (isMarkup(kindFromType(t)))
                    d.quadCount = pdf_annot_quad_point_count(c, annot);
            });
            if (!skip)
                out.push_back(std::move(d));
        }
    }
    return out;
}

Document::AnnotRef Document::addAnnotation(int page, const AnnotSpec& spec)
{
    AnnotRef ref{ page, -1 };
    runEdit(spec.kind == AnnotKind::RedactMark ? "Mark redaction" : "Add comment", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, page);
        mupdf::PageRef keep(ctx, &pg->super);
        const int before = annotCountOn(ctx, pg);
        pdf_annot* annot = nullptr;
        guarded(ctx, [&](fz_context* c) { annot = pdf_create_annot(c, pg, mupdfType(spec.kind)); });
        mupdf::Owner<pdf_annot, pdf_drop_annot> owner(ctx, annot);
        const fz_rect rect = fz_make_rect(spec.x0, spec.y0, spec.x1, spec.y1);
        guarded(ctx, [&](fz_context* c) {
            // /Rect is settable only on rect subtypes (MuPDF's setter throws for
            // Line/Polygon/Ink/text markup, whose rect derives from their geometry).
            switch (spec.kind) {
            case AnnotKind::Text: case AnnotKind::FreeText: case AnnotKind::Square:
            case AnnotKind::Circle: case AnnotKind::Stamp: case AnnotKind::Caret:
            case AnnotKind::RedactMark:
                pdf_set_annot_rect(c, annot, rect);
                break;
            default:
                break;
            }
            if (spec.hasColor)
                pdf_set_annot_color(c, annot, 3, spec.color);
            pdf_set_annot_opacity(c, annot, spec.opacity);
            // /BS exists only on border-capable subtypes; MuPDF's setter throws for
            // others (Text, Stamp, Caret, text markup, Redact, ...).
            switch (spec.kind) {
            case AnnotKind::Square: case AnnotKind::Circle: case AnnotKind::Polygon:
            case AnnotKind::PolyLine: case AnnotKind::Cloud: case AnnotKind::Line:
            case AnnotKind::Arrow: case AnnotKind::FreeText: case AnnotKind::Ink:
                pdf_set_annot_border_width(c, annot, spec.borderWidth);
                break;
            default:
                break;
            }
            if (!spec.contents.empty())
                pdf_set_annot_contents(c, annot, spec.contents.c_str());
            if (!spec.author.empty())
                pdf_set_annot_author(c, annot, spec.author.c_str());
            if (!spec.subject.empty())
                pdf_set_annot_subject(c, annot, spec.subject.c_str());
            switch (spec.kind) {
            case AnnotKind::Text:
                pdf_set_annot_icon_name(c, annot, spec.name.empty() ? "Comment" : spec.name.c_str());
                pdf_set_annot_is_open(c, annot, 0);
                pdf_set_annot_popup(c, annot, fz_make_rect(rect.x0 + 20, rect.y0 + 20, rect.x0 + 220, rect.y0 + 120));
                break;
            case AnnotKind::FreeText:
                pdf_set_annot_default_appearance(c, annot, "Helv",
                                                  static_cast<float>(spec.fontSize), spec.hasColor ? 3 : 0,
                                                  spec.hasColor ? spec.color : nullptr);
                pdf_set_annot_quadding(c, annot, spec.quadding);
                break;
            case AnnotKind::Line:
                if (spec.points.size() >= 2)
                    pdf_set_annot_line(c, annot, fz_make_point(spec.points[0][0], spec.points[0][1]),
                                       fz_make_point(spec.points[1][0], spec.points[1][1]));
                break;
            case AnnotKind::Arrow:
                if (spec.points.size() >= 2)
                    pdf_set_annot_line(c, annot, fz_make_point(spec.points[0][0], spec.points[0][1]),
                                       fz_make_point(spec.points[1][0], spec.points[1][1]));
                pdf_set_annot_line_ending_styles(c, annot, PDF_ANNOT_LE_NONE, PDF_ANNOT_LE_CLOSED_ARROW);
                break;
            case AnnotKind::Polygon:
            case AnnotKind::PolyLine:
            case AnnotKind::Cloud:
                if (!spec.points.empty()) {
                    std::vector<fz_point> pts;
                    pts.reserve(spec.points.size());
                    for (const auto& pt : spec.points)
                        pts.push_back(fz_make_point(pt[0], pt[1]));
                    pdf_set_annot_vertices(c, annot, static_cast<int>(pts.size()), pts.data());
                }
                if (spec.kind == AnnotKind::Cloud) {
                    pdf_set_annot_intent(c, annot, PDF_ANNOT_IT_POLYGON_CLOUD);
                    pdf_set_annot_border_effect(c, annot, PDF_BORDER_EFFECT_CLOUDY);
                }
                break;
            case AnnotKind::Ink:
                if (!spec.points.empty()) {
                    std::vector<fz_point> pts;
                    pts.reserve(spec.points.size());
                    for (const auto& pt : spec.points)
                        pts.push_back(fz_make_point(pt[0], pt[1]));
                    const int count[1] = { static_cast<int>(pts.size()) };
                    pdf_set_annot_ink_list(c, annot, 1, count, pts.data());
                }
                break;
            case AnnotKind::Highlight:
            case AnnotKind::Underline:
            case AnnotKind::Squiggly:
            case AnnotKind::StrikeOut: {
                std::vector<std::array<float, 4>> rects = spec.rects;
                if (rects.empty())
                    rects.push_back({ spec.x0, spec.y0, spec.x1, spec.y1 });
                std::vector<fz_quad> quads;
                for (const auto& r : rects) {
                    quads.push_back(fz_make_quad(r[0], r[1], r[2], r[1], r[0], r[3], r[2], r[3]));
                }
                pdf_set_annot_quad_points(c, annot, static_cast<int>(quads.size()), quads.data());
                // No /Rect setter for text markup annots: MuPDF derives it from QuadPoints.
                break;
            }
            case AnnotKind::Stamp:
                pdf_set_annot_name(c, annot, spec.name.empty() ? "Approved" : spec.name.c_str());
                break;
            case AnnotKind::RedactMark:
                if (spec.hasColor)
                    pdf_set_annot_interior_color(c, annot, 3, spec.color);
                break;
            default:
                break;
            }
            pdf_update_annot(c, annot);
            if (spec.kind == AnnotKind::Stamp) {
                // MuPDF does not draw stamp appearances for us: build one (frame + label).
                const std::string stampName = spec.name.empty() ? "Approved" : spec.name;
                const float stampRgb[3] = { spec.color[0], spec.color[1], spec.color[2] };
                makeStampAppearance(c, doc, annot, stampName, stampRgb);
            }
        });
        ref.index = before;
    });
    return ref;
}

void Document::deleteAnnotation(AnnotRef ref)
{
    runEdit("Delete comment", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, ref.index);
        if (!annot)
            fail("the comment was not found");
        guarded(ctx, [&](fz_context* c) { pdf_delete_annot(c, pg, annot); });
    });
}

void Document::setAnnotationContents(AnnotRef ref, const std::string& text)
{
    runEdit("Edit comment", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, ref.index);
        if (!annot)
            fail("the comment was not found");
        guarded(ctx, [&](fz_context* c) {
            pdf_set_annot_contents(c, annot, text.c_str());
            pdf_update_annot(c, annot);
        });
    });
}

void Document::setAnnotationAuthor(AnnotRef ref, const std::string& text)
{
    runEdit("Edit comment", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, ref.index);
        if (!annot)
            fail("the comment was not found");
        guarded(ctx, [&](fz_context* c) {
            pdf_set_annot_author(c, annot, text.c_str());
            pdf_update_annot(c, annot);
        });
    });
}

void Document::setAnnotationSubject(AnnotRef ref, const std::string& text)
{
    runEdit("Edit comment", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, ref.index);
        if (!annot)
            fail("the comment was not found");
        guarded(ctx, [&](fz_context* c) {
            pdf_set_annot_subject(c, annot, text.c_str());
            pdf_update_annot(c, annot);
        });
    });
}

void Document::setAnnotationColor(AnnotRef ref, bool has, const float rgb[3])
{
    runEdit("Edit comment", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, ref.index);
        if (!annot)
            fail("the comment was not found");
        guarded(ctx, [&](fz_context* c) {
            if (has)
                pdf_set_annot_color(c, annot, 3, rgb);
            else
                pdf_set_annot_color(c, annot, 0, nullptr);
            pdf_update_annot(c, annot);
        });
    });
}

void Document::setAnnotationOpacity(AnnotRef ref, float opacity)
{
    runEdit("Edit comment", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, ref.index);
        if (!annot)
            fail("the comment was not found");
        guarded(ctx, [&](fz_context* c) {
            pdf_set_annot_opacity(c, annot, opacity);
            pdf_update_annot(c, annot);
        });
    });
}

void Document::setAnnotationLayer(AnnotRef ref, int ocgNum, int ocgGen)
{
    runEdit(ocgNum >= 0 ? "Put comment on layer" : "Remove comment from layer", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, ref.index);
        if (!annot)
            fail("the comment was not found");
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* dict = pdf_annot_obj(c, annot);
            if (dict && pdf_is_indirect(c, dict))
                dict = pdf_resolve_indirect(c, dict);
            if (!dict || !pdf_is_dict(c, dict))
                fail("the comment was not found");
            if (ocgNum >= 0)
                pdf_dict_put_drop(c, dict, PDF_NAME(OC), pdf_new_indirect(c, doc, ocgNum, ocgGen));
            else
                pdf_dict_del(c, dict, PDF_NAME(OC));
        });
    });
}

std::pair<int, int> Document::annotationLayer(AnnotRef ref) const
{
    if (!isOpen() || ref.page < 0 || ref.page >= pageCount() || ref.index < 0)
        return { 0, 0 };
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    std::pair<int, int> out{ 0, 0 };
    try {
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, ref.index);
        if (!annot)
            return out;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* dict = pdf_annot_obj(c, annot);
            if (dict && pdf_is_indirect(c, dict))
                dict = pdf_resolve_indirect(c, dict);
            if (!dict || !pdf_is_dict(c, dict))
                return;
            pdf_obj* oc = pdf_dict_get(c, dict, PDF_NAME(OC));
            if (oc && pdf_is_indirect(c, oc))
                out = { pdf_to_num(c, oc), pdf_to_gen(c, oc) };
        });
    } catch (...) {
        return { 0, 0 };
    }
    return out;
}

void Document::setAnnotationHidden(AnnotRef ref, bool hidden)
{
    runEdit(hidden ? "Hide comment" : "Show comment", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, ref.index);
        if (!annot)
            fail("the comment was not found");
        guarded(ctx, [&](fz_context* c) {
            int flags = pdf_annot_flags(c, annot);
            if (hidden)
                flags |= PDF_ANNOT_IS_HIDDEN;
            else
                flags &= ~PDF_ANNOT_IS_HIDDEN;
            if (hidden)
                flags &= ~PDF_ANNOT_IS_PRINT;
            else
                flags |= PDF_ANNOT_IS_PRINT;
            pdf_set_annot_flags(c, annot, flags);
            pdf_update_annot(c, annot);
        });
    });
}

// The standard rubber-stamp names (ISO 32000-2 Table 184) with display label and colour.
// Colours follow pdfcraft's StampKind palette (green/red/orange/blue by meaning).
static const Document::StampStyle kStandardStamps[] = {
    { "Approved", "APPROVED", { 0.13f, 0.55f, 0.13f } },
    { "AsIs", "AS IS", { 0.45f, 0.45f, 0.45f } },
    { "Confidential", "CONFIDENTIAL", { 0.80f, 0.10f, 0.10f } },
    { "Denied", "DENIED", { 0.80f, 0.10f, 0.10f } },
    { "Departmental", "DEPARTMENTAL", { 0.10f, 0.30f, 0.70f } },
    { "Draft", "DRAFT", { 0.55f, 0.30f, 0.30f } },
    { "Experimental", "EXPERIMENTAL", { 0.85f, 0.35f, 0.05f } },
    { "Expired", "EXPIRED", { 0.60f, 0.10f, 0.10f } },
    { "Final", "FINAL", { 0.10f, 0.30f, 0.70f } },
    { "ForComment", "FOR COMMENT", { 0.10f, 0.30f, 0.70f } },
    { "ForPublicRelease", "FOR PUBLIC RELEASE", { 0.13f, 0.55f, 0.13f } },
    { "NotApproved", "NOT APPROVED", { 0.80f, 0.10f, 0.10f } },
    { "NotForPublicRelease", "NOT FOR PUBLIC RELEASE", { 0.80f, 0.10f, 0.10f } },
    { "Reviewed", "REVIEWED", { 0.10f, 0.30f, 0.70f } },
    { "Sold", "SOLD", { 0.13f, 0.55f, 0.13f } },
    { "TopSecret", "TOP SECRET", { 0.60f, 0.10f, 0.10f } },
};

const Document::StampStyle* Document::standardStamps(int* count)
{
    if (count)
        *count = static_cast<int>(sizeof(kStandardStamps) / sizeof(kStandardStamps[0]));
    return kStandardStamps;
}

// Draws a rubber-stamp appearance (pdfcraft's stamp(): tinted rounded frame + bold label)
// into the annotation, in absolute default-user-space coordinates with an identity matrix,
// so the stamp renders identically everywhere - viewers scale the form's /BBox into /Rect
// when the stamp is later moved or resized. MuPDF does not generate stamp appearances, so a
// name-only stamp would be invisible; standard names take their table label/colour, any
// other text is upper-cased and tinted with the caller's colour.
static void makeStampAppearance(fz_context* c, pdf_document* doc, pdf_annot* annot, const std::string& name, const float fallbackRgb[3])
{
    const Document::StampStyle* st = nullptr;
    for (const auto& s : kStandardStamps)
        if (name == s.name) { st = &s; break; }
    std::string label = st ? st->label : name;
    float col[3];
    if (st) { col[0] = st->rgb[0]; col[1] = st->rgb[1]; col[2] = st->rgb[2]; }
    else { col[0] = fallbackRgb[0]; col[1] = fallbackRgb[1]; col[2] = fallbackRgb[2]; }
    if (label.size() > 40)
        label.resize(40);
    for (char& ch : label) {
        unsigned char u = static_cast<unsigned char>(ch);
        if (u >= 'a' && u <= 'z') u = static_cast<unsigned char>(u - 'a' + 'A');
        if (u < 32 || u > 126) u = '?';
        ch = static_cast<char>(u);
    }
    const fz_rect rb = pdf_dict_get_rect(c, pdf_annot_obj(c, annot), PDF_NAME(Rect));
    const float w = rb.x1 - rb.x0, h = rb.y1 - rb.y0;
    if (w < 4.0f || h < 4.0f)
        return;
    const float lw = std::clamp(h * 0.07f, 1.0f, 3.0f);
    const float inset = lw * 0.5f + 0.5f;
    const float a0 = rb.x0 + inset, b0 = rb.y0 + inset, a1 = rb.x1 - inset, b1 = rb.y1 - inset;
    const float rr = std::min(h * 0.2f, 8.0f), kk = 0.55228475f * rr;
    const float tint0 = 1.0f - (1.0f - col[0]) * 0.12f, tint1 = 1.0f - (1.0f - col[1]) * 0.12f, tint2 = 1.0f - (1.0f - col[2]) * 0.12f;

    // Fit the label: one line at ~half the stamp height, else two lines (split at the middle
    // space) or a shrink-to-fit single line. Advance estimate: 0.74 em per cap/digit glyph.
    auto estW = [](const std::string& s, float sz) { return 0.74f * sz * static_cast<float>(s.size()); };
    std::vector<std::string> lines{ label };
    float size = h * 0.52f;
    const float maxW = w - 12.0f;
    if (estW(label, size) > maxW && maxW > 4.0f) {
        size_t best = std::string::npos;
        int bestDist = 1 << 30;
        for (size_t i = 0; i < label.size(); ++i) {
            if (label[i] != ' ')
                continue;
            const int d = std::abs(static_cast<int>(i) - static_cast<int>(label.size()) / 2);
            if (d < bestDist) { bestDist = d; best = i; }
        }
        if (best != std::string::npos) {
            lines = { label.substr(0, best), label.substr(best + 1) };
            size = std::min(h * 0.40f, maxW / (0.74f * static_cast<float>(std::max(lines[0].size(), lines[1].size()))));
        } else {
            size = maxW / (0.74f * static_cast<float>(label.size()));
        }
    }
    if (size < 5.0f)
        size = 5.0f;

    fz_buffer* buf = fz_new_buffer(c, 1024);
    fz_append_printf(c, buf, "%g %g %g rg\n%g %g %g RG\n%g w\n",
                     tint0, tint1, tint2, col[0], col[1], col[2], lw);
    fz_append_printf(c, buf,
                     "%g %g m %g %g l %g %g %g %g %g %g c %g %g l %g %g %g %g %g %g c "
                     "%g %g l %g %g %g %g %g %g c %g %g l %g %g %g %g %g %g c h B\n",
                     a0 + rr, b0, a1 - rr, b0,
                     a1 - rr + kk, b0, a1, b0 + rr - kk, a1, b0 + rr,
                     a1, b1 - rr,
                     a1, b1 - rr + kk, a1 - kk, b1, a1 - rr, b1,
                     a0 + rr, b1,
                     a0 + rr - kk, b1, a0, b1 - rr + kk, a0, b1 - rr,
                     a0, b0 + rr,
                     a0, b0 + rr - kk, a0 + kk, b0, a0 + rr, b0);
    const float lh = size * 1.12f;
    const float totalH = size * 0.72f + (static_cast<float>(lines.size()) - 1.0f) * lh;
    float ty = rb.y0 + (h - totalH) * 0.5f + size * 0.72f;
    fz_append_printf(c, buf, "BT\n/HelvB %g Tf\n%g %g %g rg\n", size, col[0], col[1], col[2]);
    for (const std::string& line : lines) {
        const float tx = rb.x0 + (w - estW(line, size)) * 0.5f;
        fz_append_printf(c, buf, "1 0 0 1 %g %g Tm\n", tx, ty);
        std::string literal = "(";
        for (char ch : line) {
            if (ch == '\\' || ch == '(' || ch == ')')
                literal += '\\';
            literal += ch;
        }
        literal += ") Tj\n";
        fz_append_data(c, buf, literal.data(), literal.size());
        ty -= lh;
    }
    fz_append_data(c, buf, "ET\n", 3);

    pdf_obj* res = pdf_new_dict(c, doc, 2);
    pdf_obj* fonts = pdf_new_dict(c, doc, 1);
    pdf_obj* font = pdf_new_dict(c, doc, 4);
    pdf_dict_put_name(c, font, PDF_NAME(Type), "Font");
    pdf_dict_put_name(c, font, PDF_NAME(Subtype), "Type1");
    pdf_dict_put_name(c, font, PDF_NAME(BaseFont), "Helvetica-Bold");
    pdf_dict_put_name(c, font, PDF_NAME(Encoding), "WinAnsiEncoding");
    pdf_dict_put_drop(c, fonts, pdf_new_name(c, "HelvB"), font);
    pdf_dict_put_drop(c, res, pdf_new_name(c, "Font"), fonts);
    pdf_set_annot_appearance(c, annot, "N", nullptr, fz_identity, rb, res, buf);
    pdf_drop_obj(c, res);
    fz_drop_buffer(c, buf);
}

// Moves/resizes an annotation to a new rectangle (displayed page points). Rect-authoritative
// subtypes go through pdf_set_annot_rect (MuPDF handles /RD insets and callout lines, and
// moves a sticky note's pop-up with it); geometry-held subtypes (text markup quads, lines,
// polygon/polyline vertices, ink strokes) have every stored point mapped from the old
// rectangle to the new one first - pdfcraft's move_annotation/set_rect, via MuPDF's setters
// instead of raw dictionary writes, so /Rect and the appearance are regenerated by
// pdf_update_annot. Stamps keep their appearance stream, scaled by viewers into the new rect.
void Document::setAnnotationRect(AnnotRef ref, float x0, float y0, float x1, float y1)
{
    runEdit("Move annotation", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, ref.index);
        if (!annot)
            fail("the annotation was not found");
        guarded(ctx, [&](fz_context* c) {
            if (pdf_annot_flags(c, annot) & PDF_ANNOT_IS_LOCKED)
                fz_throw(c, FZ_ERROR_GENERIC, "the annotation is locked");
            const fz_rect oldR = pdf_annot_rect(c, annot);
            const fz_rect newR = fz_make_rect(std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1));
            const float ow = oldR.x1 - oldR.x0, oh = oldR.y1 - oldR.y0;
            const float nw = newR.x1 - newR.x0, nh = newR.y1 - newR.y0;
            if (nw < 0.5f || nh < 0.5f)
                fz_throw(c, FZ_ERROR_GENERIC, "the rectangle is too small");
            auto mapPt = [&](fz_point p) {
                const float mx = ow > 0.01f ? newR.x0 + (p.x - oldR.x0) * nw / ow : p.x + (newR.x0 - oldR.x0);
                const float my = oh > 0.01f ? newR.y0 + (p.y - oldR.y0) * nh / oh : p.y + (newR.y0 - oldR.y0);
                return fz_make_point(mx, my);
            };
            const int type = pdf_annot_type(c, annot);
            switch (type) {
            case PDF_ANNOT_TEXT: case PDF_ANNOT_FREE_TEXT: case PDF_ANNOT_SQUARE:
            case PDF_ANNOT_CIRCLE: case PDF_ANNOT_STAMP: case PDF_ANNOT_CARET:
            case PDF_ANNOT_REDACT: case PDF_ANNOT_FILE_ATTACHMENT: case PDF_ANNOT_SOUND:
            case PDF_ANNOT_MOVIE: case PDF_ANNOT_RICH_MEDIA: case PDF_ANNOT_3D:
                pdf_set_annot_rect(c, annot, newR);
                if (type == PDF_ANNOT_TEXT) {
                    const fz_rect pr = pdf_annot_popup(c, annot);
                    if (pr.x1 > pr.x0 && pr.y1 > pr.y0) {
                        const float dx = newR.x0 - oldR.x0, dy = newR.y0 - oldR.y0;
                        pdf_set_annot_popup(c, annot, fz_make_rect(pr.x0 + dx, pr.y0 + dy, pr.x1 + dx, pr.y1 + dy));
                    }
                }
                break;
            case PDF_ANNOT_HIGHLIGHT: case PDF_ANNOT_UNDERLINE: case PDF_ANNOT_SQUIGGLY:
            case PDF_ANNOT_STRIKE_OUT: {
                const int n = pdf_annot_quad_point_count(c, annot);
                if (n <= 0)
                    fz_throw(c, FZ_ERROR_GENERIC, "the annotation has no quad points");
                std::vector<fz_quad> quads;
                quads.reserve(static_cast<size_t>(n));
                for (int i = 0; i < n; ++i) {
                    const fz_quad q = pdf_annot_quad_point(c, annot, i);
                    fz_quad m;
                    m.ul = mapPt(q.ul); m.ur = mapPt(q.ur); m.ll = mapPt(q.ll); m.lr = mapPt(q.lr);
                    quads.push_back(m);
                }
                pdf_set_annot_quad_points(c, annot, n, quads.data());
                break;
            }
            case PDF_ANNOT_LINE: {
                fz_point a, b;
                pdf_annot_line(c, annot, &a, &b);
                pdf_set_annot_line(c, annot, mapPt(a), mapPt(b));
                // The callout line (/CL, two points in default space) follows under the same map.
                fz_matrix ctm, inv;
                pdf_page_transform(c, pg, NULL, &ctm);
                inv = fz_invert_matrix(ctm);
                pdf_obj* obj = pdf_annot_obj(c, annot);
                pdf_obj* cl = pdf_resolve_indirect(c, pdf_dict_get(c, obj, PDF_NAME(CL)));
                if (cl && pdf_is_array(c, cl) && pdf_array_len(c, cl) >= 4) {
                    pdf_obj* arr = pdf_dict_put_array(c, obj, PDF_NAME(CL), 2);
                    for (int i = 0; i < 2; ++i) {
                        fz_point p = fz_make_point(pdf_to_real(c, pdf_array_get(c, cl, i * 2)),
                                                   pdf_to_real(c, pdf_array_get(c, cl, i * 2 + 1)));
                        p = fz_transform_point(mapPt(fz_transform_point(p, ctm)), inv);
                        pdf_array_push_real(c, arr, p.x);
                        pdf_array_push_real(c, arr, p.y);
                    }
                }
                break;
            }
            case PDF_ANNOT_POLYGON: case PDF_ANNOT_POLY_LINE: {
                // No vertices getter in the public API: read /Vertices (default space) directly.
                fz_matrix ctm, inv;
                pdf_page_transform(c, pg, NULL, &ctm);
                inv = fz_invert_matrix(ctm);
                pdf_obj* obj = pdf_annot_obj(c, annot);
                pdf_obj* verts = pdf_resolve_indirect(c, pdf_dict_get(c, obj, PDF_NAME(Vertices)));
                if (!verts || !pdf_is_array(c, verts) || pdf_array_len(c, verts) < 2)
                    fz_throw(c, FZ_ERROR_GENERIC, "the annotation has no vertices");
                const int n = pdf_array_len(c, verts) / 2;
                std::vector<fz_point> pts;
                pts.reserve(static_cast<size_t>(n));
                for (int i = 0; i < n; ++i) {
                    fz_point p = fz_make_point(pdf_to_real(c, pdf_array_get(c, verts, i * 2)),
                                               pdf_to_real(c, pdf_array_get(c, verts, i * 2 + 1)));
                    pts.push_back(mapPt(fz_transform_point(p, ctm)));
                }
                pdf_set_annot_vertices(c, annot, n, pts.data());
                break;
            }
            case PDF_ANNOT_INK: {
                const int strokes = pdf_annot_ink_list_count(c, annot);
                if (strokes <= 0)
                    fz_throw(c, FZ_ERROR_GENERIC, "the annotation has no ink strokes");
                std::vector<int> counts;
                std::vector<fz_point> pts;
                for (int i = 0; i < strokes; ++i) {
                    const int n = pdf_annot_ink_list_stroke_count(c, annot, i);
                    counts.push_back(n);
                    for (int k = 0; k < n; ++k)
                        pts.push_back(mapPt(pdf_annot_ink_list_stroke_vertex(c, annot, i, k)));
                }
                pdf_set_annot_ink_list(c, annot, strokes, counts.data(), pts.data());
                break;
            }
            default:
                fz_throw(c, FZ_ERROR_GENERIC, "this annotation cannot be moved or resized");
            }
            if (type != PDF_ANNOT_STAMP)
                pdf_update_annot(c, annot);
        });
    });
}

Document::AnnotRef Document::addAnnotationReply(AnnotRef parent, const std::string& text, const std::string& author)
{
    AnnotSpec spec;
    spec.kind = AnnotKind::Text;
    spec.contents = text;
    spec.author = author;
    spec.name = "Comment";
    // Place the reply beside the parent; exact rect filled from the parent below.
    AnnotRef ref = addAnnotation(parent.page, spec);
    // Fix the rect and link /IRT + /RT to the parent (a second touch on the same step would
    // be nicer; two undo steps for one reply is avoided by doing the link inside addAnnotation's
    // step only when possible. Here we amend in a nested runEdit, which joins the outer step
    // when called from one; standalone it is its own small step).
    runEdit("Reply to comment", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, parent.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* parentAnnot = annotAt(ctx, pg, parent.index);
        pdf_annot* reply = annotAt(ctx, pg, ref.index);
        if (!parentAnnot || !reply)
            fail("the comment was not found");
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* parentObj = pdf_annot_obj(c, parentAnnot);
            pdf_obj* replyObj = pdf_annot_obj(c, reply);
            const fz_rect pr = pdf_bound_annot(c, parentAnnot);
            pdf_set_annot_rect(c, reply, fz_make_rect(pr.x0 + 24, pr.y0 + 24, pr.x0 + 40, pr.y0 + 40));
            pdf_dict_put(c, replyObj, PDF_NAME(IRT), parentObj);
            pdf_dict_put_name(c, replyObj, PDF_NAME(RT), "R");
            pdf_update_annot(c, reply);
        });
    });
    return ref;
}

void Document::flattenAnnotations()
{
    runEdit("Flatten comments", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        guarded(ctx, [&](fz_context* c) { pdf_bake_document(c, doc, 1, 0); });
    });
}

void Document::flattenForms()
{
    runEdit("Flatten form", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        guarded(ctx, [&](fz_context* c) { pdf_bake_document(c, doc, 0, 1); });
    });
}

std::string Document::exportAnnotationsXfdf() const
{
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                      "<xfdf xmlns=\"http://ns.adobe.com/xfdf/\" xml:space=\"preserve\">\n<annots>\n";
    const char* subtypeOf = nullptr; (void)subtypeOf;
    for (const AnnotDetail& d : annotationDetails()) {
        char rect[160];
        std::snprintf(rect, sizeof rect, "%.2f,%.2f,%.2f,%.2f", d.x0, d.y0, d.x1, d.y1);
        out += "  <annot subtype=\"";
        out += subtypeName(kindFromType(pdfAnnotTypeOf(d.type)));
        out += "\" rect=\"";
        out += rect;
        out += "\" page=\"";
        out += std::to_string(d.ref.page);
        out += "\"";
        if (!d.author.empty())
            out += " title=\"" + xmlEscapeText(d.author) + "\"";
        if (!d.subject.empty())
            out += " subject=\"" + xmlEscapeText(d.subject) + "\"";
        out += ">\n";
        if (!d.contents.empty())
            out += "    <contents>" + xmlEscapeText(d.contents) + "</contents>\n";
        out += "  </annot>\n";
    }
    out += "</annots>\n</xfdf>\n";
    return out;
}

int Document::importAnnotationsXfdf(const std::string& xfdf)
{
    int added = 0;
    const std::vector<XmlTag> tags = xmlTags(xfdf, "annot");
    if (tags.empty())
        fail("no annotations were found in the XFDF");
    runEdit("Import comments", Right::Annotate, [&] {
        for (const XmlTag& tag : tags) {
            AnnotSpec spec;
            const auto attr = [&](const char* key) {
                auto it = tag.attrs.find(key);
                return it == tag.attrs.end() ? std::string() : it->second;
            };
            const std::string subtype = attr("subtype");
            if (subtype == "highlight") spec.kind = AnnotKind::Highlight;
            else if (subtype == "underline") spec.kind = AnnotKind::Underline;
            else if (subtype == "squiggly") spec.kind = AnnotKind::Squiggly;
            else if (subtype == "strikeout" || subtype == "strikeOut") spec.kind = AnnotKind::StrikeOut;
            else if (subtype == "freetext") spec.kind = AnnotKind::FreeText;
            else if (subtype == "line") spec.kind = AnnotKind::Line;
            else if (subtype == "square") spec.kind = AnnotKind::Square;
            else if (subtype == "circle") spec.kind = AnnotKind::Circle;
            else if (subtype == "polygon") spec.kind = AnnotKind::Polygon;
            else if (subtype == "polyline") spec.kind = AnnotKind::PolyLine;
            else if (subtype == "ink") spec.kind = AnnotKind::Ink;
            else if (subtype == "stamp") spec.kind = AnnotKind::Stamp;
            else if (subtype == "caret") spec.kind = AnnotKind::Caret;
            else spec.kind = AnnotKind::Text;
            const std::string rectText = attr("rect");
            float vals[4] = { 0, 0, 24, 24 };
            {
                std::string copy = rectText;
                std::replace(copy.begin(), copy.end(), ',', ' ');
                std::istringstream iss(copy);
                iss >> vals[0] >> vals[1] >> vals[2] >> vals[3];
            }
            spec.x0 = vals[0]; spec.y0 = vals[1]; spec.x1 = vals[2]; spec.y1 = vals[3];
            spec.contents = tag.text;
            spec.author = attr("title");
            spec.subject = attr("subject");
            if (spec.x1 - spec.x0 < 8)
                spec.x1 = spec.x0 + 8;
            if (spec.y1 - spec.y0 < 8)
                spec.y1 = spec.y0 + 8;
            int page = 0;
            try {
                page = std::stoi(attr("page"));
            } catch (...) {
                page = 0;
            }
            if (page < 0 || page >= pageCount())
                continue;
            // Inline creation (nested inside this edit step): reuse addAnnotation's guts by
            // calling it - nested runEdit joins this step.
            addAnnotation(page, spec);
            ++added;
        }
    });
    return added;
}

std::string Document::annotationsSummaryText() const
{
    std::string out = "Comment summary\n\n";
    const std::vector<AnnotDetail> list = annotationDetails();
    if (list.empty())
        return out + "No comments.\n";
    int currentPage = -1;
    for (const AnnotDetail& d : list) {
        if (d.ref.page != currentPage) {
            currentPage = d.ref.page;
            out += "Page " + std::to_string(d.ref.page + 1) + "\n";
        }
        out += "  " + std::to_string(static_cast<int>(d.type));
        if (!d.author.empty())
            out += " by " + d.author;
        out += "\n";
        if (!d.contents.empty())
            out += "    " + d.contents + "\n";
    }
    return out;
}

// ============================================================================================
// Form fields (pdfcraft forms; build 28)
// ============================================================================================

namespace {

struct FieldRow {
    pdf_obj* field = nullptr;          // borrowed resolved field dict
    pdf_obj* widget = nullptr;         // borrowed resolved widget dict (maybe == field)
    std::string name, label, type, value;
    std::string defaultValue;
    int page = -1;
    int flags = 0;
    int maxLen = 0;
    std::vector<std::string> options;
    fz_rect rect = fz_empty_rect;
};

std::string objText(fz_context* ctx, pdf_obj* o)
{
    std::string s;
    guarded(ctx, [&](fz_context* c) {
        if (!o)
            return;
        if (pdf_is_string(c, o)) {
            const char* t = pdf_to_text_string(c, o);
            if (t)
                s = t;
        } else if (pdf_is_name(c, o)) {
            s = pdf_to_name(c, o);
        }
    });
    return s;
}

std::string fieldNameOf(fz_context* ctx, pdf_obj* field)
{
    std::string s;
    guarded(ctx, [&](fz_context* c) {
        if (pdf_obj* t = pdf_dict_get(c, field, PDF_NAME(T))) {
            const char* str = pdf_to_text_string(c, t);
            if (str)
                s = str;
        }
    });
    return s;
}

// Walks the field tree collecting rows (one per field, first widget's rect).
void collectFields(fz_context* ctx, pdf_obj* list, const std::string& prefix, int pageOfFirstWidgetHint,
                   std::vector<FieldRow>& rows)
{
    (void)pageOfFirstWidgetHint;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* arr = list ? pdf_resolve_indirect(c, list) : nullptr;
        if (!arr || !pdf_is_array(c, arr))
            return;
        const int n = pdf_array_len(c, arr);
        for (int i = 0; i < n; ++i) {
            pdf_obj* ref = pdf_array_get(c, arr, i);
            pdf_obj* field = pdf_resolve_indirect(c, ref);
            if (!field || !pdf_is_dict(c, field))
                continue;
            const std::string part = fieldNameOf(c, field);
            const std::string full = prefix.empty() ? part : (part.empty() ? prefix : prefix + "." + part);
            const std::string ft = objText(c, pdf_dict_get(c, field, PDF_NAME(FT)));
            // Widgets are the kids without their own /T chain; a field with no /FT inherits
            // its parent's, but for our forms every terminal field carries /FT.
            if (!ft.empty() || !pdf_dict_get(c, field, PDF_NAME(Kids))) {
                FieldRow row;
                row.field = field;
                row.widget = field;
                row.name = full;
                row.type = ft;
                row.label = objText(c, pdf_dict_get(c, field, PDF_NAME(TU)));
                row.value = objText(c, pdf_dict_get(c, field, PDF_NAME(V)));
                row.defaultValue = objText(c, pdf_dict_get(c, field, PDF_NAME(DV)));
                const int ff = pdf_dict_get_int(c, field, PDF_NAME(Ff));
                row.flags = ff;
                row.maxLen = pdf_dict_get_int(c, field, PDF_NAME(MaxLen));
                if (pdf_obj* opt = pdf_resolve_indirect(c, pdf_dict_get(c, field, PDF_NAME(Opt)))) {
                    if (pdf_is_array(c, opt)) {
                        const int m = pdf_array_len(c, opt);
                        for (int j = 0; j < m; ++j) {
                            pdf_obj* o = pdf_resolve_indirect(c, pdf_array_get(c, opt, j));
                            if (pdf_is_array(c, o) && pdf_array_len(c, o) >= 2)
                                row.options.push_back(objText(c, pdf_array_get(c, o, 0)));
                            else
                                row.options.push_back(objText(c, o));
                        }
                    }
                }
                // First widget: the field itself, or its first /Kids entry that is a widget.
                pdf_obj* widget = field;
                bool isWidget = pdf_dict_get(c, field, PDF_NAME(Rect)) != nullptr ||
                                pdf_dict_get(c, field, PDF_NAME(Subtype)) != nullptr;
                if (!isWidget) {
                    if (pdf_obj* kids = pdf_resolve_indirect(c, pdf_dict_get(c, field, PDF_NAME(Kids)))) {
                        if (pdf_is_array(c, kids) && pdf_array_len(c, kids) > 0) {
                            pdf_obj* first = pdf_resolve_indirect(c, pdf_array_get(c, kids, 0));
                            if (first && pdf_is_dict(c, first)) {
                                widget = first;
                                isWidget = true;
                            }
                        }
                    }
                }
                row.widget = widget;
                if (isWidget) {
                    if (pdf_obj* r = pdf_dict_get(c, widget, PDF_NAME(Rect))) {
                        fz_rect rr = pdf_to_rect(c, r);
                        row.rect = rr;
                    }
                    // The page holding this widget: match by the widget's /P (preferred) or by
                    // scanning pages' /Annots for the widget reference.
                    if (pdf_obj* pref = pdf_dict_get(c, widget, PDF_NAME(P))) {
                        (void)pref;  // resolved below by page scan
                    }
                }
                rows.push_back(std::move(row));
            }
            collectFields(c, pdf_dict_get(c, field, PDF_NAME(Kids)), full, pageOfFirstWidgetHint, rows);
        }
    });
}

// The index of the page whose /Annots contains widget object `widgetRef` (or whose resolved
// dict is `widget`), -1 when none does.
int pageOfWidget(fz_context* ctx, pdf_document* doc, pdf_obj* widget)
{
    int page = -1;
    guarded(ctx, [&](fz_context* c) {
        const int count = pdf_count_pages(c, doc);
        for (int p = 0; p < count && page < 0; ++p) {
            pdf_obj* pageObj = pdf_lookup_page_obj(c, doc, p);
            pdf_obj* pageDict = pageObj ? pdf_resolve_indirect(c, pageObj) : nullptr;
            pdf_obj* annots = pageDict ? pdf_resolve_indirect(c, pdf_dict_get(c, pageDict, PDF_NAME(Annots))) : nullptr;
            if (!annots || !pdf_is_array(c, annots))
                continue;
            const int n = pdf_array_len(c, annots);
            for (int i = 0; i < n; ++i) {
                pdf_obj* cand = pdf_resolve_indirect(c, pdf_array_get(c, annots, i));
                if (cand == widget) {
                    page = p;
                    break;
                }
            }
        }
    });
    return page;
}

std::vector<FieldRow> allFieldRows(fz_context* ctx, pdf_document* doc)
{
    std::vector<FieldRow> rows;
    collectFields(ctx, acroFormFields(ctx, doc), "", -1, rows);
    for (FieldRow& row : rows) {
        if (row.rect.x1 > row.rect.x0 || row.rect.y1 > row.rect.y0 || true) {
            // Page lookup is O(pages) per field; fine for the sizes of forms that exist.
            row.page = pageOfWidget(ctx, doc, row.widget);
        }
    }
    return rows;
}

Document::FieldKind kindOfType(const std::string& ft, int ff)
{
    if (ft == "Tx")
        return Document::FieldKind::Text;
    if (ft == "Btn") {
        if (ff & PDF_BTN_FIELD_IS_RADIO)
            return Document::FieldKind::Radio;
        if (ff & PDF_BTN_FIELD_IS_PUSHBUTTON)
            return Document::FieldKind::PushButton;
        return Document::FieldKind::CheckBox;
    }
    if (ft == "Ch")
        return (ff & PDF_CH_FIELD_IS_COMBO) ? Document::FieldKind::Combo : Document::FieldKind::ListBox;
    if (ft == "Sig")
        return Document::FieldKind::Signature;
    return Document::FieldKind::Text;
}

std::string typeOfKind(Document::FieldKind kind)
{
    switch (kind) {
    case Document::FieldKind::Text: return "Tx";
    case Document::FieldKind::CheckBox:
    case Document::FieldKind::Radio:
    case Document::FieldKind::PushButton: return "Btn";
    case Document::FieldKind::Combo:
    case Document::FieldKind::ListBox: return "Ch";
    case Document::FieldKind::Signature: return "Sig";
    case Document::FieldKind::Image: return "Tx";
    case Document::FieldKind::Date: return "Tx";
    }
    return "Tx";
}

void putTextObj(fz_context* ctx, pdf_document* doc, pdf_obj* dict, const char* key, const std::string& value)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* s = pdf_new_text_string(c, value.c_str());
        pdf_dict_put_drop(c, dict, pdf_new_name(c, key), s);
    });
}

} // namespace

namespace {

// Builds a field (+ its widget) the way MuPDF's own pdf_create_signature_widget does, for any
// kind: a widget dict on the page, a terminal field carrying /T (merged with the widget for
// single-widget fields), registered in the AcroForm /Fields array. Returns the final name.
std::string createFieldImpl(fz_context* ctx, pdf_document* doc, int pageIndex,
                            const std::array<float, 4>& rect, Document::FieldKind kind,
                            const std::string& wantedName, const std::vector<std::string>& options)
{
    const std::string name = uniqueFieldName(ctx, doc, wantedName);
    pdf_page* page = loadPageRaw(ctx, doc, pageIndex);
    mupdf::PageRef keep(ctx, &page->super);

    guarded(ctx, [&](fz_context* c) {
        pdf_obj* pageObj = page->obj;
        pdf_obj* widget = pdf_new_dict(c, doc, 1);
        pdf_dict_put_name(c, widget, PDF_NAME(Type), "Annot");
        pdf_dict_put_name(c, widget, PDF_NAME(Subtype), "Widget");
        pdf_dict_put_rect(c, widget, PDF_NAME(Rect), fz_make_rect(rect[0], rect[1], rect[2], rect[3]));
        pdf_dict_put(c, widget, PDF_NAME(P), pageObj);
        pdf_dict_put_int(c, widget, PDF_NAME(F), PDF_ANNOT_IS_PRINT);

        const std::string ft = typeOfKind(kind);
        int ff = 0;
        if (kind == Document::FieldKind::Combo)
            ff |= PDF_CH_FIELD_IS_COMBO;
        if (kind == Document::FieldKind::Radio)
            ff |= PDF_BTN_FIELD_IS_RADIO;
        if (kind == Document::FieldKind::PushButton)
            ff |= PDF_BTN_FIELD_IS_PUSHBUTTON;
        if (kind == Document::FieldKind::Text)
            ff |= PDF_TX_FIELD_IS_DO_NOT_SCROLL;
        pdf_dict_put_name(c, widget, PDF_NAME(FT), ft.c_str());
        pdf_dict_put_int(c, widget, PDF_NAME(Ff), ff);
        {
            pdf_obj* da = pdf_new_text_string(c, "/Helv 0 Tf 0 g");
            pdf_dict_put_drop(c, widget, PDF_NAME(DA), da);
        }
        putTextObj(c, doc, widget, "T", name);
        if (kind == Document::FieldKind::Date)
            putTextObj(c, doc, widget, "TU", "Date");

        if (kind == Document::FieldKind::CheckBox || kind == Document::FieldKind::Radio ||
            kind == Document::FieldKind::PushButton) {
            // /AP /N with an /Off and an on-state appearance (ZapfDingbats check or the option).
            std::string onName = (kind == Document::FieldKind::CheckBox) ? std::string("Yes") : std::string("OnState");
            if (kind == Document::FieldKind::CheckBox && !options.empty())
                onName = options[0];
            pdf_obj* ap = pdf_new_dict(c, doc, 3);
            pdf_dict_put_name(c, ap, PDF_NAME(N), (kind == Document::FieldKind::CheckBox) ? "Off" : "Off");
            pdf_dict_put_name(c, ap, pdf_new_name(c, onName.c_str()), onName.c_str());
            pdf_dict_put_drop(c, widget, PDF_NAME(AP), ap);
            if (kind == Document::FieldKind::CheckBox)
                putTextObj(c, doc, widget, "V", "Off");
        } else if (kind == Document::FieldKind::Combo || kind == Document::FieldKind::ListBox) {
            if (!options.empty()) {
                pdf_obj* opt = pdf_new_array(c, doc, static_cast<int>(options.size()));
                for (const std::string& o : options) {
                    pdf_obj* s = pdf_new_text_string(c, o.c_str());
                    pdf_array_push_drop(c, opt, s);
                }
                pdf_dict_put_drop(c, widget, PDF_NAME(Opt), opt);
                putTextObj(c, doc, widget, "V", options[0]);
            }
        } else if (kind == Document::FieldKind::Signature) {
            pdf_obj* lock = pdf_new_dict(c, doc, 1);
            pdf_dict_put(c, lock, pdf_new_name(c, "Perms"), pdf_new_name(c, "All"));
            pdf_dict_put_drop(c, widget, PDF_NAME(Lock), lock);
            pdf_dict_put_name(c, widget, PDF_NAME(Action), "All");
        }

        // Register: page /Annots gets the widget reference; AcroForm /Fields gets the field.
        pdf_obj* widgetRef = pdf_add_object(c, doc, widget);
        pdf_obj* annots = pdf_resolve_indirect(c, pdf_dict_get(c, pageObj, PDF_NAME(Annots)));
        if (!annots || !pdf_is_array(c, annots)) {
            pdf_obj* arr = pdf_new_array(c, doc, 1);
            pdf_dict_put_drop(c, pageObj, PDF_NAME(Annots), arr);
            annots = pdf_resolve_indirect(c, pdf_dict_get(c, pageObj, PDF_NAME(Annots)));
        }
        pdf_array_push(c, annots, widgetRef);

        pdf_obj* fields = ensureFieldsArray(c, doc);
        pdf_array_push(c, fields, widgetRef);
        pdf_drop_obj(c, widgetRef);
        pdf_drop_obj(c, widget);
    });
    return name;
}

} // namespace

std::vector<Document::FieldDetail> Document::fieldDetails() const
{
    std::vector<FieldDetail> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const std::vector<FieldRow> rows = allFieldRows(ctx, doc);
    for (const FieldRow& row : rows) {
        FieldDetail d;
        d.name = row.name;
        d.label = row.label;
        d.type = row.type;
        d.value = row.value;
        d.defaultValue = row.defaultValue;
        d.page = row.page;
        d.x0 = row.rect.x0; d.y0 = row.rect.y0; d.x1 = row.rect.x1; d.y1 = row.rect.y1;
        d.readOnly = (row.flags & PDF_FIELD_IS_READ_ONLY) != 0;
        d.required = (row.flags & PDF_FIELD_IS_REQUIRED) != 0;
        d.multiline = (row.flags & PDF_TX_FIELD_IS_MULTILINE) != 0;
        d.password = (row.flags & PDF_TX_FIELD_IS_PASSWORD) != 0;
        d.combo = (row.flags & PDF_CH_FIELD_IS_COMBO) != 0;
        d.radio = (row.flags & PDF_BTN_FIELD_IS_RADIO) != 0;
        d.multiSelect = (row.flags & PDF_CH_FIELD_IS_MULTI_SELECT) != 0;
        d.maxLen = row.maxLen;
        d.options = row.options;
        out.push_back(std::move(d));
    }
    return out;
}

Document::AnnotRef Document::fieldWidget(const std::string& name) const
{
    AnnotRef none{ -1, -1 };
    if (!isOpen())
        return none;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const std::vector<FieldRow> rows = allFieldRows(ctx, doc);
    for (const FieldRow& row : rows) {
        if (row.name != name)
            continue;
        if (row.page < 0)
            return none;
        pdf_page* page = loadPageRaw(ctx, doc, row.page);
        mupdf::PageRef keep(ctx, &page->super);
        int index = 0;
        for (pdf_annot* annot = nullptr;; ++index) {
            guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, page); });
            if (!annot)
                break;
            pdf_obj* obj = nullptr;
            guarded(ctx, [&](fz_context* c) { obj = pdf_annot_obj(c, annot); });
            if (obj && obj == row.widget)
                return AnnotRef{ row.page, index };
        }
        return none;
    }
    return none;
}

void Document::setFieldValue(const std::string& name, const std::string& value)
{
    checkOpenImpl(*m_impl);
    runEdit("Fill in field", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_obj* field = findFieldByName(ctx, doc, name);
        if (!field)
            fail("the field was not found");
        guarded(ctx, [&](fz_context* c) {
            pdf_set_field_value(c, doc, field, value.c_str(), 0);
        });
    });
}

void Document::setFieldValueAt(AnnotRef widget, const std::string& value)
{
    checkOpenImpl(*m_impl);
    runEdit("Fill in field", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, widget.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = annotAt(ctx, pg, widget.index);
        if (!annot)
            fail("the field was not found");
        guarded(ctx, [&](fz_context* c) {
            if (pdf_annot_type(c, annot) != PDF_ANNOT_WIDGET)
                fail("that annotation is not a field");
            const std::string ft = objText(c, pdf_dict_get(c, pdf_annot_obj(c, annot), PDF_NAME(FT)));
            if (ft == "Tx") {
                if (!pdf_set_text_field_value(c, annot, value.c_str()))
                    fail("the field rejected the value");
            } else if (ft == "Ch") {
                if (!pdf_set_choice_field_value(c, annot, value.c_str()))
                    fail("the field rejected the value");
            } else {
                pdf_obj* field = pdf_dict_get(c, pdf_annot_obj(c, annot), PDF_NAME(Parent));
                if (!field)
                    field = pdf_annot_obj(c, annot);
                pdf_set_field_value(c, doc, field, value.c_str(), 0);
            }
        });
    });
}

void Document::resetField(const std::string& name)
{
    checkOpenImpl(*m_impl);
    runEdit("Reset field", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_obj* field = findFieldByName(ctx, doc, name);
        if (!field)
            fail("the field was not found");
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* reset = pdf_new_array(c, doc, 1);
            pdf_array_push(c, reset, field);
            pdf_reset_form(c, doc, reset, 0);
            pdf_drop_obj(c, reset);
        });
    });
}

void Document::clearForm()
{
    checkOpenImpl(*m_impl);
    runEdit("Clear form", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        guarded(ctx, [&](fz_context* c) { pdf_reset_form(c, doc, nullptr, 0); });
    });
}

void Document::setFieldReadOnly(const std::string& name, bool readOnly)
{
    checkOpenImpl(*m_impl);
    runEdit(readOnly ? "Make field read only" : "Make field editable", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_obj* field = findFieldByName(ctx, doc, name);
        if (!field)
            fail("the field was not found");
        guarded(ctx, [&](fz_context* c) {
            int ff = pdf_dict_get_int(c, field, PDF_NAME(Ff));
            if (readOnly) ff |= PDF_FIELD_IS_READ_ONLY; else ff &= ~PDF_FIELD_IS_READ_ONLY;
            pdf_dict_put_int(c, field, PDF_NAME(Ff), ff);
        });
    });
}

void Document::setFieldRequired(const std::string& name, bool required)
{
    checkOpenImpl(*m_impl);
    runEdit(required ? "Make field required" : "Make field optional", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_obj* field = findFieldByName(ctx, doc, name);
        if (!field)
            fail("the field was not found");
        guarded(ctx, [&](fz_context* c) {
            int ff = pdf_dict_get_int(c, field, PDF_NAME(Ff));
            if (required) ff |= PDF_FIELD_IS_REQUIRED; else ff &= ~PDF_FIELD_IS_REQUIRED;
            pdf_dict_put_int(c, field, PDF_NAME(Ff), ff);
        });
    });
}

void Document::setFieldLabel(const std::string& name, const std::string& label)
{
    checkOpenImpl(*m_impl);
    runEdit("Rename field label", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_obj* field = findFieldByName(ctx, doc, name);
        if (!field)
            fail("the field was not found");
        guarded(ctx, [&](fz_context* c) {
            if (label.empty())
                pdf_dict_del(c, field, PDF_NAME(TU));
            else {
                pdf_obj* s = pdf_new_text_string(c, label.c_str());
                pdf_dict_put_drop(c, field, PDF_NAME(TU), s);
            }
        });
    });
}

void Document::renameField(const std::string& name, const std::string& newName)
{
    checkOpenImpl(*m_impl);
    runEdit("Rename field", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_obj* field = findFieldByName(ctx, doc, name);
        if (!field)
            fail("the field was not found");
        const std::string unique = uniqueFieldName(ctx, doc, newName);
        guarded(ctx, [&](fz_context* c) { putTextObj(c, doc, field, "T", unique); });
    });
}

std::string Document::addField(int page, const std::array<float, 4>& rect, Document::FieldKind kind,
                               const std::string& name, const std::vector<std::string>& options)
{
    checkOpenImpl(*m_impl);
    std::string finalName;
    runEdit("Add field", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        finalName = createFieldImpl(ctx, doc, page, rect, kind, name, options);
    });
    return finalName;
}

int Document::detectFormFields()
{
    checkOpenImpl(*m_impl);
    // Collect candidates first (reads), then create inside one edit step.
    const int count = pageCount();
    struct Cand { int page; std::array<float, 4> rect; std::string label; };
    std::vector<Cand> cands;
    for (int p = 0; p < count; ++p) {
        const std::shared_ptr<const text::PageText> layer = textLayer(p);
        if (!layer || layer->empty())
            continue;
        const text::PageText& pt = *layer;
        const size_t glyphs = pt.size();
        for (size_t g = 0; g < glyphs; ++g) {
            // A labelled blank: "...label... ____" at a line end.
            if (g + 4 <= glyphs) {
                bool underscores = true;
                for (size_t k = 0; k < 4; ++k)
                    if (pt.glyphs[g + k].text != "_") underscores = false;
                if (underscores && g > 0) {
                    (void)g;
                    // The blank starts at glyph g's x; the field spans to the line's right edge.
                    const float x0 = pt.glyphs[g].x0;
                    float x1 = x0;
                    for (size_t k = g; k < glyphs && pt.glyphs[k].text == "_"; ++k)
                        x1 = pt.glyphs[k].x1;
                    if (x1 - x0 >= 24) {
                        const float y0 = pt.glyphs[g].y0;
                        const float y1 = pt.glyphs[g].y1;
                        // Label = words before the blank on this line.
                        std::string label;
                        for (size_t k = g; k-- > 0;) {
                            if (pt.lineOf[k] != pt.lineOf[g])
                                break;
                            if (pt.glyphs[k].text != " " && pt.glyphs[k].text != ":") {
                                label = pt.glyphs[k].text + label;
                                if (label.size() > 40)
                                    break;
                            } else if (!label.empty()) {
                                break;
                            }
                        }
                        cands.push_back(Cand{ p, { x0, y0, x1, std::max(y1, y0 + 14.0f) }, label });
                    }
                }
            }
        }
    }
    if (cands.empty())
        return 0;
    int created = 0;
    runEdit("Detect form fields", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        // Skip candidates that already overlap an existing field widget.
        const std::vector<FieldRow> existing = allFieldRows(ctx, doc);
        for (const Cand& cand : cands) {
            bool overlap = false;
            for (const FieldRow& row : existing) {
                if (row.page != cand.page)
                    continue;
                const float ix0 = std::max(row.rect.x0, cand.rect[0]);
                const float ix1 = std::min(row.rect.x1, cand.rect[2]);
                const float iy0 = std::max(row.rect.y0, cand.rect[1]);
                const float iy1 = std::min(row.rect.y1, cand.rect[3]);
                if (ix1 > ix0 && iy1 > iy0) { overlap = true; break; }
            }
            if (overlap)
                continue;
            std::string name = cand.label.empty() ? std::string("Field") : cand.label;
            for (char& ch : name)
                if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_' && ch != '.')
                    ch = '_';
            createFieldImpl(ctx, doc, cand.page, cand.rect, Document::FieldKind::Text, name, {});
            ++created;
        }
    });
    return created;
}

std::vector<std::string> Document::tabOrder(int page, Document::TabOrderMode mode)
{
    std::vector<std::string> out;
    if (!isOpen() || page < 0 || page >= pageCount())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const std::vector<FieldRow> rows = allFieldRows(ctx, doc);
    struct Item { std::string name; float x0, y0, x1, y1; };
    std::vector<Item> items;
    for (const FieldRow& row : rows)
        if (row.page == page)
            items.push_back(Item{ row.name, row.rect.x0, row.rect.y0, row.rect.x1, row.rect.y1 });
    if (mode == Document::TabOrderMode::Row) {
        std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
            const float rowA = std::floor(a.y0 / 12.0f);
            const float rowB = std::floor(b.y0 / 12.0f);
            if (rowA != rowB) return rowA < rowB;
            return a.x0 < b.x0;
        });
    } else if (mode == Document::TabOrderMode::Column) {
        std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
            const float colA = std::floor(a.x0 / 60.0f);
            const float colB = std::floor(b.x0 / 60.0f);
            if (colA != colB) return colA < colB;
            return a.y0 < b.y0;
        });
    }
    // Structure order: the field-tree order, which is the collection order already.
    for (const Item& item : items)
        out.push_back(item.name);
    return out;
}

void Document::setTabOrder(int page, const std::vector<std::string>& namesInOrder)
{
    checkOpenImpl(*m_impl);
    runEdit("Set tab order", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, page);
        mupdf::PageRef keep(ctx, &pg->super);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* pageObj = pdf_resolve_indirect(c, pg->obj);
            // Reorder the page's widget annots to the given order (unknown names last).
            pdf_obj* annots = pdf_resolve_indirect(c, pdf_dict_get(c, pageObj, PDF_NAME(Annots)));
            if (!annots || !pdf_is_array(c, annots))
                return;
            const int n = pdf_array_len(c, annots);
            std::vector<pdf_obj*> all;
            for (int i = 0; i < n; ++i)
                all.push_back(pdf_array_get(c, annots, i));
            std::vector<pdf_obj*> ordered;
            std::vector<bool> used(static_cast<size_t>(n), false);
            for (const std::string& want : namesInOrder) {
                for (int i = 0; i < n; ++i) {
                    if (used[static_cast<size_t>(i)])
                        continue;
                    pdf_obj* w = pdf_resolve_indirect(c, all[static_cast<size_t>(i)]);
                    if (!w)
                        continue;
                    // Field name: /T on the widget, else on its /Parent chain.
                    std::string nm;
                    pdf_obj* cur = w;
                    for (int depth = 0; depth < 6 && cur; ++depth) {
                        if (pdf_obj* t = pdf_dict_get(c, cur, PDF_NAME(T))) {
                            const char* s = pdf_to_text_string(c, t);
                            if (s) { nm = s; break; }
                        }
                        cur = pdf_dict_get(c, cur, PDF_NAME(Parent));
                    }
                    if (nm == want) {
                        ordered.push_back(all[static_cast<size_t>(i)]);
                        used[static_cast<size_t>(i)] = true;
                        break;
                    }
                }
            }
            for (int i = 0; i < n; ++i)
                if (!used[static_cast<size_t>(i)])
                    ordered.push_back(all[static_cast<size_t>(i)]);
            pdf_obj* fresh = pdf_new_array(c, doc, static_cast<int>(ordered.size()));
            for (pdf_obj* o : ordered)
                pdf_array_push(c, fresh, o);
            pdf_dict_put_drop(c, pageObj, PDF_NAME(Annots), fresh);
        });
    });
}

std::vector<std::string> Document::calculationOrder() const
{
    std::vector<std::string> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        pdf_obj* form = root ? pdf_dict_get(c, root, PDF_NAME(AcroForm)) : nullptr;
        pdf_obj* co = form ? pdf_resolve_indirect(c, pdf_dict_get(c, pdf_resolve_indirect(c, form), PDF_NAME(CO))) : nullptr;
        if (!co || !pdf_is_array(c, co))
            return;
        const int n = pdf_array_len(c, co);
        for (int i = 0; i < n; ++i) {
            pdf_obj* field = pdf_resolve_indirect(c, pdf_array_get(c, co, i));
            if (!field)
                continue;
            // Full name via the /Parent chain.
            std::vector<std::string> parts;
            pdf_obj* cur = field;
            for (int depth = 0; depth < 16 && cur; ++depth) {
                if (pdf_obj* t = pdf_dict_get(c, cur, PDF_NAME(T))) {
                    const char* s = pdf_to_text_string(c, t);
                    if (s && *s)
                        parts.push_back(s);
                }
                cur = pdf_dict_get(c, cur, PDF_NAME(Parent));
            }
            std::reverse(parts.begin(), parts.end());
            std::string full;
            for (size_t k = 0; k < parts.size(); ++k) {
                if (k)
                    full += ".";
                full += parts[k];
            }
            out.push_back(full);
        }
    });
    return out;
}

void Document::setCalculationOrder(const std::vector<std::string>& names)
{
    checkOpenImpl(*m_impl);
    runEdit("Set calculation order", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
            if (!root)
                return;
            pdf_obj* formRef = pdf_dict_get(c, root, PDF_NAME(AcroForm));
            pdf_obj* form = formRef ? pdf_resolve_indirect(c, formRef) : nullptr;
            if (!form) {
                pdf_obj* nd = pdf_new_dict(c, doc, 1);
                pdf_dict_put_drop(c, root, PDF_NAME(AcroForm), nd);
                form = pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(AcroForm)));
            }
            pdf_obj* co = pdf_new_array(c, doc, static_cast<int>(names.size()));
            for (const std::string& nm : names) {
                if (pdf_obj* field = findFieldByName(c, doc, nm))
                    pdf_array_push(c, co, field);
            }
            pdf_dict_put_drop(c, form, PDF_NAME(CO), co);
        });
    });
}

std::string Document::exportFormData(const std::string& format) const
{
    const std::vector<FieldDetail> fields = fieldDetails();
    if (format == "csv" || format == "tsv") {
        const char sep = format == "csv" ? ',' : '\t';
        std::string out = "name,value\n";
        for (const FieldDetail& f : fields) {
            out += f.name;
            out += sep;
            out += f.value;
            out += '\n';
        }
        return out;
    }
    if (format == "xml") {
        std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<xfdf xmlns=\"http://ns.adobe.com/xdf/\" xml:space=\"preserve\">\n<fields>\n";
        for (const FieldDetail& f : fields)
            out += "  <field name=\"" + xmlEscapeText(f.name) + "\">" + xmlEscapeText(f.value) + "</field>\n";
        out += "</fields>\n</xfdf>\n";
        return out;
    }
    // xfdf and fdf share the same body in practice (pdfcraft writes one XFDF dialect).
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<xfdf xmlns=\"http://ns.adobe.com/xfdf/\" xml:space=\"preserve\">\n<fields>\n";
    for (const FieldDetail& f : fields)
        out += "  <field name=\"" + xmlEscapeText(f.name) + "\">" + xmlEscapeText(f.value) + "</field>\n";
    out += "</fields>\n</xfdf>\n";
    return out;
}

int Document::importFormData(const std::vector<uint8_t>& bytes)
{
    if (bytes.empty())
        fail("the form data is empty");
    const std::string text(bytes.begin(), bytes.end());
    std::map<std::string, std::string> values;
    if (text.find("<field") != std::string::npos || text.find("<xfdf") != std::string::npos ||
        text.find("<fdf") != std::string::npos) {
        for (const XmlTag& tag : xmlTags(text, "field")) {
            auto it = tag.attrs.find("name");
            if (it != tag.attrs.end())
                values[it->second] = tag.text;
        }
        // FDF also carries <value> children; xmlTags keeps the raw inner text, which for
        // <field name="x"><value>y</value></field> is markup - strip tags from that.
        for (auto& kv : values) {
            std::string& v = kv.second;
            if (v.find('<') != std::string::npos) {
                std::string cleaned;
                bool inTag = false;
                for (char ch : v) {
                    if (ch == '<') inTag = true;
                    else if (ch == '>') inTag = false;
                    else if (!inTag) cleaned.push_back(ch);
                }
                v = cleaned;
            }
        }
    } else {
        values = parseFlatData(text);
    }
    if (values.empty())
        fail("no field values were found");
    int applied = 0;
    checkOpenImpl(*m_impl);
    runEdit("Import form data", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        for (const auto& kv : values) {
            pdf_obj* field = findFieldByName(ctx, doc, kv.first);
            if (!field)
                continue;
            guarded(ctx, [&](fz_context* c) {
                pdf_set_field_value(c, doc, field, kv.second.c_str(), 0);
            });
            ++applied;
        }
    });
    return applied;
}

void Document::setTabOrderFromMode(int page, TabOrderMode mode)
{
    setTabOrder(page, tabOrder(page, mode));
}

} // namespace pdfbin
