// Shared page-content helpers for the build-28 tools (review.cpp, redact_sign.cpp,
// ocr_measure.cpp, edit_content.cpp, export.cpp, create.cpp): loading pages and annotations,
// drawing new content onto a page through MuPDF's recording PDF device (pdf_new_pdf_device),
// and removing PDFbin's own stamped content streams (header/footer, watermark, background,
// Bates, printer marks) by a marker comment.
//
// Why not draw with the recording device directly on the page's resources: the device names
// its fonts/images /F0, /Img12, ... and would overwrite same-named entries the page already
// uses. Each stamp is therefore recorded against a fresh resources dictionary, merged into
// the page's (cloned, per-page) resources with every name prefixed by a call-unique "PB<n>",
// and the emitted operators renamed to match. Nothing outside engine/ includes this header.
#pragma once
#include "engine/organize.h"
#include "engine/mupdf_raii.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace pdfbin::pagewrite {

using organize::fail;
using mupdf::guarded;

// A loaded page (borrowed pdf_page*, owned by the returned PageRef).
inline pdf_page* loadPageRaw(fz_context* ctx, pdf_document* doc, int pageIndex)
{
    pdf_page* raw = nullptr;
    guarded(ctx, [&](fz_context* c) { raw = pdf_load_page(c, doc, pageIndex); });
    return raw;
}

// The annotation at `index` in pdf_first_annot order on `page` (borrowed; null when past the end).
inline pdf_annot* annotAt(fz_context* ctx, pdf_page* page, int index)
{
    pdf_annot* annot = nullptr;
    guarded(ctx, [&](fz_context* c) {
        annot = pdf_first_annot(c, page);
        for (int i = 0; annot && i < index; ++i)
            annot = pdf_next_annot(c, annot);
    });
    return annot;
}

inline int annotCountOn(fz_context* ctx, pdf_page* page)
{
    int n = 0;
    guarded(ctx, [&](fz_context* c) {
        for (pdf_annot* a = pdf_first_annot(c, page); a; a = pdf_next_annot(c, a))
            ++n;
    });
    return n;
}

// The page's bounds as displayed (fitz points, y down): pdf_bound_page over the crop box.
inline fz_rect pageDisplayRect(fz_context* ctx, pdf_page* page)
{
    fz_rect r = fz_empty_rect;
    guarded(ctx, [&](fz_context* c) { r = pdf_bound_page(c, page, FZ_CROP_BOX); });
    return r;
}

// The Base-14 font for a short or full name ("Helv", "Helvetica-Bold", ...). Caller drops it
// after use (the recording device keeps its own reference once the text is filled).
inline fz_font* base14Font(fz_context* ctx, const std::string& name)
{
    const char* full = name.c_str();
    if (name == "Helv") full = "Helvetica";
    else if (name == "HeBo") full = "Helvetica-Bold";
    else if (name == "HeIt") full = "Helvetica-Oblique";
    else if (name == "HeBI") full = "Helvetica-BoldOblique";
    else if (name == "TiRo") full = "Times-Roman";
    else if (name == "TiBo") full = "Times-Bold";
    else if (name == "TiIt") full = "Times-Italic";
    else if (name == "TiBI") full = "Times-BoldItalic";
    else if (name == "Cour") full = "Courier";
    else if (name == "CoBo") full = "Courier-Bold";
    else if (name == "CoIt") full = "Courier-Oblique";
    else if (name == "CoBI") full = "Courier-BoldOblique";
    else if (name == "Symb") full = "Symbol";
    else if (name == "ZaDb") full = "ZapfDingbats";
    fz_font* font = nullptr;
    guarded(ctx, [&](fz_context* c) { font = fz_new_base14_font(c, full); });
    return font;
}

