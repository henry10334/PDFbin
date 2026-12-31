// New documents (pdfcraft create/src/lib.rs `blank`, and the byte sources the session and the
// CLI open): what a document is before its first save. A new document has no file yet: nothing
// for an incremental save to copy in front, no original bytes to undo back to; its first save is
// always a full rewrite (Document::canSaveIncrementally), after which it is an ordinary file.
#include "engine/organize.h"
#include "util.h"
#include <cmath>
#include <memory>
#include <new>

namespace pdfbin {

using mupdf::Context;
using mupdf::Error;
using mupdf::guarded;
using organize::fail;

// The largest page side PDF allows (pdfcraft create MAX_SIDE): 200 inches.
constexpr double kMaxSide = 14400.0;
constexpr int kMaxBlankPages = 10000;

namespace {

// A page side PDF allows (pdfcraft create: 3 to MAX_SIDE points, finite).
bool sideOk(double v)
{
    return std::isfinite(v) && v >= 3.0 && v <= kMaxSide;
}

} // namespace

// ============================================================================================
// Document::blank
// ============================================================================================

// A document of `count` empty pages of `width` x `height` points (pdfcraft `blank`): each page
// is a /Type /Page with a /MediaBox, an empty /Resources and no /Contents; the page tree's
// /Kids and /Count are written once at the end (pdfcraft `Pages::finish`).
std::unique_ptr<Document> Document::blank(double width, double height, int count)
{
    if (!sideOk(width) || !sideOk(height) || count < 1 || count > kMaxBlankPages)
        fail("invalid page size or count");
    Context& ctx = sharedContext();
    fz_context* c = ctx.get();
    fz_document* handle = organize::newDocumentHandle(c);
    try {
        pdf_document* doc = pdfOf(handle);
        // Reserved first: a push inside the guarded() must not throw through MuPDF's fz_try.
        std::vector<int> pages;
        pages.reserve(static_cast<size_t>(count));
        guarded(c, [&](fz_context* cc) {
            pdf_obj* root = pdf_dict_get(cc, pdf_trailer(cc, doc), PDF_NAME(Root));
            pdf_obj* pagesTree = pdf_dict_get(cc, root, PDF_NAME(Pages));
            for (int i = 0; i < count; ++i) {
                pdf_obj* page = pdf_new_dict(cc, doc, 4);
                pdf_dict_put(cc, page, PDF_NAME(Type), PDF_NAME(Page));
                pdf_dict_put(cc, page, PDF_NAME(Parent), pagesTree);
                pdf_obj* box = pdf_new_array(cc, doc, 4);
                pdf_array_push_real(cc, box, 0.0);
                pdf_array_push_real(cc, box, 0.0);
                pdf_array_push_real(cc, box, width);
                pdf_array_push_real(cc, box, height);
                pdf_dict_put_drop(cc, page, PDF_NAME(MediaBox), box);
                pdf_dict_put_drop(cc, page, PDF_NAME(Resources), pdf_new_dict(cc, doc, 0));
                pdf_obj* ref = pdf_add_object_drop(cc, doc, page);
                pages.push_back(pdf_to_num(cc, ref));
                pdf_drop_obj(cc, ref);
            }
            pdf_dict_put_int(cc, pagesTree, PDF_NAME(Count), count);
            pdf_obj* kids = pdf_new_array(cc, doc, static_cast<int>(pages.size()));
            for (int num : pages)
                pdf_array_push_drop(cc, kids, pdf_new_indirect(cc, doc, num, 0));
            pdf_dict_put_drop(cc, pagesTree, PDF_NAME(Kids), kids);
        });
    } catch (...) {
        organize::dropHandle(c, handle);
        throw;
    }
    return organize::adoptNew(handle);
}

// ============================================================================================
// Document::fromBytes
// ============================================================================================

// A document from PDF bytes (recovery copies, the CLI, tests): unsaved until a save, wherever
// the bytes came from.
std::unique_ptr<Document> Document::fromBytes(const std::vector<uint8_t>& bytes, const std::string& password)
{
    std::unique_ptr<Document> out(new Document());
    out->openBytes(bytes, password);
    return out;
}

} // namespace pdfbin

