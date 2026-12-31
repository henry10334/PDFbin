// Redact, sign, Fill & Sign, OCR and measure (pdfcraft redact / audit / sign / ocr / measure;
// build 28, milestone M4 engine).
//
// Redaction: marks are ordinary Redact annotations (addAnnotation, AnnotKind::RedactMark);
// applying them is MuPDF's content-stream redaction (pdf_redact_page), which removes the text,
// images and line art under each mark and deletes the mark itself. Sanitize strips JavaScript,
// actions and embedded files; the hidden-information sweep additionally clears metadata,
// thumbnails and hidden annotations. The faux-redaction audit renders each page and flags text
// lines almost entirely covered by black fill that no redaction mark explains (pdfcraft audit).
//
// Signing: signature fields and signing go through MuPDF (pdf_create_signature_widget,
// pdf_sign_signature) with the OpenSSL PKCS#7 helper (pkcs7_openssl_*). Builds without
// HAVE_LIBCRYPTO get the stubs that throw "No OpenSSL support."; signingSupported() probes for
// exactly that and signField turns it into an actionable message.
//
// OCR: MuPDF's Tesseract-backed pdfocr writer (needs <lang>.traineddata on disk). Measure:
// PolyLine/Polygon annotations carrying a /Measure dictionary sized by PDFbin's own ratio.
#include "engine/organize.h"
#include "engine/pagewrite.h"
extern "C" {
#include "mupdf/helpers/pkcs7-openssl.h"
}
// Direct libtesseract OCR (build 35) declares only the C-API surface it uses, here,
// instead of including <tesseract/capi.h>: that header pulls in baseapi.h, which needs
// the build-generated tesseract/version.h - not present in the vendored source tree.
// The C ABI is stable, and libtesseract.lib is already linked (for MuPDF's pdfocr).
struct TessBaseAPI;
struct TessResultIterator;
struct TessPageIterator;
enum TessPageSegMode {
    PSM_OSD_ONLY = 0, PSM_AUTO_OSD = 1, PSM_AUTO_ONLY = 2, PSM_AUTO = 3, PSM_SINGLE_COLUMN = 4,
    PSM_SINGLE_BLOCK_VERT_TEXT = 5, PSM_SINGLE_BLOCK = 6, PSM_SINGLE_LINE = 7, PSM_SINGLE_WORD = 8,
    PSM_CIRCLE_WORD = 9, PSM_SINGLE_CHAR = 10, PSM_SPARSE_TEXT = 11, PSM_SPARSE_TEXT_OSD = 12, PSM_RAW_LINE = 13,
};
enum TessPageIteratorLevel { RIL_BLOCK = 0, RIL_PARA = 1, RIL_TEXTLINE = 2, RIL_WORD = 3, RIL_SYMBOL = 4 };
extern "C" {
TessBaseAPI* TessBaseAPICreate();
void TessBaseAPIDelete(TessBaseAPI* handle);
int TessBaseAPIInit3(TessBaseAPI* handle, const char* datapath, const char* language);
void TessBaseAPIEnd(TessBaseAPI* handle);
void TessBaseAPISetImage(TessBaseAPI* handle, const unsigned char* imagedata, int width, int height,
                         int bytes_per_pixel, int bytes_per_line);
void TessBaseAPISetSourceResolution(TessBaseAPI* handle, int ppi);
void TessBaseAPISetPageSegMode(TessBaseAPI* handle, TessPageSegMode mode);
TessResultIterator* TessBaseAPIGetIterator(TessBaseAPI* handle);
void TessResultIteratorDelete(TessResultIterator* handle);
void TessPageIteratorBegin(TessPageIterator* handle);
int TessPageIteratorNext(TessPageIterator* handle, TessPageIteratorLevel level);
int TessPageIteratorBoundingBox(const TessPageIterator* handle, TessPageIteratorLevel level,
                                int* left, int* top, int* right, int* bottom);
char* TessResultIteratorGetUTF8Text(const TessResultIterator* handle, TessPageIteratorLevel level);
float TessResultIteratorConfidence(const TessResultIterator* handle, TessPageIteratorLevel level);
void TessDeleteText(char* text);
}
#include "util.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <map>
#include <set>

namespace pdfbin {

using mupdf::guarded;
using pagewrite::annotAt;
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

// The fully-qualified /T name of a field/widget dict, walking /Parent ("" when unnamed).
std::string fieldChainName(fz_context* ctx, pdf_obj* obj)
{
    std::vector<std::string> parts;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* cur = obj;
        for (int depth = 0; depth < 16 && cur; ++depth) {
            cur = pdf_resolve_indirect(c, cur);
            if (!cur)
                break;
            if (pdf_obj* t = pdf_dict_get(c, cur, PDF_NAME(T))) {
                const char* s = pdf_to_text_string(c, t);
                if (s && *s)
                    parts.push_back(s);
            }
            cur = pdf_dict_get(c, cur, PDF_NAME(Parent));
        }
    });
    std::reverse(parts.begin(), parts.end());
    std::string full;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i)
            full += ".";
        full += parts[i];
    }
    return full;
}

struct SigRow {
    std::string name;
    int page = -1;
    int index = -1;          // pdf_first_annot order
    pdf_obj* field = nullptr;  // resolved field dict (borrowed, valid while page loaded)
    pdf_obj* widget = nullptr; // resolved widget dict (borrowed)
};

// Every signature field's first widget, in document order (pages loaded one at a time by the
// callback so nothing borrows across the walk).
template <typename Fn>
void forEachSigWidget(fz_context* ctx, pdf_document* doc, Fn&& fn)
{
    const int count = pdf_count_pages(ctx, doc);
    for (int p = 0; p < count; ++p) {
        pdf_page* page = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &page->super);
        int index = 0;
        for (pdf_annot* annot = nullptr;; ++index) {
            guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, page); });
            if (!annot)
                break;
            enum pdf_annot_type t = PDF_ANNOT_TEXT;
            guarded(ctx, [&](fz_context* c) { t = pdf_annot_type(c, annot); });
            if (t != PDF_ANNOT_WIDGET)
                continue;
            SigRow row;
            row.page = p;
            row.index = index;
            bool isSig = false;
            guarded(ctx, [&](fz_context* c) {
                row.widget = pdf_resolve_indirect(c, pdf_annot_obj(c, annot));
                row.field = row.widget;
                // The field dict is the widget itself (merged) or its /Parent.
                std::string ft = objText(c, pdf_dict_get(c, row.widget, PDF_NAME(FT)));
                pdf_obj* parent = pdf_resolve_indirect(c, pdf_dict_get(c, row.widget, PDF_NAME(Parent)));
                if (ft.empty() && parent) {
                    ft = objText(c, pdf_dict_get(c, parent, PDF_NAME(FT)));
                    if (ft == "Sig")
                        row.field = parent;
                }
                isSig = ft == "Sig";
                row.name = fieldChainName(c, row.field);
            });
            if (isSig)
                fn(row, annot);
        }
    }
}

// Parses a PDF date ("D:20261225103000Z", "D:... +02'00'") to epoch seconds (UTC). 0 on failure.
int64_t parsePdfDate(const std::string& s)
{
    const size_t colon = s.find(':');
    const std::string d = colon == std::string::npos ? s : s.substr(colon + 1);
    auto digits = [&](size_t at, size_t len, int fallback) {
        if (at + len > d.size())
            return fallback;
        int v = 0;
        for (size_t i = at; i < at + len; ++i) {
            if (!std::isdigit(static_cast<unsigned char>(d[i])))
                return fallback;
            v = v * 10 + (d[i] - '0');
        }
        return v;
    };
    const int year = digits(0, 4, 1970);
    const int month = digits(4, 2, 1);
    const int day = digits(6, 2, 1);
    const int hour = digits(8, 2, 0);
    const int min = digits(10, 2, 0);
    const int sec = digits(12, 2, 0);
    // Days since epoch (Howard Hinnant's civil algorithm).
    const int y = month <= 2 ? year - 1 : year;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t days = static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
    int64_t epoch = days * 86400 + hour * 3600 + min * 60 + sec;
    // Time zone offset (+HH'mm' / -HH'mm'): epoch is local; shift to UTC.
    const size_t z = d.find('+');
    const size_t zm = d.find('-');
    const size_t at = z != std::string::npos ? z : zm;
    if (at != std::string::npos && at + 3 <= d.size()) {
        const int sign = d[at] == '+' ? 1 : -1;
        const int zh = digits(at + 1, 2, 0);
        const int zmin = at + 5 <= d.size() ? digits(at + 4, 2, 0) : 0;
        epoch -= sign * (zh * 3600 + zmin * 60);
    }
    return epoch;
}

std::string formatMeasure(double value, const std::string& unit)
{
    char buf[96];
    std::snprintf(buf, sizeof buf, "%.2f", value);
    std::string s = buf;
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0')
            s.pop_back();
        if (!s.empty() && s.back() == '.')
            s.pop_back();
    }
    return unit.empty() ? s : s + " " + unit;
}

// Does a MuPDF exception carry the "no OpenSSL" stub message?
bool isOpenSslStub(const mupdf::Error& e)
{
    return std::string(e.what()).find("OpenSSL") != std::string::npos;
}