// The advance width of `text` in `font` at `size` points.
inline float textWidthPts(fz_context* ctx, fz_font* font, double size, const std::string& text)
{
    float w = 0.0f;
    guarded(ctx, [&](fz_context* c) {
        fz_matrix trm = fz_scale(static_cast<float>(size), static_cast<float>(-size));
        fz_matrix adv = fz_measure_string(c, font, trm, text.c_str(), 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
        w = adv.e;
    });
    return w;
}

// Fills one line of text: baseline starting at displayed (x, y). Upright in fitz space means
// a (size, -size) glyph matrix (font space is y-up, the page is y-down).
inline void drawTextLine(fz_context* ctx, fz_device* dev, fz_font* font, float x, float yBaseline,
                         double size, const float color[3], float alpha, const std::string& text)
{
    if (text.empty())
        return;
    guarded(ctx, [&](fz_context* c) {
        fz_text* t = fz_new_text(c);
        fz_var(t);
        fz_try(c) {
            // MuPDF text pattern: the glyph matrix carries only the font scale; placement
            // goes in the fill-text CTM. (fz_concat(a, b) applies a first, so baking the
            // translation into the glyph matrix would scale it by the font size.)
            fz_matrix trm = fz_scale(static_cast<float>(size), static_cast<float>(-size));
            fz_show_string(c, t, font, trm, text.c_str(), 0, 0, FZ_BIDI_LTR, FZ_LANG_UNSET);
            fz_fill_text(c, dev, t, fz_translate(x, yBaseline), fz_device_rgb(c), color, alpha,
                         fz_default_color_params);
        }
        fz_always(c) { fz_drop_text(c, t); }
        fz_catch(c) { fz_rethrow(c); }
    });
}

// Fills (or strokes) an axis-aligned displayed rect. `fill` picks fill vs stroke.
inline void drawRect(fz_context* ctx, fz_device* dev, float x0, float y0, float x1, float y1,
                     const float color[3], float alpha, bool fill, float lineWidth = 1.0f)
{
    guarded(ctx, [&](fz_context* c) {
        fz_path* path = fz_new_path(c);
        fz_var(path);
        fz_try(c) {
            fz_moveto(c, path, x0, y0);
            fz_lineto(c, path, x1, y0);
            fz_lineto(c, path, x1, y1);
            fz_lineto(c, path, x0, y1);
            fz_closepath(c, path);
            if (fill) {
                fz_fill_path(c, dev, path, 0, fz_identity, fz_device_rgb(c), color, alpha, fz_default_color_params);
            } else {
                fz_stroke_state ss = fz_default_stroke_state;
                ss.linewidth = lineWidth;
                fz_stroke_path(c, dev, path, &ss, fz_identity, fz_device_rgb(c), color, alpha, fz_default_color_params);
            }
        }
        fz_always(c) { fz_drop_path(c, path); }
        fz_catch(c) { fz_rethrow(c); }
    });
}

// Renames the recording device's resource references (/F0, /Img12, /Fm3, /Alp1, /BlendMode2)
// in an emitted content buffer by inserting `prefix` after the slash.
inline std::string renameResourceRefs(const uint8_t* data, size_t len, const std::string& prefix)
{
    std::string out;
    out.reserve(len + len / 8);
    const auto isDigit = [](char ch) { return ch >= '0' && ch <= '9'; };
    for (size_t i = 0; i < len;) {
        if (data[i] == '/' && i + 1 < len) {
            size_t j = i + 1;
            auto match = [&](const char* word) {
                const size_t wl = std::strlen(word);
                return len - j >= wl && std::memcmp(data + j, word, wl) == 0 && j + wl < len && isDigit(static_cast<char>(data[j + wl]));
            };
            const char* word = nullptr;
            if (match("BlendMode")) word = "BlendMode";
            else if (match("Img")) word = "Img";
            else if (match("Fm")) word = "Fm";
            else if (match("Alp")) word = "Alp";
            else if (match("F")) word = "F";
            if (word) {
                out.push_back('/');
                out += prefix;
                out += word;
                i = j + std::strlen(word);
                continue;
            }
        }
        out.push_back(static_cast<char>(data[i]));
        ++i;
    }
    return out;
}

// Merges `fresh` resources (values renamed with `prefix`) into `target` (both dicts, borrowed).
inline void mergeResources(fz_context* ctx, pdf_document* doc, pdf_obj* target, pdf_obj* fresh, const std::string& prefix)
{
    // `target` may be an indirect reference; merge into the resolved dictionary.
    ObjRef targetResolved = organize::resolveObj(ctx, target);
    if (!targetResolved)
        return;
    target = targetResolved.get();
    static const char* const kGroups[] = { "Font", "XObject", "ExtGState", "ColorSpace", "Pattern", "Shading" };
    for (const char* group : kGroups) {
        pdf_obj* srcGroup = nullptr;
        guarded(ctx, [&](fz_context* c) { srcGroup = pdf_dict_gets(c, fresh, group); });
        if (!srcGroup)
            continue;
        ObjRef srcResolved = organize::resolveObj(ctx, srcGroup);
        if (!srcResolved)
            continue;
        pdf_obj* dstGroup = nullptr;
        guarded(ctx, [&](fz_context* c) { dstGroup = pdf_dict_gets(c, target, group); });
        ObjRef dstResolved;
        if (dstGroup && organize::resolveObj(ctx, dstGroup))
            dstResolved = organize::resolveObj(ctx, dstGroup);
        // Names of the fresh group, collected outside any fz_try.
        std::vector<std::string> names;
        guarded(ctx, [&](fz_context* c) {
            const int n = pdf_dict_len(c, srcResolved.get());
            for (int i = 0; i < n; ++i) {
                pdf_obj* key = pdf_dict_get_key(c, srcResolved.get(), i);
                const char* nm = key ? pdf_to_name(c, key) : nullptr;
                if (nm)
                    names.emplace_back(nm);
            }
        });
        if (!dstResolved) {
            pdf_obj* raw = nullptr;
            guarded(ctx, [&](fz_context* c) { raw = pdf_new_dict(c, doc, 0); });
            ObjRef nd(ctx, raw);
            guarded(ctx, [&](fz_context* c) { pdf_dict_puts(c, target, group, nd.get()); });
            dstResolved = organize::resolveObj(ctx, nd.get());
        }
        for (const std::string& nm : names) {
            pdf_obj* val = nullptr;
            guarded(ctx, [&](fz_context* c) { val = pdf_dict_gets(c, srcResolved.get(), nm.c_str()); });
            if (!val)
                continue;
            const std::string renamed = prefix + nm;
            guarded(ctx, [&](fz_context* c) {
                pdf_obj* keep = pdf_keep_obj(c, val);
                pdf_dict_puts_drop(c, dstResolved.get(), renamed.c_str(), keep);
            });
        }
    }
}

// The page's own resources dictionary (borrowed): clones the effective (possibly inherited)
// dictionary onto the page object first, with fresh Font/XObject/... sub-dictionaries, so
// merging a stamp never mutates a dictionary shared with other pages.
inline pdf_obj* pageOwnResources(fz_context* ctx, pdf_document* doc, pdf_obj* pageObj)
{
    pdf_obj* own = nullptr;
    guarded(ctx, [&](fz_context* c) { own = pdf_dict_get(c, pageObj, PDF_NAME(Resources)); });
    if (own) {
        // Already the page's own: still ensure sub-dicts we merge into are not shared indirect
        // objects with siblings. Indirect shared sub-dicts are the usual case only through an
        // inherited top dict, handled below; an own top dict with shared sub-dicts is rare and
        // merging-by-rename only adds uniquely named entries, which is harmless for siblings.
        return own;
    }
    pdf_obj* effective = nullptr;
    guarded(ctx, [&](fz_context* c) { effective = pdf_dict_get_inheritable(c, pageObj, PDF_NAME(Resources)); });
    ObjRef resolved = effective ? organize::resolveObj(ctx, effective) : ObjRef();
    pdf_obj* raw = nullptr;
    guarded(ctx, [&](fz_context* c) {
        raw = pdf_new_dict(c, doc, resolved ? pdf_dict_len(c, resolved.get()) : 0);
        if (resolved) {
            const int n = pdf_dict_len(c, resolved.get());
            for (int i = 0; i < n; ++i) {
                pdf_obj* key = pdf_dict_get_key(c, resolved.get(), i);
                pdf_obj* val = pdf_dict_get_val(c, resolved.get(), i);
                if (key && val)
                    pdf_dict_put(c, raw, key, val);
            }
        }
        pdf_dict_put(c, pageObj, PDF_NAME(Resources), raw);
    });
    // `raw` is owned by the page dict now (put keeps it); drop our reference count via the dict:
    // pdf_dict_put added a reference, so drop the creation reference... MuPDF dict_put keeps,
    // and pdf_new_dict returns one reference: drop it.
    guarded(ctx, [&](fz_context* c) { pdf_drop_obj(c, raw); });
    pdf_obj* out = nullptr;
    guarded(ctx, [&](fz_context* c) { out = pdf_dict_get(c, pageObj, PDF_NAME(Resources)); });
    return out;
}

// Appends `buf`'s bytes as a new content stream on the page (or prepends: backgrounds draw
// under everything). The page's /Contents becomes an array when it is not already one.
inline void attachContentStream(fz_context* ctx, pdf_document* doc, pdf_obj* pageObj,
                                const uint8_t* data, size_t len, bool prepend)
{
    fz_buffer* buf = nullptr;
    guarded(ctx, [&](fz_context* c) { buf = fz_new_buffer_from_copied_data(c, data, len); });
    mupdf::Owner<fz_buffer, fz_drop_buffer> bufOwner(ctx, buf);
    const int num = organize::reserveObject(ctx, doc);
    pdf_obj* dictRaw = nullptr;
    guarded(ctx, [&](fz_context* c) { dictRaw = pdf_new_dict(c, doc, 0); });
    ObjRef dict(ctx, dictRaw);
    organize::setStreamObject(ctx, doc, num, dict.get(), buf);
    ObjRef ref = organize::refTo(ctx, doc, num);
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* contents = pdf_dict_get(c, pageObj, PDF_NAME(Contents));
        if (!contents) {
            pdf_obj* arr = pdf_new_array(c, doc, 1);
            pdf_array_push(c, arr, ref.get());
            pdf_dict_put_drop(c, pageObj, PDF_NAME(Contents), arr);
            return;
        }
        pdf_obj* resolved = pdf_resolve_indirect(c, contents);
        if (pdf_is_array(c, resolved)) {
            if (prepend) {
                // Insert at the front: rebuild (arrays have no insert API).
                const int n = pdf_array_len(c, resolved);
                pdf_obj* arr = pdf_new_array(c, doc, n + 1);
                pdf_array_push(c, arr, ref.get());
                for (int i = 0; i < n; ++i)
                    pdf_array_push(c, arr, pdf_array_get(c, resolved, i));
                pdf_dict_put_drop(c, pageObj, PDF_NAME(Contents), arr);
            } else {
                pdf_array_push(c, resolved, ref.get());
            }
            return;
        }
        pdf_obj* arr = pdf_new_array(c, doc, 2);
        if (prepend) {
            pdf_array_push(c, arr, ref.get());
            pdf_array_push(c, arr, contents);
        } else {
            pdf_array_push(c, arr, contents);
            pdf_array_push(c, arr, ref.get());
        }
        pdf_dict_put_drop(c, pageObj, PDF_NAME(Contents), arr);
    });
}

