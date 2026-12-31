// Edit a PDF: content, stamps, links, find & replace, JavaScript (pdfcraft edit / links / js;
// build 28, milestone M5 engine; reader extras and the JS console API ride along).
//
// New drawing (text, images, header/footer, watermark, background, Bates numbers) goes through
// pagewrite::recordOnPage: each stamp is recorded against fresh resources, merged into the
// page's own with unique names, and attached as a content stream carrying a marker comment
// (stampMarker), so update/remove only ever take PDFbin's own stamp. Text replacement and
// recolouring redact the old glyphs with MuPDF's content-stream redaction (one mark at a time,
// pdf_apply_redaction) and write the new text in their place.
#include "engine/organize.h"
#include "engine/pagewrite.h"
#include "util.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>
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

using FontOwner = mupdf::Owner<fz_font, fz_drop_font>;

FontOwner fontFor(fz_context* ctx, const std::string& name)
{
    try {
        return FontOwner(ctx, pagewrite::base14Font(ctx, name));
    } catch (...) {
        return FontOwner(ctx, pagewrite::base14Font(ctx, "Helvetica"));
    }
}

// The baseline/size a replacement line gets inside a glyph box (displayed points).
float baselineFor(float y0, float y1) { return y1 - 0.20f * (y1 - y0); }
double sizeFor(float y0, float y1)
{
    const double s = static_cast<double>(y1 - y0) * 0.80;
    return std::min(400.0, std::max(4.0, s));
}

// Redacts exactly `rect` (displayed points) on one page with a throwaway Redact mark, using
// `opts`; the mark itself is deleted by pdf_apply_redaction.
void applyRedactionRect(fz_context* ctx, pdf_document* doc, int pageIndex, const fz_rect& rect,
                        const pdf_redact_options& opts)
{
    pdf_page* pg = loadPageRaw(ctx, doc, pageIndex);
    mupdf::PageRef keep(ctx, &pg->super);
    pdf_annot* annot = nullptr;
    guarded(ctx, [&](fz_context* c) {
        annot = pdf_create_annot(c, pg, PDF_ANNOT_REDACT);
        pdf_set_annot_rect(c, annot, rect);
        pdf_update_annot(c, annot);
    });
    mupdf::Owner<pdf_annot, pdf_drop_annot> owner(ctx, annot);
    pdf_redact_options copy = opts;
    guarded(ctx, [&](fz_context* c) { pdf_apply_redaction(c, annot, &copy); });
}

pdf_redact_options textOnlyRedaction()
{
    pdf_redact_options o{};
    o.black_boxes = 0;
    o.image_method = PDF_REDACT_IMAGE_NONE;
    o.line_art = PDF_REDACT_LINE_ART_NONE;
    o.text = PDF_REDACT_TEXT_REMOVE;
    return o;
}

// The pages a stamp applies to: the given list (valid ones, in order) or every page.
std::vector<int> stampPages(const std::vector<int>& wanted, int count)
{
    std::vector<int> pages;
    if (wanted.empty()) {
        for (int i = 0; i < count; ++i)
            pages.push_back(i);
        return pages;
    }
    for (int p : wanted)
        if (p >= 0 && p < count)
            pages.push_back(p);
    return pages;
}

std::string expandStampTokens(const std::string& text, int page, int pages, Document& self)
{
    std::string out;
    for (size_t i = 0; i < text.size();) {
        if (text[i] == '{') {
            const size_t close = text.find('}', i);
            if (close != std::string::npos) {
                const std::string token = text.substr(i + 1, close - i - 1);
                std::string value;
                if (token == "page") value = std::to_string(page + 1);
                else if (token == "pages") value = std::to_string(pages);
                else if (token == "date" || token == "time") {
                    const std::time_t now = std::time(nullptr);
                    std::tm tmv{};
#if defined(_WIN32)
                    localtime_s(&tmv, &now);
#else
                    localtime_r(&now, &tmv);
#endif
                    char buf[64];
                    std::strftime(buf, sizeof buf, token == "date" ? "%Y-%m-%d" : "%H:%M", &tmv);
                    value = buf;
                } else if (token == "title") {
                    value = self.metadata(meta::kTitle);
                } else if (token == "filename") {
                    value = util::wideToUtf8(self.path());
                    const size_t slash = value.find_last_of("/\\");
                    if (slash != std::string::npos)
                        value = value.substr(slash + 1);
                }
                if (!value.empty() || token == "page" || token == "pages" || token == "date" || token == "time") {
                    out += value;
                    i = close + 1;
                    continue;
                }
            }
        }
        out.push_back(text[i]);
        ++i;
    }
    return out;
}

// One glyph run to (re)draw after a redaction.
struct TextRun {
    std::string text;
    float x = 0;
    float baseline = 0;
    double size = 12.0;
    float color[3] = { 0, 0, 0 };
};

void drawRunsOnPage(fz_context* ctx, pdf_document* doc, int page, const std::vector<TextRun>& runs,
                    const std::string& fontName)
{
    if (runs.empty())
        return;
    FontOwner font = fontFor(ctx, fontName);
    pagewrite::recordOnPage(ctx, doc, page, false, "", [&](fz_context* c, fz_device* dev) {
        for (const TextRun& run : runs)
            pagewrite::drawTextLine(c, dev, font.get(), run.x, run.baseline, run.size, run.color, 1.0f, run.text);
    });
}

// The dominant (darkest) ink colour inside a displayed box, sampled from a 1x render:
// used to redraw replaced/recoloured text in something like its original colour.
std::array<float, 3> inkColorAt(const Document& self, int page, float x0, float y0, float x1, float y1)
{
    const PageBitmap bmp = self.renderPage(page, 1.0, false);
    if (bmp.empty() || bmp.stride <= 0)
        return { 0.0f, 0.0f, 0.0f };
    const int px0 = std::max(0, static_cast<int>(std::floor(x0)));
    const int py0 = std::max(0, static_cast<int>(std::floor(y0)));
    const int px1 = std::min(bmp.width, static_cast<int>(std::ceil(x1)));
    const int py1 = std::min(bmp.height, static_cast<int>(std::ceil(y1)));
    double best = 1e9;
    std::array<float, 3> color = { 0.0f, 0.0f, 0.0f };
    for (int y = py0; y < py1; ++y) {
        const uint8_t* row = bmp.pixels.data() + static_cast<size_t>(y) * bmp.stride;
        for (int x = px0; x < px1; ++x) {
            const uint8_t* px = row + static_cast<size_t>(x) * 4;  // BGRA premultiplied
            const double lum = 0.114 * px[0] + 0.587 * px[1] + 0.299 * px[2];
            if (px[3] > 20 && lum < best) {
                best = lum;
                const double a = px[3] / 255.0;
                color = { static_cast<float>(px[2] / 255.0 / a), static_cast<float>(px[1] / 255.0 / a),
                          static_cast<float>(px[0] / 255.0 / a) };
            }
        }
    }
    for (float& v : color)
        v = std::min(1.0f, std::max(0.0f, v));
    return color;
}

} // namespace

