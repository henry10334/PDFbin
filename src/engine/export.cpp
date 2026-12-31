// Export, optimize, compare, impose (pdfcraft export / optimize / compare / print; build 28,
// milestone M6 engine, first half).
//
// Page images render through MuPDF pixmaps; whole-document formats go through MuPDF's document
// writers (docx, odt, xhtml, html, svg, text, ps). PPTX is written directly as a ZIP package
// (stored entries): one slide per page with the rendered page as a picture and its text below.
// Optimize works on a scratch copy (pdf_rewrite_images to downsample/recompress images, then a
// garbage-collecting, compressing save), so the open document is never touched.
#include "engine/organize.h"
#include "engine/pagewrite.h"
#include "engine/icc_profile.h"
#include "util.h"
#include "version.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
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

std::string xmlEscape(const std::string& s)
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

// ---- a store-only ZIP writer (PPTX parts; no compression library needed) -------------------

uint32_t zipCrc32(const uint8_t* data, size_t len)
{
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

void put16(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}
void put32(std::vector<uint8_t>& out, uint32_t v)
{
    put16(out, static_cast<uint16_t>(v & 0xFFFF));
    put16(out, static_cast<uint16_t>((v >> 16) & 0xFFFF));
}

struct ZipEntry {
    std::string name;
    std::vector<uint8_t> data;
};

std::vector<uint8_t> buildZip(const std::vector<ZipEntry>& entries)
{
    std::vector<uint8_t> out;
    struct Central { uint32_t crc, size, offset; uint16_t nameLen; };
    std::vector<Central> centrals;
    const uint16_t dosDate = static_cast<uint16_t>(((2026 - 1980) << 9) | (1 << 5) | 1);
    for (const ZipEntry& e : entries) {
        const uint32_t crc = zipCrc32(e.data.data(), e.data.size());
        Central c{ crc, static_cast<uint32_t>(e.data.size()), static_cast<uint32_t>(out.size()),
                   static_cast<uint16_t>(e.name.size()) };
        put32(out, 0x04034b50u);              // local file header
        put16(out, 20);                       // version needed
        put16(out, 0x800);                    // UTF-8 filename flag
        put16(out, 0);                        // stored
        put16(out, 0);                        // time
        put16(out, dosDate);
        put32(out, crc);
        put32(out, c.size);
        put32(out, c.size);
        put16(out, c.nameLen);
        put16(out, 0);                        // extra length
        out.insert(out.end(), e.name.begin(), e.name.end());
        out.insert(out.end(), e.data.begin(), e.data.end());
        centrals.push_back(c);
    }
    const size_t centralStart = out.size();
    for (size_t i = 0; i < entries.size(); ++i) {
        const Central& c = centrals[i];
        put32(out, 0x02014b50u);              // central directory
        put16(out, 20);                       // version made by
        put16(out, 20);                       // version needed
        put16(out, 0x800);
        put16(out, 0);
        put16(out, 0);
        put16(out, dosDate);
        put32(out, c.crc);
        put32(out, c.size);
        put32(out, c.size);
        put16(out, c.nameLen);
        put16(out, 0); put16(out, 0); put16(out, 0); put16(out, 0);
        put32(out, 0);                        // external attrs
        put32(out, c.offset);
        out.insert(out.end(), entries[i].name.begin(), entries[i].name.end());
    }
    put32(out, 0x06054b50u);                  // end of central directory
    put16(out, 0); put16(out, 0);
    put16(out, static_cast<uint16_t>(entries.size()));
    put16(out, static_cast<uint16_t>(entries.size()));
    put32(out, static_cast<uint32_t>(out.size() - centralStart));
    put32(out, static_cast<uint32_t>(centralStart));
    put16(out, 0);
    return out;
}

// ---- placed images (same scan as edit_content.cpp, local copy for this TU) ------------------

struct PlacedImageX {
    fz_rect rect = fz_empty_rect;
    fz_image* image = nullptr;
    int width = 0, height = 0;
};

struct ScanDeviceX {
    fz_device super;
    std::vector<PlacedImageX>* out = nullptr;
};

void scanFillImageX(fz_context* ctx, fz_device* dev, fz_image* img, fz_matrix ctm, float, fz_color_params)
{
    auto* sd = reinterpret_cast<ScanDeviceX*>(dev);
    PlacedImageX p;
    p.rect = fz_transform_rect(fz_make_rect(0, 0, 1, 1), ctm);
    p.image = fz_keep_image(ctx, img);
    p.width = img->w;
    p.height = img->h;
    sd->out->push_back(p);
}

std::vector<PlacedImageX> scanPlaced(fz_context* ctx, pdf_document* doc, int pageIndex)
{
    std::vector<PlacedImageX> placed;
    pdf_page* pg = loadPageRaw(ctx, doc, pageIndex);
    mupdf::PageRef keep(ctx, &pg->super);
    auto* sd = reinterpret_cast<ScanDeviceX*>(fz_new_device_of_size(ctx, sizeof(ScanDeviceX)));
    sd->out = &placed;
    sd->super.fill_image = &scanFillImageX;
    mupdf::Owner<fz_device, fz_drop_device> dev(ctx, reinterpret_cast<fz_device*>(sd));
    guarded(ctx, [&](fz_context* c) { fz_run_page_contents(c, &pg->super, reinterpret_cast<fz_device*>(sd), fz_identity, nullptr); });
    return placed;
}

void dropPlacedX(fz_context* ctx, std::vector<PlacedImageX>& placed)
{
    for (PlacedImageX& p : placed) {
        if (p.image)
            fz_drop_image(ctx, p.image);
        p.image = nullptr;
    }
}

} // namespace

// ============================================================================================
// Exports (pdfcraft export)
// ============================================================================================

std::vector<uint8_t> Document::exportPageImage(int page, const std::string& format, int dpi) const
{
    checkOpenImpl(*m_impl);
    if (dpi <= 0 || dpi > 2400)
        fail("invalid resolution");
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    pdf_page* pg = loadPageRaw(ctx, doc, page);
    mupdf::PageRef keep(ctx, &pg->super);
    const double scale = static_cast<double>(dpi) / 72.0;
    fz_pixmap* pixRaw = nullptr;
    guarded(ctx, [&](fz_context* c) {
        fz_matrix m = fz_scale(static_cast<float>(scale), static_cast<float>(scale));
        pixRaw = fz_new_pixmap_from_page(c, &pg->super, m, fz_device_rgb(c), 0);
    });
    mupdf::PixmapRef pix(ctx, pixRaw);
    fz_buffer* buf = nullptr;
    if (format == "jpeg" || format == "jpg") {
        guarded(ctx, [&](fz_context* c) {
            buf = fz_new_buffer_from_pixmap_as_jpeg(c, pixRaw, fz_default_color_params, 88, FZ_CMYK_JPEG_NON_INVERTED);
        });
    } else if (format == "png" || format.empty()) {
        guarded(ctx, [&](fz_context* c) { buf = fz_new_buffer_from_pixmap_as_png(c, pixRaw, fz_default_color_params); });
    } else {
        fail("unsupported image format: " + format);
    }
    mupdf::Owner<fz_buffer, fz_drop_buffer> owner(ctx, buf);
    if (!buf)
        fail("the page could not be rendered");
    return std::vector<uint8_t>(buf->data, buf->data + buf->len);
}

std::vector<Document::NamedBytes> Document::exportAllImages() const
{
    std::vector<NamedBytes> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    std::set<std::string> seen;
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        std::vector<PlacedImageX> placed = scanPlaced(ctx, doc, p);
        int onPage = 0;
        for (PlacedImageX& img : placed) {
            unsigned char digest[16] = { 0 };
            guarded(ctx, [&](fz_context* c) { fz_image_digest(c, img.image, digest); });
            const std::string key(reinterpret_cast<const char*>(digest), 16);
            if (!seen.insert(key).second) {
                ++onPage;
                continue;
            }
            bool lossy = false;
            guarded(ctx, [&](fz_context* c) { lossy = fz_is_lossy_image(c, img.image) != 0; });
            fz_buffer* buf = nullptr;
            if (lossy) {
                guarded(ctx, [&](fz_context* c) {
                    buf = fz_new_buffer_from_image_as_jpeg(c, img.image, fz_default_color_params, 90, FZ_CMYK_JPEG_NON_INVERTED);
                });
            } else {
                fz_pixmap* pixRaw = nullptr;
                guarded(ctx, [&](fz_context* c) { pixRaw = fz_get_unscaled_pixmap_from_image(c, img.image); });
                mupdf::PixmapRef pix(ctx, pixRaw);
                guarded(ctx, [&](fz_context* c) { buf = fz_new_buffer_from_pixmap_as_png(c, pixRaw, fz_default_color_params); });
            }
            mupdf::Owner<fz_buffer, fz_drop_buffer> owner(ctx, buf);
            if (buf) {
                NamedBytes nb;
                nb.name = "page" + std::to_string(p + 1) + "-image" + std::to_string(onPage + 1) + (lossy ? ".jpg" : ".png");
                nb.bytes.assign(buf->data, buf->data + buf->len);
                out.push_back(std::move(nb));
            }
            ++onPage;
        }
        dropPlacedX(ctx, placed);
    }
    return out;
}

std::string Document::exportText() const
{
    return documentText();
}

std::string Document::exportMarkdown() const
{
    std::string out;
    if (!isOpen())
        return out;
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        out += "## Page " + std::to_string(p + 1) + "\n\n";
        const std::string text = pageText(p);
        // Lines become paragraphs; blank lines stay blank. Light-touch emphasis for ALL-CAPS
        // short lines (likely headings in the source layout).
        size_t at = 0;
        while (at <= text.size()) {
            size_t nl = text.find('\n', at);
            if (nl == std::string::npos)
                nl = text.size();
            std::string line = text.substr(at, nl - at);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            bool caps = line.size() >= 4 && line.size() <= 80;
            for (char ch : line)
                if (std::islower(static_cast<unsigned char>(ch)))
                    caps = false;
            if (caps)
                out += "### " + line + "\n\n";
            else
                out += line + "\n\n";
            if (nl >= text.size())
                break;
            at = nl + 1;
        }
        out += "\n";
    }
    return out;
}

std::string Document::exportRtf() const
{
    std::string out = "{\\rtf1\\ansi\\ansicpg1252\\deff0\\deflang1033{\\fonttbl{\\f0\\fnil\\fcharset0 Helvetica;}}\n\\viewkind4\\uc1\\pard\\f0\\fs24\n";
    auto escapeRtf = [&](const std::string& s) {
        std::string r;
        for (size_t i = 0; i < s.size();) {
            const unsigned char lead = static_cast<unsigned char>(s[i]);
            if (lead == '\\' || lead == '{' || lead == '}') {
                r.push_back('\\');
                r.push_back(static_cast<char>(lead));
                ++i;
            } else if (lead == '\n') {
                r += "\\par\n";
                ++i;
            } else if (lead < 0x80) {
                r.push_back(static_cast<char>(lead));
                ++i;
            } else {
                uint32_t cp = lead;
                size_t len = 1;
                if (lead >= 0xF0) { cp = lead & 0x07; len = 4; }
                else if (lead >= 0xE0) { cp = lead & 0x0F; len = 3; }
                else if (lead >= 0xC0) { cp = lead & 0x1F; len = 2; }
                for (size_t k = 1; k < len && i + k < s.size(); ++k)
                    cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
                i += len;
                const int16_t v = static_cast<int16_t>(cp > 0x7FFF ? static_cast<int>(cp) - 65536 : static_cast<int>(cp));
                r += "\\u";
                r += std::to_string(v);
                r.push_back('?');
            }
        }
        return r;
    };
    if (isOpen()) {
        const int count = pageCount();
        for (int p = 0; p < count; ++p) {
            if (p)
                out += "\\page\n";
            out += escapeRtf(pageText(p));
            out += "\n";
        }
    }
    out += "}\n";
    return out;
}

std::vector<uint8_t> Document::exportViaWriter(const std::string& format) const
{
    checkOpenImpl(*m_impl);
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    fz_buffer* buf = nullptr;
    try {
        guarded(ctx, [&](fz_context* c) {
            buf = fz_new_buffer(c, 0);
            fz_output* out = fz_new_output_with_buffer(c, buf);
            fz_document_writer* wri = fz_new_document_writer_with_output(c, out, format.c_str(), nullptr);
            fz_write_document(c, wri, reinterpret_cast<fz_document*>(doc));
            fz_close_document_writer(c, wri);
            fz_drop_document_writer(c, wri);
        });
    } catch (const mupdf::Error&) {
        fail("cannot export as " + format + " (format not available in this build)");
    }
    mupdf::Owner<fz_buffer, fz_drop_buffer> owner(ctx, buf);
    if (!buf)
        fail("the export failed");
    return std::vector<uint8_t>(buf->data, buf->data + buf->len);
}

std::vector<uint8_t> Document::exportPptx() const
{
    checkOpenImpl(*m_impl);
    const char* ns = "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
                     "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"";
    const std::string group =
        "<p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr>"
        "<p:grpSpPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/>"
        "<a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"0\" cy=\"0\"/></a:xfrm></p:grpSpPr>";
    std::vector<ZipEntry> entries;
    const int count = pageCount();
    auto bytes = [](const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); };

    std::string contentTypes =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Default Extension=\"png\" ContentType=\"image/png\"/>"
        "<Override PartName=\"/ppt/presentation.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.presentationml.presentation.main+xml\"/>"
        "<Override PartName=\"/ppt/slideMasters/slideMaster1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.presentationml.slideMaster+xml\"/>"
        "<Override PartName=\"/ppt/slideLayouts/slideLayout1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.presentationml.slideLayout+xml\"/>"
        "<Override PartName=\"/ppt/theme/theme1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.theme+xml\"/>";
    for (int i = 1; i <= count; ++i)
        contentTypes += "<Override PartName=\"/ppt/slides/slide" + std::to_string(i) +
                        ".xml\" ContentType=\"application/vnd.openxmlformats-officedocument.presentationml.slide+xml\"/>";
    contentTypes += "</Types>";
    entries.push_back(ZipEntry{ "[Content_Types].xml", bytes(contentTypes) });
    entries.push_back(ZipEntry{ "_rels/.rels", bytes(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"ppt/presentation.xml\"/>"
        "</Relationships>") });

    std::string presentation =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<p:presentation xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
        "xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\">"
        "<p:sldMasterIdLst><p:sldMasterId id=\"2147483648\" r:id=\"rId1\"/></p:sldMasterIdLst><p:sldIdLst>";
    std::string presentationRels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/slideMaster\" Target=\"slideMasters/slideMaster1.xml\"/>";
    for (int i = 0; i < count; ++i) {
        presentation += "<p:sldId id=\"" + std::to_string(256 + i) + "\" r:id=\"rId" + std::to_string(i + 2) + "\"/>";
        presentationRels += "<Relationship Id=\"rId" + std::to_string(i + 2) +
                            "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/slide\" Target=\"slides/slide" +
                            std::to_string(i + 1) + ".xml\"/>";
    }
    presentation += "</p:sldIdLst><p:sldSz cx=\"9144000\" cy=\"6858000\"/><p:notesSz cx=\"6858000\" cy=\"9144000\"/></p:presentation>";
    presentationRels += "</Relationships>";
    entries.push_back(ZipEntry{ "ppt/presentation.xml", bytes(presentation) });
    entries.push_back(ZipEntry{ "ppt/_rels/presentation.xml.rels", bytes(presentationRels) });

    entries.push_back(ZipEntry{ "ppt/slideMasters/slideMaster1.xml", bytes(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<p:sldMaster " + std::string(ns) + " xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\">"
        "<p:cSld><p:spTree>" + group + "</p:spTree></p:cSld>"
        "<p:clrMap bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent1\" accent2=\"accent2\" "
        "accent3=\"accent3\" accent4=\"accent4\" accent5=\"accent5\" accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"/>"
        "<p:sldLayoutIdLst><p:sldLayoutId id=\"2147483649\" r:id=\"rId1\"/></p:sldLayoutIdLst>"
        "<p:txStyles><p:titleStyle/><p:bodyStyle/><p:otherStyle/></p:txStyles></p:sldMaster>") });
    entries.push_back(ZipEntry{ "ppt/slideMasters/_rels/slideMaster1.xml.rels", bytes(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/slideLayout\" Target=\"../slideLayouts/slideLayout1.xml\"/>"
        "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/theme\" Target=\"../theme/theme1.xml\"/>"
        "</Relationships>") });
    entries.push_back(ZipEntry{ "ppt/slideLayouts/slideLayout1.xml", bytes(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<p:sldLayout " + std::string(ns) + " xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\" type=\"blank\" preserve=\"1\">"
        "<p:cSld name=\"Blank\"><p:spTree>" + group + "</p:spTree></p:cSld>"
        "<p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sldLayout>") });
    entries.push_back(ZipEntry{ "ppt/slideLayouts/_rels/slideLayout1.xml.rels", bytes(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/slideMaster\" Target=\"../slideMasters/slideMaster1.xml\"/>"
        "</Relationships>") });
    entries.push_back(ZipEntry{ "ppt/theme/theme1.xml", bytes(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" name=\"Office Theme\">"
        "<a:themeElements>"
        "<a:clrScheme name=\"Office\">"
        "<a:dk1><a:sysClr val=\"windowText\" lastClr=\"000000\"/></a:dk1>"
        "<a:lt1><a:sysClr val=\"window\" lastClr=\"FFFFFF\"/></a:lt1>"
        "<a:dk2><a:srgbClr val=\"1F497D\"/></a:dk2>"
        "<a:lt2><a:srgbClr val=\"EEECE1\"/></a:lt2>"
        "<a:accent1><a:srgbClr val=\"4F81BD\"/></a:accent1>"
        "<a:accent2><a:srgbClr val=\"C0504D\"/></a:accent2>"
        "<a:accent3><a:srgbClr val=\"9BBB59\"/></a:accent3>"
        "<a:accent4><a:srgbClr val=\"8064A2\"/></a:accent4>"
        "<a:accent5><a:srgbClr val=\"4BACC6\"/></a:accent5>"
        "<a:accent6><a:srgbClr val=\"F79646\"/></a:accent6>"
        "<a:hlink><a:srgbClr val=\"0000FF\"/></a:hlink>"
        "<a:folHlink><a:srgbClr val=\"800080\"/></a:folHlink>"
        "</a:clrScheme>"
        "<a:fontScheme name=\"Office\">"
        "<a:majorFont><a:latin typeface=\"Calibri Light\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/></a:majorFont>"
        "<a:minorFont><a:latin typeface=\"Calibri\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/></a:minorFont>"
        "</a:fontScheme>"
        "<a:fmtScheme name=\"Office\">"
        "<a:fillStyleLst>"
        "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>"
        "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>"
        "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>"
        "</a:fillStyleLst>"
        "<a:lnStyleLst>"
        "<a:ln w=\"9525\"><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill></a:ln>"
        "<a:ln w=\"25400\"><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill></a:ln>"
        "<a:ln w=\"38100\"><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill></a:ln>"
        "</a:lnStyleLst>"
        "<a:effectStyleLst><a:effectLst/><a:effectLst/><a:effectLst/></a:effectStyleLst>"
        "<a:bgFillStyleLst>"
        "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>"
        "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>"
        "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>"
        "</a:bgFillStyleLst>"
        "</a:fmtScheme></a:themeElements></a:theme>") });

    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    for (int p = 0; p < count; ++p) {
        // Render the page (150 dpi) as the slide picture.
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        fz_rect bound = fz_empty_rect;
        guarded(ctx, [&](fz_context* c) { bound = pdf_bound_page(c, pg, FZ_CROP_BOX); });
        const double scale = 150.0 / 72.0;
        fz_pixmap* pixRaw = nullptr;
        guarded(ctx, [&](fz_context* c) {
            fz_matrix m = fz_scale(static_cast<float>(scale), static_cast<float>(scale));
            pixRaw = fz_new_pixmap_from_page(c, &pg->super, m, fz_device_rgb(c), 0);
        });
        mupdf::PixmapRef pix(ctx, pixRaw);
        fz_buffer* buf = nullptr;
        guarded(ctx, [&](fz_context* c) { buf = fz_new_buffer_from_pixmap_as_png(c, pixRaw, fz_default_color_params); });
        mupdf::Owner<fz_buffer, fz_drop_buffer> bufOwner(ctx, buf);
        const float pw = std::max(1.0f, bound.x1 - bound.x0);
        const float ph = std::max(1.0f, bound.y1 - bound.y0);
        long picH = static_cast<long>(9144000.0 * ph / pw);
        picH = std::min<long>(5400000, picH);
        const int slideNo = p + 1;
        entries.push_back(ZipEntry{ "ppt/media/image" + std::to_string(slideNo) + ".png",
                                    buf ? std::vector<uint8_t>(buf->data, buf->data + buf->len) : std::vector<uint8_t>() });
        entries.push_back(ZipEntry{ "ppt/slides/_rels/slide" + std::to_string(slideNo) + ".xml.rels", bytes(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/slideLayout\" Target=\"../slideLayouts/slideLayout1.xml\"/>"
            "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"../media/image" +
            std::to_string(slideNo) + ".png\"/></Relationships>") });
        std::string slide =
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
            "<p:sld " + std::string(ns) + " xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\">"
            "<p:cSld><p:spTree>" + group +
            "<p:pic><p:nvPicPr><p:cNvPr id=\"2\" name=\"image" + std::to_string(slideNo) + ".png\"/>"
            "<p:cNvPicPr/><p:nvPr/></p:nvPicPr>"
            "<p:blipFill><a:blip r:embed=\"rId2\"/><a:stretch><a:fillRect/></a:stretch></p:blipFill>"
            "<p:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"9144000\" cy=\"" + std::to_string(picH) + "\"/></a:xfrm></p:spPr></p:pic>";
        const std::string text = pageText(p);
        if (!text.empty()) {
            const long textY = picH + 100000;
            const long textH = std::max<long>(100000, 6858000 - textY - 100000);
            slide += "<p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Page text\"/><p:cNvSpPr txBox=\"1\"/><p:nvPr/></p:nvSpPr>"
                     "<p:spPr><a:xfrm><a:off x=\"457200\" y=\"" + std::to_string(textY) + "\"/>"
                     "<a:ext cx=\"8229600\" cy=\"" + std::to_string(textH) + "\"/></a:xfrm></p:spPr>"
                     "<p:txBody><a:bodyPr wrap=\"square\"/><a:lstStyle/>";
            int lineCount = 0;
            size_t at = 0;
            while (at <= text.size() && lineCount < 300) {
                size_t nl = text.find('\n', at);
                if (nl == std::string::npos)
                    nl = text.size();
                std::string line = text.substr(at, nl - at);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                slide += "<a:p><a:r><a:t>" + xmlEscape(line) + "</a:t></a:r></a:p>";
                ++lineCount;
                if (nl >= text.size())
                    break;
                at = nl + 1;
            }
            slide += "</p:txBody></p:sp>";
        }
        slide += "</p:spTree></p:cSld><p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr></p:sld>";
        entries.push_back(ZipEntry{ "ppt/slides/slide" + std::to_string(slideNo) + ".xml", bytes(slide) });
    }
    return buildZip(entries);
}