// ---- Leftover-CTM tracking over existing content streams -------------------------------
// Content streams in a /Contents array run as ONE stream: graphics state set by an earlier
// stream (notably the CTM from `cm`) is still in effect when a later stream starts. A stamp
// recorded through the PDF device assumes it starts from the identity CTM (the device emits
// its topctm as the first `cm`), so without writing the inverse of whatever CTM the existing
// contents leave behind, the stamp lands mirrored/offset by that leftover. This lightweight
// scanner replays only `cm`/`q`/`Q` (the operators that move the CTM) over the decoded
// contents and reports the CTM in effect at the end. Strings, hex strings, arrays, dicts and
// inline images are skipped so their bytes are never mistaken for operators.

inline bool isPdfSpace(uint8_t c)
{
    return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}

inline bool isPdfDelim(uint8_t c)
{
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}

inline void skipPdfString(const uint8_t* d, size_t n, size_t& i)
{
    // d[i] == '(': consume through the matching ')' honouring backslash escapes and nesting.
    int depth = 0;
    while (i < n) {
        const uint8_t c = d[i++];
        if (c == '\\') {
            if (i < n)
                ++i;
        } else if (c == '(') {
            ++depth;
        } else if (c == ')') {
            if (--depth <= 0)
                break;
        }
    }
}