std::string Document::stampMarker(const char* kind)
{
    return std::string("PDFBIN-") + (kind ? kind : "") + "-v1";
}

// ============================================================================================
// Add text / image (pdfcraft edit)
// ============================================================================================

void Document::addText(int page, float x, float y, const std::string& text, const TextSpec& spec)
{
    checkOpenImpl(*m_impl);
    runEdit("Add text", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        FontOwner font = fontFor(ctx, spec.font);
        pagewrite::recordOnPage(ctx, doc, page, false, "", [&](fz_context* c, fz_device* dev) {
            pagewrite::drawTextLine(c, dev, font.get(), x, y, spec.size, spec.color, spec.opacity, text);
        });
    });
}

std::string Document::addTextBox(int page, const std::array<float, 4>& rect, const std::string& text,
                                 const TextSpec& spec)
{
    checkOpenImpl(*m_impl);
    const float width = rect[2] - rect[0];
    const float height = rect[3] - rect[1];
    if (width <= 0 || height <= 0)
        fail("the text box has no size");
    fz_context* ctx = ctxOf(*m_impl);
    FontOwner font = fontFor(ctx, spec.font);
    // Wrap first (reads only), then draw what fits inside one edit step.
    std::vector<std::string> lines;
    {
        size_t at = 0;
        while (at <= text.size()) {
            size_t nl = text.find('\n', at);
            if (nl == std::string::npos)
                nl = text.size();
            std::string para = text.substr(at, nl - at);
            if (!para.empty() && para.back() == '\r')
                para.pop_back();
            if (para.empty()) {
                lines.push_back({});
            } else {
                std::string line;
                size_t w = 0;
                while (w < para.size()) {
                    size_t sp = para.find(' ', w);
                    if (sp == std::string::npos)
                        sp = para.size();
                    const std::string word = para.substr(w, sp - w);
                    const std::string trial = line.empty() ? word : line + " " + word;
                    if (!line.empty() && pagewrite::textWidthPts(ctx, font.get(), spec.size, trial) > width) {
                        lines.push_back(line);
                        line = word;
                    } else {
                        line = trial;
                    }
                    w = sp + 1;
                }
                lines.push_back(line);
            }
            if (nl >= text.size())
                break;
            at = nl + 1;
        }
    }
    const double lineH = spec.size * 1.25;
    const int fit = height < spec.size ? 0 : static_cast<int>((height - spec.size) / lineH) + 1;
    const int drawn = std::min<int>(fit, static_cast<int>(lines.size()));
    std::string leftover;
    for (int i = drawn; i < static_cast<int>(lines.size()); ++i) {
        if (i > drawn)
            leftover += '\n';
        leftover += lines[static_cast<size_t>(i)];
    }
    if (drawn > 0) {
        runEdit("Add text", Right::Modify, [&] {
            pdf_document* doc = docOf(*m_impl);
            pagewrite::recordOnPage(ctx, doc, page, false, "", [&](fz_context* c, fz_device* dev) {
                for (int i = 0; i < drawn; ++i) {
                    const float baseline = rect[1] + static_cast<float>(spec.size + i * lineH);
                    pagewrite::drawTextLine(c, dev, font.get(), rect[0], baseline, spec.size,
                                            spec.color, spec.opacity, lines[static_cast<size_t>(i)]);
                }
            });
        });
    }
    return leftover;
}

void Document::addImage(int page, const std::array<float, 4>& rect, const std::vector<uint8_t>& imageBytes,
                        float opacity)
{
    checkOpenImpl(*m_impl);
    if (imageBytes.empty())
        fail("the image is empty");
    runEdit("Insert image", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        fz_buffer* buf = nullptr;
        guarded(ctx, [&](fz_context* c) { buf = fz_new_buffer_from_copied_data(c, imageBytes.data(), imageBytes.size()); });
        mupdf::Owner<fz_buffer, fz_drop_buffer> bufOwner(ctx, buf);
        fz_image* img = nullptr;
        guarded(ctx, [&](fz_context* c) { img = fz_new_image_from_buffer(c, buf); });
        mupdf::Owner<fz_image, fz_drop_image> image(ctx, img);
        fz_matrix orient = fz_identity;
        guarded(ctx, [&](fz_context* c) { orient = fz_image_orientation_matrix(c, img); });
        const float w = rect[2] - rect[0];
        const float h = rect[3] - rect[1];
        pagewrite::recordOnPage(ctx, doc, page, false, "", [&](fz_context* c, fz_device* dev) {
            fz_matrix m = fz_concat(fz_post_scale(orient, w, h), fz_translate(rect[0], rect[1]));
            fz_fill_image(c, dev, img, m, opacity, fz_default_color_params);
        });
    });
}

// ============================================================================================
// Replace / recolour text (pdfcraft edit)
// ============================================================================================

void Document::replaceTextLine(int page, int lineIndex, const std::string& newText)
{
    checkOpenImpl(*m_impl);
    const std::vector<TextLine> lines = textLines(page);
    if (lineIndex < 0 || lineIndex >= static_cast<int>(lines.size()))
        fail("that text line was not found");
    const TextLine& line = lines[static_cast<size_t>(lineIndex)];
    const fz_rect rect = fz_make_rect(line.x0, line.y0, line.x1, line.y1);
    const std::array<float, 3> ink = inkColorAt(*this, page, line.x0, line.y0, line.x1, line.y1);
    runEdit("Edit text", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        applyRedactionRect(ctx, doc, page, rect, textOnlyRedaction());
        if (!newText.empty()) {
            TextRun run;
            run.text = newText;
            run.x = line.x0;
            run.baseline = baselineFor(line.y0, line.y1);
            run.size = sizeFor(line.y0, line.y1);
            run.color[0] = ink[0]; run.color[1] = ink[1]; run.color[2] = ink[2];
            drawRunsOnPage(ctx, doc, page, { run }, "Helv");
        }
    });
}