// Grayscale + contrast stretch of a pixmap (owned result; the input is not touched).
fz_pixmap* enhancePixmap(fz_context* ctx, fz_pixmap* src)
{
    fz_pixmap* gray = nullptr;
    guarded(ctx, [&](fz_context* c) {
        bool isGray = src->colorspace && fz_colorspace_is_gray(c, src->colorspace);
        gray = isGray ? fz_keep_pixmap(c, src)
                      : fz_convert_pixmap(c, src, fz_device_gray(c), fz_device_gray(c), nullptr,
                                          fz_default_color_params, 0);
    });
    mupdf::PixmapRef owner(ctx, gray);
    guarded(ctx, [&](fz_context* c) {
        const int comps = gray->alpha ? gray->n - 1 : gray->n;
        if (comps < 1 || !gray->samples)
            return;
        int lo = 255, hi = 0;
        for (int y = 0; y < gray->h; ++y) {
            const uint8_t* row = gray->samples + static_cast<size_t>(y) * gray->stride;
            for (int x = 0; x < gray->w; ++x) {
                const int v = row[static_cast<size_t>(x) * gray->n];
                if (v < lo) lo = v;
                if (v > hi) hi = v;
            }
        }
        if (hi <= lo)
            return;
        const int range = hi - lo;
        for (int y = 0; y < gray->h; ++y) {
            uint8_t* row = gray->samples + static_cast<size_t>(y) * gray->stride;
            for (int x = 0; x < gray->w; ++x) {
                uint8_t& v = row[static_cast<size_t>(x) * gray->n];
                v = static_cast<uint8_t>((static_cast<int>(v) - lo) * 255 / range);
            }
        }
    });
    return fz_keep_pixmap(ctx, gray);
}

struct PageBuild {
    fz_device* dev = nullptr;
    pdf_obj* resources = nullptr;
    fz_buffer* contents = nullptr;
};

void buildImagePageFromPixmap(fz_context* ctx, pdf_document* doc, fz_pixmap* pix, float pw, float ph)
{
    fz_image* img = nullptr;
    guarded(ctx, [&](fz_context* c) { img = fz_new_image_from_pixmap(c, pix, nullptr); });
    mupdf::Owner<fz_image, fz_drop_image> image(ctx, img);
    PageBuild build;
    const fz_rect mediabox = fz_make_rect(0, 0, pw, ph);
    guarded(ctx, [&](fz_context* c) {
        build.dev = pdf_page_write(c, doc, mediabox, &build.resources, &build.contents);
    });
    guarded(ctx, [&](fz_context* c) {
        fz_fill_image(c, build.dev, img, fz_scale(pw, ph), 1.0f, fz_default_color_params);
        fz_close_device(c, build.dev);
        fz_drop_device(c, build.dev);
        pdf_obj* page = pdf_add_page(c, doc, mediabox, 0, build.resources, build.contents);
        pdf_insert_page(c, doc, -1, page);
        pdf_drop_obj(c, page);
        pdf_drop_obj(c, build.resources);
        fz_drop_buffer(c, build.contents);
    });
}

std::string todayText()
{
    const std::time_t now = std::time(nullptr);
    std::tm tmv{};
#if defined(_WIN32)
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    char buf[64];
    if (std::strftime(buf, sizeof buf, "%d %b %Y", &tmv) == 0)
        return "Today";
    return buf;
}

// Shared JavaScript/action/embedded-file stripping (sanitize + hidden-information sweep).
void stripScriptsAndActions(fz_context* ctx, pdf_document* doc)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
        if (!root)
            return;
        pdf_dict_del(c, root, pdf_new_name(c, "OpenAction"));
        pdf_dict_del(c, root, PDF_NAME(AA));
        pdf_dict_del(c, root, PDF_NAME(EmbeddedFiles));
        if (pdf_obj* names = pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(Names)))) {
            pdf_dict_del(c, names, PDF_NAME(JavaScript));
            pdf_dict_del(c, names, PDF_NAME(EmbeddedFiles));
        }
    });
    const int count = pdf_count_pages(ctx, doc);
    for (int p = 0; p < count; ++p) {
        pdf_page* page = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &page->super);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* pageObj = pdf_resolve_indirect(c, page->obj);
            if (pageObj)
                pdf_dict_del(c, pageObj, PDF_NAME(AA));
            for (pdf_annot* annot = pdf_first_annot(c, page); annot; annot = pdf_next_annot(c, annot)) {
                pdf_obj* o = pdf_resolve_indirect(c, pdf_annot_obj(c, annot));
                if (!o)
                    continue;
                pdf_dict_del(c, o, PDF_NAME(A));
                pdf_dict_del(c, o, PDF_NAME(AA));
                if (pdf_obj* parent = pdf_resolve_indirect(c, pdf_dict_get(c, o, PDF_NAME(Parent)))) {
                    pdf_dict_del(c, parent, PDF_NAME(AA));
                }
            }
        });
    }
}

bool isRedactAnnot(fz_context* ctx, pdf_annot* annot)
{
    bool red = false;
    guarded(ctx, [&](fz_context* c) {
        red = pdf_annot_type(c, annot) == PDF_ANNOT_REDACT;
    });
    return red;
}

} // namespace

// ============================================================================================
// Redaction (pdfcraft redact / audit)
// ============================================================================================

int Document::applyRedactions(const RedactOptions& options)
{
    checkOpenImpl(*m_impl);
    int applied = 0;
    runEdit("Apply redactions", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_redact_options opts{};
        opts.black_boxes = options.blackBoxes ? 1 : 0;
        opts.image_method = options.imageMethod == 0 ? PDF_REDACT_IMAGE_NONE
                          : options.imageMethod == 2 ? PDF_REDACT_IMAGE_REMOVE
                                                     : PDF_REDACT_IMAGE_PIXELS;
        opts.line_art = options.lineArt == 0 ? PDF_REDACT_LINE_ART_NONE : PDF_REDACT_LINE_ART_REMOVE_IF_TOUCHED;
        opts.text = options.removeText ? PDF_REDACT_TEXT_REMOVE : PDF_REDACT_TEXT_NONE;
        const int count = pageCount();
        for (int p = 0; p < count; ++p) {
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            int marks = 0;
            for (pdf_annot* annot = nullptr;;) {
                guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
                if (!annot)
                    break;
                if (isRedactAnnot(ctx, annot))
                    ++marks;
            }
            if (!marks)
                continue;
            bool done = false;
            guarded(ctx, [&](fz_context* c) { done = pdf_redact_page(c, doc, pg, &opts) != 0; });
            if (done)
                applied += marks;
        }
    });
    return applied;
}

void Document::clearRedactionMarks()
{
    checkOpenImpl(*m_impl);
    runEdit("Clear redaction marks", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        const int count = pageCount();
        for (int p = 0; p < count; ++p) {
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            for (;;) {
                pdf_annot* target = nullptr;
                for (pdf_annot* annot = nullptr;;) {
                    guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
                    if (!annot)
                        break;
                    if (isRedactAnnot(ctx, annot)) {
                        target = annot;
                        break;
                    }
                }
                if (!target)
                    break;
                guarded(ctx, [&](fz_context* c) { pdf_delete_annot(c, pg, target); });
            }
        }
    });
}

int Document::markRedactionsForText(const std::string& needle, bool caseSensitive, int maxPages)
{
    checkOpenImpl(*m_impl);
    if (needle.empty())
        return 0;
    int total = 0;
    const int count = pageCount();
    const int limit = maxPages < 0 ? count : std::min(count, maxPages);
    runEdit("Mark redactions", Right::Annotate, [&] {
        for (int p = 0; p < limit; ++p) {
            const std::vector<SearchHit> hits = search(p, needle, caseSensitive, false);
            for (const SearchHit& hit : hits) {
                AnnotSpec spec;
                spec.kind = AnnotKind::RedactMark;
                spec.x0 = hit.x0; spec.y0 = hit.y0; spec.x1 = hit.x1; spec.y1 = hit.y1;
                spec.color[0] = spec.color[1] = spec.color[2] = 0.0f;
                addAnnotation(p, spec);
                ++total;
            }
        }
    });
    return total;
}

void Document::sanitizeDocument()
{
    checkOpenImpl(*m_impl);
    runEdit("Sanitize document", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        stripScriptsAndActions(ctx, doc);
    });
}

void Document::removeHiddenInformation()
{
    checkOpenImpl(*m_impl);
    runEdit("Remove hidden information", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        stripScriptsAndActions(ctx, doc);
        guarded(ctx, [&](fz_context* c) {
            // Document information and XMP.
            const char* keys[] = { "Title", "Author", "Subject", "Keywords", "Creator", "Producer",
                                   "CreationDate", "ModDate" };
            for (const char* key : keys)
                organize::setInfoEntry(c, doc, key, "");
            pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
            if (root) {
                pdf_dict_del(c, root, PDF_NAME(Metadata));
                pdf_dict_del(c, root, PDF_NAME(PieceInfo));
            }
        });
        const int count = pageCount();
        for (int p = 0; p < count; ++p) {
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* pageObj = pdf_resolve_indirect(c, pg->obj);
                if (pageObj)
                    pdf_dict_del(c, pageObj, PDF_NAME(Thumb));
            });
            for (;;) {
                pdf_annot* target = nullptr;
                for (pdf_annot* annot = nullptr;;) {
                    guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
                    if (!annot)
                        break;
                    bool hidden = false;
                    guarded(ctx, [&](fz_context* c) { hidden = (pdf_annot_flags(c, annot) & PDF_ANNOT_IS_HIDDEN) != 0; });
                    if (hidden) {
                        target = annot;
                        break;
                    }
                }
                if (!target)
                    break;
                guarded(ctx, [&](fz_context* c) { pdf_delete_annot(c, pg, target); });
            }
        }
    });
}