// ============================================================================================
// Optimize & space audit (pdfcraft optimize)
// ============================================================================================

Document::OptimizeResult Document::optimizePdf(int imageDpi, bool downsample) const
{
    checkOpenImpl(*m_impl);
    OptimizeResult result;
    SaveOptions base;
    base.incremental = false;
    base.garbage = 0;
    base.compress = true;
    const std::vector<uint8_t> startBytes = writeBytes(base);
    result.before = static_cast<int64_t>(startBytes.size());
    Document tmp;
    tmp.openBytes(startBytes);
    if (downsample && imageDpi > 0 && tmp.isOpen()) {
        fz_context* ctx = tmp.m_impl->ctx->get();
        pdf_document* tdoc = pdfOf(tmp.m_impl->doc.get());
        // Count distinct images first (the rewriter reports nothing back).
        int distinct = 0;
        {
            std::set<std::string> seen;
            const int count = tmp.pageCount();
            for (int p = 0; p < count; ++p) {
                std::vector<PlacedImageX> placed = scanPlaced(ctx, tdoc, p);
                for (PlacedImageX& img : placed) {
                    unsigned char digest[16] = { 0 };
                    guarded(ctx, [&](fz_context* c) { fz_image_digest(c, img.image, digest); });
                    seen.insert(std::string(reinterpret_cast<const char*>(digest), 16));
                }
                distinct = static_cast<int>(seen.size());
                dropPlacedX(ctx, placed);
            }
        }
        // Image rewriting alters objects, so it must run inside a journal operation (the
        // scratch document has the journal enabled, like every openBytes document).
        tmp.runEdit("Optimize images", [&] {
        guarded(ctx, [&](fz_context* c) {
            pdf_image_rewriter_options o{};
            const int to = imageDpi;
            o.color_lossy_image_subsample_threshold = to;
            o.color_lossy_image_subsample_to = to;
            o.color_lossless_image_subsample_threshold = to;
            o.color_lossless_image_subsample_to = to;
            o.gray_lossy_image_subsample_threshold = to;
            o.gray_lossy_image_subsample_to = to;
            o.gray_lossless_image_subsample_threshold = to;
            o.gray_lossless_image_subsample_to = to;
            o.color_lossy_image_recompress_method = FZ_RECOMPRESS_JPEG;
            o.color_lossy_image_recompress_quality = const_cast<char*>("85");
            o.color_lossless_image_recompress_method = FZ_RECOMPRESS_LOSSLESS;
            o.gray_lossy_image_recompress_method = FZ_RECOMPRESS_JPEG;
            o.gray_lossy_image_recompress_quality = const_cast<char*>("85");
            o.gray_lossless_image_recompress_method = FZ_RECOMPRESS_LOSSLESS;
            o.recompress_when = FZ_RECOMPRESS_WHEN_SMALLER;
            pdf_rewrite_images(c, tdoc, &o);
        });
        });
        result.imagesRewritten = distinct;
    }
    SaveOptions opt;
    opt.incremental = false;
    opt.garbage = 3;
    opt.compress = true;
    result.bytes = tmp.writeBytes(opt);
    result.after = static_cast<int64_t>(result.bytes.size());
    return result;
}

std::vector<Document::SpaceEntry> Document::auditSpaceUsage() const
{
    std::vector<SpaceEntry> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    int total = 0;
    guarded(ctx, [&](fz_context* c) { total = pdf_xref_len(c, doc); });
    for (int num = 1; num < total; ++num) {
        pdf_obj* refRaw = nullptr;
        guarded(ctx, [&](fz_context* c) { refRaw = pdf_new_indirect(c, doc, num, 0); });
        mupdf::Owner<pdf_obj, pdf_drop_obj> ref(ctx, refRaw);
        bool isStream = false;
        std::string kind;
        int64_t size = 0;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* resolved = refRaw ? pdf_resolve_indirect(c, refRaw) : nullptr;
            if (!resolved || !pdf_is_stream(c, resolved))
                return;
            isStream = true;
            kind = objText(c, pdf_dict_get(c, resolved, PDF_NAME(Subtype)));
            if (kind.empty())
                kind = objText(c, pdf_dict_get(c, resolved, PDF_NAME(Type)));
            if (kind.empty())
                kind = "stream";
        });
        if (!isStream)
            continue;
        guarded(ctx, [&](fz_context* c) {
            fz_buffer* buf = nullptr;
            fz_var(buf);
            fz_try(c) {
                buf = pdf_load_stream(c, refRaw);
                if (buf)
                    size = static_cast<int64_t>(buf->len);
            }
            fz_always(c) { fz_drop_buffer(c, buf); }
            fz_catch(c) { }
        });
        SpaceEntry e;
        e.object = num;
        e.bytes = size;
        e.kind = kind;
        out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(), [](const SpaceEntry& a, const SpaceEntry& b) { return a.bytes > b.bytes; });
    if (out.size() > 100)
        out.resize(100);
    return out;
}

// ============================================================================================
// Compare & impose (pdfcraft compare / print)
// ============================================================================================

Document::CompareResult Document::compareTo(const Document& other) const
{
    CompareResult result;
    result.pagesA = pageCount();
    result.pagesB = other.pageCount();
    const int common = std::min(result.pagesA, result.pagesB);
    for (int p = 0; p < common; ++p) {
        const PageBitmap a = renderPage(p, 1.0, false);
        const PageBitmap b = other.renderPage(p, 1.0, false);
        double unlike = 100.0;
        if (!a.empty() && !b.empty() && a.width == b.width && a.height == b.height && a.stride == b.stride) {
            long diff = 0, total = 0;
            for (int y = 0; y < a.height; ++y) {
                const uint8_t* ra = a.pixels.data() + static_cast<size_t>(y) * a.stride;
                const uint8_t* rb = b.pixels.data() + static_cast<size_t>(y) * b.stride;
                for (int x = 0; x < a.width; ++x) {
                    const uint8_t* pa = ra + static_cast<size_t>(x) * 4;
                    const uint8_t* pb = rb + static_cast<size_t>(x) * 4;
                    ++total;
                    if (std::abs(static_cast<int>(pa[0]) - pb[0]) > 16 ||
                        std::abs(static_cast<int>(pa[1]) - pb[1]) > 16 ||
                        std::abs(static_cast<int>(pa[2]) - pb[2]) > 16 ||
                        std::abs(static_cast<int>(pa[3]) - pb[3]) > 16)
                        ++diff;
                }
            }
            unlike = total ? 100.0 * static_cast<double>(diff) / static_cast<double>(total) : 0.0;
        }
        if (unlike > 0.5) {
            result.differing.push_back(p);
            result.pixelDifference.push_back(unlike);
        }
    }
    for (int p = common; p < result.pagesA; ++p) {
        result.differing.push_back(p);
        result.pixelDifference.push_back(100.0);
    }
    result.differingPages = static_cast<int>(result.differing.size());
    // Text diff (level lines, multiset difference).
    auto lineCounts = [](const std::string& text) {
        std::map<std::string, int> counts;
        size_t at = 0;
        while (at <= text.size()) {
            size_t nl = text.find('\n', at);
            if (nl == std::string::npos)
                nl = text.size();
            std::string line = text.substr(at, nl - at);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (!line.empty())
                counts[line] += 1;
            if (nl >= text.size())
                break;
            at = nl + 1;
        }
        return counts;
    };
    const std::map<std::string, int> aLines = lineCounts(documentText());
    const std::map<std::string, int> bLines = lineCounts(other.documentText());
    for (const auto& kv : aLines) {
        const int inB = bLines.count(kv.first) ? bLines.at(kv.first) : 0;
        for (int i = inB; i < kv.second && static_cast<int>(result.removedLines.size()) < 200; ++i)
            result.removedLines.push_back(kv.first);
    }
    for (const auto& kv : bLines) {
        const int inA = aLines.count(kv.first) ? aLines.at(kv.first) : 0;
        for (int i = inA; i < kv.second && static_cast<int>(result.addedLines.size()) < 200; ++i)
            result.addedLines.push_back(kv.first);
    }
    return result;
}

std::unique_ptr<Document> Document::impose(int perSheet, bool booklet) const
{
    if (!isOpen())
        fail("no document is open");
    if (!booklet && perSheet != 1 && perSheet != 2 && perSheet != 4)
        fail("impose supports 1, 2 or 4 pages per sheet (or booklet)");
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const int count = pageCount();
    if (count == 0)
        fail("the document has no pages");
    // Slot size from the largest page in the document, so no imposed page is shrunk
    // (or clipped) merely because the first page happens to be small.
    float slotW = 1.0f, slotH = 1.0f;
    for (int p = 0; p < count; ++p) {
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        fz_rect bound = fz_empty_rect;
        guarded(ctx, [&](fz_context* c) { bound = pdf_bound_page(c, pg, FZ_CROP_BOX); });
        slotW = std::max(slotW, bound.x1 - bound.x0);
        slotH = std::max(slotH, bound.y1 - bound.y0);
    }
    struct Slot { int page; };  // -1 = blank
    std::vector<std::vector<Slot>> sheets;
    if (booklet) {
        const int padded = ((count + 3) / 4) * 4;
        auto pg = [&](int i) { return i < count ? i : -1; };
        for (int s = 0; s < padded / 4; ++s) {
            sheets.push_back({ Slot{ pg(padded - 1 - 2 * s) }, Slot{ pg(2 * s) } });
            sheets.push_back({ Slot{ pg(2 * s + 1) }, Slot{ pg(padded - 2 - 2 * s) } });
        }
    } else if (perSheet == 1) {
        for (int p = 0; p < count; ++p)
            sheets.push_back({ Slot{ p } });
    } else if (perSheet == 2) {
        for (int p = 0; p < count; p += 2)
            sheets.push_back({ Slot{ p }, Slot{ p + 1 < count ? p + 1 : -1 } });
    } else {
        for (int p = 0; p < count; p += 4)
            sheets.push_back({ Slot{ p }, Slot{ p + 1 < count ? p + 1 : -1 },
                              Slot{ p + 2 < count ? p + 2 : -1 }, Slot{ p + 3 < count ? p + 3 : -1 } });
    }
    const int cols = booklet || perSheet == 2 ? 2 : (perSheet == 4 ? 2 : 1);
    const int rows = perSheet == 4 ? 2 : 1;
    fz_document* handle = organize::newDocumentHandle(ctx);
    try {
        pdf_document* out = pdfOf(handle);
        const double scale = 150.0 / 72.0;
        for (const std::vector<Slot>& sheet : sheets) {
            const fz_rect mediabox = fz_make_rect(0, 0, slotW * cols, slotH * rows);
            pdf_obj* resources = nullptr;
            fz_buffer* contents = nullptr;
            fz_device* dev = nullptr;
            guarded(ctx, [&](fz_context* c) { dev = pdf_page_write(c, out, mediabox, &resources, &contents); });
            for (int i = 0; i < static_cast<int>(sheet.size()); ++i) {
                const int p = sheet[static_cast<size_t>(i)].page;
                if (p < 0)
                    continue;
                const int col = i % cols;
                const int row = i / cols;
                pdf_page* pg = loadPageRaw(ctx, doc, p);
                mupdf::PageRef keep(ctx, &pg->super);
                fz_rect bound = fz_empty_rect;
                guarded(ctx, [&](fz_context* c) { bound = pdf_bound_page(c, pg, FZ_CROP_BOX); });
                fz_pixmap* pixRaw = nullptr;
                guarded(ctx, [&](fz_context* c) {
                    fz_matrix m = fz_scale(static_cast<float>(scale), static_cast<float>(scale));
                    pixRaw = fz_new_pixmap_from_page(c, &pg->super, m, fz_device_rgb(c), 0);
                });
                mupdf::PixmapRef pix(ctx, pixRaw);
                fz_image* img = nullptr;
                guarded(ctx, [&](fz_context* c) { img = fz_new_image_from_pixmap(c, pixRaw, nullptr); });
                mupdf::Owner<fz_image, fz_drop_image> image(ctx, img);
                const float pw = std::max(1.0f, bound.x1 - bound.x0);
                const float ph = std::max(1.0f, bound.y1 - bound.y0);
                const float fit = std::min(slotW / pw, slotH / ph);
                const float dw = pw * fit, dh = ph * fit;
                const float dx = col * slotW + (slotW - dw) * 0.5f;
                const float dy = row * slotH + (slotH - dh) * 0.5f;
                guarded(ctx, [&](fz_context* c) {
                    fz_matrix m = fz_concat(fz_scale(dw, dh), fz_translate(dx, dy));
                    fz_fill_image(c, dev, img, m, 1.0f, fz_default_color_params);
                });
            }
            guarded(ctx, [&](fz_context* c) {
                fz_close_device(c, dev);
                fz_drop_device(c, dev);
                pdf_obj* page = pdf_add_page(c, out, mediabox, 0, resources, contents);
                pdf_insert_page(c, out, -1, page);
                pdf_drop_obj(c, page);
                pdf_drop_obj(c, resources);
                fz_drop_buffer(c, contents);
            });
        }
    } catch (...) {
        organize::dropHandle(ctx, handle);
        throw;
    }
    return organize::adoptNew(handle);
}

// ============================================================================================
// PDF/A (pdfcraft preflight; MuPDF has no PDF/A writer, so: verify + stamp identification)
// ============================================================================================