int Document::recolorText(int page, const std::array<float, 4>& rect, const float rgb[3])
{
    checkOpenImpl(*m_impl);
    const auto layer = textLayer(page);
    if (!layer || layer->empty())
        return 0;
    const std::vector<size_t> inside = layer->glyphsIn(rect[0], rect[1], rect[2], rect[3]);
    if (inside.empty())
        return 0;
    // Group into contiguous same-line runs first; redact afterwards.
    struct Pending { std::vector<size_t> glyphs; fz_rect box; };
    std::vector<Pending> pendings;
    for (size_t gi : inside) {
        const auto& g = layer->glyphs[gi];
        if (!pendings.empty() && layer->lineOf[gi] == layer->lineOf[pendings.back().glyphs.back()] &&
            gi == pendings.back().glyphs.back() + 1) {
            Pending& p = pendings.back();
            p.glyphs.push_back(gi);
            p.box.x0 = std::min(p.box.x0, g.x0); p.box.y0 = std::min(p.box.y0, g.y0);
            p.box.x1 = std::max(p.box.x1, g.x1); p.box.y1 = std::max(p.box.y1, g.y1);
        } else {
            Pending p;
            p.glyphs = { gi };
            p.box = fz_make_rect(g.x0, g.y0, g.x1, g.y1);
            pendings.push_back(std::move(p));
        }
    }
    std::vector<TextRun> runs;
    std::vector<fz_rect> boxes;
    for (const Pending& p : pendings) {
        TextRun run;
        run.text = layer->textOf(p.glyphs.front(), p.glyphs.back() + 1);
        while (!run.text.empty() && run.text.back() == ' ')
            run.text.pop_back();
        run.x = p.box.x0;
        run.baseline = baselineFor(p.box.y0, p.box.y1);
        run.size = sizeFor(p.box.y0, p.box.y1);
        run.color[0] = rgb[0]; run.color[1] = rgb[1]; run.color[2] = rgb[2];
        runs.push_back(run);
        boxes.push_back(p.box);
    }
    runEdit("Recolour text", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        const pdf_redact_options opts = textOnlyRedaction();
        for (const fz_rect& box : boxes)
            applyRedactionRect(ctx, doc, page, box, opts);
        drawRunsOnPage(ctx, doc, page, runs, "Helv");
    });
    return static_cast<int>(inside.size());
}

// ============================================================================================
// Page images: list, move, delete (pdfcraft edit images)
// ============================================================================================

namespace {

struct PlacedImage {
    fz_rect rect = fz_empty_rect;   // displayed points
    fz_image* image = nullptr;      // kept reference (caller drops)
    int width = 0, height = 0;
};

struct ScanDevice {
    fz_device super;
    std::vector<PlacedImage>* out = nullptr;
};

void scanFillImage(fz_context* ctx, fz_device* dev, fz_image* img, fz_matrix ctm, float, fz_color_params)
{
    auto* sd = reinterpret_cast<ScanDevice*>(dev);
    PlacedImage p;
    p.rect = fz_transform_rect(fz_make_rect(0, 0, 1, 1), ctm);
    p.image = fz_keep_image(ctx, img);
    p.width = img->w;
    p.height = img->h;
    sd->out->push_back(p);
}

std::vector<PlacedImage> scanImages(fz_context* ctx, pdf_document* doc, int pageIndex)
{
    std::vector<PlacedImage> placed;
    pdf_page* pg = loadPageRaw(ctx, doc, pageIndex);
    mupdf::PageRef keep(ctx, &pg->super);
    ScanDevice* sd = reinterpret_cast<ScanDevice*>(fz_new_device_of_size(ctx, sizeof(ScanDevice)));
    sd->out = &placed;
    sd->super.fill_image = &scanFillImage;
    mupdf::Owner<fz_device, fz_drop_device> dev(ctx, reinterpret_cast<fz_device*>(sd));
    guarded(ctx, [&](fz_context* c) { fz_run_page_contents(c, &pg->super, reinterpret_cast<fz_device*>(sd), fz_identity, nullptr); });
    return placed;
}

void dropPlacedImages(fz_context* ctx, std::vector<PlacedImage>& placed)
{
    for (PlacedImage& p : placed) {
        if (p.image)
            fz_drop_image(ctx, p.image);
        p.image = nullptr;
    }
}

} // namespace

std::vector<Document::ImagePlacement> Document::imagePlacements(int page) const
{
    std::vector<ImagePlacement> out;
    if (!isOpen() || page < 0 || page >= pageCount())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    std::vector<PlacedImage> placed = scanImages(ctx, doc, page);
    for (int i = 0; i < static_cast<int>(placed.size()); ++i) {
        ImagePlacement ip;
        ip.page = page;
        ip.index = i;
        ip.x0 = placed[static_cast<size_t>(i)].rect.x0;
        ip.y0 = placed[static_cast<size_t>(i)].rect.y0;
        ip.x1 = placed[static_cast<size_t>(i)].rect.x1;
        ip.y1 = placed[static_cast<size_t>(i)].rect.y1;
        ip.width = placed[static_cast<size_t>(i)].width;
        ip.height = placed[static_cast<size_t>(i)].height;
        out.push_back(ip);
    }
    dropPlacedImages(ctx, placed);
    return out;
}

void Document::deleteImage(int page, int index)
{
    checkOpenImpl(*m_impl);
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    std::vector<PlacedImage> placed = scanImages(ctx, doc, page);
    if (index < 0 || index >= static_cast<int>(placed.size())) {
        dropPlacedImages(ctx, placed);
        fail("that image was not found");
    }
    const fz_rect rect = placed[static_cast<size_t>(index)].rect;
    dropPlacedImages(ctx, placed);
    runEdit("Delete image", Right::Modify, [&] {
        pdf_redact_options opts{};
        opts.black_boxes = 0;
        opts.image_method = PDF_REDACT_IMAGE_REMOVE;
        opts.line_art = PDF_REDACT_LINE_ART_NONE;
        opts.text = PDF_REDACT_TEXT_NONE;
        applyRedactionRect(ctx, doc, page, rect, opts);
    });
}