std::vector<Document::FauxRedaction> Document::auditFauxRedactions() const
{
    std::vector<FauxRedaction> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        const auto layer = textLayer(p);
        if (!layer || layer->empty())
            continue;
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        std::vector<fz_rect> legit;
        for (pdf_annot* annot = nullptr;;) {
            guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
            if (!annot)
                break;
            if (isRedactAnnot(ctx, annot)) {
                fz_rect r = fz_empty_rect;
                guarded(ctx, [&](fz_context* c) { r = pdf_annot_rect(c, annot); });
                legit.push_back(r);
            }
        }
        const PageBitmap bmp = renderPage(p, 1.0, false);
        if (bmp.empty() || bmp.stride <= 0)
            continue;
        const fz_rect bounds = pagewrite::pageDisplayRect(ctx, pg);
        // One bounding box per text line, in displayed points.
        std::map<uint32_t, std::array<float, 4>> lines;
        for (size_t i = 0; i < layer->glyphs.size(); ++i) {
            const auto& g = layer->glyphs[i];
            auto& box = lines[layer->lineOf[i]];
            if (i == 0 || box[2] <= box[0]) {
                box = { g.x0, g.y0, g.x1, g.y1 };
            } else {
                box[0] = std::min(box[0], g.x0);
                box[1] = std::min(box[1], g.y0);
                box[2] = std::max(box[2], g.x1);
                box[3] = std::max(box[3], g.y1);
            }
        }
        for (const auto& kv : lines) {
            const std::array<float, 4>& box = kv.second;
            const float w = box[2] - box[0];
            const float h = box[3] - box[1];
            if (w < 8 || h < 4)
                continue;
            // A real redaction already explains this line: skip when a mark covers most of it.
            bool explained = false;
            for (const fz_rect& r : legit) {
                const float ix0 = std::max(r.x0, box[0]);
                const float iy0 = std::max(r.y0, box[1]);
                const float ix1 = std::min(r.x1, box[2]);
                const float iy1 = std::min(r.y1, box[3]);
                if (ix1 > ix0 && iy1 > iy0 && (ix1 - ix0) * (iy1 - iy0) > 0.5f * w * h)
                    explained = true;
            }
            if (explained)
                continue;
            const int px0 = std::max(0, static_cast<int>((box[0] - bounds.x0)));
            const int py0 = std::max(0, static_cast<int>((box[1] - bounds.y0)));
            const int px1 = std::min(bmp.width, static_cast<int>(std::ceil(box[2] - bounds.x0)));
            const int py1 = std::min(bmp.height, static_cast<int>(std::ceil(box[3] - bounds.y0)));
            if (px1 <= px0 || py1 <= py0)
                continue;
            long dark = 0, total = 0;
            for (int y = py0; y < py1; y += 2) {
                const uint8_t* row = bmp.pixels.data() + static_cast<size_t>(y) * bmp.stride;
                for (int x = px0; x < px1; x += 2) {
                    const uint8_t* px = row + static_cast<size_t>(x) * 4;  // BGRA premultiplied
                    ++total;
                    if (px[3] > 200 && px[0] < 48 && px[1] < 48 && px[2] < 48)
                        ++dark;
                }
            }
            if (total > 0 && static_cast<double>(dark) / static_cast<double>(total) > 0.85) {
                FauxRedaction f;
                f.page = p;
                f.x0 = box[0]; f.y0 = box[1]; f.x1 = box[2]; f.y1 = box[3];
                f.reason = "Black fill covers this text but is not a redaction";
                out.push_back(std::move(f));
            }
        }
    }
    return out;
}

// ============================================================================================
// Signing & Fill & Sign (pdfcraft sign / fill_sign)
// ============================================================================================

std::vector<Document::SignatureInfo> Document::signatures() const
{
    std::vector<SignatureInfo> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    // A verifier for the signer name (best effort; needs the OpenSSL helper).
    pdf_pkcs7_verifier* verifierRaw = nullptr;
    bool haveVerifier = false;
    try {
        guarded(ctx, [&](fz_context* c) { verifierRaw = pkcs7_openssl_new_verifier(c); });
        haveVerifier = verifierRaw != nullptr;
    } catch (...) {
        haveVerifier = false;
    }
    forEachSigWidget(ctx, doc, [&](const SigRow& row, pdf_annot* annot) {
        SignatureInfo info;
        info.name = row.name;
        info.page = row.page;
        guarded(ctx, [&](fz_context* c) {
            info.isSigned = pdf_widget_is_signed(c, annot) != 0;
            const fz_rect r = pdf_annot_rect(c, annot);
            info.x0 = r.x0; info.y0 = r.y0; info.x1 = r.x1; info.y1 = r.y1;
            if (pdf_obj* v = pdf_resolve_indirect(c, pdf_dict_get(c, row.field, PDF_NAME(V)))) {
                info.signer = objText(c, pdf_dict_get(c, v, PDF_NAME(Name)));
                info.reason = objText(c, pdf_dict_get(c, v, PDF_NAME(Reason)));
                info.location = objText(c, pdf_dict_get(c, v, PDF_NAME(Location)));
                info.date = parsePdfDate(objText(c, pdf_dict_get(c, v, PDF_NAME(M))));
                // The signer's distinguished name from the certificate, via the verifier
                // (the free pkcs7_openssl_distinguished_name helper is declared by MuPDF
                // but implemented nowhere in 1.29; the verifier vtable is the real API).
                if (info.isSigned && haveVerifier) {
                    pdf_pkcs7_distinguished_name* dn =
                        pdf_signature_get_widget_signatory(c, verifierRaw, annot);
                    if (dn) {
                        std::string name;
                        auto add = [&](const char* part) {
                            if (part && *part) {
                                if (!name.empty()) name += ", ";
                                name += part;
                            }
                        };
                        add(dn->cn); add(dn->o); add(dn->ou); add(dn->email); add(dn->c);
                        if (!name.empty())
                            info.signer = name;
                        pdf_signature_drop_distinguished_name(c, dn);
                    }
                }
                // Certifying when the signature carries /Reference DocMDP, or the catalog
                // /Perms pins this field as DocMDP.
                if (pdf_obj* refs = pdf_resolve_indirect(c, pdf_dict_get(c, v, PDF_NAME(Reference)))) {
                    if (pdf_is_array(c, refs)) {
                        for (int i = 0; i < pdf_array_len(c, refs); ++i) {
                            pdf_obj* ref = pdf_resolve_indirect(c, pdf_array_get(c, refs, i));
                            if (ref && objText(c, pdf_dict_get(c, ref, PDF_NAME(TransformMethod))) == "DocMDP")
                                info.certifying = true;
                        }
                    }
                }
            }
            if (!info.certifying) {
                pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
                if (root) {
                    if (pdf_obj* perms = pdf_resolve_indirect(c, pdf_dict_get(c, root, pdf_new_name(c, "Perms")))) {
                        pdf_obj* mdp = pdf_resolve_indirect(c, pdf_dict_get(c, perms, pdf_new_name(c, "DocMDP")));
                        if (mdp && mdp == row.field)
                            info.certifying = true;
                    }
                }
            }
        });
        out.push_back(std::move(info));
    });
    if (verifierRaw && verifierRaw->drop)
        verifierRaw->drop(ctx, verifierRaw);
    return out;
}

std::string Document::addSignatureField(int page, const std::array<float, 4>& rect, const std::string& name, bool certify)
{
    checkOpenImpl(*m_impl);
    std::set<std::string> taken;
    for (const FieldDetail& f : fieldDetails())
        taken.insert(f.name);
    std::string base = name.empty() ? std::string("Signature") : name;
    std::string finalName = base;
    for (int i = 2; taken.count(finalName); ++i)
        finalName = base + "_" + std::to_string(i);
    runEdit(certify ? "Add certification field" : "Add signature field", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* annot = nullptr;
        guarded(ctx, [&](fz_context* c) {
            annot = pdf_create_signature_widget(c, pg, const_cast<char*>(finalName.c_str()));
            pdf_set_annot_rect(c, annot, fz_make_rect(rect[0], rect[1], rect[2], rect[3]));
            pdf_update_annot(c, annot);
            if (certify) {
                pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
                if (root) {
                    pdf_obj* perms = pdf_resolve_indirect(c, pdf_dict_get(c, root, pdf_new_name(c, "Perms")));
                    if (!perms) {
                        pdf_obj* nd = pdf_new_dict(c, doc, 1);
                        pdf_dict_put_drop(c, root, pdf_new_name(c, "Perms"), nd);
                        perms = pdf_resolve_indirect(c, pdf_dict_get(c, root, pdf_new_name(c, "Perms")));
                    }
                    pdf_dict_put(c, perms, pdf_new_name(c, "DocMDP"), pdf_annot_obj(c, annot));
                }
            }
        });
    });
    return finalName;
}

bool Document::signingSupported() const
{
    fz_context* ctx = ctxOf(*m_impl);
    bool supported = true;
    try {
        pdf_pkcs7_signer* signer = nullptr;
        fz_buffer* emptyRaw = nullptr;
        guarded(ctx, [&](fz_context* c) { emptyRaw = fz_new_buffer(c, 0); });
        mupdf::Owner<fz_buffer, fz_drop_buffer> empty(ctx, emptyRaw);
        guarded(ctx, [&](fz_context* c) {
            signer = pkcs7_openssl_read_pfx_from_buffer(c, emptyRaw, "");
        });
        if (signer && signer->drop)
            signer->drop(ctx, signer);
    } catch (const mupdf::Error& e) {
        supported = !isOpenSslStub(e);
    } catch (...) {
        supported = true;
    }
    return supported;
}