namespace pdfbin {

// ============================================================================================
// Document::fromImageBytes / fromImages / fromText / fromFile (build 28: pdfcraft create)
// ============================================================================================

namespace {

// One finished page being built through the recording device.
struct PageBuild {
    fz_device* dev = nullptr;
    pdf_obj* resources = nullptr;
    fz_buffer* contents = nullptr;
};

void beginPage(fz_context* ctx, pdf_document* doc, fz_rect mediabox, PageBuild& out)
{
    guarded(ctx, [&](fz_context* c) {
        out.dev = pdf_page_write(c, doc, mediabox, &out.resources, &out.contents);
    });
}

void finishPage(fz_context* ctx, pdf_document* doc, const PageBuild& build, fz_rect mediabox, int rotate = 0)
{
    guarded(ctx, [&](fz_context* c) {
        fz_close_device(c, build.dev);
        fz_drop_device(c, build.dev);
        pdf_obj* page = pdf_add_page(c, doc, mediabox, rotate, build.resources, build.contents);
        pdf_insert_page(c, doc, -1, page);
        pdf_drop_obj(c, page);
        pdf_drop_obj(c, build.resources);
        fz_drop_buffer(c, build.contents);
    });
}

void buildImagePage(fz_context* ctx, pdf_document* doc, const std::vector<uint8_t>& bytes,
                    const Document::ImageOptions& options)
{
    fz_buffer* buf = nullptr;
    guarded(ctx, [&](fz_context* c) { buf = fz_new_buffer_from_copied_data(c, bytes.data(), bytes.size()); });
    mupdf::Owner<fz_buffer, fz_drop_buffer> bufOwner(ctx, buf);
    fz_image* img = nullptr;
    guarded(ctx, [&](fz_context* c) { img = fz_new_image_from_buffer(c, buf); });
    mupdf::Owner<fz_image, fz_drop_image> image(ctx, img);
    int w = 0, h = 0;
    uint8_t orientation = 1;
    fz_matrix immat = fz_identity;
    guarded(ctx, [&](fz_context* c) {
        w = img->w;
        h = img->h;
        orientation = fz_image_orientation(c, img);
        immat = fz_image_orientation_matrix(c, img);
    });
    if (w <= 0 || h <= 0)
        fail("the image has no size");
    const bool swapped = (orientation >= 2 && orientation <= 4) || orientation >= 6;
    const float iw = static_cast<float>(swapped ? h : w);
    const float ih = static_cast<float>(swapped ? w : h);
    // Page size from the resolution: an explicit dpi wins; otherwise the image's own
    // embedded resolution (0 = unknown -> 72 dpi, one point per pixel).
    int embeddedDpi = 0;
    guarded(ctx, [&](fz_context* c) { embeddedDpi = img->xres; });
    const double dpi = options.dpi > 0.0 ? options.dpi
                                       : (options.embeddedResolution && embeddedDpi > 0 ? embeddedDpi : 72.0);
    const float pw = static_cast<float>(iw * 72.0 / dpi);
    const float ph = static_cast<float>(ih * 72.0 / dpi);
    float mediaboxW = pw, mediaboxH = ph;
    float dw = pw, dh = ph, dx = 0.0f, dy = 0.0f;
    if (options.pageMode == Document::ImagePageMode::Fixed) {
        mediaboxW = std::max(1.0f, options.fixedWidth);
        mediaboxH = std::max(1.0f, options.fixedHeight);
        const float fit = std::min(mediaboxW / pw, mediaboxH / ph);
        dw = pw * fit;
        dh = ph * fit;
        dx = (mediaboxW - dw) * 0.5f;
        dy = (mediaboxH - dh) * 0.5f;
    }
    const fz_rect mediabox = fz_make_rect(0, 0, mediaboxW, mediaboxH);
    PageBuild build;
    beginPage(ctx, doc, mediabox, build);
    guarded(ctx, [&](fz_context* c) {
        fz_matrix m = fz_concat(fz_post_scale(immat, dw, dh), fz_translate(dx, dy));
        fz_fill_image(c, build.dev, img, m, 1.0f, fz_default_color_params);
    });
    finishPage(ctx, doc, build, mediabox);
}

// Splits UTF-8 text into words measured with `font` at `size`, wrapping at `width`.
std::vector<std::string> wrapLines(fz_context* ctx, fz_font* font, double size, double width, const std::string& text)
{
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos)
            nl = text.size();
        std::string para = text.substr(pos, nl - pos);
        if (!para.empty() && para.back() == '\r')
            para.pop_back();
        if (para.empty()) {
            lines.push_back({});
        } else {
            std::string line;
            size_t at = 0;
            while (at < para.size()) {
                size_t sp = para.find(' ', at);
                if (sp == std::string::npos)
                    sp = para.size();
                std::string word = para.substr(at, sp - at);
                const std::string trial = line.empty() ? word : line + " " + word;
                float tw = 0.0f;
                guarded(ctx, [&](fz_context* c) {
                    fz_matrix trm = fz_scale(static_cast<float>(size), static_cast<float>(-size));
                    tw = fz_measure_string(c, font, trm, trial.c_str(), 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET).e;
                });
                if (!line.empty() && tw > width) {
                    lines.push_back(line);
                    line = word;
                } else {
                    line = trial;
                }
                at = sp + 1;
            }
            lines.push_back(line);
        }
        if (nl >= text.size())
            break;
        pos = nl + 1;
    }
    return lines;
}

} // namespace