void Document::moveImage(int page, int index, const std::array<float, 4>& newRect)
{
    checkOpenImpl(*m_impl);
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    std::vector<PlacedImage> placed = scanImages(ctx, doc, page);
    if (index < 0 || index >= static_cast<int>(placed.size())) {
        dropPlacedImages(ctx, placed);
        fail("that image was not found");
    }
    const PlacedImage& target = placed[static_cast<size_t>(index)];
    // Re-encode the image itself (its decoded pixels) so it can be placed afresh.
    std::vector<uint8_t> bytes;
    {
        fz_pixmap* pixRaw = nullptr;
        guarded(ctx, [&](fz_context* c) { pixRaw = fz_get_unscaled_pixmap_from_image(c, target.image); });
        mupdf::PixmapRef pix(ctx, pixRaw);
        fz_buffer* bufRaw = nullptr;
        guarded(ctx, [&](fz_context* c) { bufRaw = fz_new_buffer_from_pixmap_as_png(c, pixRaw, fz_default_color_params); });
        mupdf::Owner<fz_buffer, fz_drop_buffer> buf(ctx, bufRaw);
        if (bufRaw)
            bytes.assign(bufRaw->data, bufRaw->data + bufRaw->len);
    }
    const fz_rect oldRect = target.rect;
    dropPlacedImages(ctx, placed);
    if (bytes.empty())
        fail("the image could not be read");
    runEdit("Move image", Right::Modify, [&] {
        pdf_redact_options opts{};
        opts.black_boxes = 0;
        opts.image_method = PDF_REDACT_IMAGE_REMOVE;
        opts.line_art = PDF_REDACT_LINE_ART_NONE;
        opts.text = PDF_REDACT_TEXT_NONE;
        applyRedactionRect(ctx, doc, page, oldRect, opts);
        addImage(page, newRect, bytes, 1.0f);
    });
}

// ============================================================================================
// Header & footer, watermark, background, Bates (pdfcraft edit stamps)
// ============================================================================================

void Document::applyHeaderFooter(const HeaderFooterSpec& spec)
{
    checkOpenImpl(*m_impl);
    const int count = pageCount();
    const std::vector<int> pages = stampPages(spec.pages, count);
    const std::string marker = stampMarker("HF");
    fz_context* ctx = ctxOf(*m_impl);
    FontOwner font = fontFor(ctx, spec.text.font);
    runEdit("Header & footer", Right::Modify, [&] {
        pdf_document* doc = docOf(*m_impl);
        for (int p : pages) {
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            const fz_rect bounds = pagewrite::pageDisplayRect(ctx, pg);
            pagewrite::recordOnPage(ctx, doc, p, false, marker.c_str(), [&](fz_context* c, fz_device* dev) {
                const double size = spec.text.size;
                const float headerBase = bounds.y0 + spec.margin;
                const float footerBase = bounds.y1 - spec.margin * 0.45f;
                struct Slot { const std::string* text; float baseline; int align; };
                const Slot slots[] = {
                    { &spec.headerLeft, headerBase, 0 }, { &spec.headerCenter, headerBase, 1 },
                    { &spec.headerRight, headerBase, 2 }, { &spec.footerLeft, footerBase, 0 },
                    { &spec.footerCenter, footerBase, 1 }, { &spec.footerRight, footerBase, 2 },
                };
                for (const Slot& slot : slots) {
                    if (slot.text->empty())
                        continue;
                    const std::string text = expandStampTokens(*slot.text, p, count, *this);
                    if (text.empty())
                        continue;
                    const float w = pagewrite::textWidthPts(c, font.get(), size, text);
                    float x = bounds.x0 + spec.margin;
                    if (slot.align == 1)
                        x = (bounds.x0 + bounds.x1) * 0.5f - w * 0.5f;
                    else if (slot.align == 2)
                        x = bounds.x1 - spec.margin - w;
                    pagewrite::drawTextLine(c, dev, font.get(), x, slot.baseline, size,
                                            spec.text.color, spec.text.opacity, text);
                }
            });
        }
    });
}

void Document::removeHeaderFooter()
{
    checkOpenImpl(*m_impl);
    runEdit("Remove header & footer", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pagewrite::removeMarkedContent(ctx, doc, stampMarker("HF").c_str());
    });
}

void Document::applyWatermark(const WatermarkSpec& spec)
{
    checkOpenImpl(*m_impl);
    const int count = pageCount();
    const std::vector<int> pages = stampPages(spec.pages, count);
    const std::string marker = stampMarker("WM");
    fz_context* ctx = ctxOf(*m_impl);
    FontOwner font;
    if (spec.imageBytes.empty())
        font = fontFor(ctx, "Helv");
    runEdit("Watermark", Right::Modify, [&] {
        pdf_document* doc = docOf(*m_impl);
        for (int p : pages) {
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            const fz_rect bounds = pagewrite::pageDisplayRect(ctx, pg);
            pagewrite::recordOnPage(ctx, doc, p, false, marker.c_str(), [&](fz_context* c, fz_device* dev) {
                const float cx = (bounds.x0 + bounds.x1) * 0.5f;
                const float cy = (bounds.y0 + bounds.y1) * 0.5f;
                if (!spec.imageBytes.empty()) {
                    fz_buffer* buf = nullptr;
                    fz_var(buf);
                    fz_try(c) {
                        buf = fz_new_buffer_from_copied_data(c, spec.imageBytes.data(), spec.imageBytes.size());
                        fz_image* img = fz_new_image_from_buffer(c, buf);
                        fz_var(img);
                        fz_try(c) {
                            const float pw = (bounds.x1 - bounds.x0) * 0.7f;
                            const float ph = pw * static_cast<float>(img->h) / static_cast<float>(std::max(1, img->w));
                            fz_matrix m = fz_concat(fz_scale(pw, ph), fz_translate(cx - pw * 0.5f, cy - ph * 0.5f));
                            fz_fill_image(c, dev, img, m, spec.opacity, fz_default_color_params);
                        }
                        fz_always(c) { fz_drop_image(c, img); }
                        fz_catch(c) { fz_rethrow(c); }
                    }
                    fz_always(c) { fz_drop_buffer(c, buf); }
                    fz_catch(c) { fz_rethrow(c); }
                } else if (!spec.text.empty()) {
                    const float tw = pagewrite::textWidthPts(c, font.get(), spec.size, spec.text);
                    fz_text* t = fz_new_text(c);
                    fz_var(t);
                    fz_try(c) {
                        fz_matrix trm = fz_concat(fz_scale(static_cast<float>(spec.size), static_cast<float>(-spec.size)),
                                                    fz_translate(-tw * 0.5f, static_cast<float>(spec.size) * 0.35f));
                        fz_show_string(c, t, font.get(), trm, spec.text.c_str(), 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
                        fz_matrix ctm = fz_concat(fz_rotate(-30.0f), fz_translate(cx, cy));
                        fz_fill_text(c, dev, t, ctm, fz_device_rgb(c), spec.color,
                                     spec.opacity, fz_default_color_params);
                    }
                    fz_always(c) { fz_drop_text(c, t); }
                    fz_catch(c) { fz_rethrow(c); }
                }
            });
        }
    });
}

void Document::removeWatermark()
{
    checkOpenImpl(*m_impl);
    runEdit("Remove watermark", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pagewrite::removeMarkedContent(ctx, doc, stampMarker("WM").c_str());
    });
}