void Document::signField(const std::string& fieldName, const std::string& pfxPath, const std::string& pfxPassword,
                         const std::string& reason, const std::string& location)
{
    checkOpenImpl(*m_impl);
    if (!signingSupported())
        fail("Signing is not available in this build: the OpenSSL PKCS#7 helper was not compiled in. "
             "See docs/MUPDF_INTEGRATION.md (thirdparty\\openssl).");
    runEdit("Sign document", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        bool found = false;
        pdf_pkcs7_signer* signerRaw = nullptr;
        try {
            guarded(ctx, [&](fz_context* c) {
                signerRaw = pkcs7_openssl_read_pfx(c, pfxPath.c_str(), pfxPassword.c_str());
            });
            forEachSigWidget(ctx, doc, [&](const SigRow& row, pdf_annot* annot) {
                if (found || row.name != fieldName)
                    return;
                found = true;
                guarded(ctx, [&](fz_context* c) {
                    pdf_sign_signature(c, annot, signerRaw, PDF_SIGNATURE_DEFAULT_APPEARANCE, nullptr,
                                       reason.c_str(), location.c_str());
                });
            });
            if (signerRaw && signerRaw->drop)
                signerRaw->drop(ctx, signerRaw);
        } catch (const mupdf::Error& e) {
            if (isOpenSslStub(e))
                fail("Signing is not available in this build: the OpenSSL PKCS#7 helper was not compiled in.");
            throw;
        }
        if (!found)
            fail("the signature field was not found");
    });
}

void Document::clearSignature(const std::string& fieldName)
{
    checkOpenImpl(*m_impl);
    runEdit("Clear signature", Right::FillForms, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        bool found = false;
        forEachSigWidget(ctx, doc, [&](const SigRow& row, pdf_annot* annot) {
            if (found || row.name != fieldName)
                return;
            found = true;
            guarded(ctx, [&](fz_context* c) { pdf_clear_signature(c, annot); });
        });
        if (!found)
            fail("the signature field was not found");
    });
}

std::vector<std::string> Document::validateSignatures() const
{
    std::vector<std::string> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    auto describe = [](pdf_signature_error e) {
        switch (e) {
        case PDF_SIGNATURE_ERROR_OKAY: return std::string("OK");
        case PDF_SIGNATURE_ERROR_NO_SIGNATURES: return std::string("no signature");
        case PDF_SIGNATURE_ERROR_DIGEST_FAILURE: return std::string("digest mismatch (document changed after signing)");
        case PDF_SIGNATURE_ERROR_NOT_SIGNED: return std::string("not signed");
        case PDF_SIGNATURE_ERROR_NOT_TRUSTED: return std::string("signer certificate is not trusted");
        case PDF_SIGNATURE_ERROR_NO_CERTIFICATE: return std::string("no certificate in signature");
        case PDF_SIGNATURE_ERROR_SELF_SIGNED: return std::string("self-signed certificate");
        case PDF_SIGNATURE_ERROR_SELF_SIGNED_IN_CHAIN: return std::string("self-signed certificate in chain");
        case PDF_SIGNATURE_ERROR_UNKNOWN: return std::string("unknown error");
        }
        return std::string("unknown error");
    };
    pdf_pkcs7_verifier* verifierRaw = nullptr;
    bool haveVerifier = false;
    try {
        guarded(ctx, [&](fz_context* c) { verifierRaw = pkcs7_openssl_new_verifier(c); });
        haveVerifier = verifierRaw != nullptr;
    } catch (...) {
        haveVerifier = false;
    }
    forEachSigWidget(ctx, doc, [&](const SigRow& row, pdf_annot* annot) {
        std::string line = row.name + ": ";
        bool signedField = false;
        guarded(ctx, [&](fz_context* c) { signedField = pdf_widget_is_signed(c, annot) != 0; });
        if (!signedField) {
            out.push_back(line + "not signed");
            return;
        }
        if (!haveVerifier) {
            out.push_back(line + "signed; digest and certificate not checked (OpenSSL helper not built in)");
            return;
        }
        pdf_signature_error digest = PDF_SIGNATURE_ERROR_UNKNOWN;
        pdf_signature_error cert = PDF_SIGNATURE_ERROR_UNKNOWN;
        guarded(ctx, [&](fz_context* c) {
            digest = pdf_check_widget_digest(c, verifierRaw, annot);
            cert = pdf_check_widget_certificate(c, verifierRaw, annot);
        });
        line += "digest: " + describe(digest) + "; certificate: " + describe(cert);
        out.push_back(line);
    });
    if (verifierRaw && verifierRaw->drop)
        verifierRaw->drop(ctx, verifierRaw);
    return out;
}

Document::AnnotRef Document::addFillSignMark(int page, const std::array<float, 4>& rect, const std::string& kind,
                                             const std::string& text)
{
    checkOpenImpl(*m_impl);
    AnnotRef ref{ page, -1 };
    const float w = rect[2] - rect[0];
    const float h = rect[3] - rect[1];
    if (w <= 0 || h <= 0)
        fail("the mark has no size");
    runEdit("Add Fill & Sign mark", Right::Annotate, [&] {
        AnnotSpec spec;
        spec.x0 = rect[0]; spec.y0 = rect[1]; spec.x1 = rect[2]; spec.y1 = rect[3];
        spec.color[0] = spec.color[1] = spec.color[2] = 0.0f;
        // Every Fill & Sign mark carries a private /PBFillSign key naming its kind, so
        // removal matches the key — never the visible text (see removeFillSignMarks).
        const auto stamp = [&](const AnnotRef& r) {
            if (r.index < 0)
                return;
            fz_context* ctx = ctxOf(*m_impl);
            pdf_document* doc = docOf(*m_impl);
            pdf_page* pg = loadPageRaw(ctx, doc, r.page);
            mupdf::PageRef keep(ctx, &pg->super);
            pdf_annot* a = annotAt(ctx, pg, r.index);
            if (!a)
                return;
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* obj = pdf_resolve_indirect(c, pdf_annot_obj(c, a));
                if (obj)
                    pdf_dict_put_name(c, obj, pdf_new_name(c, "PBFillSign"), kind.c_str());
                pdf_update_annot(c, a);
            });
        };
        if (kind == "text" || kind == "date" || kind == "signature" || kind == "initials") {
            spec.kind = AnnotKind::FreeText;
            spec.contents = (kind == "date" && text.empty()) ? todayText() : text;
            if (kind == "signature" || kind == "initials")
                spec.fontSize = 20.0;
            ref = addAnnotation(page, spec);
            stamp(ref);
        } else if (kind == "check") {
            spec.kind = AnnotKind::Ink;
            spec.borderWidth = 2.0f;
            spec.points = { { rect[0] + 0.08f * w, rect[1] + 0.52f * h },
                            { rect[0] + 0.36f * w, rect[1] + 0.82f * h },
                            { rect[0] + 0.92f * w, rect[1] + 0.14f * h } };
            ref = addAnnotation(page, spec);
            stamp(ref);
        } else if (kind == "cross") {
            spec.kind = AnnotKind::Ink;
            spec.borderWidth = 2.0f;
            const float ix = 0.12f * w, iy = 0.12f * h;
            spec.points = { { rect[0] + ix, rect[1] + iy }, { rect[2] - ix, rect[3] - iy } };
            ref = addAnnotation(page, spec);
            stamp(ref);
            spec.points = { { rect[0] + ix, rect[3] - iy }, { rect[2] - ix, rect[1] + iy } };
            stamp(addAnnotation(page, spec));
        } else if (kind == "dot") {
            spec.kind = AnnotKind::FreeText;
            spec.contents = "\xE2\x80\xA2";  // bullet •
            spec.fontSize = std::max(6.0, static_cast<double>(h));
            ref = addAnnotation(page, spec);
            stamp(ref);
        } else if (kind == "line") {
            spec.kind = AnnotKind::Line;
            spec.borderWidth = 1.0f;
            const float mid = rect[1] + 0.5f * h;
            spec.points = { { rect[0], mid }, { rect[2], mid } };
            ref = addAnnotation(page, spec);
            stamp(ref);
        } else {
            fail("unknown Fill & Sign mark: " + kind);
        }
    });
    return ref;
}

int Document::removeFillSignMarks(const std::string& kind)
{
    checkOpenImpl(*m_impl);
    int removed = 0;
    runEdit("Remove Fill & Sign marks", Right::Annotate, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        const int count = pageCount();
        for (int p = 0; p < count; ++p) {
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            for (;;) {
                pdf_annot* target = nullptr;
                for (pdf_annot* annot = nullptr;;) {
                    guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
                    if (!annot)
                        break;
                    bool hit = false;
                    guarded(ctx, [&](fz_context* c) {
                        pdf_obj* obj = pdf_resolve_indirect(c, pdf_annot_obj(c, annot));
                        pdf_obj* key = obj ? pdf_dict_get(c, obj, pdf_new_name(c, "PBFillSign")) : nullptr;
                        if (key && kind.empty())
                            hit = true;
                        else if (key && objText(c, key) == kind)
                            hit = true;
                    });
                    if (hit) {
                        target = annot;
                        break;
                    }
                }
                if (!target)
                    break;
                guarded(ctx, [&](fz_context* c) { pdf_delete_annot(c, pg, target); });
                ++removed;
            }
        }
    });
    return removed;
}

// ============================================================================================
// OCR & enhancement (pdfcraft ocr)
// ============================================================================================

namespace {

std::string ocrWriterOptions(const Document::OcrOptions& options)
{
    std::string opts = "ocr-language=" + (options.language.empty() ? std::string("eng") : options.language);
    if (!options.dataDir.empty())
        opts += ",ocr-datadir=" + options.dataDir;
    opts += ",ocr-dpi=" + std::to_string(options.dpi);
    return opts;
}

} // namespace