std::unique_ptr<Document> Document::fromImageBytes(const std::vector<uint8_t>& bytes, const std::string& /*name*/)
{
    if (bytes.empty())
        fail("the image is empty");
    Context& ctx = sharedContext();
    fz_context* c = ctx.get();
    fz_document* handle = organize::newDocumentHandle(c);
    try {
        ImageOptions opts;
        opts.embeddedResolution = false;   // single-image inserts stay one point per pixel
        buildImagePage(c, pdfOf(handle), bytes, opts);
    } catch (...) {
        organize::dropHandle(c, handle);
        throw;
    }
    return organize::adoptNew(handle);
}

std::unique_ptr<Document> Document::fromImages(const std::vector<std::wstring>& paths)
{
    return fromImages(paths, ImageOptions{});
}

std::unique_ptr<Document> Document::fromImages(const std::vector<std::wstring>& paths, const ImageOptions& options)
{
    if (paths.empty())
        fail("no images were given");
    if (options.dpi != 0.0 && (options.dpi < 1.0 || options.dpi > 1200.0))
        fail("the image resolution must be between 1 and 1200 dpi");
    Context& ctx = sharedContext();
    fz_context* c = ctx.get();
    fz_document* handle = organize::newDocumentHandle(c);
    try {
        pdf_document* doc = pdfOf(handle);
        for (const std::wstring& path : paths) {
            fz_buffer* buf = nullptr;
            guarded(c, [&](fz_context* cc) { buf = fz_read_file(cc, util::wideToUtf8(path).c_str()); });
            mupdf::Owner<fz_buffer, fz_drop_buffer> owner(c, buf);
            if (!buf)
                fail("an image could not be read");
            std::vector<uint8_t> bytes(buf->data, buf->data + buf->len);
            buildImagePage(c, doc, bytes, options);
        }
    } catch (...) {
        organize::dropHandle(c, handle);
        throw;
    }
    return organize::adoptNew(handle);
}