void Document::applyBackground(const BackgroundSpec& spec)
{
    checkOpenImpl(*m_impl);
    const int count = pageCount();
    const std::vector<int> pages = stampPages(spec.pages, count);
    const std::string marker = stampMarker("BG");
    fz_context* ctx = ctxOf(*m_impl);
    runEdit("Background", Right::Modify, [&] {
        pdf_document* doc = docOf(*m_impl);
        for (int p : pages) {
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            const fz_rect bounds = pagewrite::pageDisplayRect(ctx, pg);
            pagewrite::recordOnPage(ctx, doc, p, true, marker.c_str(), [&](fz_context* c, fz_device* dev) {
                if (!spec.imageBytes.empty()) {
                    fz_buffer* buf = nullptr;
                    fz_var(buf);
                    fz_try(c) {
                        buf = fz_new_buffer_from_copied_data(c, spec.imageBytes.data(), spec.imageBytes.size());
                        fz_image* img = fz_new_image_from_buffer(c, buf);
                        fz_var(img);
                        fz_try(c) {
                            fz_matrix m = fz_concat(fz_scale(bounds.x1 - bounds.x0, bounds.y1 - bounds.y0),
                                                    fz_translate(bounds.x0, bounds.y0));
                            fz_fill_image(c, dev, img, m, spec.opacity, fz_default_color_params);
                        }
                        fz_always(c) { fz_drop_image(c, img); }
                        fz_catch(c) { fz_rethrow(c); }
                    }
                    fz_always(c) { fz_drop_buffer(c, buf); }
                    fz_catch(c) { fz_rethrow(c); }
                } else {
                    pagewrite::drawRect(c, dev, bounds.x0, bounds.y0, bounds.x1, bounds.y1,
                                        spec.color, spec.opacity, true);
                }
            });
        }
    });
}

void Document::removeBackground()
{
    checkOpenImpl(*m_impl);
    runEdit("Remove background", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pagewrite::removeMarkedContent(ctx, doc, stampMarker("BG").c_str());
    });
}

void Document::applyBates(const BatesSpec& spec)
{
    checkOpenImpl(*m_impl);
    const int count = pageCount();
    const std::vector<int> pages = stampPages(spec.pages, count);
    const std::string marker = stampMarker("BATES");
    fz_context* ctx = ctxOf(*m_impl);
    FontOwner font = fontFor(ctx, spec.text.font);
    runEdit("Bates numbering", Right::Modify, [&] {
        pdf_document* doc = docOf(*m_impl);
        int ordinal = 0;
        for (int p : pages) {
            char number[32];
            std::snprintf(number, sizeof number, "%0*d", std::max(1, spec.digits), spec.start + ordinal);
            const std::string text = spec.prefix + number + spec.suffix;
            ++ordinal;
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            const fz_rect bounds = pagewrite::pageDisplayRect(ctx, pg);
            pagewrite::recordOnPage(ctx, doc, p, false, marker.c_str(), [&](fz_context* c, fz_device* dev) {
                const float margin = 36.0f;
                const float w = pagewrite::textWidthPts(c, font.get(), spec.text.size, text);
                const float x = spec.bottomRight ? bounds.x1 - margin - w : bounds.x0 + margin;
                const float baseline = bounds.y1 - margin * 0.45f;
                pagewrite::drawTextLine(c, dev, font.get(), x, baseline, spec.text.size,
                                        spec.text.color, spec.text.opacity, text);
            });
        }
    });
}

void Document::removeBates()
{
    checkOpenImpl(*m_impl);
    runEdit("Remove Bates numbering", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pagewrite::removeMarkedContent(ctx, doc, stampMarker("BATES").c_str());
    });
}

// ============================================================================================
// Links (pdfcraft edit links)
// ============================================================================================

void Document::addLink(int page, const std::array<float, 4>& rect, const std::string& uri, int destPage)
{
    checkOpenImpl(*m_impl);
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    if (destPage >= pageCount())
        fail("the destination page is out of range");
    const fz_rect bbox = fz_make_rect(rect[0], rect[1], rect[2], rect[3]);
    if (destPage < 0 && uri.empty())
        fail("the link has no destination");
    runEdit("Add link", Right::Modify, [&] {
        pdf_page* pg = loadPageRaw(ctx, doc, page);
        mupdf::PageRef keep(ctx, &pg->super);
        if (destPage < 0) {
            fz_link* link = nullptr;
            guarded(ctx, [&](fz_context* c) { link = pdf_create_link(c, pg, bbox, uri.c_str()); });
            guarded(ctx, [&](fz_context* c) { fz_drop_link(c, link); });
        } else {
            pdf_annot* annot = nullptr;
            guarded(ctx, [&](fz_context* c) {
                annot = pdf_create_annot_raw(c, pg, PDF_ANNOT_LINK);
                pdf_obj* obj = pdf_annot_obj(c, annot);
                // Link is not a Rect subtype in MuPDF's setter table: write /Rect directly,
                // in PDF user space (as pdf_create_link does).
                fz_matrix pageCtm = fz_identity;
                pdf_page_transform(c, pg, NULL, &pageCtm);
                pdf_dict_put_rect(c, obj, PDF_NAME(Rect),
                                  fz_transform_rect(bbox, fz_invert_matrix(pageCtm)));
                pdf_dict_put(c, obj, PDF_NAME(P), pdf_lookup_page_obj(c, doc, page));
                pdf_obj* border = pdf_new_array(c, doc, 3);
                pdf_array_push_drop(c, border, pdf_new_int(c, 0));
                pdf_array_push_drop(c, border, pdf_new_int(c, 0));
                pdf_array_push_drop(c, border, pdf_new_int(c, 0));
                pdf_dict_put_drop(c, obj, PDF_NAME(Border), border);
                pdf_obj* destPageObj = pdf_lookup_page_obj(c, doc, destPage);
                pdf_obj* dest = pdf_new_array(c, doc, 5);
                pdf_array_push(c, dest, destPageObj);
                pdf_array_push_drop(c, dest, pdf_new_name(c, "XYZ"));
                pdf_array_push(c, dest, PDF_NULL);
                pdf_array_push(c, dest, PDF_NULL);
                pdf_array_push(c, dest, PDF_NULL);
                pdf_dict_put_drop(c, obj, PDF_NAME(Dest), dest);
                pdf_update_annot(c, annot);
            });
            mupdf::Owner<pdf_annot, pdf_drop_annot> owner(ctx, annot);
        }
    });
}