namespace {

// (page index, font BaseFont name) for every distinct non-embedded font in the document.
std::vector<std::pair<int, std::string>> unembeddedFonts(fz_context* ctx, pdf_document* doc)
{
    std::map<std::string, int> byName;
    const int count = pdf_count_pages(ctx, doc);
    for (int p = 0; p < count; ++p) {
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        std::vector<std::pair<std::string, pdf_obj*>> fonts;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* pageObj = pdf_resolve_indirect(c, pg->obj);
            pdf_obj* res = pageObj ? pdf_resolve_indirect(c, pdf_dict_get_inheritable(c, pageObj, PDF_NAME(Resources))) : nullptr;
            pdf_obj* fontDict = res ? pdf_resolve_indirect(c, pdf_dict_get(c, res, PDF_NAME(Font))) : nullptr;
            if (!fontDict || !pdf_is_dict(c, fontDict))
                return;
            const int n = pdf_dict_len(c, fontDict);
            for (int i = 0; i < n; ++i) {
                pdf_obj* key = pdf_dict_get_key(c, fontDict, i);
                const char* nm = key ? pdf_to_name(c, key) : nullptr;
                pdf_obj* val = pdf_resolve_indirect(c, pdf_dict_get_val(c, fontDict, i));
                if (nm && val)
                    fonts.push_back({ nm, val });
            }
        });
        for (const auto& kv : fonts) {
            bool embedded = false;
            std::string base;
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* font = kv.second;
                base = objText(c, pdf_dict_get(c, font, PDF_NAME(BaseFont)));
                if (base.empty())
                    base = kv.first;
                const std::string subtype = objText(c, pdf_dict_get(c, font, PDF_NAME(Subtype)));
                if (subtype == "Type3") {
                    embedded = true;
                    return;
                }
                pdf_obj* desc = font;
                if (subtype == "Type0") {
                    pdf_obj* kids = pdf_resolve_indirect(c, pdf_dict_get(c, font, PDF_NAME(DescendantFonts)));
                    if (kids && pdf_is_array(c, kids) && pdf_array_len(c, kids) > 0)
                        desc = pdf_resolve_indirect(c, pdf_array_get(c, kids, 0));
                }
                if (desc && pdf_is_dict(c, desc)) {
                    pdf_obj* fd = pdf_resolve_indirect(c, pdf_dict_get(c, desc, PDF_NAME(FontDescriptor)));
                    if (fd && pdf_is_dict(c, fd)) {
                        embedded = pdf_dict_get(c, fd, pdf_new_name(c, "FontFile")) ||
                                   pdf_dict_get(c, fd, pdf_new_name(c, "FontFile2")) ||
                                   pdf_dict_get(c, fd, pdf_new_name(c, "FontFile3"));
                    }
                }
            });
            if (!embedded && !byName.count(base))
                byName[base] = p;
        }
    }
    std::vector<std::pair<int, std::string>> out;
    for (const auto& kv : byName)
        out.push_back({ kv.second, kv.first });
    return out;
}

bool hasTransparency(fz_context* ctx, pdf_document* doc)
{
    bool found = false;
    const int count = pdf_count_pages(ctx, doc);
    for (int p = 0; p < count && !found; ++p) {
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* pageObj = pdf_resolve_indirect(c, pg->obj);
            pdf_obj* res = pageObj ? pdf_resolve_indirect(c, pdf_dict_get_inheritable(c, pageObj, PDF_NAME(Resources))) : nullptr;
            pdf_obj* gs = res ? pdf_resolve_indirect(c, pdf_dict_get(c, res, pdf_new_name(c, "ExtGState"))) : nullptr;
            if (!gs || !pdf_is_dict(c, gs))
                return;
            const int n = pdf_dict_len(c, gs);
            for (int i = 0; i < n && !found; ++i) {
                pdf_obj* state = pdf_resolve_indirect(c, pdf_dict_get_val(c, gs, i));
                if (!state || !pdf_is_dict(c, state))
                    continue;
                if (pdf_dict_get(c, state, PDF_NAME(SMask)))
                    found = true;
                for (const char* key : { "CA", "ca" }) {
                    pdf_obj* v = pdf_dict_get(c, state, pdf_new_name(c, key));
                    if (v && pdf_to_real(c, v) < 0.999f)
                        found = true;
                }
            }
        });
    }
    return found;
}

// Device-dependent colour spaces still referenced by page resources or image XObjects
// (name -> first page using it). PDF/A wants an ICC profile instead; MuPDF's convert
// path declares one via OutputIntent, but stray Device* spaces are what validators flag.
std::map<std::string, int> deviceColourSpaces(fz_context* ctx, pdf_document* doc)
{
    std::map<std::string, int> out;
    const auto noteSpace = [&](fz_context* c, pdf_obj* cs, int p) {
        cs = pdf_resolve_indirect(c, cs);
        if (!cs)
            return;
        std::string name;
        if (pdf_is_name(c, cs))
            name = pdf_to_name(c, cs);
        else if (pdf_is_array(c, cs) && pdf_array_len(c, cs) > 0) {
            pdf_obj* head = pdf_resolve_indirect(c, pdf_array_get(c, cs, 0));
            if (head && pdf_is_name(c, head))
                name = pdf_to_name(c, head);
        }
        static const char* const kDevice[] = { "DeviceRGB", "DeviceGray", "DeviceCMYK",
                                               "DefaultRGB", "DefaultGray", "DefaultCMYK" };
        for (const char* d : kDevice)
            if (name == d && !out.count(name))
                out[name] = p;
    };
    const int count = pdf_count_pages(ctx, doc);
    for (int p = 0; p < count; ++p) {
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* pageObj = pdf_resolve_indirect(c, pg->obj);
            pdf_obj* res = pageObj ? pdf_resolve_indirect(c, pdf_dict_get_inheritable(c, pageObj, PDF_NAME(Resources))) : nullptr;
            if (!res || !pdf_is_dict(c, res))
                return;
            pdf_obj* csDict = pdf_resolve_indirect(c, pdf_dict_get(c, res, PDF_NAME(ColorSpace)));
            if (csDict && pdf_is_dict(c, csDict)) {
                const int n = pdf_dict_len(c, csDict);
                for (int i = 0; i < n; ++i)
                    noteSpace(c, pdf_dict_get_val(c, csDict, i), p);
            }
            pdf_obj* xo = pdf_resolve_indirect(c, pdf_dict_get(c, res, PDF_NAME(XObject)));
            if (xo && pdf_is_dict(c, xo)) {
                const int n = pdf_dict_len(c, xo);
                for (int i = 0; i < n; ++i) {
                    pdf_obj* img = pdf_resolve_indirect(c, pdf_dict_get_val(c, xo, i));
                    if (!img || !pdf_is_dict(c, img))
                        continue;
                    if (objText(c, pdf_dict_get(c, img, PDF_NAME(Subtype))) != "Image")
                        continue;
                    noteSpace(c, pdf_dict_get(c, img, PDF_NAME(ColorSpace)), p);
                }
            }
        });
    }
    return out;
}

// Reads pdfaid:part / pdfaid:conformance from an XMP packet (element or attribute form).
void parsePdfaid(const std::string& xmp, int& part, std::string& conformance)
{
    part = 0;
    conformance.clear();
    auto grab = [&](const char* tag, std::string& out) {
        const std::string open = std::string("<pdfaid:") + tag + ">";
        size_t at = xmp.find(open);
        if (at != std::string::npos) {
            at += open.size();
            const size_t end = xmp.find('<', at);
            if (end != std::string::npos) {
                out = xmp.substr(at, end - at);
                return;
            }
        }
        const std::string attr = std::string("pdfaid:") + tag + "=\"";
        at = xmp.find(attr);
        if (at != std::string::npos) {
            at += attr.size();
            const size_t end = xmp.find('"', at);
            if (end != std::string::npos)
                out = xmp.substr(at, end - at);
        }
    };
    std::string partText;
    grab("part", partText);
    try {
        part = std::stoi(partText);
    } catch (...) {
        part = 0;
    }
    grab("conformance", conformance);
}

std::string pdfaPacket(int part, const std::string& conformance)
{
    return "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>"
           "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
           "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
           "<rdf:Description rdf:about=\"\" xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\">"
           "<pdfaid:part>" + std::to_string(part) + "</pdfaid:part>"
           "<pdfaid:conformance>" + conformance + "</pdfaid:conformance>"
           "</rdf:Description></rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>";
}

// Removes every <pdfaid:part>/<pdfaid:conformance> element or attribute from a packet.
std::string stripPdfaid(std::string xmp)
{
    for (const char* tag : { "part", "conformance" }) {
        const std::string open = std::string("<pdfaid:") + tag + ">";
        const std::string close = std::string("</pdfaid:") + tag + ">";
        size_t at;
        while ((at = xmp.find(open)) != std::string::npos) {
            size_t end = xmp.find(close, at);
            if (end == std::string::npos)
                break;
            xmp.erase(at, end + close.size() - at);
        }
        const std::string attr = std::string("pdfaid:") + tag + "=\"";
        while ((at = xmp.find(attr)) != std::string::npos) {
            size_t end = xmp.find('"', at + attr.size());
            if (end == std::string::npos)
                break;
            xmp.erase(at, end + 1 - at);
        }
    }
    return xmp;
}

} // namespace

Document::PdfaReport Document::checkPdfA(int part, const std::string& conformance) const
{
    PdfaReport report;
    if (!isOpen())
        return report;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    auto issue = [&](const char* severity, const char* rule, const std::string& detail, int page = -1) {
        PdfaIssue i;
        i.severity = severity;
        i.rule = rule;
        i.detail = detail;
        i.page = page;
        report.issues.push_back(std::move(i));
    };
    if (const std::optional<std::string> packet = organize::xmpPacket(ctx, doc)) {
        parsePdfaid(*packet, report.declaredPart, report.declaredConformance);
        report.declared = report.declaredPart > 0;
    }
    if (!report.declared) {
        issue("error", "pdfa-identification", "The document does not declare PDF/A identification (pdfaid:part is missing).");
    } else {
        if (report.declaredPart != part)
            issue("warning", "pdfa-part", "Declared PDF/A part " + std::to_string(report.declaredPart) +
                                             " differs from the requested part " + std::to_string(part) + ".");
        if (!report.declaredConformance.empty() && report.declaredConformance != conformance)
            issue("warning", "pdfa-conformance", "Declared conformance \"" + report.declaredConformance +
                                                     "\" differs from the requested \"" + conformance + "\".");
    }
    if (isEncrypted())
        issue("error", "encryption", "Encrypted documents cannot be PDF/A.");
    bool hasIntent = false;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
        pdf_obj* intents = root ? pdf_resolve_indirect(c, pdf_dict_get(c, root, pdf_new_name(c, "OutputIntents"))) : nullptr;
        hasIntent = intents && pdf_is_array(c, intents) && pdf_array_len(c, intents) > 0;
    });
    if (!hasIntent)
        issue("error", "output-intent", "No OutputIntent colour profile is declared.");
    for (const auto& f : unembeddedFonts(ctx, doc))
        issue("error", "embedded-font", "Font \"" + f.second + "\" is not embedded.", f.first);
    bool hasJs = false;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
        pdf_obj* names = root ? pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(Names))) : nullptr;
        hasJs = names && pdf_dict_get(c, names, PDF_NAME(JavaScript)) != nullptr;
    });
    if (hasJs)
        issue("warning", "javascript", "Document JavaScript is present (not permitted in strict PDF/A profiles).");
    if (part == 1 && hasTransparency(ctx, doc))
        issue("error", "transparency", "Transparency is not permitted in PDF/A-1.");
    return report;
}

void Document::convertToPdfA(int part, const std::string& conformance)
{
    checkOpenImpl(*m_impl);
    const std::string existingTitle = metadata(meta::kTitle);
    runEdit("Convert to PDF/A", Right::Modify, [&, existingTitle] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        std::string packet;
        if (const std::optional<std::string> existing = organize::xmpPacket(ctx, doc))
            packet = stripPdfaid(*existing);
        const std::string elems = "<pdfaid:part>" + std::to_string(part) + "</pdfaid:part>"
                                  "<pdfaid:conformance>" + conformance + "</pdfaid:conformance>";
        bool placed = false;
        if (packet.find("rdf:Description") != std::string::npos) {
            std::string& p = packet;
            if (p.find("xmlns:pdfaid") == std::string::npos) {
                const size_t at = p.find("<rdf:Description");
                const size_t gt = p.find('>', at);
                if (gt != std::string::npos)
                    p.insert(gt, " xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\"");
            }
            const size_t at = p.find("<rdf:Description");
            const size_t gt = p.find('>', at == std::string::npos ? 0 : at);
            if (gt != std::string::npos) {
                p.insert(gt + 1, elems);
                placed = true;
            }
        }
        if (!placed)
            packet = pdfaPacket(part, conformance);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
            if (!root)
                fail("the document has no catalog");
            // Metadata stream.
            {
                const int num = organize::reserveObject(c, doc);
                pdf_obj* dictRaw = pdf_new_dict(c, doc, 2);
                mupdf::Owner<pdf_obj, pdf_drop_obj> dict(c, dictRaw);
                pdf_dict_put_name(c, dictRaw, PDF_NAME(Type), "Metadata");
                pdf_dict_put_name(c, dictRaw, PDF_NAME(Subtype), "XML");
                fz_buffer* buf = fz_new_buffer_from_copied_data(c, reinterpret_cast<const unsigned char*>(packet.data()), packet.size());
                mupdf::Owner<fz_buffer, fz_drop_buffer> bufOwner(c, buf);
                organize::setStreamObject(c, doc, num, dictRaw, buf);
                pdf_obj* ref = organize::refTo(c, doc, num).release();
                pdf_dict_put_drop(c, root, PDF_NAME(Metadata), ref);
            }
            // OutputIntent with the embedded sRGB profile.
            pdf_obj* profileRef = nullptr;
            {
                const int num = organize::reserveObject(c, doc);
                pdf_obj* dictRaw = pdf_new_dict(c, doc, 1);
                mupdf::Owner<pdf_obj, pdf_drop_obj> dict(c, dictRaw);
                pdf_dict_put_int(c, dictRaw, PDF_NAME(N), 3);
                fz_buffer* buf = fz_new_buffer_from_copied_data(c, detail::kSrgbIcc, static_cast<size_t>(detail::kSrgbIccSize));
                mupdf::Owner<fz_buffer, fz_drop_buffer> bufOwner(c, buf);
                organize::setStreamObject(c, doc, num, dictRaw, buf);
                profileRef = organize::refTo(c, doc, num).release();
            }
            mupdf::Owner<pdf_obj, pdf_drop_obj> profileOwner(c, profileRef);
            const int intentNum = organize::reserveObject(c, doc);
            pdf_obj* intentRaw = pdf_new_dict(c, doc, 5);
            mupdf::Owner<pdf_obj, pdf_drop_obj> intent(c, intentRaw);
            pdf_dict_put_name(c, intentRaw, PDF_NAME(Type), "OutputIntent");
            pdf_dict_put_name(c, intentRaw, PDF_NAME(S), "GTS_PDFA1");
            {
                pdf_obj* s1 = pdf_new_text_string(c, "sRGB IEC61966-2.1");
                pdf_dict_put_drop(c, intentRaw, pdf_new_name(c, "OutputConditionIdentifier"), s1);
                pdf_obj* s2 = pdf_new_text_string(c, "sRGB IEC61966-2.1");
                pdf_dict_put_drop(c, intentRaw, PDF_NAME(Info), s2);
                pdf_obj* s3 = pdf_new_text_string(c, "http://www.color.org");
                pdf_dict_put_drop(c, intentRaw, pdf_new_name(c, "RegistryName"), s3);
            }
            pdf_dict_put(c, intentRaw, pdf_new_name(c, "DestOutputProfile"), profileRef);
            organize::setObject(c, doc, intentNum, intentRaw);
            pdf_obj* intentRef = organize::refTo(c, doc, intentNum).release();
            mupdf::Owner<pdf_obj, pdf_drop_obj> intentRefOwner(c, intentRef);
            pdf_obj* intents = pdf_new_array(c, doc, 1);
            pdf_array_push(c, intents, intentRef);
            pdf_dict_put_drop(c, root, pdf_new_name(c, "OutputIntents"), intents);
            // Appearance-preserving identification fixes: a declared language, and the
            // document title mirrored into DocInfo when it is not already there.
            if (!pdf_dict_get(c, root, PDF_NAME(Lang)))
                pdf_dict_put_drop(c, root, PDF_NAME(Lang), pdf_new_text_string(c, "en"));
            if (!existingTitle.empty()) {
                pdf_obj* info = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Info)));
                if (info && pdf_is_dict(c, info) && !pdf_dict_get(c, info, PDF_NAME(Title)))
                    pdf_dict_put_drop(c, info, PDF_NAME(Title), pdf_new_text_string(c, existingTitle.c_str()));
            }
        });
    });
}

Document::PdfaReport Document::verifyPdfA(int part, const std::string& conformance) const
{
    PdfaReport report = checkPdfA(part, conformance);
    if (!isOpen())
        return report;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    auto issue = [&](const char* severity, const char* rule, const std::string& detail, int page = -1) {
        PdfaIssue i;
        i.severity = severity;
        i.rule = rule;
        i.detail = detail;
        i.page = page;
        report.issues.push_back(std::move(i));
    };
    bool hasMetaStream = false;
    bool needAppearances = false;
    bool hasActions = false;
    bool hasEmbeddedFiles = false;
    std::string lang;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
        if (!root)
            return;
        hasMetaStream = pdf_dict_get(c, root, PDF_NAME(Metadata)) != nullptr;
        lang = objText(c, pdf_dict_get(c, root, PDF_NAME(Lang)));
        hasActions = pdf_dict_get(c, root, pdf_new_name(c, "OpenAction")) != nullptr ||
                     pdf_dict_get(c, root, PDF_NAME(AA)) != nullptr;
        pdf_obj* acro = pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(AcroForm)));
        if (acro && pdf_is_dict(c, acro)) {
            pdf_obj* na = pdf_dict_get(c, acro, PDF_NAME(NeedAppearances));
            needAppearances = na && pdf_to_bool(c, na);
        }
        pdf_obj* names = pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(Names)));
        hasEmbeddedFiles = names && pdf_dict_get(c, names, pdf_new_name(c, "EmbeddedFiles")) != nullptr;
    });
    if (!hasMetaStream)
        issue("error", "metadata-stream", "The catalog has no XMP Metadata stream.");
    const std::optional<std::string> packet = organize::xmpPacket(ctx, doc);
    const bool hasTitle = !metadata(meta::kTitle).empty() ||
                          (packet && packet->find("dc:title") != std::string::npos);
    if (!hasTitle)
        issue("error", "title", "The document has no title (DocInfo /Title or XMP dc:title).");
    if (lang.empty())
        issue("warning", "language", "The catalog declares no language (/Lang).");
    if (hasActions)
        issue("warning", "actions", "The catalog carries an open action or trigger set, which PDF/A forbids.");
    if (hasEmbeddedFiles)
        issue(part == 1 ? "error" : "warning", "embedded-files",
              "Embedded files are present (not permitted in PDF/A-1; PDF/A-2 requires an AFRelationship).");
    for (const auto& kv : deviceColourSpaces(ctx, doc))
        issue("warning", "device-colour", "Device-dependent colour space /" + kv.first + " is used; an ICC profile is required.", kv.second);
    // Appearance streams: markup annotations and widgets must carry one (unless the form
    // regenerates appearances on open).
    std::set<std::pair<std::string, int>> annotSeen;
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        for (pdf_annot* annot = nullptr;;) {
            guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
            if (!annot)
                break;
            guarded(ctx, [&](fz_context* c) {
                const enum pdf_annot_type type = pdf_annot_type(c, annot);
                const bool widget = type == PDF_ANNOT_WIDGET;
                const bool markup = type == PDF_ANNOT_SQUARE || type == PDF_ANNOT_CIRCLE ||
                                    type == PDF_ANNOT_POLYGON || type == PDF_ANNOT_POLY_LINE ||
                                    type == PDF_ANNOT_LINE || type == PDF_ANNOT_INK ||
                                    type == PDF_ANNOT_HIGHLIGHT || type == PDF_ANNOT_UNDERLINE ||
                                    type == PDF_ANNOT_SQUIGGLY || type == PDF_ANNOT_STRIKE_OUT ||
                                    type == PDF_ANNOT_FREE_TEXT || type == PDF_ANNOT_STAMP ||
                                    type == PDF_ANNOT_CARET;
                if (!markup && !widget)
                    return;
                if (widget && needAppearances)
                    return;
                pdf_obj* obj = pdf_resolve_indirect(c, pdf_annot_obj(c, annot));
                if (obj && !pdf_dict_get(c, obj, PDF_NAME(AP))) {
                    const std::string rule = widget ? "widget-appearance" : "annot-appearance";
                    const std::pair<std::string, int> key{ rule, p };
                    if (annotSeen.insert(key).second)
                        issue("warning", rule.c_str(),
                              widget ? "A form widget has no appearance stream."
                                     : "A markup annotation has no appearance stream.", p);
                }
            });
            if (report.issues.size() > 200)
                break;
        }
        if (report.issues.size() > 200)
            break;
    }
    return report;
}