bool Document::ocrDataAvailable(const OcrOptions& options) const
{
    if (!options.dataDir.empty()) {
        std::error_code ec;
        const std::filesystem::path file = std::filesystem::path(util::utf8ToWide(options.dataDir)) /
                                           (util::utf8ToWide(options.language.empty() ? "eng" : options.language) + L".traineddata");
        return std::filesystem::exists(file, ec);
    }
    if (const char* prefix = std::getenv("TESSDATA_PREFIX")) {
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::path(util::utf8ToWide(prefix));
        const std::filesystem::path direct = dir / (util::utf8ToWide(options.language.empty() ? "eng" : options.language) + L".traineddata");
        const std::filesystem::path nested = dir / "tessdata" / (util::utf8ToWide(options.language.empty() ? "eng" : options.language) + L".traineddata");
        if (std::filesystem::exists(direct, ec) || std::filesystem::exists(nested, ec))
            return true;
    }
    // Probe: creating the OCR writer initialises Tesseract; without data (or without
    // Tesseract compiled in) creation throws.
    fz_context* ctx = ctxOf(*m_impl);
    try {
        guarded(ctx, [&](fz_context* c) {
            fz_buffer* buf = fz_new_buffer(c, 0);
            fz_output* out = fz_new_output_with_buffer(c, buf);
            fz_document_writer* wri = fz_new_pdfocr_writer_with_output(c, out, ocrWriterOptions(options).c_str());
            fz_drop_document_writer(c, wri);
        });
        return true;
    } catch (...) {
        return false;
    }
}

std::unique_ptr<Document> Document::ocrDocument(const OcrOptions& options) const
{
    if (!isOpen())
        fail("no document is open");
    if (!ocrDataAvailable(options))
        fail("OCR data for \"" + options.language +
             "\" was not found. Put the tessdata files next to the executable or set the folder in the OCR dialog.");
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    fz_buffer* buf = nullptr;
    guarded(ctx, [&](fz_context* c) {
        buf = fz_new_buffer(c, 0);
        fz_output* out = fz_new_output_with_buffer(c, buf);
        fz_document_writer* wri = fz_new_pdfocr_writer_with_output(c, out, ocrWriterOptions(options).c_str());
        fz_write_document(c, wri, reinterpret_cast<fz_document*>(doc));
        fz_close_document_writer(c, wri);
        fz_drop_document_writer(c, wri);
    });
    mupdf::Owner<fz_buffer, fz_drop_buffer> owner(ctx, buf);
    if (!buf || buf->len == 0)
        fail("OCR produced no output");
    std::vector<uint8_t> bytes(buf->data, buf->data + buf->len);
    auto result = std::make_unique<Document>();
    result->openBytes(bytes);
    return result;
}

// ============================================================================================
// Direct Tesseract OCR (build 35)
//
// The same libtesseract MuPDF's pdfocr writer uses, called directly through its C API: the
// caller chooses the segmentation mode and resolution, and recognition returns per-word
// boxes and confidences (what the OCR Verify screen reviews). The MuPDF path above stays
// the one-click default; this path writes its own invisible text layer (alpha 0) over the
// rendered page image, word by word - invisible, but searchable and selectable.
// ============================================================================================

namespace {

struct TessApi {
    TessApi() = default;
    TessBaseAPI* api = nullptr;
    ~TessApi()
    {
        if (api) {
            TessBaseAPIEnd(api);
            TessBaseAPIDelete(api);
        }
    }
    TessApi(const TessApi&) = delete;
    TessApi& operator=(const TessApi&) = delete;
};

// The tessdata folder for the direct engine, resolved like the MuPDF path: the caller's
// folder, else $TESSDATA_PREFIX (direct or nested), else an actionable failure.
std::string resolveDirectTessDir(const Document::DirectOcrOptions& options)
{
    const std::string lang = options.language.empty() ? "eng" : options.language;
    const std::string fileName = lang + ".traineddata";
    auto hasData = [&](const std::filesystem::path& dir) {
        std::error_code ec;
        return std::filesystem::exists(dir / util::utf8ToWide(fileName), ec);
    };
    if (!options.dataDir.empty()) {
        if (hasData(util::utf8ToWide(options.dataDir)))
            return options.dataDir;
        fail("OCR data for \"" + lang + "\" was not found in the folder given. Pick the folder holding " + fileName + ".");
    }
    if (const char* prefix = std::getenv("TESSDATA_PREFIX")) {
        const std::filesystem::path dir = util::utf8ToWide(prefix);
        if (hasData(dir))
            return prefix;
        if (hasData(dir / "tessdata"))
            return util::wideToUtf8((dir / "tessdata").wstring());
    }
    fail("OCR data for \"" + lang + "\" was not found. Put the tessdata files next to the executable or set the folder in the OCR dialog.");
    return {};
}

void initDirectTess(TessApi& tess, const Document::DirectOcrOptions& options)
{
    tess.api = TessBaseAPICreate();
    if (!tess.api)
        fail("Tesseract could not be started");
    const std::string dir = resolveDirectTessDir(options);
    const std::string lang = options.language.empty() ? "eng" : options.language;
    if (TessBaseAPIInit3(tess.api, dir.c_str(), lang.c_str()) != 0)
        fail("Tesseract could not load the \"" + lang + "\" language data from " + dir + ".");
    TessBaseAPISetSourceResolution(tess.api, options.dpi);
    TessBaseAPISetPageSegMode(tess.api, static_cast<TessPageSegMode>(options.pageSegMode));
}

// Renders one page for OCR (opaque RGB pixmap at the requested DPI) and reports its crop
// box, so pixel coordinates map to page points from the box's top-left corner.
fz_pixmap* renderOcrPage(fz_context* ctx, pdf_document* doc, int page, int dpi, fz_rect& boundOut)
{
    pdf_page* pg = loadPageRaw(ctx, doc, page);
    mupdf::PageRef keep(ctx, &pg->super);
    fz_rect bound = fz_empty_rect;
    guarded(ctx, [&](fz_context* c) { bound = pdf_bound_page(c, pg, FZ_CROP_BOX); });
    boundOut = bound;
    fz_pixmap* pix = nullptr;
    guarded(ctx, [&](fz_context* c) {
        const float scale = static_cast<float>(dpi) / 72.0f;
        pix = fz_new_pixmap_from_page(c, &pg->super, fz_scale(scale, scale), fz_device_rgb(c), 0);
    });
    return pix;
}

// Recognizes an already-rendered page image. Words come back in page points (72/dpi per
// pixel) with Tesseract's confidence (0..100, -1 reported as 0).
std::vector<uint8_t> pixmapToGray(fz_pixmap* pix, int& wOut, int& hOut)
{
    const int w = pix->w, h = pix->h;
    wOut = w;
    hOut = h;
    const int comps = pix->alpha ? pix->n - 1 : pix->n;
    std::vector<uint8_t> gray(static_cast<size_t>(w) * static_cast<size_t>(h));
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = pix->samples + static_cast<size_t>(y) * pix->stride;
        uint8_t* out = gray.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = row + static_cast<size_t>(x) * pix->n;
            out[x] = comps == 1 ? p[0]
                                : static_cast<uint8_t>((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8);
        }
    }
    return gray;
}

// Recognizes a grayscale image (1 byte/pixel, `stride` bytes per row from `data`). Words
// come back in page points (72/dpi per pixel) offset by (offX, offY) - the sub-image's
// origin within the full page, for region recognition.
std::vector<Document::OcrWord> recognizeOcrGray(const uint8_t* data, int w, int h, int stride, int dpi,
                                                TessBaseAPI* api, float offX, float offY)
{
    TessBaseAPISetImage(api, data, w, h, 1, stride);
    std::vector<Document::OcrWord> words;
    TessResultIterator* it = TessBaseAPIGetIterator(api);
    if (!it)
        return words;
    TessPageIterator* pageIt = reinterpret_cast<TessPageIterator*>(it);
    const float scale = 72.0f / static_cast<float>(dpi);
    int lineNo = -1;
    float bandMin = 0.0f, bandMax = 0.0f;
    TessPageIteratorBegin(pageIt);
    do {
        char* raw = TessResultIteratorGetUTF8Text(it, RIL_WORD);
        if (!raw)
            continue;
        std::string text(raw);
        TessDeleteText(raw);
        std::string trimmed;
        for (char c : text)
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
                trimmed += c;
        if (trimmed.empty())
            continue;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!TessPageIteratorBoundingBox(pageIt, RIL_WORD, &x0, &y0, &x1, &y1))
            continue;
        Document::OcrWord word;
        word.x0 = static_cast<float>(x0) * scale + offX;
        word.y0 = static_cast<float>(y0) * scale + offY;
        word.x1 = static_cast<float>(x1) * scale + offX;
        word.y1 = static_cast<float>(y1) * scale + offY;
        const float conf = TessResultIteratorConfidence(it, RIL_WORD);
        word.confidence = conf < 0.0f ? 0.0f : conf;
        word.text = trimmed;
        const float cy = (word.y0 + word.y1) * 0.5f;
        if (lineNo < 0 || cy < bandMin - 2.0f || cy > bandMax + 2.0f) {
            ++lineNo;
            bandMin = word.y0;
            bandMax = word.y1;
        } else {
            bandMin = std::min(bandMin, word.y0);
            bandMax = std::max(bandMax, word.y1);
        }
        word.line = lineNo;
        words.push_back(std::move(word));
    } while (TessPageIteratorNext(pageIt, RIL_WORD));
    TessResultIteratorDelete(it);
    return words;
}

std::vector<Document::OcrWord> recognizeOcrPixmap(fz_pixmap* pix, int dpi, TessBaseAPI* api)
{
    int w = 0, h = 0;
    const std::vector<uint8_t> gray = pixmapToGray(pix, w, h);
    return recognizeOcrGray(gray.data(), w, h, w, dpi, api, 0.0f, 0.0f);
}