void Document::removeLinks(int page)
{
    checkOpenImpl(*m_impl);
    const int count = pageCount();
    const int first = page < 0 ? 0 : page;
    const int last = page < 0 ? count - 1 : page;
    if (page >= count)
        fail("page not found");
    runEdit("Remove links", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        for (int p = first; p <= last; ++p) {
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            for (;;) {
                pdf_annot* target = nullptr;
                for (pdf_annot* annot = nullptr;;) {
                    guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
                    if (!annot)
                        break;
                    enum pdf_annot_type t = PDF_ANNOT_TEXT;
                    guarded(ctx, [&](fz_context* c) { t = pdf_annot_type(c, annot); });
                    if (t == PDF_ANNOT_LINK) {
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

int Document::createLinksFromUrls()
{
    checkOpenImpl(*m_impl);
    const int count = pageCount();
    struct Found { int page; std::array<float, 4> rect; std::string uri; };
    std::vector<Found> found;
    for (int p = 0; p < count; ++p) {
        const auto layer = textLayer(p);
        if (!layer || layer->empty())
            continue;
        const size_t glyphs = layer->size();
        size_t lineStart = 0;
        while (lineStart < glyphs) {
            size_t lineEnd = lineStart;
            while (lineEnd < glyphs && layer->lineOf[lineEnd] == layer->lineOf[lineStart])
                ++lineEnd;
            // The line as text, with a parallel glyph index per character (-1 for inserted spaces).
            std::string text;
            std::vector<int> owner;
            for (size_t i = lineStart; i < lineEnd; ++i) {
                if (layer->spaceBefore[i] && i > lineStart) {
                    text.push_back(' ');
                    owner.push_back(-1);
                }
                for (char ch : layer->glyphs[i].text) {
                    text.push_back(ch);
                    owner.push_back(static_cast<int>(i));
                }
            }
            auto rectFor = [&](size_t from, size_t to) {
                std::array<float, 4> r = { 0, 0, 0, 0 };
                bool first = true;
                for (size_t k = from; k < to && k < owner.size(); ++k) {
                    if (owner[k] < 0)
                        continue;
                    const auto& g = layer->glyphs[static_cast<size_t>(owner[k])];
                    if (first) {
                        r = { g.x0, g.y0, g.x1, g.y1 };
                        first = false;
                    } else {
                        r[0] = std::min(r[0], g.x0); r[1] = std::min(r[1], g.y0);
                        r[2] = std::max(r[2], g.x1); r[3] = std::max(r[3], g.y1);
                    }
                }
                return r;
            };
            const auto startsWith = [&](size_t at, const char* prefix) {
                const size_t len = std::strlen(prefix);
                return at + len <= text.size() && text.compare(at, len, prefix) == 0;
            };
            const auto isSpace = [](char ch) { return ch == ' ' || ch == '\t'; };
            for (size_t i = 0; i < text.size();) {
                size_t begin = i;
                size_t end = i;
                std::string uri;
                bool isUrl = false;
                if (startsWith(i, "https://") || startsWith(i, "http://") || startsWith(i, "ftp://")) {
                    end = i;
                    while (end < text.size() && !isSpace(text[end]))
                        ++end;
                    uri = text.substr(i, end - i);
                    isUrl = true;
                } else if (startsWith(i, "www.") && i + 4 < text.size()) {
                    end = i;
                    while (end < text.size() && !isSpace(text[end]))
                        ++end;
                    uri = "https://" + text.substr(i, end - i);
                    isUrl = true;
                } else if (startsWith(i, "mailto:") && i + 7 < text.size()) {
                    end = i;
                    while (end < text.size() && !isSpace(text[end]))
                        ++end;
                    uri = text.substr(i, end - i);
                    isUrl = true;
                } else if (text[i] == '@' && i > 0) {
                    // A bare email address: extend both ways over address characters.
                    const auto addrChar = [](char ch) {
                        return std::isalnum(static_cast<unsigned char>(ch)) || ch == '.' || ch == '_' ||
                               ch == '%' || ch == '+' || ch == '-';
                    };
                    begin = i;
                    while (begin > 0 && addrChar(text[begin - 1]))
                        --begin;
                    end = i + 1;
                    while (end < text.size() && (addrChar(text[end]) || text[end] == '@'))
                        ++end;
                    const std::string domain = text.substr(i + 1, end - i - 1);
                    if (begin < i && domain.find('.') != std::string::npos) {
                        uri = "mailto:" + text.substr(begin, end - begin);
                        isUrl = true;
                    }
                }
                if (isUrl && end > begin) {
                    // Trim trailing sentence punctuation.
                    while (end > begin) {
                        const char last = text[end - 1];
                        if (last == '.' || last == ',' || last == ';' || last == ':' || last == '!' || last == '?' ||
                            last == ')' || last == ']' || last == '}' || last == '"')
                            --end;
                        else
                            break;
                    }
                    if (uri.size() > 7) {
                        // Rebuild the uri from the trimmed span for the non-prefixed cases.
                        if (uri.compare(0, 7, "mailto:") == 0)
                            uri = "mailto:" + text.substr(begin == i || text[i] == '@' ? (text[i] == '@' ? begin : i) : i, end - (text[i] == '@' ? begin : i));
                        else if (uri.compare(0, 8, "https://") == 0)
                            uri = text.substr(i, end - i);
                        const std::array<float, 4> r = rectFor(text[i] == '@' ? begin : i, end);
                        if (r[2] > r[0] && r[3] > r[1])
                            found.push_back(Found{ p, r, uri });
                    }
                    i = end;
                } else {
                    ++i;
                }
            }
            lineStart = lineEnd;
        }
    }
    if (found.empty())
        return 0;
    int added = 0;
    for (const Found& f : found) {
        addLink(f.page, f.rect, f.uri, -1);
        ++added;
    }
    return added;
}

// ============================================================================================
// Find & replace (pdfcraft edit)
// ============================================================================================

Document::ReplaceOutcome Document::findAndReplace(const std::string& needle, const std::string& replacement,
                                                  bool caseSensitive, bool wholeWords)
{
    checkOpenImpl(*m_impl);
    ReplaceOutcome outcome;
    if (needle.empty())
        return outcome;
    const int count = pageCount();
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    for (int p = 0; p < count; ++p) {
        const std::vector<SearchHit> hits = search(p, needle, caseSensitive, wholeWords);
        if (hits.empty())
            continue;
        // Sizing/position from the glyphs under each hit, computed before this page changes.
        const auto layer = textLayer(p);
        struct Job { fz_rect rect; TextRun run; bool draw; };
        std::vector<Job> jobs;
        for (const SearchHit& hit : hits) {
            Job job;
            job.draw = !replacement.empty();
            job.rect = fz_make_rect(hit.x0, hit.y0, hit.x1, hit.y1);
            float minY = hit.y0, maxY = hit.y1;
            if (layer) {
                for (const auto& g : layer->glyphs) {
                    const float cx = (g.x0 + g.x1) * 0.5f;
                    const float cy = (g.y0 + g.y1) * 0.5f;
                    if (cx >= hit.x0 && cx <= hit.x1 && cy >= hit.y0 && cy <= hit.y1) {
                        minY = std::min(minY, g.y0);
                        maxY = std::max(maxY, g.y1);
                    }
                }
            }
            job.run.text = replacement;
            job.run.x = hit.x0;
            job.run.baseline = baselineFor(minY, maxY);
            job.run.size = sizeFor(minY, maxY);
            { const std::array<float, 3> c = inkColorAt(*this, p, hit.x0, hit.y0, hit.x1, hit.y1);
              job.run.color[0] = c[0]; job.run.color[1] = c[1]; job.run.color[2] = c[2]; }
            jobs.push_back(job);
        }
        runEdit("Find & replace", Right::Modify, [&] {
            const pdf_redact_options opts = textOnlyRedaction();
            for (const Job& job : jobs) {
                applyRedactionRect(ctx, doc, p, job.rect, opts);
                if (job.draw)
                    drawRunsOnPage(ctx, doc, p, { job.run }, "Helv");
            }
        });
        outcome.pagesChanged += 1;
        outcome.replacements += static_cast<int>(jobs.size());
        // The cached text layer for this page is now stale (gone through textCache on runEdit
        // invalidation in edit.cpp); later pages still get fresh layers.
    }
    return outcome;
}

// ============================================================================================
// Reader extras: whole-document search, plain text, word count (pdfcraft engine)
// ============================================================================================

std::vector<Document::SearchEverywhere> Document::searchDocument(const std::string& needle, bool caseSensitive,
                                                                 bool wholeWords, bool ignoreDiacritics) const
{
    std::vector<SearchEverywhere> out;
    if (!isOpen() || needle.empty())
        return out;
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        for (const SearchHit& hit : search(p, needle, caseSensitive, wholeWords, 512, ignoreDiacritics)) {
            SearchEverywhere entry;
            entry.page = p;
            entry.hit = hit;
            out.push_back(std::move(entry));
        }
    }
    return out;
}

std::string Document::pageText(int pageIndex) const
{
    if (!isOpen())
        return {};
    const auto layer = textLayer(pageIndex);
    return layer ? layer->plainText() : std::string();
}

std::string Document::documentText() const
{
    std::string out;
    if (!isOpen())
        return out;
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        if (p)
            out += "\n\n";
        out += pageText(p);
    }
    return out;
}

Document::WordCount Document::wordCount() const
{
    WordCount wc;
    if (!isOpen())
        return wc;
    wc.pages = pageCount();
    const std::string text = documentText();
    bool inWord = false;
    for (size_t i = 0; i < text.size();) {
        // Decode one UTF-8 code point.
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        uint32_t cp = lead;
        size_t len = 1;
        if (lead >= 0xF0) { cp = lead & 0x07; len = 4; }
        else if (lead >= 0xE0) { cp = lead & 0x0F; len = 3; }
        else if (lead >= 0xC0) { cp = lead & 0x1F; len = 2; }
        for (size_t k = 1; k < len && i + k < text.size(); ++k)
            cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3F);
        i += len;
        ++wc.characters;
        const bool space = cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x0B || cp == 0x0C ||
                           cp == 0xA0 || cp == 0x2028 || cp == 0x2029 || cp == 0x3000;
        if (cp == '\n')
            ++wc.lines;
        if (space) {
            inWord = false;
        } else if (!inWord) {
            ++wc.words;
            inWord = true;
        }
    }
    if (!text.empty() && text.back() != '\n')
        ++wc.lines;
    return wc;
}

// ============================================================================================
// JavaScript (pdfcraft js, on MuPDF's MuJS)
// ============================================================================================

bool Document::javaScriptSupported() const
{
    if (!isOpen())
        return false;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    bool ok = false;
    guarded(ctx, [&](fz_context* c) {
        // MuPDF creates the MuJS interpreter lazily, and pdf_js_supported()
        // only reports true once it exists (doc->js != NULL). Enabling first
        // is idempotent; in builds compiled without FZ_ENABLE_JS the enable
        // is a no-op and the probe correctly stays false.
        pdf_enable_js(c, doc);
        ok = pdf_js_supported(c, doc) != 0;
    });
    return ok;
}

std::string Document::executeJavaScript(const std::string& code)
{
    checkOpenImpl(*m_impl);
    if (!javaScriptSupported())
        fail("JavaScript is not available in this build (MuJS was not compiled in).");
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    guarded(ctx, [&](fz_context* c) { pdf_enable_js(c, doc); });
    char* result = nullptr;
    guarded(ctx, [&](fz_context* c) { pdf_js_execute(doc->js, "console", code.c_str(), &result); });
    std::string out = result ? result : "";
    if (result)
        fz_free(ctx, result);
    return out;
}

namespace {

// Collects (name -> action object) pairs from a JavaScript name tree node (borrowed objects).
void collectJsNames(fz_context* ctx, pdf_obj* node, std::map<std::string, pdf_obj*>& pairs)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* dict = node ? pdf_resolve_indirect(c, node) : nullptr;
        if (!dict || !pdf_is_dict(c, dict))
            return;
        if (pdf_obj* names = pdf_resolve_indirect(c, pdf_dict_get(c, dict, PDF_NAME(Names)))) {
            if (pdf_is_array(c, names)) {
                const int n = pdf_array_len(c, names);
                for (int i = 0; i + 1 < n; i += 2) {
                    pdf_obj* key = pdf_array_get(c, names, i);
                    const char* s = key ? pdf_to_text_string(c, key) : nullptr;
                    if (s)
                        pairs[s] = pdf_array_get(c, names, i + 1);
                }
            }
        }
        if (pdf_obj* kids = pdf_resolve_indirect(c, pdf_dict_get(c, dict, PDF_NAME(Kids)))) {
            if (pdf_is_array(c, kids)) {
                const int n = pdf_array_len(c, kids);
                for (int i = 0; i < n; ++i)
                    collectJsNames(c, pdf_array_get(c, kids, i), pairs);
            }
        }
    });
}

pdf_obj* jsNameTree(fz_context* ctx, pdf_document* doc, bool create)
{
    pdf_obj* node = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
        if (!root)
            return;
        pdf_obj* names = pdf_dict_get(c, root, PDF_NAME(Names));
        if (!names) {
            if (!create)
                return;
            pdf_obj* nd = pdf_new_dict(c, doc, 1);
            pdf_dict_put_drop(c, root, PDF_NAME(Names), nd);
            names = pdf_dict_get(c, root, PDF_NAME(Names));
        }
        pdf_obj* namesDict = pdf_resolve_indirect(c, names);
        node = namesDict ? pdf_dict_get(c, namesDict, PDF_NAME(JavaScript)) : nullptr;
        if (!node && create) {
            pdf_obj* empty = pdf_new_dict(c, doc, 0);
            pdf_dict_put_drop(c, namesDict, PDF_NAME(JavaScript), empty);
            node = pdf_dict_get(c, namesDict, PDF_NAME(JavaScript));
        }
    });
    return node;
}