// ============================================================================================
// Printer marks, colour conversion, hairlines, print readiness (pdfcraft print)
// ============================================================================================

namespace {

using FontOwnerX = mupdf::Owner<fz_font, fz_drop_font>;

FontOwnerX fontForX(fz_context* ctx, const std::string& name)
{
    try {
        return FontOwnerX(ctx, pagewrite::base14Font(ctx, name));
    } catch (...) {
        return FontOwnerX(ctx, pagewrite::base14Font(ctx, "Helvetica"));
    }
}

void markLine(fz_context* ctx, fz_device* dev, float x0, float y0, float x1, float y1, float weight)
{
    const float black[3] = { 0, 0, 0 };
    if (x1 < x0) std::swap(x0, x1);
    if (y1 < y0) std::swap(y0, y1);
    pagewrite::drawRect(ctx, dev, x0, y0 - (y1 > y0 ? 0.0f : weight * 0.5f), x1, y1 + (y1 > y0 ? 0.0f : weight * 0.5f),
                        black, 1.0f, true);
    (void)weight;
}

void markCircle(fz_context* ctx, fz_device* dev, float cx, float cy, float r)
{
    const float black[3] = { 0, 0, 0 };
    guarded(ctx, [&](fz_context* c) {
        fz_path* path = fz_new_path(c);
        fz_var(path);
        fz_try(c) {
            const int steps = 24;
            for (int i = 0; i <= steps; ++i) {
                const double a = 6.283185307179586 * i / steps;
                const float x = cx + r * static_cast<float>(std::cos(a));
                const float y = cy + r * static_cast<float>(std::sin(a));
                if (i == 0) fz_moveto(c, path, x, y);
                else fz_lineto(c, path, x, y);
            }
            fz_stroke_state ss = fz_default_stroke_state;
            ss.linewidth = 0.5f;
            fz_stroke_path(c, dev, path, &ss, fz_identity, fz_device_rgb(c), black, 1.0f, fz_default_color_params);
        }
        fz_always(c) { fz_drop_path(c, path); }
        fz_catch(c) { fz_rethrow(c); }
    });
}

} // namespace

void Document::addPrinterMarks(const PrinterMarksSpec& spec)
{
    checkOpenImpl(*m_impl);
    const int count = pageCount();
    const std::vector<int> pages = spec.pages.empty() ? [&] {
        std::vector<int> all;
        for (int i = 0; i < count; ++i) all.push_back(i);
        return all;
    }() : spec.pages;
    const std::string marker = stampMarker("PM");
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    runEdit("Printer marks", Right::Modify, [&] {
        // Grow every page's boxes by the margin first (marks live in the grown area).
        for (int p : pages) {
            if (p < 0 || p >= count)
                continue;
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            guarded(ctx, [&](fz_context* c) {
                const fz_rect crop = pdf_bound_page(c, pg, FZ_CROP_BOX);
                const fz_rect media = pdf_bound_page(c, pg, FZ_MEDIA_BOX);
                const float m = spec.margin;
                pdf_set_page_box(c, pg, FZ_CROP_BOX, fz_make_rect(crop.x0 - m, crop.y0 - m, crop.x1 + m, crop.y1 + m));
                pdf_set_page_box(c, pg, FZ_MEDIA_BOX, fz_make_rect(media.x0 - m, media.y0 - m, media.x1 + m, media.y1 + m));
            });
        }
        FontOwnerX font = fontForX(ctx, "Helv");
        for (int p : pages) {
            if (p < 0 || p >= count)
                continue;
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            const fz_rect bounds = pagewrite::pageDisplayRect(ctx, pg);
            const float m = spec.margin;
            const fz_rect trim{ bounds.x0 + m, bounds.y0 + m, bounds.x1 - m, bounds.y1 - m };
            const float black[3] = { 0, 0, 0 };
            pagewrite::recordOnPage(ctx, doc, p, false, marker.c_str(), [&](fz_context* c, fz_device* dev) {
                if (spec.cropMarks) {
                    const float ext = m * 0.85f;
                    const float gap = 3.0f;
                    // Top-left
                    markLine(c, dev, trim.x0 - ext, trim.y0, trim.x0 - gap, trim.y0, 0.5f);
                    markLine(c, dev, trim.x0, trim.y0 - ext, trim.x0, trim.y0 - gap, 0.5f);
                    // Top-right
                    markLine(c, dev, trim.x1 + gap, trim.y0, trim.x1 + ext, trim.y0, 0.5f);
                    markLine(c, dev, trim.x1, trim.y0 - ext, trim.x1, trim.y0 - gap, 0.5f);
                    // Bottom-left
                    markLine(c, dev, trim.x0 - ext, trim.y1, trim.x0 - gap, trim.y1, 0.5f);
                    markLine(c, dev, trim.x0, trim.y1 + gap, trim.x0, trim.y1 + ext, 0.5f);
                    // Bottom-right
                    markLine(c, dev, trim.x1 + gap, trim.y1, trim.x1 + ext, trim.y1, 0.5f);
                    markLine(c, dev, trim.x1, trim.y1 + gap, trim.x1, trim.y1 + ext, 0.5f);
                }
                if (spec.registration) {
                    const float midX = (bounds.x0 + bounds.x1) * 0.5f;
                    const float midY = (bounds.y0 + bounds.y1) * 0.5f;
                    const float spots[4][2] = { { midX, bounds.y0 + m * 0.5f }, { midX, bounds.y1 - m * 0.5f },
                                                { bounds.x0 + m * 0.5f, midY }, { bounds.x1 - m * 0.5f, midY } };
                    for (const auto& s : spots) {
                        markCircle(c, dev, s[0], s[1], m * 0.26f);
                        markLine(c, dev, s[0] - m * 0.32f, s[1], s[0] + m * 0.32f, s[1], 0.5f);
                        markLine(c, dev, s[0], s[1] - m * 0.32f, s[0], s[1] + m * 0.32f, 0.5f);
                    }
                }
                if (spec.colourBars) {
                    const float cols[8][3] = { { 0, 1, 1 }, { 1, 0, 1 }, { 1, 1, 0 }, { 0, 0, 0 },
                                               { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0.5f, 0.5f, 0.5f } };
                    for (int i = 0; i < 8; ++i) {
                        const float x = bounds.x0 + 10.0f + i * 11.0f;
                        pagewrite::drawRect(c, dev, x, bounds.y0 + 5.0f, x + 8.0f, bounds.y0 + 13.0f, cols[i], 1.0f, true);
                    }
                }
                if (spec.infoText) {
                    char mm[64];
                    std::snprintf(mm, sizeof mm, "%.0f x %.0f mm", (trim.x1 - trim.x0) * 25.4 / 72.0, (trim.y1 - trim.y0) * 25.4 / 72.0);
                    std::string name = util::wideToUtf8(path());
                    const size_t slash = name.find_last_of("/\\");
                    if (slash != std::string::npos)
                        name = name.substr(slash + 1);
                    const std::string label = name + " - Page " + std::to_string(p + 1) + " - " + mm;
                    pagewrite::drawTextLine(c, dev, font.get(), bounds.x0 + 8.0f, bounds.y1 - m * 0.32f, 7.0, black, 1.0f, label);
                }
            });
        }
    });
}

void Document::removePrinterMarks()
{
    checkOpenImpl(*m_impl);
    runEdit("Remove printer marks", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pagewrite::removeMarkedContent(ctx, doc, stampMarker("PM").c_str());
        // The grown page boxes stay as they are (the trim box still frames the original page).
    });
}