inline fz_matrix trackLeftoverCtm(const std::vector<uint8_t>& data)
{
    const uint8_t* d = data.data();
    const size_t n = data.size();
    size_t i = 0;
    fz_matrix ctm = fz_identity;
    std::vector<fz_matrix> stack;
    std::vector<double> operands;
    int bracketDepth = 0;
    int dictDepth = 0;
    const auto topLevel = [&] { return bracketDepth == 0 && dictDepth == 0; };
    const auto skipSpace = [&] {
        while (i < n) {
            if (isPdfSpace(d[i])) {
                ++i;
            } else if (d[i] == '%') {
                while (i < n && d[i] != '\n' && d[i] != '\r')
                    ++i;
            } else {
                break;
            }
        }
    };
    while (true) {
        skipSpace();
        if (i >= n)
            break;
        const uint8_t c = d[i];
        if (c == '(') {
            skipPdfString(d, n, i);
            if (topLevel())
                operands.clear();
            continue;
        }
        if (c == '<') {
            if (i + 1 < n && d[i + 1] == '<') {
                i += 2;
                ++dictDepth;
                if (topLevel())
                    operands.clear();
            } else {
                ++i;
                while (i < n && d[i] != '>')
                    ++i;
                if (i < n)
                    ++i;
                if (topLevel())
                    operands.clear();
            }
            continue;
        }
        if (c == '>') {
            if (i + 1 < n && d[i + 1] == '>') {
                i += 2;
                if (dictDepth > 0)
                    --dictDepth;
            } else {
                ++i;
            }
            continue;
        }
        if (c == '[') {
            if (bracketDepth == 0)
                operands.clear();
            ++bracketDepth;
            ++i;
            continue;
        }
        if (c == ']') {
            if (bracketDepth > 0)
                --bracketDepth;
            ++i;
            continue;
        }
        if (c == '{' || c == '}') {
            ++i;
            continue;
        }
        if (c == '/') {
            ++i;
            while (i < n && !isPdfSpace(d[i]) && !isPdfDelim(d[i]))
                ++i;
            if (topLevel())
                operands.clear();
            continue;
        }
        // A word: number or keyword.
        const size_t start = i;
        while (i < n && !isPdfSpace(d[i]) && !isPdfDelim(d[i]))
            ++i;
        if (i == start) {  // stray delimiter byte; step over it
            ++i;
            continue;
        }
        const std::string word(reinterpret_cast<const char*>(d + start), i - start);
        if (topLevel()) {
            char* endp = nullptr;
            const double value = std::strtod(word.c_str(), &endp);
            if (endp != word.c_str() && *endp == '\0') {
                operands.push_back(value);
                continue;
            }
        }
        if (!topLevel())
            continue;
        if (word == "cm" && operands.size() >= 6) {
            const size_t k = operands.size() - 6;
            const fz_matrix m{ static_cast<float>(operands[k]), static_cast<float>(operands[k + 1]),
                               static_cast<float>(operands[k + 2]), static_cast<float>(operands[k + 3]),
                               static_cast<float>(operands[k + 4]), static_cast<float>(operands[k + 5]) };
            ctm = fz_concat(m, ctm);  // reader semantics: CTM' = cm x CTM (cm applies first)
        } else if (word == "q") {
            stack.push_back(ctm);
        } else if (word == "Q") {
            if (!stack.empty()) {
                ctm = stack.back();
                stack.pop_back();
            }
        } else if (word == "BI") {
            // Inline image: skip key/value pairs to ID, then the data up to EI.
            bool idFound = false;
            while (i < n) {
                skipSpace();
                if (i >= n)
                    break;
                const uint8_t wc = d[i];
                if (wc == '(') {
                    skipPdfString(d, n, i);
                    continue;
                }
                if (wc == '<') {
                    ++i;
                    while (i < n && d[i] != '>')
                        ++i;
                    if (i < n)
                        ++i;
                    continue;
                }
                if (wc == '[' || wc == ']') {
                    ++i;
                    continue;
                }
                const size_t ws = i;
                while (i < n && !isPdfSpace(d[i]) && !isPdfDelim(d[i]))
                    ++i;
                if (i == ws) {
                    ++i;
                    continue;
                }
                if (i - ws == 2 && d[ws] == 'I' && d[ws + 1] == 'D') {
                    idFound = true;
                    break;
                }
            }
            if (idFound) {
                if (i < n && isPdfSpace(d[i]))
                    ++i;  // the single whitespace delimiter after ID
                while (i + 1 < n) {
                    if (d[i] == 'E' && d[i + 1] == 'I' &&
                        (i == 0 || isPdfSpace(d[i - 1])) &&
                        (i + 2 >= n || isPdfSpace(d[i + 2]) || isPdfDelim(d[i + 2]))) {
                        i += 2;
                        break;
                    }
                    ++i;
                }
            }
        }
        operands.clear();
    }
    return ctm;
}