std::string jsCodeOf(fz_context* ctx, pdf_obj* action)
{
    std::string code;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* a = action ? pdf_resolve_indirect(c, action) : nullptr;
        if (!a)
            return;
        pdf_obj* js = pdf_is_dict(c, a) ? pdf_dict_get(c, a, pdf_new_name(c, "JS")) : a;
        if (!js)
            return;
        pdf_obj* resolved = pdf_resolve_indirect(c, js);
        if (pdf_is_string(c, resolved)) {
            const char* s = pdf_to_text_string(c, resolved);
            if (s)
                code = s;
        } else if (resolved) {
            fz_buffer* buf = nullptr;
            fz_var(buf);
            fz_try(c) {
                buf = pdf_load_stream(c, resolved);
                if (buf && buf->data)
                    code.assign(reinterpret_cast<const char*>(buf->data), buf->len);
            }
            fz_always(c) { fz_drop_buffer(c, buf); }
            fz_catch(c) { }
        }
    });
    return code;
}

void writeJsNameTree(fz_context* ctx, pdf_document* doc, const std::map<std::string, pdf_obj*>& pairs)
{
    pdf_obj* node = jsNameTree(ctx, doc, true);
    pdf_obj* dict = nullptr;
    guarded(ctx, [&](fz_context* c) { dict = pdf_resolve_indirect(c, node); });
    guarded(ctx, [&](fz_context* c) {
        pdf_dict_del(c, dict, PDF_NAME(Kids));
        pdf_dict_del(c, dict, PDF_NAME(Limits));
        pdf_dict_del(c, dict, PDF_NAME(Names));
        if (!pairs.empty()) {
            pdf_obj* arr = pdf_new_array(c, doc, static_cast<int>(pairs.size()) * 2);
            for (const auto& kv : pairs) {
                pdf_obj* key = pdf_new_text_string(c, kv.first.c_str());
                pdf_array_push_drop(c, arr, key);
                pdf_array_push(c, arr, kv.second);
            }
            pdf_dict_put_drop(c, dict, PDF_NAME(Names), arr);
        }
    });
}

} // namespace