int Document::removePrinterMarkAnnots()
{
    checkOpenImpl(*m_impl);
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    int removed = 0;
    runEdit("Remove printer-mark annotations", Right::Modify, [&] {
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
                    std::string name;
                    guarded(ctx, [&](fz_context* c) {
                        if (const char* s = pdf_annot_name(c, annot))
                            name = s;
                        if (name.empty())
                            name = objText(c, pdf_dict_get(c, pdf_resolve_indirect(c, pdf_annot_obj(c, annot)), pdf_new_name(c, "NM")));
                    });
                    if (name.find("PrinterMark") != std::string::npos || name.find(stampMarker("PM")) != std::string::npos) {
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

int Document::convertColours(int numComp, const std::vector<int>& pages)
{
    checkOpenImpl(*m_impl);
    if (numComp != 1 && numComp != 3 && numComp != 4)
        fail("invalid colour target");
    const int count = pageCount();
    std::vector<int> targets;
    if (pages.empty()) {
        for (int i = 0; i < count; ++i)
            targets.push_back(i);
    } else {
        for (int p : pages)
            if (p >= 0 && p < count)
                targets.push_back(p);
    }
    int converted = 0;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    runEdit(numComp == 1 ? "Convert colours to Gray" : numComp == 3 ? "Convert colours to RGB" : "Convert colours to CMYK", Right::Modify, [&] {
        pdf_recolor_options opts{};
        opts.num_comp = numComp;
        for (int p : targets) {
            guarded(ctx, [&](fz_context* c) { pdf_recolor_page(c, doc, p, &opts); });
            ++converted;
        }
        if (converted)
            guarded(ctx, [&](fz_context* c) { pdf_remove_output_intents(c, doc); });
    });
    return converted;
}

int Document::convertColoursToCmyk(const std::vector<int>& pages)
{
    return convertColours(4, pages);
}

namespace {

// Rewrites a content stream raising every `w` (line width) operand below `minPt` to `minPt`.
// Strings, hex strings, names and inline-image data are passed through untouched.
std::string rewriteHairlines(const std::string& in, double narrowerThan, double widthPt, int& fixed)
{
    fixed = 0;
    std::string out;
    out.reserve(in.size());
    const auto isWs = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\0'; };
    const auto isDelim = [&](char ch) {
        return isWs(ch) || ch == '(' || ch == ')' || ch == '<' || ch == '>' || ch == '[' || ch == ']' ||
               ch == '{' || ch == '}' || ch == '/' || ch == '%';
    };
    size_t numBegin = std::string::npos;
    double numValue = 0.0;
    bool haveNum = false;
    bool inInline = false;
    size_t i = 0;
    auto formatMin = [&]() {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%g", widthPt);
        return std::string(buf);
    };
    while (i < in.size()) {
        const char ch = in[i];
        if (isWs(ch)) {
            out.push_back(ch);
            ++i;
            continue;
        }
        if (ch == '%') {
            while (i < in.size() && in[i] != '\n') {
                out.push_back(in[i]);
                ++i;
            }
            continue;
        }
        if (ch == '(') {
            int depth = 0;
            while (i < in.size()) {
                const char s = in[i];
                out.push_back(s);
                ++i;
                if (s == '\\' && i < in.size()) {
                    out.push_back(in[i]);
                    ++i;
                } else if (s == '(') {
                    ++depth;
                } else if (s == ')') {
                    if (--depth == 0)
                        break;
                }
            }
            haveNum = false;
            continue;
        }
        if (ch == '<') {
            if (i + 1 < in.size() && in[i + 1] == '<') {
                out += "<<";
                i += 2;
            } else {
                out.push_back(ch);
                ++i;
                while (i < in.size() && in[i] != '>') {
                    out.push_back(in[i]);
                    ++i;
                }
                if (i < in.size()) {
                    out.push_back(in[i]);
                    ++i;
                }
            }
            haveNum = false;
            continue;
        }
        if (ch == '>' || ch == '[' || ch == ']' || ch == '{' || ch == '}') {
            out.push_back(ch);
            ++i;
            haveNum = false;
            continue;
        }
        if (ch == '/') {
            while (i < in.size() && !isDelim(in[i])) {
                out.push_back(in[i]);
                ++i;
            }
            haveNum = false;
            continue;
        }
        if ((ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.') {
            const size_t begin = i;
            while (i < in.size() && !isDelim(in[i]))
                ++i;
            numBegin = out.size();
            out.append(in, begin, i - begin);
            numValue = std::strtod(in.substr(begin, i - begin).c_str(), nullptr);
            haveNum = true;
            continue;
        }
        // A word: an operator or a keyword.
        const size_t begin = i;
        while (i < in.size() && !isDelim(in[i]))
            ++i;
        const std::string word = in.substr(begin, i - begin);
        if (word == "w" && haveNum && numBegin != std::string::npos && numValue >= 0.0 && (numValue < narrowerThan || numValue == 0.0)) {
            out.erase(numBegin);
            out += formatMin();
            ++fixed;
        }
        haveNum = false;
        out += word;
        if (word == "BI")
            inInline = true;
        if (inInline && word == "ID") {
            // Exactly one whitespace byte separates ID from the binary data.
            if (i < in.size() && isWs(in[i])) {
                out.push_back(in[i]);
                ++i;
            }
            // Find the EI terminator: whitespace + "EI" + delimiter/EOF.
            size_t end = in.size();
            for (size_t k = i; k + 2 <= in.size(); ++k) {
                if (in[k] == 'E' && k + 1 < in.size() && in[k + 1] == 'I' && k > i && isWs(in[k - 1]) &&
                    (k + 2 >= in.size() || isDelim(in[k + 2]) || isWs(in[k + 2]))) {
                    end = k;
                    break;
                }
            }
            out.append(in, i, end - i);
            i = end;
            inInline = false;
        }
    }
    return out;
}

} // namespace

namespace {

// The page's /Resources (inherited walked), resolved, or null.
pdf_obj* hairlineResources(fz_context* c, pdf_obj* pageObj)
{
    pdf_obj* node = pageObj;
    while (node) {
        pdf_obj* res = pdf_dict_get(c, node, PDF_NAME(Resources));
        res = res ? pdf_resolve_indirect(c, res) : nullptr;
        if (res)
            return res;
        pdf_obj* parent = pdf_dict_get(c, node, PDF_NAME(Parent));
        node = parent ? pdf_resolve_indirect(c, parent) : nullptr;
    }
    return nullptr;
}

// Loads a stream's decoded content (empty when unreadable).
std::string loadStreamText(fz_context* c, pdf_obj* stream)
{
    std::string text;
    pdf_obj* resolved = stream ? pdf_resolve_indirect(c, stream) : nullptr;
    if (!resolved || !pdf_is_stream(c, resolved))
        return text;
    fz_buffer* buf = nullptr;
    fz_var(buf);
    fz_try(c) {
        buf = pdf_load_stream(c, resolved);
        if (buf && buf->data)
            text.assign(reinterpret_cast<const char*>(buf->data), buf->len);
    }
    fz_always(c) { fz_drop_buffer(c, buf); }
    fz_catch(c) { }
    return text;
}

// The shared strokes a page can fix: Type 3 charprocs and tiling-pattern streams
// (indirect objects, rewritten in place). Entries are (object as referenced,
// content); direct streams are skipped - they cannot be updated in place.
void gatherSharedHairlines(fz_context* c, pdf_obj* pageObj, const Document::HairlinesSpec& spec,
                           std::vector<std::pair<pdf_obj*, std::string>>& out)
{
    pdf_obj* res = hairlineResources(c, pageObj);
    if (!res)
        return;
    auto addStream = [&](pdf_obj* stream) {
        if (!stream || !pdf_is_indirect(c, stream))
            return;
        pdf_obj* resolved = pdf_resolve_indirect(c, stream);
        if (!resolved || !pdf_is_stream(c, resolved))
            return;
        out.push_back({ stream, loadStreamText(c, stream) });
    };
    if (spec.type3) {
        pdf_obj* fonts = pdf_dict_get(c, res, PDF_NAME(Font));
        fonts = fonts ? pdf_resolve_indirect(c, fonts) : nullptr;
        if (fonts && pdf_is_dict(c, fonts)) {
            for (int i = 0; i < pdf_dict_len(c, fonts); ++i) {
                pdf_obj* font = pdf_resolve_indirect(c, pdf_dict_get_val(c, fonts, i));
                if (!font || !pdf_is_dict(c, font))
                    continue;
                pdf_obj* subtype = pdf_dict_get(c, font, PDF_NAME(Subtype));
                if (!subtype || !pdf_is_name(c, subtype) || std::string(pdf_to_name(c, subtype)) != "Type3")
                    continue;
                pdf_obj* procs = pdf_dict_get(c, font, PDF_NAME(CharProcs));
                procs = procs ? pdf_resolve_indirect(c, procs) : nullptr;
                if (!procs || !pdf_is_dict(c, procs))
                    continue;
                for (int k = 0; k < pdf_dict_len(c, procs); ++k)
                    addStream(pdf_dict_get_val(c, procs, k));
            }
        }
    }
    if (spec.patterns) {
        pdf_obj* pats = pdf_dict_get(c, res, PDF_NAME(Pattern));
        pats = pats ? pdf_resolve_indirect(c, pats) : nullptr;
        if (pats && pdf_is_dict(c, pats))
            for (int i = 0; i < pdf_dict_len(c, pats); ++i)
                addStream(pdf_dict_get_val(c, pats, i));
    }
}

struct HairlineCounts {
    int lines = 0;
    int pages = 0;
};

// One pass over the target pages: page contents (joined and replaced, as before)
// plus each shared Type 3/pattern stream once. apply=false only counts.
HairlineCounts runHairlines(fz_context* ctx, pdf_document* doc, const Document::HairlinesSpec& spec,
                            const std::vector<int>& targets, bool apply)
{
    HairlineCounts result;
    std::set<pdf_obj*> done;   // resolved shared-stream objects already rewritten
    for (int p : targets) {
        bool pageHit = false;
        pdf_obj* pageObj = nullptr;
        guarded(ctx, [&](fz_context* c) { pageObj = pdf_lookup_page_obj(c, doc, p); });
        if (!pageObj)
            continue;
        std::string joined;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* contents = pdf_dict_get(c, pageObj, PDF_NAME(Contents));
            pdf_obj* list = contents ? pdf_resolve_indirect(c, contents) : nullptr;
            auto addStream = [&](pdf_obj* stream) {
                joined += loadStreamText(c, stream);
                joined.push_back('\n');
            };
            if (list && pdf_is_array(c, list)) {
                for (int i2 = 0; i2 < pdf_array_len(c, list); ++i2)
                    addStream(pdf_array_get(c, list, i2));
            } else if (contents) {
                addStream(contents);
            }
        });
        int fixed = 0;
        const std::string rewritten = rewriteHairlines(joined, spec.narrowerThan, spec.width, fixed);
        if (fixed > 0) {
            result.lines += fixed;
            pageHit = true;
            if (apply) {
                guarded(ctx, [&](fz_context* c) {
                    const int num = organize::reserveObject(c, doc);
                    pdf_obj* dictRaw = pdf_new_dict(c, doc, 0);
                    mupdf::Owner<pdf_obj, pdf_drop_obj> dict(c, dictRaw);
                    fz_buffer* buf = fz_new_buffer_from_copied_data(c, reinterpret_cast<const unsigned char*>(rewritten.data()), rewritten.size());
                    mupdf::Owner<fz_buffer, fz_drop_buffer> bufOwner(c, buf);
                    organize::setStreamObject(c, doc, num, dictRaw, buf);
                    pdf_obj* ref = organize::refTo(c, doc, num).release();
                    pdf_dict_put_drop(c, pageObj, PDF_NAME(Contents), ref);
                });
            }
        }
        if (spec.type3 || spec.patterns) {
            std::vector<std::pair<pdf_obj*, std::string>> shared;
            guarded(ctx, [&](fz_context* c) { gatherSharedHairlines(c, pageObj, spec, shared); });
            for (auto& entry : shared) {
                pdf_obj* resolved = nullptr;
                guarded(ctx, [&](fz_context* c) { resolved = pdf_resolve_indirect(c, entry.first); });
                if (!resolved || done.count(resolved))
                    continue;
                done.insert(resolved);
                int f2 = 0;
                const std::string rw = rewriteHairlines(entry.second, spec.narrowerThan, spec.width, f2);
                if (f2 == 0)
                    continue;
                result.lines += f2;
                pageHit = true;
                if (apply) {
                    guarded(ctx, [&](fz_context* c) {
                        fz_buffer* buf = fz_new_buffer_from_copied_data(c, reinterpret_cast<const unsigned char*>(rw.data()), rw.size());
                        mupdf::Owner<fz_buffer, fz_drop_buffer> bufOwner(c, buf);
                        pdf_update_stream(c, doc, entry.first, buf, 0);
                    });
                }
            }
        }
        if (pageHit)
            ++result.pages;
    }
    return result;
}

bool hairlineSpecValid(const Document::HairlinesSpec& spec)
{
    return spec.narrowerThan >= 0.0 && spec.width > 0.0 && spec.narrowerThan <= 72.0 && spec.width <= 72.0
           && std::isfinite(spec.narrowerThan) && std::isfinite(spec.width);
}

std::vector<int> hairlineTargets(int count, const std::vector<int>& pages)
{
    std::vector<int> targets;
    if (pages.empty()) {
        for (int i = 0; i < count; ++i)
            targets.push_back(i);
    } else {
        for (int p : pages)
            if (p >= 0 && p < count)
                targets.push_back(p);
    }
    return targets;
}

} // namespace

int Document::countHairlines(const HairlinesSpec& spec, const std::vector<int>& pages, int* pagesHit)
{
    if (pagesHit)
        *pagesHit = 0;
    if (!isOpen() || !hairlineSpecValid(spec))
        return -1;
    const HairlineCounts counts = runHairlines(ctxOf(*m_impl), docOf(*m_impl), spec,
                                               hairlineTargets(pageCount(), pages), false);
    if (pagesHit)
        *pagesHit = counts.pages;
    return counts.lines;
}

int Document::fixHairlines(const HairlinesSpec& spec, const std::vector<int>& pages)
{
    checkOpenImpl(*m_impl);
    if (!hairlineSpecValid(spec))
        fail("invalid hairline widths");
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const std::vector<int> targets = hairlineTargets(pageCount(), pages);
    HairlineCounts counts;
    runEdit("Fix hairlines", Right::Modify, [&] { counts = runHairlines(ctx, doc, spec, targets, true); });
    return counts.lines;
}

int Document::fixHairlines(double minimumPt, const std::vector<int>& pages)
{
    return fixHairlines(HairlinesSpec{ minimumPt, minimumPt, false, false }, pages);
}

std::vector<Document::PrintReadinessIssue> Document::printReadiness() const
{
    std::vector<PrintReadinessIssue> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    auto add = [&](const std::string& detail) {
        PrintReadinessIssue i;
        i.detail = detail;
        out.push_back(std::move(i));
    };
    for (const auto& f : unembeddedFonts(ctx, doc))
        add("Font \"" + f.second + "\" is not embedded (first used on page " + std::to_string(f.first + 1) + ").");
    int rgbImages = 0;
    int lowRes = 0;
    int lowResPage = -1;
    double lowResDpi = 0;
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        std::vector<PlacedImageX> placed = scanPlaced(ctx, doc, p);
        for (const PlacedImageX& img : placed) {
            bool isRgb = false;
            guarded(ctx, [&](fz_context* c) {
                isRgb = img.image && img.image->colorspace && fz_colorspace_is_rgb(c, img.image->colorspace);
            });
            if (isRgb)
                ++rgbImages;
            const float wPt = std::max(1.0f, img.rect.x1 - img.rect.x0);
            const double dpi = img.width * 72.0 / wPt;
            if (dpi < 150.0) {
                ++lowRes;
                if (lowResPage < 0) {
                    lowResPage = p;
                    lowResDpi = dpi;
                }
            }
        }
        dropPlacedX(ctx, placed);
    }
    if (rgbImages > 0)
        add(std::to_string(rgbImages) + " RGB image(s) found; print shops usually want CMYK.");
    if (lowRes > 0) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "%d image(s) below 150 dpi (first on page %d at %.0f dpi).",
                      lowRes, lowResPage + 1, lowResDpi);
        add(buf);
    }
    bool anyBleed = false;
    guarded(ctx, [&](fz_context* c) {
        for (int p = 0; p < count; ++p) {
            pdf_page* pg = loadPageRaw(c, doc, p);
            mupdf::PageRef keep(c, &pg->super);
            const fz_rect trim = pdf_bound_page(c, pg, FZ_TRIM_BOX);
            const fz_rect media = pdf_bound_page(c, pg, FZ_MEDIA_BOX);
            if (std::fabs(trim.x0 - media.x0) > 0.5 || std::fabs(trim.y0 - media.y0) > 0.5 ||
                std::fabs(trim.x1 - media.x1) > 0.5 || std::fabs(trim.y1 - media.y1) > 0.5)
                anyBleed = true;
        }
    });
    if (!anyBleed && count > 0)
        add("No bleed box (TrimBox equals MediaBox); printers may clip at the trim edge.");
    // Spot colourants named in the page resources (build 49): Separation and
    // DeviceN inks a print shop may want kept spot, or converted on purpose.
    {
        std::vector<std::string> spots;
        guarded(ctx, [&](fz_context* c) {
            for (int p = 0; p < count; ++p) {
                pdf_obj* pageObj = pdf_lookup_page_obj(c, doc, p);
                pdf_obj* res = pageObj ? hairlineResources(c, pageObj) : nullptr;
                if (!res)
                    continue;
                pdf_obj* cs = pdf_dict_get(c, res, PDF_NAME(ColorSpace));
                cs = cs ? pdf_resolve_indirect(c, cs) : nullptr;
                if (!cs || !pdf_is_dict(c, cs))
                    continue;
                auto addSpot = [&](const std::string& name) {
                    if (name.empty() || name == "All" || name == "None")
                        return;
                    if (std::find(spots.begin(), spots.end(), name) == spots.end())
                        spots.push_back(name);
                };
                for (int i2 = 0; i2 < pdf_dict_len(c, cs); ++i2) {
                    pdf_obj* arr = pdf_resolve_indirect(c, pdf_dict_get_val(c, cs, i2));
                    if (!arr || !pdf_is_array(c, arr) || pdf_array_len(c, arr) < 2)
                        continue;
                    pdf_obj* kind = pdf_array_get(c, arr, 0);
                    if (!kind || !pdf_is_name(c, kind))
                        continue;
                    const std::string space = pdf_to_name(c, kind);
                    if (space == "Separation") {
                        pdf_obj* ink = pdf_array_get(c, arr, 1);
                        if (ink && pdf_is_name(c, ink))
                            addSpot(pdf_to_name(c, ink));
                    } else if (space == "DeviceN") {
                        pdf_obj* inks = pdf_resolve_indirect(c, pdf_array_get(c, arr, 1));
                        if (inks && pdf_is_array(c, inks))
                            for (int k = 0; k < pdf_array_len(c, inks); ++k) {
                                pdf_obj* ink = pdf_array_get(c, inks, k);
                                if (ink && pdf_is_name(c, ink))
                                    addSpot(pdf_to_name(c, ink));
                            }
                    }
                }
            }
        });
        if (!spots.empty()) {
            std::string detail = "Spot colour(s): ";
            for (size_t i2 = 0; i2 < spots.size() && i2 < 6; ++i2)
                detail += (i2 ? ", " : "") + spots[i2];
            if (spots.size() > 6)
                detail += ", +" + std::to_string(spots.size() - 6) + " more";
            detail += ". Keep them spot, or convert with Print production > Convert colours.";
            add(detail);
        }
    }
    // Total ink coverage (build 49): the worst page's summed CMYK channels
    // against the usual 300% coated-stock limit, from a small CMYK render.
    {
        int tacPage = -1, tacPct = 0;
        for (int p = 0; p < count; ++p) {
            const geom::PageRect b = pageBounds(p);
            if (b.width() <= 0 || b.height() <= 0)
                continue;
            const double ppp = 400.0 / std::max(b.width(), b.height());
            const PageBitmap bmp = renderPageCmyk(p, ppp);
            if (bmp.width <= 0 || bmp.height <= 0 || bmp.stride < bmp.width * 4)
                continue;
            int worst = 0;
            for (int yy = 0; yy < bmp.height; ++yy) {
                const uint8_t* row = bmp.pixels.data() + static_cast<size_t>(yy) * static_cast<size_t>(bmp.stride);
                for (int xx = 0; xx < bmp.width; ++xx) {
                    const uint8_t* px = row + static_cast<size_t>(xx) * 4;
                    const int sum = px[0] + px[1] + px[2] + px[3];
                    if (sum > worst)
                        worst = sum;
                }
            }
            const int pct = worst * 100 / 255;
            if (pct > tacPct) {
                tacPct = pct;
                tacPage = p;
            }
        }
        if (tacPct > 300)
            add("Total ink coverage reaches " + std::to_string(tacPct) + "% on page " + std::to_string(tacPage + 1)
                + " (usual coated-stock limit 300%).");
    }
    if (out.size() > 50)
        out.resize(50);
    return out;
}

// ============================================================================================
// Accessibility (pdfcraft a11y)
// ============================================================================================

namespace {

// The catalog's /StructTreeRoot, resolved (created when `create`).
pdf_obj* structRoot(fz_context* ctx, pdf_document* doc, bool create)
{
    pdf_obj* root = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* catalog = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
        if (!catalog)
            return;
        root = pdf_resolve_indirect(c, pdf_dict_get(c, catalog, PDF_NAME(StructTreeRoot)));
        if (!root && create) {
            pdf_obj* dict = pdf_new_dict(c, doc, 1);
            pdf_dict_put_name(c, dict, PDF_NAME(Type), "StructTreeRoot");
            pdf_obj* ref = pdf_add_object(c, doc, dict);
            pdf_dict_put_drop(c, catalog, PDF_NAME(StructTreeRoot), ref);  // consumes ref
            pdf_drop_obj(c, dict);
            root = pdf_resolve_indirect(c, pdf_dict_get(c, catalog, PDF_NAME(StructTreeRoot)));
        }
    });
    return root;
}

// Resolved page-dict pointer -> 0-based page index.
std::map<pdf_obj*, int> pageDictIndex(fz_context* ctx, pdf_document* doc)
{
    std::map<pdf_obj*, int> out;
    const int count = pdf_count_pages(ctx, doc);
    for (int p = 0; p < count; ++p) {
        pdf_obj* resolved = nullptr;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* obj = pdf_lookup_page_obj(c, doc, p);
            resolved = obj ? pdf_resolve_indirect(c, obj) : nullptr;
        });
        if (resolved)
            out[resolved] = p;
    }
    return out;
}

int pageOfStructElem(fz_context* ctx, pdf_obj* elem, const std::map<pdf_obj*, int>& pages)
{
    int page = -1;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* pg = elem ? pdf_resolve_indirect(c, pdf_dict_get(c, elem, pdf_new_name(c, "Pg"))) : nullptr;
        if (pg) {
            auto it = pages.find(pg);
            if (it != pages.end())
                page = it->second;
        }
    });
    return page;
}

void walkStruct(fz_context* ctx, pdf_obj* node, int depth, const std::map<pdf_obj*, int>& pages,
                std::vector<Document::TagEntry>& out)
{
    if (out.size() >= 1000)
        return;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* resolved = node ? pdf_resolve_indirect(c, node) : nullptr;
        if (!resolved)
            return;
        if (pdf_is_array(c, resolved)) {
            const int n = pdf_array_len(c, resolved);
            for (int i = 0; i < n; ++i)
                walkStruct(c, pdf_array_get(c, resolved, i), depth, pages, out);
            return;
        }
        if (!pdf_is_dict(c, resolved))
            return;
        const std::string type = objText(c, pdf_dict_get(c, resolved, PDF_NAME(S)));
        if (!type.empty()) {
            Document::TagEntry entry;
            entry.type = type;
            entry.depth = depth;
            entry.page = pageOfStructElem(c, resolved, pages);
            entry.title = objText(c, pdf_dict_get(c, resolved, PDF_NAME(T)));
            if (entry.title.empty())
                entry.title = objText(c, pdf_dict_get(c, resolved, PDF_NAME(Alt)));
            out.push_back(std::move(entry));
        }
        if (pdf_obj* kids = pdf_dict_get(c, resolved, PDF_NAME(K)))
            walkStruct(c, kids, depth + 1, pages, out);
    });
}

// Every StructElem dict in the tree (resolved), breadth not important.
void collectStructElems(fz_context* ctx, pdf_obj* node, std::vector<pdf_obj*>& elems)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* resolved = node ? pdf_resolve_indirect(c, node) : nullptr;
        if (!resolved)
            return;
        if (pdf_is_array(c, resolved)) {
            const int n = pdf_array_len(c, resolved);
            for (int i = 0; i < n; ++i)
                collectStructElems(c, pdf_array_get(c, resolved, i), elems);
            return;
        }
        if (!pdf_is_dict(c, resolved))
            return;
        elems.push_back(resolved);
        if (pdf_obj* kids = pdf_dict_get(c, resolved, PDF_NAME(K)))
            collectStructElems(c, kids, elems);
    });
}

// The StructElem (resolved + its reference as stored) for page `pageIndex` under the root, if any.
std::pair<pdf_obj*, pdf_obj*> findPageElem(fz_context* ctx, pdf_document* doc, int pageIndex)
{
    std::pair<pdf_obj*, pdf_obj*> found{ nullptr, nullptr };
    pdf_obj* root = structRoot(ctx, doc, false);
    if (!root)
        return found;
    pdf_obj* pageObj = nullptr;
    guarded(ctx, [&](fz_context* c) { pageObj = pdf_lookup_page_obj(c, doc, pageIndex); });
    pdf_obj* pageResolved = nullptr;
    guarded(ctx, [&](fz_context* c) { pageResolved = pageObj ? pdf_resolve_indirect(c, pageObj) : nullptr; });
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* kids = pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(K)));
        if (!kids || !pdf_is_array(c, kids))
            return;
        const int n = pdf_array_len(c, kids);
        for (int i = 0; i < n; ++i) {
            pdf_obj* item = pdf_array_get(c, kids, i);
            pdf_obj* elem = pdf_resolve_indirect(c, item);
            if (!elem || !pdf_is_dict(c, elem))
                continue;
            pdf_obj* pg = pdf_resolve_indirect(c, pdf_dict_get(c, elem, pdf_new_name(c, "Pg")));
            if (pg && pg == pageResolved) {
                found = { elem, item };
                return;
            }
        }
    });
    return found;
}

// Creates a StructElem child under `parentRef` (or the root) with the given /S and extras.
// Returns its reference object (owned - caller drops after storing).
pdf_obj* createStructElem(fz_context* ctx, pdf_document* doc, pdf_obj* parentRef, pdf_obj* pageRef,
                          const char* role)
{
    pdf_obj* ref = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* elem = pdf_new_dict(c, doc, 4);
        pdf_dict_put_name(c, elem, PDF_NAME(Type), "StructElem");
        pdf_dict_put_name(c, elem, PDF_NAME(S), role);
        if (parentRef)
            pdf_dict_put(c, elem, PDF_NAME(P), parentRef);
        if (pageRef)
            pdf_dict_put(c, elem, pdf_new_name(c, "Pg"), pageRef);
        ref = pdf_add_object(c, doc, elem);
        pdf_drop_obj(c, elem);
    });
    return ref;
}

} // namespace

// Every StructElem dict carrying an /S, in walkStruct's order (the Tags panel's
// rows index into this list; structureTree() walks the same way).
void collectTaggedElems(fz_context* ctx, pdf_obj* node, std::vector<pdf_obj*>& elems)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* resolved = node ? pdf_resolve_indirect(c, node) : nullptr;
        if (!resolved)
            return;
        if (pdf_is_array(c, resolved)) {
            const int n = pdf_array_len(c, resolved);
            for (int i = 0; i < n; ++i)
                collectTaggedElems(c, pdf_array_get(c, resolved, i), elems);
            return;
        }
        if (!pdf_is_dict(c, resolved))
            return;
        if (!objText(c, pdf_dict_get(c, resolved, PDF_NAME(S))).empty())
            elems.push_back(resolved);
        if (pdf_obj* kids = pdf_dict_get(c, resolved, PDF_NAME(K)))
            collectTaggedElems(c, kids, elems);
    });
}