// The CTM in effect at the end of the page's existing contents (identity when there are none).
inline fz_matrix leftoverCtm(fz_context* ctx, pdf_obj* pageObj)
{
    std::vector<uint8_t> bytes;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* contents = pdf_dict_get(c, pageObj, PDF_NAME(Contents));
        if (!contents)
            return;
        pdf_obj* resolved = pdf_resolve_indirect(c, contents);
        std::vector<pdf_obj*> parts;
        if (pdf_is_array(c, resolved)) {
            const int count = pdf_array_len(c, resolved);
            for (int k = 0; k < count; ++k)
                parts.push_back(pdf_array_get(c, resolved, k));
        } else {
            parts.push_back(contents);
        }
        for (pdf_obj* part : parts) {
            fz_buffer* buf = nullptr;
            fz_var(buf);
            fz_try(c) {
                buf = pdf_load_stream(c, part);
                if (buf)
                    bytes.insert(bytes.end(), buf->data, buf->data + buf->len);
            }
            fz_always(c) {
                if (buf)
                    fz_drop_buffer(c, buf);
            }
            fz_catch(c) { fz_rethrow(c); }
        }
    });
    return trackLeftoverCtm(bytes);
}

// Records drawing operations for one page and attaches them as a content stream carrying
// `marker` (e.g. "PDFBIN-HF"). `draw(dev)` runs inside MuPDF error guards per call.
inline void recordOnPage(fz_context* ctx, pdf_document* doc, int pageIndex, bool prepend, const char* marker,
                         const std::function<void(fz_context*, fz_device*)>& draw)
{
    pdf_obj* pageObj = nullptr;
    guarded(ctx, [&](fz_context* c) { pageObj = pdf_lookup_page_obj(c, doc, pageIndex); });
    if (!pageObj)
        fail("page not found");
    pdf_obj* ownResObj = pageOwnResources(ctx, doc, pageObj);
    ObjRef ownRes = organize::resolveObj(ctx, ownResObj ? ownResObj : pageObj);
    // Fresh resources + contents for the recording device.
    pdf_obj* freshRaw = nullptr;
    guarded(ctx, [&](fz_context* c) { freshRaw = pdf_new_dict(c, doc, 0); });
    ObjRef fresh(ctx, freshRaw);
    fz_buffer* bufRaw = nullptr;
    guarded(ctx, [&](fz_context* c) { bufRaw = fz_new_buffer(c, 256); });
    mupdf::Owner<fz_buffer, fz_drop_buffer> contents(ctx, bufRaw);
    // Page transform: pdf_page_transform_box maps fitz (displayed, y down) coordinates to
    // PDF user space, which is exactly the recording device's topctm (it is emitted as the
    // stream's first `cm`, so drawing coordinates are in displayed page points).
    pdf_page* pageRaw = loadPageRaw(ctx, doc, pageIndex);
    mupdf::PageRef page(ctx, &pageRaw->super);
    fz_rect box = fz_empty_rect;
    fz_matrix ctm = fz_identity;
    guarded(ctx, [&](fz_context* c) { pdf_page_transform_box(c, pageRaw, &box, &ctm, FZ_CROP_BOX); });
    fz_device* devRaw = nullptr;
    guarded(ctx, [&](fz_context* c) { devRaw = pdf_new_pdf_device(c, doc, ctm, fresh.get(), contents.get()); });
    mupdf::Owner<fz_device, fz_drop_device> dev(ctx, devRaw);
    draw(ctx, dev.get());
    guarded(ctx, [&](fz_context* c) { fz_close_device(c, dev.get()); });
    dev.reset();
    // Unique prefix for this stamp's resource names.
    static int stampCounter = 0;
    const std::string prefix = "PB" + std::to_string(++stampCounter);
    const std::string renamed = renameResourceRefs(contents->data, contents->len, prefix);
    std::string marked;
    if (marker && marker[0]) {
        marked = "%";
        marked += marker;
        marked += "\n";
    }
    // Isolate the stamp in q/Q so it cannot disturb (or be disturbed by) the state around it.
    marked += "q\n";
    if (!prepend) {
        // The recording device assumes a fresh identity CTM, but content streams run as one:
        // whatever CTM the existing contents leave behind is still in effect. Cancel it with
        // its inverse so the device's own first `cm` applies exactly as recorded.
        const fz_matrix left = leftoverCtm(ctx, pageObj);
        const float det = left.a * left.d - left.b * left.c;
        const bool identity = left.a == 1.0f && left.b == 0.0f && left.c == 0.0f && left.d == 1.0f &&
                              left.e == 0.0f && left.f == 0.0f;
        if (!identity && std::fabs(det) > 1e-12f) {
            const fz_matrix inv = fz_invert_matrix(left);
            char line[160];
            std::snprintf(line, sizeof line, "%.9g %.9g %.9g %.9g %.9g %.9g cm\n",
                          static_cast<double>(inv.a), static_cast<double>(inv.b), static_cast<double>(inv.c),
                          static_cast<double>(inv.d), static_cast<double>(inv.e), static_cast<double>(inv.f));
            marked += line;
        }
    }
    marked += renamed;
    if (!marked.empty() && marked.back() != '\n')
        marked += "\n";
    marked += "Q\n";
    mergeResources(ctx, doc, ownRes.get(), fresh.get(), prefix);
    attachContentStream(ctx, doc, pageObj, reinterpret_cast<const uint8_t*>(marked.data()), marked.size(), prepend);
}