// One OCR output page: the rendered page as a full-bleed image with the words written over
// it in completely transparent ink (alpha 0) - invisible, but searchable, selectable and
// copyable. Each word is stretched to its recognized box so selection lands where the
// word was read.
void buildOcrPage(fz_context* ctx, pdf_document* doc, fz_pixmap* pix, float pw, float ph,
                  const std::vector<Document::OcrWord>& words)
{
    fz_image* img = nullptr;
    guarded(ctx, [&](fz_context* c) { img = fz_new_image_from_pixmap(c, pix, nullptr); });
    mupdf::Owner<fz_image, fz_drop_image> image(ctx, img);
    PageBuild build;
    const fz_rect mediabox = fz_make_rect(0, 0, pw, ph);
    guarded(ctx, [&](fz_context* c) { build.dev = pdf_page_write(c, doc, mediabox, &build.resources, &build.contents); });
    guarded(ctx, [&](fz_context* c) {
        fz_fill_image(c, build.dev, img, fz_scale(pw, ph), 1.0f, fz_default_color_params);
        fz_font* font = pagewrite::base14Font(c, "Helvetica");
        const float black[3] = { 0.0f, 0.0f, 0.0f };
        for (const Document::OcrWord& w : words) {
            if (w.text.empty())
                continue;
            const float hgt = std::max(1.0f, w.y1 - w.y0);
            const float size = std::max(1.0f, hgt * 0.85f);
            const float adv = pagewrite::textWidthPts(c, font, size, w.text);
            float sx = adv > 0.0f ? (w.x1 - w.x0) / adv : 1.0f;
            sx = std::clamp(sx, 0.2f, 5.0f);
            const float baseline = w.y1 - hgt * 0.18f;
            fz_text* t = fz_new_text(c);
            fz_var(t);
            fz_try(c) {
                fz_matrix trm = fz_scale(size * sx, -size);
                fz_show_string(c, t, font, trm, w.text.c_str(), 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
                fz_fill_text(c, build.dev, t, fz_translate(w.x0, baseline), fz_device_rgb(c), black, 0.0f,
                             fz_default_color_params);
            }
            fz_always(c) { fz_drop_text(c, t); }
            fz_catch(c) { fz_rethrow(c); }
        }
        fz_close_device(c, build.dev);
        fz_drop_device(c, build.dev);
        pdf_obj* page = pdf_add_page(c, doc, mediabox, 0, build.resources, build.contents);
        pdf_insert_page(c, doc, -1, page);
        pdf_drop_obj(c, page);
        pdf_drop_obj(c, build.resources);
        fz_drop_buffer(c, build.contents);
    });
}

} // namespace

std::vector<Document::OcrWord> Document::ocrPageDirect(int page, const DirectOcrOptions& options) const
{
    if (!isOpen())
        fail("no document is open");
    if (page < 0 || page >= pageCount())
        fail("the page does not exist");
    if (options.dpi < 72 || options.dpi > 1200)
        fail("invalid resolution");
    if (options.pageSegMode < 0 || options.pageSegMode > 12)
        fail("invalid segmentation mode");
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    TessApi tess;
    initDirectTess(tess, options);
    fz_rect bound;
    fz_pixmap* pix = renderOcrPage(ctx, doc, page, options.dpi, bound);
    mupdf::Owner<fz_pixmap, fz_drop_pixmap> pixOwner(ctx, pix);
    return recognizeOcrPixmap(pix, options.dpi, tess.api);
}

std::vector<Document::OcrWord> Document::ocrRegionDirect(int page, float x0, float y0, float x1, float y1,
                                                         const DirectOcrOptions& options) const
{
    if (!isOpen())
        fail("no document is open");
    if (page < 0 || page >= pageCount())
        fail("the page does not exist");
    if (options.dpi < 72 || options.dpi > 1200)
        fail("invalid resolution");
    if (options.pageSegMode < 0 || options.pageSegMode > 12)
        fail("invalid segmentation mode");
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    TessApi tess;
    initDirectTess(tess, options);
    fz_rect bound;
    fz_pixmap* pix = renderOcrPage(ctx, doc, page, options.dpi, bound);
    mupdf::Owner<fz_pixmap, fz_drop_pixmap> pixOwner(ctx, pix);
    int w = 0, h = 0;
    const std::vector<uint8_t> gray = pixmapToGray(pix, w, h);
    const float scale = static_cast<float>(options.dpi) / 72.0f;
    const int px0 = std::clamp(static_cast<int>(std::floor(std::min(x0, x1) * scale)), 0, std::max(0, w - 1));
    const int py0 = std::clamp(static_cast<int>(std::floor(std::min(y0, y1) * scale)), 0, std::max(0, h - 1));
    const int px1 = std::clamp(static_cast<int>(std::ceil(std::max(x0, x1) * scale)), px0, w);
    const int py1 = std::clamp(static_cast<int>(std::ceil(std::max(y0, y1) * scale)), py0, h);
    if (px1 - px0 < 8 || py1 - py0 < 8)
        return {};
    const uint8_t* sub = gray.data() + static_cast<size_t>(py0) * static_cast<size_t>(w) + static_cast<size_t>(px0);
    return recognizeOcrGray(sub, px1 - px0, py1 - py0, w, options.dpi, tess.api,
                            static_cast<float>(px0) / scale, static_cast<float>(py0) / scale);
}

std::unique_ptr<Document> Document::ocrDocumentDirect(const DirectOcrOptions& options,
                                                      const std::map<int, std::vector<OcrWord>>* reviewed) const
{
    if (!isOpen())
        fail("no document is open");
    if (options.dpi < 72 || options.dpi > 1200)
        fail("invalid resolution");
    if (options.pageSegMode < 0 || options.pageSegMode > 12)
        fail("invalid segmentation mode");
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    TessApi tess;
    initDirectTess(tess, options);
    fz_document* handle = organize::newDocumentHandle(ctx);
    try {
        pdf_document* out = pdfOf(handle);
        const int count = pageCount();
        for (int p = 0; p < count; ++p) {
            fz_rect bound;
            fz_pixmap* pix = renderOcrPage(ctx, doc, p, options.dpi, bound);
            mupdf::Owner<fz_pixmap, fz_drop_pixmap> pixOwner(ctx, pix);
            std::vector<OcrWord> words;
            const auto found = reviewed ? reviewed->find(p) : std::map<int, std::vector<OcrWord>>::const_iterator{};
            if (reviewed && found != reviewed->end())
                words = found->second;
            else
                words = recognizeOcrPixmap(pix, options.dpi, tess.api);
            const float pw = std::max(1.0f, bound.x1 - bound.x0);
            const float ph = std::max(1.0f, bound.y1 - bound.y0);
            buildOcrPage(ctx, out, pix, pw, ph, words);
        }
    } catch (...) {
        organize::dropHandle(ctx, handle);
        throw;
    }
    return organize::adoptNew(handle);
}

std::unique_ptr<Document> Document::enhanceScannedDocument(int dpi) const
{
    if (!isOpen())
        fail("no document is open");
    if (dpi <= 0 || dpi > 1200)
        fail("invalid resolution");
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    fz_document* handle = organize::newDocumentHandle(ctx);
    try {
        pdf_document* out = pdfOf(handle);
        const double scale = static_cast<double>(dpi) / 72.0;
        const int count = pageCount();
        for (int p = 0; p < count; ++p) {
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            fz_rect bound = fz_empty_rect;
            guarded(ctx, [&](fz_context* c) { bound = pdf_bound_page(c, pg, FZ_CROP_BOX); });
            fz_pixmap* pixRaw = nullptr;
            guarded(ctx, [&](fz_context* c) {
                fz_matrix m = fz_scale(static_cast<float>(scale), static_cast<float>(scale));
                pixRaw = fz_new_pixmap_from_page(c, &pg->super, m, fz_device_gray(c), 0);
            });
            mupdf::PixmapRef pix(ctx, pixRaw);
            fz_pixmap* enh = enhancePixmap(ctx, pixRaw);
            mupdf::PixmapRef enhOwner(ctx, enh);
            buildImagePageFromPixmap(ctx, out, enh, static_cast<float>(bound.x1 - bound.x0),
                                     static_cast<float>(bound.y1 - bound.y0));
        }
        if (count == 0)
            fail("the document has no pages");
    } catch (...) {
        organize::dropHandle(ctx, handle);
        throw;
    }
    return organize::adoptNew(handle);
}

std::vector<uint8_t> Document::enhanceImageBytes(const std::vector<uint8_t>& imageBytes)
{
    if (imageBytes.empty())
        fail("the image is empty");
    mupdf::Context& ctx = sharedContext();
    fz_context* c = ctx.get();
    fz_buffer* buf = nullptr;
    guarded(c, [&](fz_context* cc) { buf = fz_new_buffer_from_copied_data(cc, imageBytes.data(), imageBytes.size()); });
    mupdf::Owner<fz_buffer, fz_drop_buffer> bufOwner(c, buf);
    fz_image* img = nullptr;
    guarded(c, [&](fz_context* cc) { img = fz_new_image_from_buffer(cc, buf); });
    mupdf::Owner<fz_image, fz_drop_image> image(c, img);
    fz_pixmap* pixRaw = nullptr;
    guarded(c, [&](fz_context* cc) { pixRaw = fz_get_unscaled_pixmap_from_image(cc, img); });
    mupdf::PixmapRef pix(c, pixRaw);
    fz_pixmap* enh = enhancePixmap(c, pixRaw);
    mupdf::PixmapRef enhOwner(c, enh);
    fz_buffer* out = nullptr;
    guarded(c, [&](fz_context* cc) { out = fz_new_buffer_from_pixmap_as_png(cc, enh, fz_default_color_params); });
    mupdf::Owner<fz_buffer, fz_drop_buffer> outOwner(c, out);
    if (!out)
        fail("the image could not be enhanced");
    return std::vector<uint8_t>(out->data, out->data + out->len);
}

// ============================================================================================
// Measure (pdfcraft measure)
// ============================================================================================