bool Document::setTagType(int index, const std::string& type)
{
    if (!isOpen() || index < 0 || type.empty())
        return false;
    for (char ch : type)   // a PDF name takes no delimiters or whitespace
        if (ch <= ' ' || ch == '(' || ch == ')' || ch == '<' || ch == '>' || ch == '[' || ch == ']'
            || ch == '{' || ch == '}' || ch == '/' || ch == '%')
            return false;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    pdf_obj* root = structRoot(ctx, doc, false);
    if (!root)
        return false;
    pdf_obj* kids = nullptr;
    guarded(ctx, [&](fz_context* c) { kids = pdf_dict_get(c, root, PDF_NAME(K)); });
    std::vector<pdf_obj*> elems;
    collectTaggedElems(ctx, kids, elems);
    if (index >= static_cast<int>(elems.size()))
        return false;
    guarded(ctx, [&](fz_context* c) {
        pdf_dict_put_name(c, elems[static_cast<size_t>(index)], PDF_NAME(S), type.c_str());
    });
    return true;
}

bool Document::setTagTitle(int index, const std::string& title)
{
    if (!isOpen() || index < 0)
        return false;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    pdf_obj* root = structRoot(ctx, doc, false);
    if (!root)
        return false;
    pdf_obj* kids = nullptr;
    guarded(ctx, [&](fz_context* c) { kids = pdf_dict_get(c, root, PDF_NAME(K)); });
    std::vector<pdf_obj*> elems;
    collectTaggedElems(ctx, kids, elems);
    if (index >= static_cast<int>(elems.size()))
        return false;
    pdf_obj* elem = elems[static_cast<size_t>(index)];
    guarded(ctx, [&](fz_context* c) {
        if (title.empty())
            pdf_dict_del(c, elem, PDF_NAME(T));
        else
            pdf_dict_puts_drop(c, elem, "T", pdf_new_text_string(c, title.c_str()));
    });
    return true;
}

std::vector<Document::TagEntry> Document::structureTree() const
{
    std::vector<TagEntry> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    pdf_obj* root = structRoot(ctx, doc, false);
    if (!root)
        return out;
    const std::map<pdf_obj*, int> pages = pageDictIndex(ctx, doc);
    pdf_obj* kids = nullptr;
    guarded(ctx, [&](fz_context* c) { kids = pdf_dict_get(c, root, PDF_NAME(K)); });
    walkStruct(ctx, kids, 0, pages, out);
    return out;
}

int Document::untaggedContentCount() const
{
    if (!isOpen())
        return 0;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const int count = pageCount();
    std::vector<bool> pageTagged(static_cast<size_t>(count), false);
    std::vector<int> figuresMissingAlt(static_cast<size_t>(count), 0);
    if (pdf_obj* root = structRoot(ctx, doc, false)) {
        const std::map<pdf_obj*, int> pages = pageDictIndex(ctx, doc);
        std::vector<pdf_obj*> elems;
        pdf_obj* kids = nullptr;
        guarded(ctx, [&](fz_context* c) { kids = pdf_dict_get(c, root, PDF_NAME(K)); });
        collectStructElems(ctx, kids, elems);
        for (pdf_obj* elem : elems) {
            const int p = pageOfStructElem(ctx, elem, pages);
            if (p < 0)
                continue;
            bool hasMcid = false;
            std::string role;
            guarded(ctx, [&](fz_context* c) {
                role = objText(c, pdf_dict_get(c, elem, PDF_NAME(S)));
                pdf_obj* k = pdf_dict_get(c, elem, PDF_NAME(K));
                pdf_obj* kr = k ? pdf_resolve_indirect(c, k) : nullptr;
                if (kr && pdf_is_int(c, kr))
                    hasMcid = true;
                else if (kr && pdf_is_array(c, kr)) {
                    for (int i = 0; i < pdf_array_len(c, kr); ++i) {
                        pdf_obj* item = pdf_resolve_indirect(c, pdf_array_get(c, kr, i));
                        if (item && pdf_is_int(c, item))
                            hasMcid = true;
                    }
                }
            });
            if (hasMcid)
                pageTagged[static_cast<size_t>(p)] = true;
            if (role == "Figure") {
                bool hasAlt = false;
                guarded(ctx, [&](fz_context* c) { hasAlt = !objText(c, pdf_dict_get(c, elem, PDF_NAME(Alt))).empty(); });
                if (!hasAlt)
                    figuresMissingAlt[static_cast<size_t>(p)] += 1;
            }
        }
    }
    int untagged = 0;
    for (int p = 0; p < count; ++p) {
        if (pageTagged[static_cast<size_t>(p)]) {
            untagged += figuresMissingAlt[static_cast<size_t>(p)];
            continue;
        }
        std::vector<PlacedImageX> placed = scanPlaced(ctx, doc, p);
        untagged += static_cast<int>(placed.size());
        dropPlacedX(ctx, placed);
        if (const auto layer = textLayer(p)) {
            std::set<uint32_t> lines;
            for (size_t i = 0; i < layer->glyphs.size(); ++i)
                lines.insert(layer->lineOf[i]);
            untagged += static_cast<int>(lines.size());
        }
    }
    return untagged;
}

Document::A11yReport Document::checkAccessibility() const
{
    A11yReport report;
    if (!isOpen())
        return report;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    auto issue = [&](const char* severity, const char* rule, const std::string& detail) {
        A11yIssue i;
        i.rule = rule;
        i.severity = severity;
        i.detail = detail;
        report.issues.push_back(std::move(i));
    };
    if (metadata(meta::kTitle).empty())
        issue("error", "document-title", "The document has no title; screen readers announce the file name instead.");
    bool hasLang = false;
    bool marked = false;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* catalog = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
        if (catalog) {
            hasLang = !objText(c, pdf_dict_get(c, catalog, PDF_NAME(Lang))).empty();
            pdf_obj* mi = pdf_resolve_indirect(c, pdf_dict_get(c, catalog, pdf_new_name(c, "MarkInfo")));
            marked = mi && pdf_dict_get_bool(c, mi, pdf_new_name(c, "Marked"));
        }
    });
    if (!hasLang)
        issue("warning", "document-language", "No document language (/Lang) is set; text-to-speech may mispronounce.");
    if (!marked)
        issue("error", "tagged-pdf", "The document is not marked as tagged PDF (MarkInfo/Marked is not true).");
    if (!structRoot(ctx, doc, false))
        issue("error", "structure-tree", "No structure tree (/StructTreeRoot) is present.");
    const int untagged = untaggedContentCount();
    if (untagged > 0)
        issue("error", "content-in-tree", std::to_string(untagged) + " content item(s) (images and text lines) are outside the tag tree or lack alt text.");
    int unlabeled = 0;
    for (const FieldDetail& f : fieldDetails())
        if (f.label.empty())
            ++unlabeled;
    if (unlabeled > 0)
        issue("warning", "form-field-labels", std::to_string(unlabeled) + " form field(s) have no tooltip (/TU) label.");
    int noAlt = 0;
    if (pdf_obj* root = structRoot(ctx, doc, false)) {
        std::vector<pdf_obj*> elems;
        pdf_obj* kids = nullptr;
        guarded(ctx, [&](fz_context* c) { kids = pdf_dict_get(c, root, PDF_NAME(K)); });
        collectStructElems(ctx, kids, elems);
        for (pdf_obj* elem : elems) {
            bool isFigure = false, hasAlt = false;
            guarded(ctx, [&](fz_context* c) {
                isFigure = objText(c, pdf_dict_get(c, elem, PDF_NAME(S))) == "Figure";
                hasAlt = !objText(c, pdf_dict_get(c, elem, PDF_NAME(Alt))).empty();
            });
            if (isFigure && !hasAlt)
                ++noAlt;
        }
    }
    if (noAlt > 0)
        issue("warning", "image-alt-text", std::to_string(noAlt) + " image(s) have no alternative text.");
    return report;
}

void Document::autotagDocument()
{
    checkOpenImpl(*m_impl);
    runEdit("Autotag document", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* catalog = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
            if (!catalog)
                fail("the document has no catalog");
            pdf_obj* mi = pdf_resolve_indirect(c, pdf_dict_get(c, catalog, pdf_new_name(c, "MarkInfo")));
            if (!mi) {
                pdf_obj* nd = pdf_new_dict(c, doc, 1);
                pdf_dict_put_drop(c, catalog, pdf_new_name(c, "MarkInfo"), nd);
                mi = pdf_resolve_indirect(c, pdf_dict_get(c, catalog, pdf_new_name(c, "MarkInfo")));
            }
            pdf_dict_put_bool(c, mi, pdf_new_name(c, "Marked"), 1);
            if (objText(c, pdf_dict_get(c, catalog, PDF_NAME(Lang))).empty()) {
                pdf_obj* s = pdf_new_text_string(c, "en");
                pdf_dict_put_drop(c, catalog, PDF_NAME(Lang), s);
            }
        });
        if (metadata(meta::kTitle).empty()) {
            std::string stem = util::wideToUtf8(path());
            const size_t slash = stem.find_last_of("/\\");
            if (slash != std::string::npos)
                stem = stem.substr(slash + 1);
            const size_t dot = stem.find_last_of('.');
            if (dot != std::string::npos)
                stem = stem.substr(0, dot);
            organize::setInfoEntry(ctx, doc, "Title", stem.empty() ? std::string("Untitled") : stem);
        }
        pdf_obj* root = structRoot(ctx, doc, false);
        bool alreadyTagged = false;
        if (root) {
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* k = pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(K)));
                alreadyTagged = k && pdf_is_array(c, k) && pdf_array_len(c, k) > 0;
            });
        }
        if (alreadyTagged)
            return;
        root = structRoot(ctx, doc, true);
        pdf_obj* rootRef = nullptr;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* catalog = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
            rootRef = pdf_dict_get(c, catalog, PDF_NAME(StructTreeRoot));
        });
        const int count = pageCount();
        // Heading inference (pdfcraft a11y heading_levels): per text line, the style is its
        // size rounded to the half point; the body style is the size carrying the most
        // characters. A short line with a letter at least 15% larger than body is a heading;
        // levels rank the heading styles largest-first and never skip a level. (Weight
        // evidence needs font weights the text layer does not expose, so size decides.)
        std::vector<std::vector<std::pair<std::string, std::string>>> pageHeadings(static_cast<size_t>(count));
        {
            struct LineInfo { int page; int64_t style; size_t chars; bool letters; std::string text; };
            std::vector<LineInfo> lines;
            std::map<int64_t, size_t> charsByStyle;
            for (int p = 0; p < count; ++p) {
                const auto layer = textLayer(p);
                if (!layer || layer->glyphs.empty())
                    continue;
                size_t i = 0;
                while (i < layer->glyphs.size()) {
                    const uint32_t line = layer->lineOf[i];
                    float maxH = 0.0f;
                    size_t chars = 0;
                    bool letters = false;
                    std::string text;
                    while (i < layer->glyphs.size() && layer->lineOf[i] == line) {
                        const auto& g = layer->glyphs[i];
                        maxH = std::max(maxH, g.y1 - g.y0);
                        if (g.text != " ") {
                            ++chars;
                            if (!text.empty() && i < layer->spaceBefore.size() && layer->spaceBefore[i])
                                text += ' ';
                            text += g.text;
                            for (unsigned char ch : g.text)
                                if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch >= 0xC2)
                                    letters = true;
                        }
                        ++i;
                    }
                    if (chars == 0 || maxH <= 0.0f)
                        continue;
                    const int64_t style = static_cast<int64_t>(std::llround(static_cast<double>(maxH) * 2.0));
                    charsByStyle[style] += chars;
                    lines.push_back(LineInfo{ p, style, chars, letters, text });
                }
            }
            int64_t bodyStyle = 0;
            size_t bodyChars = 0;
            for (const auto& kv : charsByStyle)
                if (kv.second > bodyChars) {
                    bodyChars = kv.second;
                    bodyStyle = kv.first;
                }
            if (bodyStyle > 0) {
                const double body = static_cast<double>(bodyStyle) * 0.5;
                std::vector<int64_t> styles;
                for (const auto& ln : lines)
                    if (ln.letters && ln.chars <= 200 && static_cast<double>(ln.style) * 0.5 >= body * 1.15)
                        styles.push_back(ln.style);
                std::sort(styles.begin(), styles.end());
                styles.erase(std::unique(styles.begin(), styles.end()), styles.end());
                const auto rankOf = [&](int64_t style) {
                    int rank = 0;
                    for (int64_t s : styles)
                        if (s > style)
                            ++rank;
                    return rank;
                };
                static const char* const kLevels[] = { "H1", "H2", "H3", "H4", "H5", "H6" };
                int prevLevel = 0;
                int mergePage = -1;
                int64_t mergeStyle = -1;
                for (const auto& ln : lines) {
                    const bool cand = ln.letters && ln.chars <= 200 &&
                                      static_cast<double>(ln.style) * 0.5 >= body * 1.15;
                    if (!cand) {
                        mergePage = -1;
                        continue;
                    }
                    auto& mine = pageHeadings[static_cast<size_t>(ln.page)];
                    if (mergePage == ln.page && mergeStyle == ln.style && !mine.empty()) {
                        mine.back().second += " " + ln.text;   // adjacent heading lines merge
                        continue;
                    }
                    int level = std::min(rankOf(ln.style) + 1, prevLevel + 1);
                    level = std::min(level, 6);
                    if (level < 1)
                        level = 1;
                    prevLevel = level;
                    mine.push_back({ kLevels[level - 1], ln.text });
                    mergePage = ln.page;
                    mergeStyle = ln.style;
                }
            }
        }
        std::vector<pdf_obj*> parentTreeNums;  // borrowed refs assembled below (kept alive by the tree)
        std::vector<pdf_obj*> createdRefs;     // StructElem creation refs, dropped once built
        std::vector<pdf_obj*> rootKids;
        for (int p = 0; p < count; ++p) {
            pdf_obj* pageRef = nullptr;
            pdf_obj* pageObj = nullptr;
            guarded(ctx, [&](fz_context* c) {
                pageRef = pdf_lookup_page_obj(c, doc, p);
                pageObj = pageRef ? pdf_resolve_indirect(c, pageRef) : nullptr;
            });
            if (!pageObj)
                continue;
            std::vector<PlacedImageX> placed = scanPlaced(ctx, doc, p);
            const int imageCount = static_cast<int>(placed.size());
            dropPlacedX(ctx, placed);
            pdf_obj* elemRef = createStructElem(ctx, doc, rootRef, pageRef, "Document");
            createdRefs.push_back(elemRef);  // creation refs dropped at the end
            std::vector<pdf_obj*> kidsRefs;
            for (const auto& hd : pageHeadings[static_cast<size_t>(p)]) {
                pdf_obj* hRef = createStructElem(ctx, doc, elemRef, pageRef, hd.first.c_str());
                createdRefs.push_back(hRef);
                pdf_obj* hElem = nullptr;
                guarded(ctx, [&](fz_context* c) { hElem = pdf_resolve_indirect(c, hRef); });
                guarded(ctx, [&](fz_context* c) {
                    pdf_dict_put_int(c, hElem, pdf_new_name(c, "PBPageIndex"), p);
                    pdf_dict_put_drop(c, hElem, pdf_new_name(c, "PBText"),
                                      pdf_new_text_string(c, hd.second.substr(0, 256).c_str()));
                });
                kidsRefs.push_back(hRef);
            }
            for (int i = 0; i < imageCount; ++i) {
                pdf_obj* figRef = createStructElem(ctx, doc, elemRef, pageRef, "Figure");
                createdRefs.push_back(figRef);
                pdf_obj* fig = nullptr;
                guarded(ctx, [&](fz_context* c) { fig = pdf_resolve_indirect(c, figRef); });
                guarded(ctx, [&](fz_context* c) {
                    pdf_dict_put_int(c, fig, pdf_new_name(c, "PBPageIndex"), p);
                    pdf_dict_put_int(c, fig, pdf_new_name(c, "PBImageIndex"), i);
                });
                kidsRefs.push_back(figRef);
            }
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* elem = pdf_resolve_indirect(c, elemRef);
                pdf_obj* karr = pdf_new_array(c, doc, static_cast<int>(kidsRefs.size()) + 1);
                pdf_array_push_drop(c, karr, pdf_new_int(c, 0));  // MCID 0
                for (pdf_obj* kr : kidsRefs)
                    pdf_array_push(c, karr, kr);
                pdf_dict_put_drop(c, elem, PDF_NAME(K), karr);
                pdf_dict_put_int(c, pageObj, PDF_NAME(StructParents), p);
                pdf_obj* nums = pdf_new_array(c, doc, 2);
                pdf_array_push_drop(c, nums, pdf_new_int(c, p));
                pdf_obj* inner = pdf_new_array(c, doc, 1);
                pdf_array_push(c, inner, elemRef);
                pdf_array_push_drop(c, nums, inner);
                parentTreeNums.push_back(nums);  // owned by the ParentTree array built below; transferred there
            });
            rootKids.push_back(elemRef);
            // Mark the whole page content with MCID 0 around its existing streams.
            const char* open = "/Document <</MCID 0>> BDC\n";
            pagewrite::attachContentStream(ctx, doc, pageObj, reinterpret_cast<const uint8_t*>(open), std::strlen(open), true);
            const char* close = "\nEMC\n";
            pagewrite::attachContentStream(ctx, doc, pageObj, reinterpret_cast<const uint8_t*>(close), std::strlen(close), false);
        }
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* karr = pdf_new_array(c, doc, static_cast<int>(rootKids.size()));
            for (pdf_obj* kr : rootKids)
                pdf_array_push(c, karr, kr);
            pdf_dict_put_drop(c, root, PDF_NAME(K), karr);
            pdf_obj* pt = pdf_new_dict(c, doc, 1);
            pdf_obj* nums = pdf_new_array(c, doc, static_cast<int>(parentTreeNums.size()) * 2);
            for (size_t i = 0; i < parentTreeNums.size(); ++i) {
                // parentTreeNums[i] currently holds [idx, [elem]]; flatten into the Nums array.
                pdf_obj* pair = parentTreeNums[i];
                const int n = pair ? pdf_array_len(c, pair) : 0;
                for (int j = 0; j < n; ++j)
                    pdf_array_push(c, nums, pdf_array_get(c, pair, j));
            }
            pdf_dict_put_drop(c, pt, PDF_NAME(Nums), nums);
            pdf_dict_put_drop(c, root, PDF_NAME(ParentTree), pt);
        });
        for (pdf_obj* nums : parentTreeNums)
            pdf_drop_obj(ctx, nums);
        for (pdf_obj* r : createdRefs)
            pdf_drop_obj(ctx, r);
    });
}