// Removes every content stream on every page whose decoded text contains `marker`
// (PDFbin's own stamps). Returns streams removed.
inline int removeMarkedContent(fz_context* ctx, pdf_document* doc, const char* marker)
{
    int removed = 0;
    const int count = [&] {
        int n = 0;
        guarded(ctx, [&](fz_context* c) { n = pdf_count_pages(c, doc); });
        return n;
    }();
    for (int p = 0; p < count; ++p) {
        pdf_obj* pageObj = nullptr;
        guarded(ctx, [&](fz_context* c) { pageObj = pdf_lookup_page_obj(c, doc, p); });
        if (!pageObj)
            continue;
        // Collect the stream references of /Contents.
        std::vector<pdf_obj*> parts;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* contents = pdf_dict_get(c, pageObj, PDF_NAME(Contents));
            if (!contents)
                return;
            pdf_obj* list = pdf_resolve_indirect(c, contents);
            if (pdf_is_array(c, list)) {
                const int n = pdf_array_len(c, list);
                for (int i = 0; i < n; ++i)
                    parts.push_back(pdf_array_get(c, list, i));
            } else {
                parts.push_back(contents);
            }
        });
        std::vector<pdf_obj*> keep;
        for (pdf_obj* part : parts) {
            bool mine = false;
            guarded(ctx, [&](fz_context* c) {
                fz_buffer* buf = nullptr;
                fz_var(buf);
                fz_try(c) {
                    buf = pdf_load_stream(c, part);
                    if (buf && buf->data && buf->len >= std::strlen(marker) &&
                        std::string(reinterpret_cast<const char*>(buf->data), buf->len).find(marker) != std::string::npos)
                        mine = true;
                }
                fz_always(c) { fz_drop_buffer(c, buf); }
                fz_catch(c) {
                }
            });
            if (mine)
                ++removed;
            else
                keep.push_back(part);
        }
        if (static_cast<int>(keep.size()) != static_cast<int>(parts.size())) {
            guarded(ctx, [&](fz_context* c) {
                if (keep.empty()) {
                    pdf_dict_del(c, pageObj, PDF_NAME(Contents));
                } else if (keep.size() == 1) {
                    pdf_dict_put(c, pageObj, PDF_NAME(Contents), keep[0]);
                } else {
                    pdf_obj* arr = pdf_new_array(c, doc, static_cast<int>(keep.size()));
                    for (pdf_obj* k : keep)
                        pdf_array_push(c, arr, k);
                    pdf_dict_put_drop(c, pageObj, PDF_NAME(Contents), arr);
                }
            });
        }
    }
    return removed;
}

} // namespace pdfbin::pagewrite