std::vector<Document::DocumentScript> Document::documentScripts() const
{
    std::vector<DocumentScript> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    std::map<std::string, pdf_obj*> pairs;
    collectJsNames(ctx, jsNameTree(ctx, doc, false), pairs);
    for (const auto& kv : pairs) {
        DocumentScript script;
        script.name = kv.first;
        script.code = jsCodeOf(ctx, kv.second);
        out.push_back(std::move(script));
    }
    return out;
}

void Document::addDocumentScript(const std::string& name, const std::string& code)
{
    checkOpenImpl(*m_impl);
    if (name.empty())
        fail("the script needs a name");
    runEdit("Add document script", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        std::map<std::string, pdf_obj*> pairs;
        collectJsNames(ctx, jsNameTree(ctx, doc, false), pairs);
        pdf_obj* action = nullptr;
        guarded(ctx, [&](fz_context* c) {
            action = pdf_new_dict(c, doc, 2);
            pdf_dict_put_name(c, action, PDF_NAME(S), "JavaScript");
            pdf_obj* js = pdf_new_text_string(c, code.c_str());
            pdf_dict_put_drop(c, action, pdf_new_name(c, "JS"), js);
        });
        // The action becomes an indirect object so the name tree can reference it stably.
        const int num = organize::addObject(ctx, doc, action);
        pdf_obj* ref = nullptr;
        guarded(ctx, [&](fz_context* c) { ref = pdf_new_indirect(c, doc, num, 0); });
        mupdf::Owner<pdf_obj, pdf_drop_obj> refOwner(ctx, ref);
        guarded(ctx, [&](fz_context* c) { pdf_drop_obj(c, action); });
        pairs[name] = ref;
        writeJsNameTree(ctx, doc, pairs);
    });
}

void Document::deleteDocumentScript(const std::string& name)
{
    checkOpenImpl(*m_impl);
    runEdit("Delete document script", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        std::map<std::string, pdf_obj*> pairs;
        collectJsNames(ctx, jsNameTree(ctx, doc, false), pairs);
        if (!pairs.erase(name))
            fail("that document script was not found");
        writeJsNameTree(ctx, doc, pairs);
    });
}

std::string Document::executeDocumentScript(const std::string& name)
{
    checkOpenImpl(*m_impl);
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    std::map<std::string, pdf_obj*> pairs;
    collectJsNames(ctx, jsNameTree(ctx, doc, false), pairs);
    const auto it = pairs.find(name);
    if (it == pairs.end())
        fail("that document script was not found");
    return executeJavaScript(jsCodeOf(ctx, it->second));
}

} // namespace pdfbin