void Document::tagFormFields()
{
    checkOpenImpl(*m_impl);
    runEdit("Tag form fields", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_obj* root = structRoot(ctx, doc, true);
        pdf_obj* rootRef = nullptr;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* catalog = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
            rootRef = catalog ? pdf_dict_get(c, catalog, PDF_NAME(StructTreeRoot)) : nullptr;
        });
        // Existing ParentTree numbers.
        std::map<int, pdf_obj*> nums;  // key -> array of elems (borrowed)
        int nextIndex = 0;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* pt = root ? pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(ParentTree))) : nullptr;
            pdf_obj* arr = pt ? pdf_resolve_indirect(c, pdf_dict_get(c, pt, PDF_NAME(Nums))) : nullptr;
            if (arr && pdf_is_array(c, arr)) {
                const int n = pdf_array_len(c, arr);
                for (int i = 0; i + 1 < n; i += 2) {
                    const int key = pdf_to_int(c, pdf_array_get(c, arr, i));
                    nums[key] = pdf_array_get(c, arr, i + 1);
                    nextIndex = std::max(nextIndex, key + 1);
                }
            }
        });
        bool changed = false;
        std::vector<pdf_obj*> newArrs;  // owned ParentTree value arrays created below
        const int count = pageCount();
        for (int p = 0; p < count; ++p) {
            pdf_page* pg = loadPageRaw(ctx, doc, p);
            mupdf::PageRef keep(ctx, &pg->super);
            pdf_obj* pageRef = nullptr;
            guarded(ctx, [&](fz_context* c) { pageRef = pdf_lookup_page_obj(c, doc, p); });
            const auto pageElem = findPageElem(ctx, doc, p);
            pdf_obj* parentRef = pageElem.second ? pageElem.second : rootRef;
            for (pdf_annot* annot = nullptr;;) {
                guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
                if (!annot)
                    break;
                enum pdf_annot_type t = PDF_ANNOT_TEXT;
                guarded(ctx, [&](fz_context* c) { t = pdf_annot_type(c, annot); });
                if (t != PDF_ANNOT_WIDGET)
                    continue;
                bool hasParent = false;
                guarded(ctx, [&](fz_context* c) {
                    pdf_obj* o = pdf_resolve_indirect(c, pdf_annot_obj(c, annot));
                    hasParent = o && pdf_dict_get(c, o, PDF_NAME(StructParent)) != nullptr;
                });
                if (hasParent)
                    continue;
                const int idx = nextIndex++;
                pdf_obj* elemRef = createStructElem(ctx, doc, parentRef, pageRef, "Annot");
                mupdf::Owner<pdf_obj, pdf_drop_obj> elemOwner(ctx, elemRef);
                guarded(ctx, [&](fz_context* c) {
                    pdf_obj* widget = pdf_resolve_indirect(c, pdf_annot_obj(c, annot));
                    pdf_dict_put_int(c, widget, PDF_NAME(StructParent), idx);
                    pdf_obj* field = pdf_resolve_indirect(c, pdf_dict_get(c, widget, PDF_NAME(Parent)));
                    pdf_obj* fieldDict = field ? field : widget;
                    if (objText(c, pdf_dict_get(c, fieldDict, PDF_NAME(TU))).empty()) {
                        const std::string tname = objText(c, pdf_dict_get(c, fieldDict, PDF_NAME(T)));
                        if (!tname.empty()) {
                            pdf_obj* s = pdf_new_text_string(c, tname.c_str());
                            pdf_dict_put_drop(c, fieldDict, PDF_NAME(TU), s);
                        }
                    }
                    pdf_obj* objr = pdf_new_dict(c, doc, 3);
                    pdf_dict_put_name(c, objr, PDF_NAME(Type), "OBJR");
                    pdf_dict_put(c, objr, pdf_new_name(c, "Obj"), pdf_annot_obj(c, annot));
                    if (pageRef)
                        pdf_dict_put(c, objr, pdf_new_name(c, "Pg"), pageRef);
                    pdf_obj* karr = pdf_new_array(c, doc, 1);
                    pdf_array_push_drop(c, karr, objr);
                    pdf_obj* elem = pdf_resolve_indirect(c, elemRef);
                    pdf_dict_put_drop(c, elem, PDF_NAME(K), karr);
                    pdf_obj* arr = pdf_new_array(c, doc, 1);
                    pdf_array_push(c, arr, elemRef);
                    nums[idx] = arr;
                    newArrs.push_back(arr);  // dropped after the Nums array is written
                });
                changed = true;
            }
        }
        if (!changed)
            return;
        guarded(ctx, [&](fz_context* c) {
            if (!root)
                return;
            pdf_obj* pt = pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(ParentTree)));
            if (!pt) {
                pdf_obj* nd = pdf_new_dict(c, doc, 1);
                pdf_dict_put_drop(c, root, PDF_NAME(ParentTree), nd);
                pt = pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(ParentTree)));
            }
            pdf_obj* arr = pdf_new_array(c, doc, static_cast<int>(nums.size()) * 2);
            for (const auto& kv : nums) {
                pdf_array_push_drop(c, arr, pdf_new_int(c, kv.first));
                pdf_array_push(c, arr, kv.second);
            }
            pdf_dict_put_drop(c, pt, PDF_NAME(Nums), arr);
            // Ensure root has /K (may be empty until autotag fills it).
            if (!pdf_dict_get(c, root, PDF_NAME(K))) {
                pdf_obj* empty = pdf_new_array(c, doc, 0);
                pdf_dict_put_drop(c, root, PDF_NAME(K), empty);
            }
        });
        for (pdf_obj* arr : newArrs)
            pdf_drop_obj(ctx, arr);
    });
}

namespace {

pdf_obj* findFigureElem(fz_context* ctx, pdf_document* doc, int page, int imageIndex, pdf_obj** pageElemRef)
{
    if (pageElemRef)
        *pageElemRef = nullptr;
    const auto pageElem = findPageElem(ctx, doc, page);
    if (pageElemRef)
        *pageElemRef = pageElem.second;
    pdf_obj* found = nullptr;
    if (!pageElem.first)
        return nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* k = pdf_resolve_indirect(c, pdf_dict_get(c, pageElem.first, PDF_NAME(K)));
        if (!k || !pdf_is_array(c, k))
            return;
        const int n = pdf_array_len(c, k);
        for (int i = 0; i < n && !found; ++i) {
            pdf_obj* elem = pdf_resolve_indirect(c, pdf_array_get(c, k, i));
            if (!elem || !pdf_is_dict(c, elem))
                continue;
            if (objText(c, pdf_dict_get(c, elem, PDF_NAME(S))) != "Figure")
                continue;
            const int pi = pdf_to_int(c, pdf_dict_get(c, elem, pdf_new_name(c, "PBPageIndex")));
            const int ii = pdf_to_int(c, pdf_dict_get(c, elem, pdf_new_name(c, "PBImageIndex")));
            if (pi == page && ii == imageIndex)
                found = elem;
        }
    });
    return found;
}

} // namespace

std::string Document::imageAltText(int page, int imageIndex) const
{
    if (!isOpen())
        return {};
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    pdf_obj* fig = findFigureElem(ctx, doc, page, imageIndex, nullptr);
    return fig ? objText(ctx, pdf_dict_gets(ctx, fig, "Alt")) : std::string();
}

void Document::setImageAltText(int page, int imageIndex, const std::string& altText)
{
    checkOpenImpl(*m_impl);
    runEdit("Set image alt text", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        pdf_obj* pageElemRef = nullptr;
        pdf_obj* fig = findFigureElem(ctx, doc, page, imageIndex, &pageElemRef);
        if (fig) {
            guarded(ctx, [&](fz_context* c) {
                if (altText.empty())
                    pdf_dict_del(c, fig, PDF_NAME(Alt));
                else {
                    pdf_obj* s = pdf_new_text_string(c, altText.c_str());
                    pdf_dict_put_drop(c, fig, PDF_NAME(Alt), s);
                }
            });
            return;
        }
        structRoot(ctx, doc, true);
        pdf_obj* rootRef = nullptr;
        pdf_obj* pageRef = nullptr;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* catalog = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
            rootRef = catalog ? pdf_dict_get(c, catalog, PDF_NAME(StructTreeRoot)) : nullptr;
            pageRef = pdf_lookup_page_obj(c, doc, page);
        });
        pdf_obj* parentRef = pageElemRef ? pageElemRef : rootRef;
        pdf_obj* figRef = createStructElem(ctx, doc, parentRef, pageRef, "Figure");
        mupdf::Owner<pdf_obj, pdf_drop_obj> figOwner(ctx, figRef);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* elem = pdf_resolve_indirect(c, figRef);
            pdf_dict_put_int(c, elem, pdf_new_name(c, "PBPageIndex"), page);
            pdf_dict_put_int(c, elem, pdf_new_name(c, "PBImageIndex"), imageIndex);
            if (!altText.empty()) {
                pdf_obj* s = pdf_new_text_string(c, altText.c_str());
                pdf_dict_put_drop(c, elem, PDF_NAME(Alt), s);
            }
            // Attach under the page elem (append to its /K) or the root.
            pdf_obj* parent = parentRef ? pdf_resolve_indirect(c, parentRef) : nullptr;
            if (parent) {
                pdf_obj* k = pdf_resolve_indirect(c, pdf_dict_get(c, parent, PDF_NAME(K)));
                pdf_obj* arr = pdf_new_array(c, doc, (k && pdf_is_array(c, k)) ? pdf_array_len(c, k) + 1 : 1);
                if (k && pdf_is_array(c, k)) {
                    for (int i = 0; i < pdf_array_len(c, k); ++i)
                        pdf_array_push(c, arr, pdf_array_get(c, k, i));
                }
                pdf_array_push(c, arr, figRef);
                pdf_dict_put_drop(c, parent, PDF_NAME(K), arr);
            }
        });
    });
}

void Document::setReadingOptions(const std::string& language, bool documentTitleShown)
{
    checkOpenImpl(*m_impl);
    runEdit("Reading options", Right::Modify, [&] {
        fz_context* ctx = ctxOf(*m_impl);
        pdf_document* doc = docOf(*m_impl);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* catalog = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
            if (!catalog)
                return;
            if (!language.empty()) {
                pdf_obj* s = pdf_new_text_string(c, language.c_str());
                pdf_dict_put_drop(c, catalog, PDF_NAME(Lang), s);
            }
            pdf_obj* vp = pdf_resolve_indirect(c, pdf_dict_get(c, catalog, pdf_new_name(c, "ViewerPreferences")));
            if (!vp) {
                pdf_obj* nd = pdf_new_dict(c, doc, 1);
                pdf_dict_put_drop(c, catalog, pdf_new_name(c, "ViewerPreferences"), nd);
                vp = pdf_resolve_indirect(c, pdf_dict_get(c, catalog, pdf_new_name(c, "ViewerPreferences")));
            }
            pdf_dict_put_bool(c, vp, pdf_new_name(c, "DisplayDocTitle"), documentTitleShown ? 1 : 0);
        });
    });
}

// ============================================================================================
// Automation: wizard steps (pdfcraft automation), XFA/PRC info, update check, MCP
// ============================================================================================

namespace {

std::string trimCopy(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return s.substr(a, b - a);
}

// Parses "key=value;key=value" wizard arguments (values may contain '=' but not ';').
std::map<std::string, std::string> parseStepArgs(const std::string& argument)
{
    std::map<std::string, std::string> out;
    size_t at = 0;
    while (at <= argument.size()) {
        size_t semi = argument.find(';', at);
        if (semi == std::string::npos)
            semi = argument.size();
        const std::string piece = trimCopy(argument.substr(at, semi - at));
        const size_t eq = piece.find('=');
        if (eq != std::string::npos)
            out[trimCopy(piece.substr(0, eq))] = trimCopy(piece.substr(eq + 1));
        else if (!piece.empty())
            out["value"] = piece;
        if (semi >= argument.size())
            break;
        at = semi + 1;
    }
    return out;
}

bool writeStepFile(const std::string& workDir, const std::string& rel, const uint8_t* data, size_t len)
{
    std::error_code ec;
    const std::filesystem::path base = std::filesystem::path(util::utf8ToWide(workDir));
    const std::filesystem::path target = base / util::utf8ToWide(rel);
    if (target.has_parent_path())
        std::filesystem::create_directories(target.parent_path(), ec);
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
    return static_cast<bool>(out);
}

// ---- tiny JSON helpers for the MCP/update surfaces (flat objects only) ---------------------

std::string jsonEscape(const std::string& s)
{
    std::string out;
    for (char ch : s) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (static_cast<unsigned char>(ch) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", ch);
                out += buf;
            } else {
                out.push_back(ch);
            }
            break;
        }
    }
    return out;
}

void appendUtf8(std::string& out, uint32_t cp)
{
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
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
}

// Parses the JSON string starting at json[pos]=='"'; returns decoded text and end position.
bool parseJsonString(const std::string& json, size_t pos, std::string& out, size_t& after)
{
    if (pos >= json.size() || json[pos] != '"')
        return false;
    out.clear();
    size_t i = pos + 1;
    while (i < json.size()) {
        const char ch = json[i];
        if (ch == '"') {
            after = i + 1;
            return true;
        }
        if (ch == '\\' && i + 1 < json.size()) {
            const char esc = json[i + 1];
            switch (esc) {
            case '"': out.push_back('"'); i += 2; break;
            case '\\': out.push_back('\\'); i += 2; break;
            case '/': out.push_back('/'); i += 2; break;
            case 'n': out.push_back('\n'); i += 2; break;
            case 'r': out.push_back('\r'); i += 2; break;
            case 't': out.push_back('\t'); i += 2; break;
            case 'b': out.push_back('\b'); i += 2; break;
            case 'f': out.push_back('\f'); i += 2; break;
            case 'u': {
                if (i + 5 >= json.size())
                    return false;
                uint32_t cp = 0;
                for (int k = 0; k < 4; ++k) {
                    const char h = json[i + 2 + static_cast<size_t>(k)];
                    cp <<= 4;
                    if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                    else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                    else return false;
                }
                i += 6;
                // Surrogate pair.
                if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < json.size() && json[i] == '\\' && json[i + 1] == 'u') {
                    uint32_t lo = 0;
                    bool ok = i + 5 < json.size();
                    for (int k = 0; ok && k < 4; ++k) {
                        const char h = json[i + 2 + static_cast<size_t>(k)];
                        lo <<= 4;
                        if (h >= '0' && h <= '9') lo |= static_cast<uint32_t>(h - '0');
                        else if (h >= 'a' && h <= 'f') lo |= static_cast<uint32_t>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') lo |= static_cast<uint32_t>(h - 'A' + 10);
                        else ok = false;
                    }
                    if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        i += 6;
                    }
                }
                appendUtf8(out, cp);
                break;
            }
            default:
                out.push_back(esc);
                i += 2;
                break;
            }
            continue;
        }
        out.push_back(ch);
        ++i;
    }
    return false;
}

// The value following `"key" :` (first occurrence), when it is a JSON string.
std::optional<std::string> jsonFieldString(const std::string& json, const std::string& key)
{
    const std::string needle = "\"" + key + "\"";
    size_t at = json.find(needle);
    if (at == std::string::npos)
        return std::nullopt;
    at += needle.size();
    while (at < json.size() && std::isspace(static_cast<unsigned char>(json[at])))
        ++at;
    if (at >= json.size() || json[at] != ':')
        return std::nullopt;
    ++at;
    while (at < json.size() && std::isspace(static_cast<unsigned char>(json[at])))
        ++at;
    std::string out;
    size_t after = 0;
    if (!parseJsonString(json, at, out, after))
        return std::nullopt;
    return out;
}

long jsonFieldInt(const std::string& json, const std::string& key, long fallback)
{
    const std::string needle = "\"" + key + "\"";
    size_t at = json.find(needle);
    if (at == std::string::npos)
        return fallback;
    at += needle.size();
    while (at < json.size() && (std::isspace(static_cast<unsigned char>(json[at])) || json[at] == ':'))
        ++at;
    if (at >= json.size() || !(std::isdigit(static_cast<unsigned char>(json[at])) || json[at] == '-'))
        return fallback;
    try {
        return std::stol(json.substr(at));
    } catch (...) {
        return fallback;
    }
}

// The raw "id" token of a JSON-RPC message ("..." / number / null), "" when absent.
std::string jsonIdToken(const std::string& json)
{
    const std::string needle = "\"id\"";
    size_t at = json.find(needle);
    if (at == std::string::npos)
        return "";
    at += needle.size();
    while (at < json.size() && std::isspace(static_cast<unsigned char>(json[at])))
        ++at;
    if (at >= json.size() || json[at] != ':')
        return "";
    ++at;
    while (at < json.size() && std::isspace(static_cast<unsigned char>(json[at])))
        ++at;
    if (at >= json.size())
        return "";
    if (json[at] == '"') {
        std::string decoded;
        size_t after = 0;
        if (!parseJsonString(json, at, decoded, after))
            return "";
        return "\"" + jsonEscape(decoded) + "\"";
    }
    if (json.compare(at, 4, "null") == 0)
        return "null";
    size_t end = at;
    if (end < json.size() && json[end] == '-')
        ++end;
    bool any = false;
    while (end < json.size() && (std::isdigit(static_cast<unsigned char>(json[end])) || json[end] == '.' ||
                                 json[end] == 'e' || json[end] == 'E' || json[end] == '+' || json[end] == '-')) {
        any = std::isdigit(static_cast<unsigned char>(json[end])) || any;
        ++end;
    }
    return any ? json.substr(at, end - at) : "";
}

std::vector<long> versionParts(const std::string& v)
{
    std::string s = v;
    const size_t lead = s.find_first_not_of("vV ");
    if (lead != std::string::npos && lead > 0)
        s = s.substr(lead);
    std::vector<long> parts;
    size_t at = 0;
    while (at <= s.size()) {
        size_t dot = s.find('.', at);
        if (dot == std::string::npos)
            dot = s.size();
        long value = 0;
        bool any = false;
        for (size_t i = at; i < dot; ++i) {
            if (std::isdigit(static_cast<unsigned char>(s[i]))) {
                value = value * 10 + (s[i] - '0');
                any = true;
            } else if (any) {
                break;
            }
        }
        parts.push_back(value);
        if (dot >= s.size())
            break;
        at = dot + 1;
    }
    return parts;
}

} // namespace