namespace {

// The angle between the arms vertex->a and vertex->b, degrees, scale-independent.
double measureAngleDegrees(const std::vector<std::array<float, 2>>& points)
{
    const double ax = static_cast<double>(points[0][0]) - points[1][0];
    const double ay = static_cast<double>(points[0][1]) - points[1][1];
    const double bx = static_cast<double>(points[2][0]) - points[1][0];
    const double by = static_cast<double>(points[2][1]) - points[1][1];
    const double la = std::hypot(ax, ay), lb = std::hypot(bx, by);
    if (la <= 0.0 || lb <= 0.0)
        return 0.0;
    double cosine = (ax * bx + ay * by) / (la * lb);
    cosine = std::max(-1.0, std::min(1.0, cosine));
    return std::acos(cosine) * (180.0 / 3.14159265358979323846);
}

// Kasa algebraic circle fit: centre and mean radius of a circle through the points.
// Returns false when the points are collinear / degenerate.
bool fitMeasureCircle(const std::vector<std::array<float, 2>>& points, double& cx, double& cy, double& radius)
{
    const double n = static_cast<double>(points.size());
    if (n < 3)
        return false;
    double mx = 0.0, my = 0.0;
    for (const auto& p : points) {
        mx += p[0];
        my += p[1];
    }
    mx /= n;
    my /= n;
    double suu = 0.0, suv = 0.0, svv = 0.0, suuu = 0.0, svvv = 0.0, suv2 = 0.0, svu2 = 0.0;
    for (const auto& p : points) {
        const double u = static_cast<double>(p[0]) - mx;
        const double v = static_cast<double>(p[1]) - my;
        suu += u * u;
        suv += u * v;
        svv += v * v;
        suuu += u * u * u;
        svvv += v * v * v;
        suv2 += u * v * v;
        svu2 += v * u * u;
    }
    const double det = suu * svv - suv * suv;
    if (std::fabs(det) < 1e-12)
        return false;
    cx = mx + (svv * (suuu + suv2) - suv * (svvv + svu2)) / (2.0 * det);
    cy = my + (suu * (svvv + svu2) - suv * (suuu + suv2)) / (2.0 * det);
    double sum = 0.0;
    for (const auto& p : points) {
        const double dx = static_cast<double>(p[0]) - cx;
        const double dy = static_cast<double>(p[1]) - cy;
        sum += std::sqrt(dx * dx + dy * dy);
    }
    radius = sum / n;
    return std::isfinite(radius) && radius > 0.0;
}

std::string measureKindName(Document::MeasureKind kind)
{
    switch (kind) {
    case Document::MeasureKind::Perimeter: return "Perimeter";
    case Document::MeasureKind::Area: return "Area";
    case Document::MeasureKind::Angle: return "Angle";
    case Document::MeasureKind::Radius: return "Radius";
    case Document::MeasureKind::Diameter: return "Diameter";
    default: return "Distance";
    }
}

Document::MeasureKind measureKindFromName(const std::string& name)
{
    if (name == "Perimeter") return Document::MeasureKind::Perimeter;
    if (name == "Area") return Document::MeasureKind::Area;
    if (name == "Angle") return Document::MeasureKind::Angle;
    if (name == "Radius") return Document::MeasureKind::Radius;
    if (name == "Diameter") return Document::MeasureKind::Diameter;
    return Document::MeasureKind::Distance;
}

// Resolved scale of a spec: explicit scaleX/scaleY/scaleDenominator win; the legacy
// ratioNumerator/ratioDenominator fill in when the explicit fields are untouched.
void measureScaleOf(const Document::MeasureSpec& spec, double& sx, double& sy, double& den)
{
    sx = spec.scaleX != 1.0 ? spec.scaleX : spec.ratioNumerator;
    sy = spec.scaleY != 0.0 ? spec.scaleY : sx;
    den = spec.scaleDenominator != 1.0 ? spec.scaleDenominator : spec.ratioDenominator;
}

} // namespace

double Document::measureValueScaled(const MeasureSpec& spec)
{
    if (spec.points.size() < 2)
        fail("a measurement needs at least two points");
    double sx = 1.0, sy = 1.0, den = 1.0;
    measureScaleOf(spec, sx, sy, den);
    if (!(den > 0.0) || sx < 0.0 || sy < 0.0)
        fail("invalid measurement scale");
    const double fx = sx / den, fy = sy / den;
    const auto& pts = spec.points;
    switch (spec.kind) {
    case MeasureKind::Angle: {
        if (pts.size() < 3)
            fail("an angle measurement needs three points");
        return measureAngleDegrees(pts);
    }
    case MeasureKind::Radius:
    case MeasureKind::Diameter: {
        if (pts.size() < 3)
            fail("a radius measurement needs at least three points");
        if (std::fabs(sx - sy) > 1e-9 * std::max(std::fabs(sx), std::fabs(sy)))
            fail("a radius or diameter needs the same scale along X and Y");
        double cx = 0.0, cy = 0.0, r = 0.0;
        if (!fitMeasureCircle(pts, cx, cy, r))
            fail("the points do not define a circle");
        return r * (spec.kind == MeasureKind::Diameter ? 2.0 : 1.0) * fx;
    }
    case MeasureKind::Area: {
        if (pts.size() < 3)
            fail("an area measurement needs at least three points");
        double sum = 0.0;
        for (size_t i = 0; i < pts.size(); ++i) {
            const auto& a = pts[i];
            const auto& b = pts[(i + 1) % pts.size()];
            sum += static_cast<double>(a[0]) * b[1] - static_cast<double>(b[0]) * a[1];
        }
        return std::fabs(sum) * 0.5 * fx * fy * spec.areaFactor;
    }
    default: {
        double raw = 0.0;
        for (size_t i = 1; i < pts.size(); ++i) {
            const double dx = (static_cast<double>(pts[i][0]) - pts[i - 1][0]) * fx;
            const double dy = (static_cast<double>(pts[i][1]) - pts[i - 1][1]) * fy;
            raw += std::sqrt(dx * dx + dy * dy);
        }
        if (spec.kind == MeasureKind::Perimeter && pts.size() > 2) {
            const double dx = (static_cast<double>(pts.front()[0]) - pts.back()[0]) * fx;
            const double dy = (static_cast<double>(pts.front()[1]) - pts.back()[1]) * fy;
            raw += std::sqrt(dx * dx + dy * dy);
        }
        return raw;
    }
    }
}

double Document::measureValue(MeasureKind kind, const std::vector<std::array<float, 2>>& points,
                              double ratioNumerator, double ratioDenominator)
{
    if (points.size() < 2 || ratioDenominator == 0.0)
        return 0.0;
    MeasureSpec spec;
    spec.kind = kind;
    spec.points = points;
    spec.ratioNumerator = ratioNumerator;
    spec.ratioDenominator = ratioDenominator;
    try {
        return measureValueScaled(spec);
    } catch (...) {
        return 0.0;
    }
}