std::unique_ptr<Document> Document::fromText(const std::string& utf8, double fontSize, double width, double height)
{
    if (!sideOk(width) || !sideOk(height) || !(fontSize > 0.0) || fontSize > 720.0)
        fail("invalid page size or font size");
    Context& ctx = sharedContext();
    fz_context* c = ctx.get();
    fz_document* handle = organize::newDocumentHandle(c);
    try {
        pdf_document* doc = pdfOf(handle);
        fz_font* fontRaw = nullptr;
        guarded(c, [&](fz_context* cc) { fontRaw = fz_new_base14_font(cc, "Times-Roman"); });
        mupdf::Owner<fz_font, fz_drop_font> font(c, fontRaw);
        const double margin = fontSize * 4.0;
        const double lineH = fontSize * 1.3;
        const double textW = width - margin * 2.0;
        const std::vector<std::string> lines = wrapLines(c, font.get(), fontSize, textW, utf8);
        const int perPage = std::max(1, static_cast<int>((height - margin * 2.0) / lineH));
        const float black[3] = { 0, 0, 0 };
        for (size_t start = 0;; start += static_cast<size_t>(perPage)) {
            const fz_rect mediabox = fz_make_rect(0, 0, static_cast<float>(width), static_cast<float>(height));
            PageBuild build;
            beginPage(c, doc, mediabox, build);
            const size_t end = std::min(lines.size(), start + static_cast<size_t>(perPage));
            for (size_t i = start; i < end; ++i) {
                const double y = margin + static_cast<double>(i - start) * lineH + fontSize;
                guarded(c, [&](fz_context* cc) {
                    fz_text* t = fz_new_text(cc);
                    fz_var(t);
                    fz_try(cc) {
                        fz_matrix trm = fz_scale(static_cast<float>(fontSize), static_cast<float>(-fontSize));
                        fz_show_string(cc, t, font.get(), trm, lines[i].c_str(), 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
                        fz_fill_text(cc, build.dev, t, fz_translate(static_cast<float>(margin), static_cast<float>(y)),
                                     fz_device_rgb(cc), black, 1.0f, fz_default_color_params);
                    }
                    fz_always(cc) { fz_drop_text(cc, t); }
                    fz_catch(cc) { fz_rethrow(cc); }
                });
            }
            finishPage(c, doc, build, mediabox);
            if (end >= lines.size())
                break;
        }
        if (lines.empty()) {
            const fz_rect mediabox = fz_make_rect(0, 0, static_cast<float>(width), static_cast<float>(height));
            PageBuild build;
            beginPage(c, doc, mediabox, build);
            finishPage(c, doc, build, mediabox);
        }
    } catch (...) {
        organize::dropHandle(c, handle);
        throw;
    }
    return organize::adoptNew(handle);
}

std::unique_ptr<Document> Document::fromFile(const std::wstring& path, const std::string& password)
{
    // A PDF is returned as it is; anything else MuPDF can open (XPS, EPUB, CBZ, images...) is
    // converted page by page to image pages at 150 dpi (pdfcraft create::from_file).
    std::unique_ptr<Document> asIs(new Document());
    try {
        asIs->open(path);
        if (asIs->needsPassword())
            asIs->unlock(password);
        // The format metadata says whether MuPDF itself treated it as a PDF.
        if (asIs->metadata(meta::kFormat).rfind("PDF", 0) == 0)  // "PDF 1.7" etc.
            return asIs;
    } catch (const mupdf::Error&) {
        // Not openable as a document this way: fall through to the generic handler below.
    } catch (...) {
    }
    Context& ctx = sharedContext();
    fz_context* c = ctx.get();
    fz_document* handle = nullptr;
    guarded(c, [&](fz_context* cc) { handle = fz_open_document(cc, util::wideToUtf8(path).c_str()); });
    mupdf::DocumentRef source(c, handle);
    if (!source)
        fail("the file could not be opened");
    if (!password.empty()) {
        bool ok = false;
        guarded(c, [&](fz_context* cc) { ok = fz_authenticate_password(cc, handle, password.c_str()) != 0; });
        (void)ok;
    }
    fz_document* outHandle = organize::newDocumentHandle(c);
    try {
        pdf_document* out = pdfOf(outHandle);
        int count = 0;
        guarded(c, [&](fz_context* cc) { count = fz_count_pages(cc, handle); });
        for (int i = 0; i < count; ++i) {
            fz_page* pageRaw = nullptr;
            guarded(c, [&](fz_context* cc) { pageRaw = fz_load_page(cc, handle, i); });
            mupdf::PageRef page(c, pageRaw);
            fz_rect bound = fz_empty_rect;
            guarded(c, [&](fz_context* cc) { bound = fz_bound_page(cc, pageRaw); });
            const double scale = 150.0 / 72.0;
            fz_pixmap* pixRaw = nullptr;
            guarded(c, [&](fz_context* cc) {
                fz_matrix m = fz_scale(static_cast<float>(scale), static_cast<float>(scale));
                pixRaw = fz_new_pixmap_from_page(cc, pageRaw, m, fz_device_rgb(cc), 0);
            });
            mupdf::PixmapRef pix(c, pixRaw);
            fz_image* imgRaw = nullptr;
            guarded(c, [&](fz_context* cc) { imgRaw = fz_new_image_from_pixmap(cc, pixRaw, nullptr); });
            mupdf::Owner<fz_image, fz_drop_image> image(c, imgRaw);
            const float pw = static_cast<float>(bound.x1 - bound.x0);
            const float ph = static_cast<float>(bound.y1 - bound.y0);
            const fz_rect mediabox = fz_make_rect(0, 0, pw, ph);
            PageBuild build;
            beginPage(c, out, mediabox, build);
            guarded(c, [&](fz_context* cc) {
                fz_matrix m = fz_scale(pw, ph);
                fz_fill_image(cc, build.dev, imgRaw, m, 1.0f, fz_default_color_params);
            });
            finishPage(c, out, build, mediabox);
        }
        if (count == 0)
            fail("the file has no pages");
    } catch (...) {
        organize::dropHandle(c, outHandle);
        throw;
    }
    return organize::adoptNew(outHandle);
}

} // namespace pdfbin