std::vector<std::string> Document::runWizardSteps(const std::vector<WizardStep>& steps, const std::string& workDir)
{
    std::vector<std::string> log;
    for (const WizardStep& step : steps) {
        std::string tool = trimCopy(step.tool);
        for (char& ch : tool)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        const std::map<std::string, std::string> args = parseStepArgs(step.argument);
        auto arg = [&](const char* key, const char* fallback) {
            const auto it = args.find(key);
            if (it != args.end())
                return it->second;
            const auto bare = args.find("value");
            return bare != args.end() && std::string(key) == "file" ? bare->second : std::string(fallback);
        };
        try {
            if (tool == "info" || tool == "document-info") {
                log.push_back(step.tool + ": title=\"" + metadata(meta::kTitle) + "\", pages=" + std::to_string(pageCount()));
            } else if (tool == "pages" || tool == "page-count") {
                log.push_back(step.tool + ": " + std::to_string(pageCount()) + " pages");
            } else if (tool == "export-text") {
                const std::string text = documentText();
                const std::string file = arg("file", "document.txt");
                log.push_back(step.tool + ": " + (writeStepFile(workDir, file, reinterpret_cast<const uint8_t*>(text.data()), text.size())
                                                      ? "wrote " + file + " (" + std::to_string(text.size()) + " bytes)"
                                                      : "failed to write " + file));
            } else if (tool == "export-markdown") {
                const std::string text = exportMarkdown();
                const std::string file = arg("file", "document.md");
                log.push_back(step.tool + ": " + (writeStepFile(workDir, file, reinterpret_cast<const uint8_t*>(text.data()), text.size())
                                                      ? "wrote " + file : "failed to write " + file));
            } else if (tool == "export-rtf") {
                const std::string text = exportRtf();
                const std::string file = arg("file", "document.rtf");
                log.push_back(step.tool + ": " + (writeStepFile(workDir, file, reinterpret_cast<const uint8_t*>(text.data()), text.size())
                                                      ? "wrote " + file : "failed to write " + file));
            } else if (tool == "export-image") {
                const int page = static_cast<int>(std::strtol(arg("page", "0").c_str(), nullptr, 10));
                const int dpi = static_cast<int>(std::strtol(arg("dpi", "200").c_str(), nullptr, 10));
                std::string file = arg("file", "");
                std::string format = "png";
                if (file.size() >= 4 && (file.rfind(".jpg") == file.size() - 4 || file.rfind(".jpeg") == file.size() - 5))
                    format = "jpeg";
                if (file.empty())
                    file = "page" + std::to_string(page + 1) + (format == "jpeg" ? ".jpg" : ".png");
                const std::vector<uint8_t> bytes = exportPageImage(page, format, dpi > 0 ? dpi : 200);
                log.push_back(step.tool + ": " + (writeStepFile(workDir, file, bytes.data(), bytes.size())
                                                      ? "wrote " + file : "failed to write " + file));
            } else if (tool == "optimize") {
                const OptimizeResult r = optimizePdf();
                const std::string file = arg("file", "optimized.pdf");
                log.push_back(step.tool + ": " + (writeStepFile(workDir, file, r.bytes.data(), r.bytes.size())
                                                      ? file + ": " + std::to_string(r.before) + " -> " + std::to_string(r.after) + " bytes"
                                                      : "failed to write " + file));
            } else if (tool == "word-count") {
                const WordCount wc = wordCount();
                log.push_back(step.tool + ": " + std::to_string(wc.words) + " words, " + std::to_string(wc.characters) +
                              " characters, " + std::to_string(wc.lines) + " lines, " + std::to_string(wc.pages) + " pages");
            } else if (tool == "search") {
                const std::string query = arg("query", "");
                const auto hits = searchDocument(query, false, false, false);
                log.push_back(step.tool + ": " + std::to_string(hits.size()) + " hit(s) for \"" + query + "\"");
            } else {
                log.push_back(step.tool + ": unknown tool");
            }
        } catch (const mupdf::Error& e) {
            log.push_back(step.tool + ": failed: " + e.what());
        } catch (const std::exception& e) {
            log.push_back(step.tool + ": failed: " + e.what());
        }
    }
    return log;
}

Document::XfaInfo Document::xfaInfo() const
{
    XfaInfo info;
    if (!isOpen())
        return info;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
        pdf_obj* form = root ? pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(AcroForm))) : nullptr;
        pdf_obj* xfa = form ? pdf_dict_get(c, form, pdf_new_name(c, "XFA")) : nullptr;
        if (!xfa)
            return;
        info.present = true;
        pdf_obj* resolved = pdf_resolve_indirect(c, xfa);
        if (resolved && pdf_is_array(c, resolved)) {
            const int n = pdf_array_len(c, resolved);
            for (int i = 0; i + 1 < n; i += 2) {
                const std::string pname = objText(c, pdf_array_get(c, resolved, i));
                fz_buffer* buf = nullptr;
                fz_var(buf);
                fz_try(c) {
                    buf = pdf_load_stream(c, pdf_array_get(c, resolved, i + 1));
                    if (buf && buf->data) {
                        info.packets.push_back({ pname, static_cast<int64_t>(buf->len) });
                        if (pname == "datasets")
                            info.datasetsXml.assign(reinterpret_cast<const char*>(buf->data), buf->len);
                    }
                }
                fz_always(c) { fz_drop_buffer(c, buf); }
                fz_catch(c) { }
            }
        } else if (resolved && pdf_is_stream(c, resolved)) {
            // The single-stream form: one XDP document (build 50).
            fz_buffer* buf = nullptr;
            fz_var(buf);
            fz_try(c) {
                buf = pdf_load_stream(c, resolved);
                if (buf && buf->data)
                    info.packets.push_back({ "(stream)", static_cast<int64_t>(buf->len) });
            }
            fz_always(c) { fz_drop_buffer(c, buf); }
            fz_catch(c) { }
        }
    });
    // Field names from the datasets' name="..." attributes.
    if (!info.datasetsXml.empty()) {
        std::set<std::string> seen;
        const std::string& xml = info.datasetsXml;
        for (size_t at = 0; at < xml.size() && info.fieldNames.size() < 200;) {
            const size_t found = xml.find("name=\"", at);
            if (found == std::string::npos)
                break;
            const size_t begin = found + 6;
            const size_t end = xml.find('"', begin);
            if (end == std::string::npos)
                break;
            const std::string name = xml.substr(begin, end - begin);
            if (!name.empty() && seen.insert(name).second)
                info.fieldNames.push_back(name);
            at = end + 1;
        }
    }
    return info;
}

namespace {

// The 3D stream an annotation shows (build 50; ISO 32000-2 §13.6.3, pdfcraft's
// stream_of): /3DD itself, or the /3D entry of a 3D reference dictionary
// (/Type /3DRef) naming a stream another annotation shares. Null otherwise.
pdf_obj* model3dStream(fz_context* c, pdf_obj* annotObj)
{
    pdf_obj* dd = annotObj ? pdf_resolve_indirect(c, pdf_dict_get(c, annotObj, pdf_new_name(c, "3DD"))) : nullptr;
    if (!dd)
        return nullptr;
    pdf_obj* type = pdf_is_dict(c, dd) ? pdf_resolve_indirect(c, pdf_dict_get(c, dd, PDF_NAME(Type))) : nullptr;
    if (type && pdf_is_name(c, type) && std::string(pdf_to_name(c, type)) == "3DRef") {
        pdf_obj* ref = pdf_resolve_indirect(c, pdf_dict_get(c, dd, pdf_new_name(c, "3D")));
        return ref && pdf_is_stream(c, ref) ? ref : nullptr;
    }
    return pdf_is_stream(c, dd) ? dd : nullptr;
}

// A stream's decoded bytes, capped (pdfcraft's MAX_MODEL_BYTES is 256 MiB):
// false when unreadable or larger. The cap is checked after decoding - MuPDF
// has no bounded stream reader on this path, as elsewhere in this file.
bool loadStreamCapped(fz_context* c, pdf_obj* stream, std::string& out, size_t capBytes)
{
    fz_buffer* buf = nullptr;
    fz_var(buf);
    bool ok = false;
    fz_try(c) {
        buf = pdf_load_stream(c, stream);
        if (buf && buf->data && buf->len <= capBytes) {
            out.assign(reinterpret_cast<const char*>(buf->data), buf->len);
            ok = true;
        }
    }
    fz_always(c) { fz_drop_buffer(c, buf); }
    fz_catch(c) { }
    return ok;
}

} // namespace

bool Document::xfaPacketData(int index, std::string& out) const
{
    out.clear();
    if (!isOpen() || index < 0)
        return false;
    fz_context* ctx = ctxOf(*m_impl);
    bool ok = false;
    guarded(ctx, [&](fz_context* c) {
        pdf_document* doc = docOf(*m_impl);
        pdf_obj* root = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)));
        pdf_obj* form = root ? pdf_resolve_indirect(c, pdf_dict_get(c, root, PDF_NAME(AcroForm))) : nullptr;
        pdf_obj* xfa = form ? pdf_dict_get(c, form, pdf_new_name(c, "XFA")) : nullptr;
        pdf_obj* resolved = xfa ? pdf_resolve_indirect(c, xfa) : nullptr;
        pdf_obj* stream = nullptr;
        if (resolved && pdf_is_array(c, resolved)) {
            const int n = pdf_array_len(c, resolved);
            // packets[] lists only pairs whose stream loaded, so count the
            // readable pairs the same way xfaInfo() listed them.
            int seen = -1;
            for (int i = 0; i + 1 < n && !stream; i += 2) {
                fz_buffer* buf = nullptr;
                fz_var(buf);
                fz_try(c) {
                    buf = pdf_load_stream(c, pdf_array_get(c, resolved, i + 1));
                    if (buf && buf->data && ++seen == index)
                        stream = pdf_array_get(c, resolved, i + 1);
                }
                fz_always(c) { fz_drop_buffer(c, buf); }
                fz_catch(c) { }
            }
        } else if (resolved && pdf_is_stream(c, resolved) && index == 0) {
            stream = resolved;
        }
        if (stream)
            ok = loadStreamCapped(c, stream, out, size_t(256) << 20);
    });
    return ok;
}

std::vector<Document::Annot3dInfo> Document::annots3d() const
{
    std::vector<Annot3dInfo> out;
    if (!isOpen())
        return out;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const int count = pageCount();
    for (int p = 0; p < count; ++p) {
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        for (pdf_annot* annot = nullptr;;) {
            guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
            if (!annot)
                break;
            Annot3dInfo info;
            info.page = p;
            bool is3d = false;
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* obj = pdf_resolve_indirect(c, pdf_annot_obj(c, annot));
                info.subtype = objText(c, obj ? pdf_dict_get(c, obj, PDF_NAME(Subtype)) : nullptr);
                is3d = pdf_annot_type(c, annot) == PDF_ANNOT_3D || info.subtype == "3D";
                if (!is3d)
                    return;
                info.name = objText(c, obj ? pdf_dict_get(c, obj, pdf_new_name(c, "NM")) : nullptr);
                if (info.name.empty()) {
                    if (const char* s = pdf_annot_contents(c, annot))
                        info.name = s;
                }
                if (pdf_obj* stream = model3dStream(c, obj)) {
                    pdf_obj* st = pdf_resolve_indirect(c, pdf_dict_get(c, stream, PDF_NAME(Subtype)));
                    if (st && pdf_is_name(c, st))
                        info.kind = pdf_to_name(c, st);
                    fz_buffer* buf = nullptr;
                    fz_var(buf);
                    fz_try(c) {
                        buf = pdf_load_stream(c, stream);
                        if (buf)
                            info.streamBytes = static_cast<int64_t>(buf->len);
                    }
                    fz_always(c) { fz_drop_buffer(c, buf); }
                    fz_catch(c) { }
                }
                if (pdf_obj* rectArr = obj ? pdf_resolve_indirect(c, pdf_dict_get(c, obj, PDF_NAME(Rect))) : nullptr) {
                    if (pdf_is_array(c, rectArr) && pdf_array_len(c, rectArr) == 4) {
                        bool okRect = true;
                        double v[4] = {};
                        for (int i2 = 0; i2 < 4; ++i2) {
                            pdf_obj* num = pdf_resolve_indirect(c, pdf_array_get(c, rectArr, i2));
                            if (!num || !pdf_is_number(c, num)) {
                                okRect = false;
                                break;
                            }
                            v[i2] = pdf_to_real(c, num);
                        }
                        if (okRect) {
                            info.rect[0] = std::min(v[0], v[2]);
                            info.rect[1] = std::min(v[1], v[3]);
                            info.rect[2] = std::max(v[0], v[2]);
                            info.rect[3] = std::max(v[1], v[3]);
                            info.hasRect = true;
                        }
                    }
                }
            });
            if (is3d)
                out.push_back(std::move(info));
        }
    }
    return out;
}

bool Document::extractModel3d(int index, std::string& bytes) const
{
    bytes.clear();
    if (!isOpen() || index < 0)
        return false;
    fz_context* ctx = ctxOf(*m_impl);
    pdf_document* doc = docOf(*m_impl);
    const int count = pageCount();
    int seen = -1;
    pdf_obj* target = nullptr;   // the annotation dictionary of annots3d()[index]
    for (int p = 0; p < count && !target; ++p) {
        pdf_page* pg = loadPageRaw(ctx, doc, p);
        mupdf::PageRef keep(ctx, &pg->super);
        for (pdf_annot* annot = nullptr;;) {
            guarded(ctx, [&](fz_context* c) { annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pg); });
            if (!annot)
                break;
            bool is3d = false;
            pdf_obj* obj = nullptr;
            guarded(ctx, [&](fz_context* c) {
                obj = pdf_resolve_indirect(c, pdf_annot_obj(c, annot));
                const std::string subtype = objText(c, obj ? pdf_dict_get(c, obj, PDF_NAME(Subtype)) : nullptr);
                is3d = pdf_annot_type(c, annot) == PDF_ANNOT_3D || subtype == "3D";
            });
            if (is3d && ++seen == index) {
                target = obj;
                break;
            }
        }
    }
    if (!target)
        return false;
    bool ok = false;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* stream = model3dStream(c, target);
        if (!stream)
            return;
        pdf_obj* st = pdf_resolve_indirect(c, pdf_dict_get(c, stream, PDF_NAME(Subtype)));
        const std::string kind = st && pdf_is_name(c, st) ? pdf_to_name(c, st) : "";
        if (kind != "U3D" && kind != "PRC")
            return;
        ok = loadStreamCapped(c, stream, bytes, size_t(256) << 20);
    });
    return ok;
}

std::string Document::latestVersionFromReleaseJson(const std::string& json)
{
    const std::optional<std::string> tag = jsonFieldString(json, "tag_name");
    if (!tag)
        return {};
    const size_t lead = tag->find_first_not_of("vV ");
    return lead != std::string::npos ? tag->substr(lead) : *tag;
}

bool Document::versionIsNewer(const std::string& latest, const std::string& current)
{
    const std::vector<long> a = versionParts(latest);
    const std::vector<long> b = versionParts(current);
    const size_t n = std::max(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const long av = i < a.size() ? a[i] : 0;
        const long bv = i < b.size() ? b[i] : 0;
        if (av != bv)
            return av > bv;
    }
    return false;
}

std::string Document::mcpHandleRequest(const std::string& jsonLine) const
{
    const std::string id = jsonIdToken(jsonLine);
    const std::string idOut = id.empty() ? std::string("null") : id;
    auto reply = [&](const std::string& result) {
        return std::string("{\"jsonrpc\":\"2.0\",\"id\":") + idOut + ",\"result\":" + result + "}";
    };
    auto errorReply = [&](int code, const std::string& message) {
        return std::string("{\"jsonrpc\":\"2.0\",\"id\":") + idOut + ",\"error\":{\"code\":" + std::to_string(code) +
               ",\"message\":\"" + jsonEscape(message) + "\"}}";
    };
    const std::optional<std::string> method = jsonFieldString(jsonLine, "method");
    if (!method) {
        return id.empty() ? std::string() : errorReply(-32600, "invalid request");
    }
    if (method->rfind("notifications/", 0) == 0)
        return {};
    if (*method == "initialize") {
        return reply("{\"protocolVersion\":\"2024-11-05\",\"capabilities\":{\"tools\":{}},"
                     "\"serverInfo\":{\"name\":\"PDFbin\",\"version\":\"" PDFBIN_VERSION_STRING "\"}}");
    }
    if (*method == "ping")
        return reply("{}");
    if (*method == "tools/list") {
        return reply(
            "{\"tools\":["
            "{\"name\":\"document_info\",\"description\":\"Title, page count and path of the open document\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
            "{\"name\":\"page_text\",\"description\":\"Plain text of one page\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"page\":{\"type\":\"integer\"}}}},"
            "{\"name\":\"search\",\"description\":\"Search the whole document\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\"}}}},"
            "{\"name\":\"export_text\",\"description\":\"Plain text of the whole document\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
            "{\"name\":\"word_count\",\"description\":\"Word, character, line and page counts\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
            "{\"name\":\"annotations\",\"description\":\"Comment summary\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
            "{\"name\":\"fields\",\"description\":\"Form field names and values\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}"
            "]}");
    }
    if (*method == "tools/call") {
        const std::optional<std::string> name = jsonFieldString(jsonLine, "name");
        if (!name)
            return errorReply(-32602, "missing tool name");
        std::string text;
        try {
            if (!isOpen()) {
                text = "No document is open.";
            } else if (*name == "document_info") {
                text = "Title: " + metadata(meta::kTitle) + "\nPages: " + std::to_string(pageCount()) +
                       "\nPath: " + util::wideToUtf8(path());
            } else if (*name == "page_text") {
                long page = jsonFieldInt(jsonLine, "page", 0);
                if (page < 0)
                    page = 0;
                if (page >= pageCount())
                    page = pageCount() - 1;
                text = page >= 0 ? pageText(static_cast<int>(page)) : std::string();
            } else if (*name == "search") {
                std::string query;
                if (const auto q = jsonFieldString(jsonLine, "query"))
                    query = *q;
                else if (const auto q = jsonFieldString(jsonLine, "needle"))
                    query = *q;
                const auto hits = searchDocument(query, false, false, false);
                for (const auto& h : hits) {
                    if (text.size() > 20000)
                        break;
                    text += "page " + std::to_string(h.page + 1) + ": " + std::to_string(static_cast<int>(h.hit.x0)) + "," +
                            std::to_string(static_cast<int>(h.hit.y0)) + " - " + std::to_string(static_cast<int>(h.hit.x1)) + "," +
                            std::to_string(static_cast<int>(h.hit.y1)) + "\n";
                }
                if (text.empty())
                    text = "No hits.";
            } else if (*name == "export_text") {
                text = documentText();
            } else if (*name == "word_count") {
                const WordCount wc = wordCount();
                text = std::to_string(wc.words) + " words, " + std::to_string(wc.characters) + " characters, " +
                       std::to_string(wc.lines) + " lines, " + std::to_string(wc.pages) + " pages";
            } else if (*name == "annotations") {
                text = annotationsSummaryText();
            } else if (*name == "fields") {
                for (const FieldDetail& f : fieldDetails())
                    text += f.name + " = " + f.value + "\n";
                if (text.empty())
                    text = "No form fields.";
            } else {
                return errorReply(-32602, "unknown tool: " + *name);
            }
        } catch (const mupdf::Error& e) {
            return errorReply(-32603, e.what());
        }
        if (text.size() > 100000)
            text.resize(100000);
        return reply("{\"content\":[{\"type\":\"text\",\"text\":\"" + jsonEscape(text) + "\"}]}");
    }
    return id.empty() ? std::string() : errorReply(-32601, "method not found: " + *method);
}

} // namespace pdfbin