Document::AnnotRef Document::addMeasurement(int page, const MeasureSpec& spec)
{
    checkOpenImpl(*m_impl);
    const double value = measureValueScaled(spec);
    const std::string kindName = measureKindName(spec.kind);
    double sx = 1.0, sy = 1.0, den = 1.0;
    measureScaleOf(spec, sx, sy, den);
    std::string label;
    if (spec.kind == MeasureKind::Angle)
        label = formatMeasure(value, "") + "\xC2\xB0";
    else if (spec.kind == MeasureKind::Diameter)
        label = "\xC3\x98 " + formatMeasure(value, spec.unit);
    else if (spec.kind == MeasureKind::Radius)
        label = "R " + formatMeasure(value, spec.unit);
    else
        label = formatMeasure(value, spec.unit);

    // The geometry drawn on the page: the polyline itself for distance/perimeter/area,
    // the arc between the arms for an angle, centre-to-rim segment for radius/diameter.
    std::vector<std::array<float, 2>> drawPts = spec.points;
    AnnotKind annotKind = spec.kind == MeasureKind::Area ? AnnotKind::Polygon : AnnotKind::PolyLine;
    if (spec.kind == MeasureKind::Angle) {
        const auto& a = spec.points[0];
        const auto& v = spec.points[1];
        const auto& b = spec.points[2];
        const double ax = static_cast<double>(a[0]) - v[0], ay = static_cast<double>(a[1]) - v[1];
        const double bx = static_cast<double>(b[0]) - v[0], by = static_cast<double>(b[1]) - v[1];
        const double la = std::hypot(ax, ay), lb = std::hypot(bx, by);
        if (la > 0.0 && lb > 0.0) {
            const double r = std::max(20.0, 0.5 * std::min(la, lb));
            double dAng = std::atan2(by, bx) - std::atan2(ay, ax);
            while (dAng > 3.141592653589793) dAng -= 2.0 * 3.141592653589793;
            while (dAng < -3.141592653589793) dAng += 2.0 * 3.141592653589793;
            const int steps = std::max(1, static_cast<int>(std::ceil(std::fabs(dAng) / (3.0 * 3.14159265358979323846 / 180.0))));
            const double start = std::atan2(ay, ax);
            drawPts.clear();
            for (int i = 0; i <= steps; ++i) {
                const double t = start + dAng * static_cast<double>(i) / static_cast<double>(steps);
                drawPts.push_back({ static_cast<float>(v[0] + r * std::cos(t)),
                                    static_cast<float>(v[1] + r * std::sin(t)) });
            }
        }
    } else if (spec.kind == MeasureKind::Radius || spec.kind == MeasureKind::Diameter) {
        double cx = 0.0, cy = 0.0, r = 0.0;
        if (fitMeasureCircle(spec.points, cx, cy, r))
            drawPts = { { static_cast<float>(cx), static_cast<float>(cy) }, spec.points.front() };
    }

    AnnotSpec annot;
    annot.kind = annotKind;
    annot.points = drawPts;
    annot.contents = label;
    float x0 = drawPts[0][0], y0 = drawPts[0][1], x1 = x0, y1 = y0;
    for (const auto& pt : drawPts) {
        x0 = std::min(x0, pt[0]); y0 = std::min(y0, pt[1]);
        x1 = std::max(x1, pt[0]); y1 = std::max(y1, pt[1]);
    }
    annot.x0 = x0; annot.y0 = y0; annot.x1 = x1; annot.y1 = y1;
    AnnotRef ref;
    // One edit step: the annotation plus its measurement dictionary (the standard /S /RL
    // and /R entries alongside PDFbin's own scale/value keys, read back by measurements()).
    // Angles carry no /Measure (the value is scale-free); they keep /PBMeasureKind only.
    runEdit("Add measurement", Right::Annotate, [&] {
        ref = addAnnotation(page, annot);
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_page* pg = loadPageRaw(ctx, doc, ref.page);
        mupdf::PageRef keep(ctx, &pg->super);
        pdf_annot* target = annotAt(ctx, pg, ref.index);
        if (!target)
            fail("the measurement annotation was not found");
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* obj = pdf_resolve_indirect(c, pdf_annot_obj(c, target));
            pdf_dict_put_name(c, obj, pdf_new_name(c, "PBMeasureKind"), kindName.c_str());
            if (spec.kind == MeasureKind::Angle) {
                pdf_dict_put_drop(c, obj, pdf_new_name(c, "PBValue"), pdf_new_real(c, static_cast<float>(value)));
                pdf_update_annot(c, target);
                return;
            }
            pdf_obj* measure = pdf_new_dict(c, doc, 10);
            pdf_dict_put_name(c, measure, PDF_NAME(Type), "Measure");
            pdf_dict_put_name(c, measure, PDF_NAME(S), "RL");
            pdf_obj* ratio = pdf_new_array(c, doc, 3);
            pdf_array_push_drop(c, ratio, pdf_new_real(c, static_cast<float>(sx)));
            pdf_array_push_drop(c, ratio, pdf_new_real(c, static_cast<float>(sy)));
            pdf_array_push_drop(c, ratio, pdf_new_real(c, static_cast<float>(den)));
            pdf_dict_put_drop(c, measure, PDF_NAME(R), ratio);
            pdf_obj* unit = pdf_new_text_string(c, spec.unit.c_str());
            pdf_dict_put_drop(c, measure, PDF_NAME(U), unit);
            pdf_dict_put_drop(c, measure, pdf_new_name(c, "PBValue"), pdf_new_real(c, static_cast<float>(value)));
            pdf_dict_put_name(c, measure, pdf_new_name(c, "PBKind"), kindName.c_str());
            pdf_dict_put_drop(c, measure, pdf_new_name(c, "PBScaleX"), pdf_new_real(c, static_cast<float>(sx)));
            pdf_dict_put_drop(c, measure, pdf_new_name(c, "PBScaleY"), pdf_new_real(c, static_cast<float>(sy)));
            pdf_dict_put_drop(c, measure, pdf_new_name(c, "PBScaleDen"), pdf_new_real(c, static_cast<float>(den)));
            pdf_dict_put_drop(c, measure, pdf_new_name(c, "PBAreaFactor"), pdf_new_real(c, static_cast<float>(spec.areaFactor)));
            pdf_dict_put_drop(c, obj, pdf_new_name(c, "Measure"), measure);
            pdf_update_annot(c, target);
        });
    });
    return ref;
}

std::vector<std::array<float, 2>> Document::measureSnapTargets(int page) const
{
    std::vector<std::array<float, 2>> out;
    if (!isOpen() || page < 0 || page >= pageCount())
        return out;
    const size_t cap = 200000;
    if (const auto layer = textLayer(page)) {
        for (const auto& g : layer->glyphs) {
            for (int k = 0; k < 4; ++k)
                out.push_back({ g.qx[k], g.qy[k] });
            const float mx = (g.x0 + g.x1) * 0.5f;
            out.push_back({ mx, (g.y0 + g.y1) * 0.5f });
            out.push_back({ mx, g.y0 });
            out.push_back({ mx, g.y1 });
            if (out.size() >= cap)
                break;
        }
    }
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    pdf_page* pg = loadPageRaw(ctx, doc, page);
    mupdf::PageRef keep(ctx, &pg->super);
    for (pdf_annot* annot = nullptr;;) {
        guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
        if (!annot)
            break;
        guarded(ctx, [&](fz_context* c) {
            const int n = pdf_annot_vertex_count(c, annot);
            for (int i = 0; i < n; ++i) {
                const fz_point pt = pdf_annot_vertex(c, annot, i);
                out.push_back({ pt.x, pt.y });
            }
            const fz_rect r = pdf_annot_rect(c, annot);
            out.push_back({ r.x0, r.y0 });
            out.push_back({ r.x1, r.y0 });
            out.push_back({ r.x0, r.y1 });
            out.push_back({ r.x1, r.y1 });
        });
        if (out.size() >= cap)
            break;
    }
    return out;
}

std::vector<Document::RedactFinding> Document::auditRedactions() const
{
    std::vector<RedactFinding> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        std::vector<std::array<float, 4>> marks;
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        for (pdf_annot* annot = nullptr;;) {
            guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
            if (!annot)
                break;
            if (!isRedactAnnot(ctx, annot))
                continue;
            fz_rect r = fz_empty_rect;
            guarded(ctx, [&](fz_context* c) { r = pdf_annot_rect(c, annot); });
            const std::array<float, 4> rect = { r.x0, r.y0, r.x1, r.y1 };
            marks.push_back(rect);
            out.push_back(RedactFinding{ "unapplied-mark", p, rect, "" });
        }
        if (marks.empty())
            continue;
        const auto layer = textLayer(p);
        if (!layer)
            continue;
        // Text a mark is about to cover: consecutive covered glyphs on one line form
        // one finding, carrying the text that would disappear.
        bool open = false;
        uint32_t runLine = 0;
        RedactFinding run;
        const auto flush = [&]() {
            if (open && !run.text.empty())
                out.push_back(run);
            open = false;
            run.text.clear();
        };
        for (size_t i = 0; i < layer->glyphs.size(); ++i) {
            const auto& g = layer->glyphs[i];
            bool covered = false;
            for (const auto& m : marks) {
                if (g.x0 >= m[0] - 0.5f && g.y0 >= m[1] - 0.5f && g.x1 <= m[2] + 0.5f && g.y1 <= m[3] + 0.5f) {
                    covered = true;
                    break;
                }
            }
            if (!covered || g.text == " ") {
                flush();
                continue;
            }
            if (open && (layer->lineOf[i] != runLine || run.rect[0] > g.x0 || g.x0 > run.rect[2] + 2.0f))
                flush();
            if (!open) {
                open = true;
                runLine = layer->lineOf[i];
                run = RedactFinding{ "covered-text", p, { g.x0, g.y0, g.x1, g.y1 }, "" };
            } else {
                run.rect[0] = std::min(run.rect[0], g.x0);
                run.rect[1] = std::min(run.rect[1], g.y0);
                run.rect[2] = std::max(run.rect[2], g.x1);
                run.rect[3] = std::max(run.rect[3], g.y1);
            }
            if (i < layer->spaceBefore.size() && layer->spaceBefore[i] && !run.text.empty())
                run.text += ' ';
            run.text += g.text;
        }
        flush();
    }
    return out;
}

std::vector<Document::MeasurementInfo> Document::measurements() const
{
    std::vector<MeasurementInfo> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        int index = 0;
        for (pdf_annot* annot = nullptr;; ++index) {
            guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
            if (!annot)
                break;
            bool isMeasure = false;
            MeasurementInfo info;
            info.page = p;
            info.ref = AnnotRef{ p, index };
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* obj = pdf_resolve_indirect(c, pdf_annot_obj(c, annot));
                const std::string objKind = obj ? objText(c, pdf_dict_get(c, obj, pdf_new_name(c, "PBMeasureKind"))) : std::string();
                pdf_obj* measure = obj ? pdf_resolve_indirect(c, pdf_dict_get(c, obj, pdf_new_name(c, "Measure"))) : nullptr;
                if (measure && pdf_is_dict(c, measure) && pdf_dict_get(c, measure, pdf_new_name(c, "PBValue"))) {
                    isMeasure = true;
                    info.kind = measureKindFromName(objText(c, pdf_dict_get(c, measure, pdf_new_name(c, "PBKind"))));
                    info.unit = objText(c, pdf_dict_get(c, measure, PDF_NAME(U)));
                    info.value = static_cast<double>(pdf_to_real(c, pdf_dict_get(c, measure, pdf_new_name(c, "PBValue"))));
                } else if (!objKind.empty() && pdf_dict_get(c, obj, pdf_new_name(c, "PBValue"))) {
                    // Angle: scale-free value kept on the annotation itself, no /Measure.
                    isMeasure = true;
                    info.kind = measureKindFromName(objKind);
                    info.unit = info.kind == MeasureKind::Angle ? "\xC2\xB0" : "";
                    info.value = static_cast<double>(pdf_to_real(c, pdf_dict_get(c, obj, pdf_new_name(c, "PBValue"))));
                } else {
                    return;
                }
                if (const char* s = pdf_annot_contents(c, annot))
                    info.label = s;
                if (info.label.empty())
                    info.label = formatMeasure(info.value, info.unit);
            });
            if (isMeasure)
                out.push_back(std::move(info));
        }
    }
    return out;
}

std::string Document::measurementsCsv() const
{
    std::string out = "page,kind,label,value,unit\n";
    for (const MeasurementInfo& m : measurements()) {
        out += std::to_string(m.page + 1);
        out += ',';
        out += measureKindName(m.kind);
        out += ',';
        out += m.label;
        out += ',';
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.4f", m.value);
        out += buf;
        out += ',';
        out += m.unit;
        out += '\n';
    }
    return out;
}

} // namespace pdfbin
