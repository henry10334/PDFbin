#include "engine/impl.h"
#include <mupdf/fitz/write-pixmap.h>
#include "util.h"
#include <ctime>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>
#include <set>

namespace pdfbin {

using mupdf::Context;
using mupdf::DocumentRef;
using mupdf::Error;
using mupdf::guarded;
using mupdf::guardedIgnore;
using mupdf::PageRef;
using mupdf::STextRef;
using mupdf::LinkRef;
using mupdf::PixmapRef;
using mupdf::DeviceRef;

Document::Document() : m_impl(std::make_unique<Impl>()) {}
Document::~Document() = default;

bool Document::isOpen() const noexcept
{
    return m_impl && m_impl->doc;
}

// MuPDF contexts are heavy (font cache, store). One per process is enough; destruction happens
// at process exit, after the UI is gone.
Context& sharedContext()
{
    static Context ctx;
    return ctx;
}

namespace {

void tintForNight(PageBitmap& bitmap);

} // namespace

// Enables MuPDF's undo journal (pdfcraft `Editor`: every edit is one titled undo step); must
// precede any change to the document, as a change outside an operation is refused.
void enableJournal(Document::Impl& impl)
{
    mupdf::guarded(impl.ctx->get(), [&](fz_context* c) { pdf_enable_journal(c, pdfOf(impl.doc.get())); });
}

void applyEngineOptions(const EngineOptions& options)
{
    Context& ctx = sharedContext();
    guarded(ctx.get(), [&](fz_context* c) {
        fz_set_graphics_aa_level(c, std::clamp(options.graphicsAA, 0, 8));
        fz_set_text_aa_level(c, options.textAA > 0 ? 8 : 0);
        if (options.colourManagement)
            fz_enable_icc(c);
        else
            fz_disable_icc(c);
        // Replaces the context's store (drops the old one, evicting everything it held).
        fz_new_store_context(c, std::max<size_t>(32, options.cacheMiB) * 1024 * 1024);
    });
}

const std::wstring& Document::path() const noexcept
{
    return m_impl->path;
}

// Opens a document MuPDF already loaded (`handle` is kept): the shared context, an empty history,
// the journal enabled. The caller sets the path, the password and the unsaved marker.
void Document::adopt(void* handle, bool unsaved)
{
    close();
    Context& ctx = sharedContext();
    m_impl->ctx = &ctx;
    m_impl->doc = DocumentRef(ctx.get(), static_cast<fz_document*>(handle));
    m_impl->savedPosition = 0;
    m_impl->unsavedFile = unsaved;
    enableJournal(*m_impl);
}

namespace {

// A read-only stream over the document's file that keeps the file replaceable while the document
// is open: the handle shares deletion (the C runtime's fopen, which MuPDF's fz_open_file uses,
// never asks for FILE_SHARE_DELETE, and Windows then refuses to rename a saved file over the open
// one), and after a replace it still reads the original bytes - what an incremental save copies
// in front (pdfcraft `editor.saved`), and what the xref's offsets refer to.
struct SharedFile {
    HANDLE handle = INVALID_HANDLE_VALUE;
    unsigned char buffer[64 * 1024];
};

int nextSharedFile(fz_context* ctx, fz_stream* stm, size_t)
{
    SharedFile* state = static_cast<SharedFile*>(stm->state);
    DWORD n = 0;
    if (!ReadFile(state->handle, state->buffer, sizeof state->buffer, &n, nullptr))
        fz_throw(ctx, FZ_ERROR_SYSTEM, "read error (Windows error %lu)", static_cast<unsigned long>(GetLastError()));
    stm->rp = state->buffer;
    stm->wp = state->buffer + n;
    stm->pos += static_cast<int64_t>(n);
    if (n == 0)
        return EOF;
    return *stm->rp++;
}

void seekSharedFile(fz_context* ctx, fz_stream* stm, int64_t offset, int whence)
{
    SharedFile* state = static_cast<SharedFile*>(stm->state);
    LARGE_INTEGER off, pos;
    off.QuadPart = offset;
    pos.QuadPart = 0;
    // SEEK_SET / SEEK_CUR / SEEK_END are FILE_BEGIN / FILE_CURRENT / FILE_END.
    if (!SetFilePointerEx(state->handle, off, &pos, static_cast<DWORD>(whence)))
        fz_throw(ctx, FZ_ERROR_SYSTEM, "cannot seek (Windows error %lu)", static_cast<unsigned long>(GetLastError()));
    stm->pos = pos.QuadPart;
    stm->rp = state->buffer;
    stm->wp = state->buffer;
}

void dropSharedFile(fz_context* ctx, void* state_)
{
    (void)ctx;
    SharedFile* state = static_cast<SharedFile*>(state_);
    if (state->handle != INVALID_HANDLE_VALUE)
        CloseHandle(state->handle);
    delete state;
}

// The file at `path` as a stream (the caller drops it): "cannot open file '...'" when missing.
fz_stream* openSharedFile(fz_context* ctx, const std::wstring& path)
{
    const std::string utf8 = util::wideToUtf8(path);
    const HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD why = GetLastError();
        if (why == ERROR_FILE_NOT_FOUND || why == ERROR_PATH_NOT_FOUND)
            fz_throw(ctx, FZ_ERROR_SYSTEM, "cannot open file '%s': no such file", utf8.c_str());
        if (why == ERROR_ACCESS_DENIED)
            fz_throw(ctx, FZ_ERROR_SYSTEM, "cannot open file '%s': permission denied", utf8.c_str());
        fz_throw(ctx, FZ_ERROR_SYSTEM, "cannot open file '%s': Windows error %lu", utf8.c_str(), static_cast<unsigned long>(why));
    }
    SharedFile* state = new SharedFile();
    state->handle = handle;
    fz_stream* stm = nullptr;
    fz_try(ctx)
        stm = fz_new_stream(ctx, state, nextSharedFile, dropSharedFile);
    fz_catch(ctx)
    {
        delete state;
        fz_rethrow(ctx);
    }
    stm->seek = seekSharedFile;
    return stm;
}

} // namespace

void Document::open(const std::wstring& path)
{
    close();
    Context& ctx = sharedContext();
    fz_stream* raw = nullptr;
    guarded(ctx.get(), [&](fz_context* c) { raw = openSharedFile(c, path); });
    mupdf::StreamRef stream(ctx.get(), raw);
    fz_document* handle = nullptr;
    guarded(ctx.get(), [&](fz_context* c) { handle = fz_open_document_with_stream(c, "pdf", raw); });
    adopt(static_cast<void*>(handle), false);
    m_impl->path = path;
}

void Document::openBytes(const std::vector<uint8_t>& bytes, const std::string& password)
{
    close();
    Context& ctx = sharedContext();
    // MuPDF copies nothing: the buffer owns a copy of the bytes for the document's life.
    fz_buffer* buf = nullptr;
    guarded(ctx.get(), [&](fz_context* c) { buf = fz_new_buffer_from_copied_data(c, bytes.data(), bytes.size()); });
    mupdf::Owner<fz_buffer, fz_drop_buffer> keep(ctx.get(), buf);
    fz_stream* stm = nullptr;
    guarded(ctx.get(), [&](fz_context* c) { stm = fz_open_buffer(c, buf); });
    mupdf::StreamRef stream(ctx.get(), stm);
    fz_document* handle = nullptr;
    guarded(ctx.get(), [&](fz_context* c) { handle = fz_open_document_with_stream(c, "pdf", stm); });
    adopt(static_cast<void*>(handle), true);
    m_impl->password = password;
    m_impl->filePassword = password;
    if (needsPassword() && !password.empty())
        unlock(password);
}

void Document::close() noexcept
{
    m_impl->doc.reset();
    m_impl->path.clear();
    m_impl->textCache.clear();
    m_impl->savedPosition = 0;
    m_impl->unsavedFile = false;
    m_impl->password.clear();
    m_impl->filePassword.clear();
    m_impl->authenticated = false;
    m_impl->protectionSteps.clear();
}

bool Document::needsPassword() const
{
    if (!isOpen() || m_impl->authenticated)
        return false;
    int needed = 0;
    guarded(m_impl->ctx->get(), [&](fz_context* c) { needed = fz_needs_password(c, m_impl->doc.get()); });
    return needed != 0;
}

PasswordResult Document::unlock(const std::string& password)
{
    if (!isOpen())
        return PasswordResult::NotNeeded;
    if (!needsPassword()) {
        // Open already (no open password, or opened with it): the permissions (owner) password
        // may still lift the restrictions (pdfcraft `unlock`); an unencrypted document or one
        // opened as owner needs nothing.
        const Protection p = protection();
        if (!p.encrypted || p.ownerUnlocked)
            return PasswordResult::NotNeeded;
        const char* raw = password.c_str();
        int access = 0;
        guarded(m_impl->ctx->get(), [&](fz_context* c) { access = fz_authenticate_password(c, m_impl->doc.get(), raw); });
        if (!(access & 4))
            return PasswordResult::Wrong;
        m_impl->password = password;
        m_impl->filePassword = password;
        m_impl->authenticated = true;
        return PasswordResult::Ok;
    }
    const char* raw = password.c_str();
    int ok = 0;
    guarded(m_impl->ctx->get(), [&](fz_context* c) { ok = fz_authenticate_password(c, m_impl->doc.get(), raw); });
    if (ok) {
        m_impl->password = password;
        m_impl->filePassword = password;
        m_impl->authenticated = true;
    }
    return ok ? PasswordResult::Ok : PasswordResult::Wrong;
}

const std::string& Document::password() const noexcept
{
    return m_impl->password;
}

int Document::pageCount() const
{
    if (!isOpen())
        return 0;
    int count = 0;
    guarded(m_impl->ctx->get(), [&](fz_context* c) { count = fz_count_pages(c, m_impl->doc.get()); });
    return count;
}

PageRect Document::pageBounds(int pageIndex) const
{
    if (!isOpen())
        return {};
    fz_context* ctx = m_impl->ctx->get();
    fz_document* doc = m_impl->doc.get();
    const int index = pageIndex;
    fz_page* pageRaw = nullptr;
    guarded(ctx, [&](fz_context* c) { pageRaw = fz_load_page(c, doc, index); });
    PageRef page(ctx, pageRaw);
    fz_rect r = { 0, 0, 0, 0 };
    guarded(ctx, [&](fz_context* c) { r = fz_bound_page(c, page.get()); });
    return PageRect{ r.x0, r.y0, r.x1, r.y1 };
}

std::string Document::metadata(const char* key) const
{
    if (!isOpen())
        return {};
    char buf[1024] = {};
    guarded(m_impl->ctx->get(), [&](fz_context* c) { fz_lookup_metadata(c, m_impl->doc.get(), key, buf, sizeof buf); });
    return std::string(buf);
}

std::vector<PageTransitionInfo> Document::transitions()
{
    std::vector<PageTransitionInfo> out;
    if (!isOpen()) return out;
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        pdf_document* docRaw = pdfOf(m_impl->doc.get());
        const int count = pdf_count_pages(c, docRaw);
        auto resolve = [&](pdf_obj* o) { return o ? pdf_resolve_indirect(c, o) : nullptr; };
        auto nameOf = [&](pdf_obj* dict, const char* key, std::string& into) {
            pdf_obj* v = resolve(pdf_dict_gets(c, dict, key));
            if (v && pdf_is_name(c, v)) into = pdf_to_name(c, v);
        };
        auto realOf = [&](pdf_obj* dict, const char* key, float& value) {
            pdf_obj* v = resolve(pdf_dict_gets(c, dict, key));
            if (v && (pdf_is_int(c, v) || pdf_is_real(c, v)))
                value = static_cast<float>(pdf_to_real(c, v));
        };
        for (int i = 0; i < count; ++i) {
            pdf_obj* pageObj = resolve(pdf_lookup_page_obj(c, docRaw, i));
            if (!pageObj) continue;
            float dur = -1.0f;
            realOf(pageObj, "Dur", dur);
            const bool hasDur = dur >= 0.0f;
            pdf_obj* trans = resolve(pdf_dict_gets(c, pageObj, "Trans"));
            const bool hasTrans = trans && pdf_is_dict(c, trans);
            if (!hasTrans && !hasDur) continue;
            PageTransitionInfo t;
            t.page = i;
            t.hasDisplay = hasDur;
            t.display = hasDur ? std::min(dur, 86400.0f) : 0.0f;
            if (hasTrans) {
                nameOf(trans, "S", t.style);
                float d = 1.0f;
                realOf(trans, "D", d);
                t.duration = (d >= 0.0f && d < 1e30f) ? d : 1.0f;
                std::string dm;
                nameOf(trans, "Dm", dm);
                t.horizontal = dm != "V";
                std::string m;
                nameOf(trans, "M", m);
                t.inward = m != "O";
                t.direction = 0;
                pdf_obj* di = resolve(pdf_dict_gets(c, trans, "Di"));
                if (di && pdf_is_name(c, di)) {
                    if (std::string(pdf_to_name(c, di)) == "None") t.direction = -1;
                } else if (di && (pdf_is_int(c, di) || pdf_is_real(c, di))) {
                    const int dv = static_cast<int>(pdf_to_real(c, di));
                    t.direction = (dv == 90 || dv == 180 || dv == 270 || dv == 315) ? dv : 0;
                }
                float ss = 1.0f;
                realOf(trans, "SS", ss);
                t.scale = ss > 0.0f ? ss : 1.0f;
            }
            out.push_back(t);
        }
    });
    return out;
}

PageBitmap Document::renderPage(int pageIndex, double pixelsPerPoint, bool nightMode) const
{
    if (!isOpen())
        return {};
    fz_context* ctx = m_impl->ctx->get();
    fz_document* doc = m_impl->doc.get();
    const int index = pageIndex;
    fz_page* pageRaw = nullptr;
    guarded(ctx, [&](fz_context* c) { pageRaw = fz_load_page(c, doc, index); });
    PageRef page(ctx, pageRaw);

    // Page space (as displayed: rotated, cropped, origin top-left, y down) -> pixels.
    const fz_matrix ctm = fz_scale(static_cast<float>(pixelsPerPoint), static_cast<float>(pixelsPerPoint));
    fz_pixmap* pixRaw = nullptr;
    guarded(ctx, [&](fz_context* c) {
        // fz_device_bgr + alpha = 1: a 4-channel pixmap in B,G,R,A order with a transparent
        // background - exactly Direct2D's B8G8R8A8_UNORM. MuPDF keeps pixmaps premultiplied,
        // which is what Direct2D expects too.
        pixRaw = fz_new_pixmap_from_page(c, page.get(), ctm, fz_device_bgr(c), 1);
    });
    PixmapRef pix(ctx, pixRaw);

    PageBitmap bitmap;
    bitmap.width = pix->w;
    bitmap.height = pix->h;
    bitmap.stride = static_cast<int>(pix->stride);   // ptrdiff_t in MuPDF >= 1.24
    bitmap.pixels.assign(pix->samples, pix->samples + static_cast<size_t>(pix->stride) * pix->h);
    if (nightMode)
        tintForNight(bitmap);
    return bitmap;
}

PageBitmap Document::renderRegion(int pageIndex, const PageRect& rect, double pixelsPerPoint, bool nightMode) const
{
    if (!isOpen() || pixelsPerPoint <= 0 || rect.width() <= 0 || rect.height() <= 0)
        return {};
    fz_context* ctx = m_impl->ctx->get();
    fz_document* doc = m_impl->doc.get();
    fz_page* pageRaw = nullptr;
    guarded(ctx, [&](fz_context* c) { pageRaw = fz_load_page(c, doc, pageIndex); });
    PageRef page(ctx, pageRaw);

    // The same recipe as MuPDF's fz_new_pixmap_from_page, clipped to the region: the pixmap
    // bbox is the region in device pixels, the draw device carries the page scale, and
    // fz_run_page (contents + annotations + widgets, exactly like renderPage) rasterises
    // into it — the device clips, so only this region is drawn.
    const fz_matrix ctm = fz_scale(static_cast<float>(pixelsPerPoint), static_cast<float>(pixelsPerPoint));
    const fz_irect bbox = fz_round_rect(fz_transform_rect(fz_rect{ rect.x0, rect.y0, rect.x1, rect.y1 }, ctm));
    const int pixW = bbox.x1 - bbox.x0, pixH = bbox.y1 - bbox.y0;
    if (pixW <= 0 || pixH <= 0 || pixW > 65536 || pixH > 65536)
        return {};
    fz_pixmap* pixRaw = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pixRaw = fz_new_pixmap_with_bbox(c, fz_device_bgr(c), bbox, nullptr, 1);
    });
    PixmapRef pix(ctx, pixRaw);
    guarded(ctx, [&](fz_context* c) {
        DeviceRef dev(c, fz_new_draw_device(c, ctm, pix.get()));
        fz_clear_pixmap(c, pix.get());
        fz_run_page(c, page.get(), dev.get(), fz_identity, nullptr);
        fz_close_device(c, dev.get());
    });
    PageBitmap bitmap;
    bitmap.width = pix->w;
    bitmap.height = pix->h;
    bitmap.stride = static_cast<int>(pix->stride);   // ptrdiff_t in MuPDF >= 1.24
    bitmap.pixels.assign(pix->samples, pix->samples + static_cast<size_t>(pix->stride) * pix->h);
    if (nightMode)
        tintForNight(bitmap);
    return bitmap;
}

PageBitmap Document::renderPageCmyk(int pageIndex, double pixelsPerPoint) const
{
    // The renderRegion recipe in a CMYK pixmap (the print-readiness ink check,
    // build 49): samples are C, M, Y, K ink amounts at the pixmap's stride
    // (no alpha plane), unlike the BGR renders elsewhere.
    if (!isOpen() || pixelsPerPoint <= 0)
        return {};
    fz_context* ctx = m_impl->ctx->get();
    fz_document* doc = m_impl->doc.get();
    fz_page* pageRaw = nullptr;
    guarded(ctx, [&](fz_context* c) { pageRaw = fz_load_page(c, doc, pageIndex); });
    PageRef page(ctx, pageRaw);
    const PageRect bounds = pageBounds(pageIndex);
    if (bounds.width() <= 0 || bounds.height() <= 0)
        return {};
    const fz_matrix ctm = fz_scale(static_cast<float>(pixelsPerPoint), static_cast<float>(pixelsPerPoint));
    const fz_irect bbox = fz_round_rect(fz_transform_rect(fz_rect{ bounds.x0, bounds.y0, bounds.x1, bounds.y1 }, ctm));
    const int pixW = bbox.x1 - bbox.x0, pixH = bbox.y1 - bbox.y0;
    if (pixW <= 0 || pixH <= 0 || pixW > 65536 || pixH > 65536)
        return {};
    fz_pixmap* pixRaw = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pixRaw = fz_new_pixmap_with_bbox(c, fz_device_cmyk(c), bbox, nullptr, 0);
    });
    PixmapRef pix(ctx, pixRaw);
    guarded(ctx, [&](fz_context* c) {
        DeviceRef dev(c, fz_new_draw_device(c, ctm, pix.get()));
        fz_clear_pixmap(c, pix.get());
        fz_run_page(c, page.get(), dev.get(), fz_identity, nullptr);
        fz_close_device(c, dev.get());
    });
    PageBitmap bitmap;
    bitmap.width = pix->w;
    bitmap.height = pix->h;
    bitmap.stride = static_cast<int>(pix->stride);
    bitmap.pixels.assign(pix->samples, pix->samples + static_cast<size_t>(pix->stride) * pix->h);
    return bitmap;
}

// Encodes a PageBitmap (premultiplied B,G,R,A - see renderPage) as PNG bytes. The pixmap
// borrows the bitmap's samples, which outlive the call.
std::vector<uint8_t> Document::encodePng(const PageBitmap& bitmap)
{
    if (bitmap.empty() || bitmap.stride <= 0 ||
        bitmap.pixels.size() < static_cast<size_t>(bitmap.stride) * static_cast<size_t>(bitmap.height))
        return {};
    fz_context* ctx = sharedContext().get();
    fz_pixmap* pixRaw = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pixRaw = fz_new_pixmap_with_data(c, fz_device_bgr(c), bitmap.width, bitmap.height, nullptr, 1,
                                         bitmap.stride, const_cast<unsigned char*>(bitmap.pixels.data()));
    });
    PixmapRef pix(ctx, pixRaw);
    fz_buffer* bufRaw = nullptr;
    guarded(ctx, [&](fz_context* c) {
        bufRaw = fz_new_buffer_from_pixmap_as_png(c, pix.get(), fz_default_color_params);
    });
    mupdf::Owner<fz_buffer, fz_drop_buffer> buf(ctx, bufRaw);
    return std::vector<uint8_t>(buf->data, buf->data + buf->len);
}

std::optional<std::array<float, 4>> Document::inkBounds(int pageIndex, double pixelsPerPoint) const
{
    if (!isOpen() || !(pixelsPerPoint > 0.0))
        return std::nullopt;
    fz_context* ctx = m_impl->ctx->get();
    fz_document* doc = m_impl->doc.get();
    fz_page* pageRaw = nullptr;
    guarded(ctx, [&](fz_context* c) { pageRaw = fz_load_page(c, doc, pageIndex); });
    PageRef page(ctx, pageRaw);
    const float s = static_cast<float>(pixelsPerPoint);
    fz_pixmap* pixRaw = nullptr;
    guarded(ctx, [&](fz_context* c) { pixRaw = fz_new_pixmap_from_page(c, page.get(), fz_scale(s, s), fz_device_bgr(c), 1); });
    PixmapRef pix(ctx, pixRaw);
    const int w = pix->w, h = pix->h;
    const int n = pix->n;                     // 4: B, G, R, A premultiplied over a transparent ground
    if (w <= 0 || h <= 0 || n < 4)
        return std::nullopt;
    // A drawn pixel: more than a trace of alpha, and not near white (a white page rectangle a
    // document paints is not ink).
    const auto ink = [n](const uint8_t* p) { return p[3] > 16 && (p[0] < 240 || p[1] < 240 || p[2] < 240); };
    int x0 = w, y0 = h, x1 = 0, y1 = 0;
    const uint8_t* row = pix->samples;
    for (int y = 0; y < h; ++y, row += pix->stride) {
        const uint8_t* p = row;
        for (int x = 0; x < w; ++x, p += n) {
            if (!ink(p))
                continue;
            x0 = std::min(x0, x);
            x1 = std::max(x1, x + 1);
            y0 = std::min(y0, y);
            y1 = std::max(y1, y + 1);
        }
    }
    if (!(x1 > x0 && y1 > y0))
        return std::nullopt;
    return std::array<float, 4>{ static_cast<float>(x0) / w, static_cast<float>(y0) / h,
                                 static_cast<float>(x1) / w, static_cast<float>(y1) / h };
}

namespace {

// Night mode: luminance-based tint that keeps premultiplication intact. Black becomes light
// (0xD8D8D8), white becomes dark (0x1F1F1F); fully transparent pixels are left alone.
void tintForNight(PageBitmap& bitmap)
{
    constexpr float kLight = 0xD8, kDark = 0x1F;
    uint8_t* row = bitmap.pixels.data();
    for (int y = 0; y < bitmap.height; ++y, row += bitmap.stride) {
        uint8_t* p = row;
        for (int x = 0; x < bitmap.width; ++x, p += 4) {
            const float a = p[3];
            if (a == 0.0f)
                continue;
            // Unpremultiply, average to luminance, map, premultiply again.
            const float lum = (p[0] + p[1] + p[2]) / (3.0f * a) * 255.0f;
            const float out = kLight + (kDark - kLight) * (lum / 255.0f);
            const uint8_t v = static_cast<uint8_t>(out * a / 255.0f + 0.5f);
            p[0] = p[1] = p[2] = v;
        }
    }
}

} // namespace

std::string Document::pageLabel(int pageIndex) const
{
    if (!isOpen())
        return {};
    char buf[64] = {};
    guarded(m_impl->ctx->get(), [&](fz_context* c) { pdf_page_label(c, pdfOf(m_impl->doc.get()), pageIndex, buf, sizeof buf); });
    return std::string(buf);
}

int Document::pageRotation(int pageIndex) const
{
    if (!isOpen())
        return 0;
    int rot = 0;
    pdf_obj* obj = nullptr;
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        obj = pdf_lookup_page_obj(c, pdfOf(m_impl->doc.get()), pageIndex);
        rot = obj ? pdf_dict_get_inheritable_int(c, obj, PDF_NAME(Rotate)) : 0;
    });
    return rot;
}

std::vector<OutlineEntry> Document::outline() const
{
    std::vector<OutlineEntry> out;
    if (!isOpen())
        return out;
    fz_context* ctx = m_impl->ctx->get();
    fz_outline* root = nullptr;
    guarded(ctx, [&](fz_context* c) { root = fz_load_outline(c, m_impl->doc.get()); });
    struct OutlineOwner {                       // built after guarded(): see mupdf_raii.h
        fz_context* ctx; fz_outline* p;
        ~OutlineOwner() { if (p) mupdf::guardedIgnore(ctx, [&](fz_context* c) { fz_drop_outline(c, p); }); }
    } owner{ ctx, root };
    (void)owner;
    std::function<void(fz_outline*, int)> walk = [&](fz_outline* node, int depth) {
        for (fz_outline* n = node; n; n = n->next) {
            OutlineEntry e;
            if (n->title)
                e.title = n->title;
            if (n->uri)
                e.uri = n->uri;
            e.open = n->is_open != 0;
            e.bold = (n->flags & FZ_OUTLINE_FLAG_BOLD) != 0;
            e.italic = (n->flags & FZ_OUTLINE_FLAG_ITALIC) != 0;
            e.depth = depth;
            int number = -1;
            if (!n->uri || !n->uri[0]) {
                guarded(m_impl->ctx->get(), [&](fz_context* c) {
                    number = fz_page_number_from_location(c, m_impl->doc.get(), n->page);
                });
            }
            e.page = number;
            out.push_back(std::move(e));
            if (n->down)
                walk(n->down, depth + 1);
        }
    };
    walk(root, 0);
    return out;
}

std::vector<AnnotationInfo> Document::annotations() const
{
    std::vector<AnnotationInfo> out;
    if (!isOpen())
        return out;
    const int count = pageCount();
    for (int i = 0; i < count; ++i) {
        pdf_page* pageRaw = nullptr;
        guarded(m_impl->ctx->get(), [&](fz_context* c) { pageRaw = pdf_load_page(c, pdfOf(m_impl->doc.get()), i); });
        PageRef page(m_impl->ctx->get(), &pageRaw->super);
        for (pdf_annot* annot = nullptr;;) {
            guarded(m_impl->ctx->get(), [&](fz_context* c) {
                annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pageRaw);
            });
            if (!annot)
                break;
            AnnotationInfo info;
            info.page = i;
            enum pdf_annot_type type = PDF_ANNOT_UNKNOWN;
            guarded(m_impl->ctx->get(), [&](fz_context* c) {
                type = pdf_annot_type(c, annot);
                if (type == PDF_ANNOT_LINK || type == PDF_ANNOT_POPUP || type == PDF_ANNOT_WIDGET)
                    return;      // filtered below
                const char* author = pdf_annot_author(c, annot);
                if (author)
                    info.author = author;
                const char* contents = pdf_annot_contents(c, annot);
                if (contents)
                    info.contents = contents;
                info.open = pdf_annot_is_open(c, annot) != 0;
                info.modified = static_cast<time_t>(pdf_annot_modification_date(c, annot));
                int n = 0;
                float color[4] = { 0, 0, 0, 0 };
                pdf_annot_color(c, annot, &n, color);            // n = 0: none, 1 gray, 3 rgb, 4 cmyk
                if (n >= 3) {
                    info.hasColor = true;
                    info.color[0] = color[0];
                    info.color[1] = color[1];
                    info.color[2] = color[2];
                } else if (n == 1) {
                    info.hasColor = true;
                    info.color[0] = info.color[1] = info.color[2] = color[0];
                }
                info.opacity = pdf_annot_opacity(c, annot);
                fz_rect rect = pdf_bound_annot(c, annot);
                info.x0 = rect.x0; info.y0 = rect.y0; info.x1 = rect.x1; info.y1 = rect.y1;
            });
            switch (type) {
            case PDF_ANNOT_TEXT:          info.type = AnnotationType::Text; break;
            case PDF_ANNOT_LINK:          info.type = AnnotationType::Link; break;
            case PDF_ANNOT_FREE_TEXT:     info.type = AnnotationType::FreeText; break;
            case PDF_ANNOT_LINE:          info.type = AnnotationType::Line; break;
            case PDF_ANNOT_SQUARE:        info.type = AnnotationType::Square; break;
            case PDF_ANNOT_CIRCLE:        info.type = AnnotationType::Circle; break;
            case PDF_ANNOT_POLYGON:       info.type = AnnotationType::Polygon; break;
            case PDF_ANNOT_POLY_LINE:     info.type = AnnotationType::PolyLine; break;
            case PDF_ANNOT_HIGHLIGHT:     info.type = AnnotationType::Highlight; break;
            case PDF_ANNOT_UNDERLINE:     info.type = AnnotationType::Underline; break;
            case PDF_ANNOT_SQUIGGLY:      info.type = AnnotationType::Squiggly; break;
            case PDF_ANNOT_STRIKE_OUT:    info.type = AnnotationType::StrikeOut; break;
            case PDF_ANNOT_REDACT:        info.type = AnnotationType::Redact; break;
            case PDF_ANNOT_STAMP:         info.type = AnnotationType::Stamp; break;
            case PDF_ANNOT_CARET:         info.type = AnnotationType::Caret; break;
            case PDF_ANNOT_INK:           info.type = AnnotationType::Ink; break;
            case PDF_ANNOT_POPUP:         info.type = AnnotationType::Popup; break;
            case PDF_ANNOT_FILE_ATTACHMENT: info.type = AnnotationType::FileAttachment; break;
            case PDF_ANNOT_WIDGET:        info.type = AnnotationType::Widget; break;
            default:                      info.type = AnnotationType::Other; break;
            }
            if (info.type == AnnotationType::Link || info.type == AnnotationType::Popup || info.type == AnnotationType::Widget)
                continue;
            out.push_back(std::move(info));
        }
    }
    return out;
}

std::vector<FieldInfo> Document::fields() const
{
    std::vector<FieldInfo> out;
    if (!isOpen())
        return out;
    // Walk the AcroForm /Fields tree through the page widgets, so each field carries its page.
    const int count = pageCount();
    for (int i = 0; i < count; ++i) {
        pdf_page* pageRaw = nullptr;
        guarded(m_impl->ctx->get(), [&](fz_context* c) { pageRaw = pdf_load_page(c, pdfOf(m_impl->doc.get()), i); });
        PageRef page(m_impl->ctx->get(), &pageRaw->super);
        for (pdf_annot* annot = nullptr;;) {
            guarded(m_impl->ctx->get(), [&](fz_context* c) {
                annot = annot ? pdf_next_annot(c, annot) : pdf_first_annot(c, pageRaw);
            });
            if (!annot)
                break;
            bool isWidget = false;
            guarded(m_impl->ctx->get(), [&](fz_context* c) { isWidget = pdf_annot_type(c, annot) == PDF_ANNOT_WIDGET; });
            if (!isWidget)
                continue;
            FieldInfo f;
            guarded(m_impl->ctx->get(), [&](fz_context* c) {
                pdf_obj* obj = pdf_annot_obj(c, annot);
                char* name = pdf_load_field_name(c, obj);
                if (name) {
                    f.name = name;
                    fz_free(c, name);
                }
                const char* label = pdf_field_label(c, obj);
                if (label)
                    f.label = label;
                const char* type = pdf_field_type_string(c, obj);
                if (type)
                    f.type = type;
                const char* value = pdf_field_value(c, obj);
                if (value)
                    f.value = value;
                f.readOnly = (pdf_field_flags(c, obj) & PDF_FIELD_IS_READ_ONLY) != 0;
            });
            f.page = i;
            out.push_back(std::move(f));
        }
    }
    return out;
}

namespace {

// Mirrors MuPDF's populate_ui (pdf-layer.c): strings in /Order become header rows,
// references to OCGs listed in /OCGs become layer rows (unknown refs are skipped), arrays
// recurse. The result pairs 1:1 with pdf_count_layer_config_ui entries of the default
// configuration, giving each panel row its OCG identity for authoring edits.
void layerUiWalk(fz_context* c, pdf_obj* order, const std::set<int>& ocgNums,
                 std::set<int>& path, std::vector<std::pair<int, int>>& out)
{
    if (!order || !pdf_is_array(c, order))
        return;
    const int len = pdf_array_len(c, order);
    for (int i = 0; i < len; ++i) {
        pdf_obj* item = pdf_array_get(c, order, i);
        if (pdf_is_array(c, item)) {
            const int num = pdf_is_indirect(c, item) ? pdf_to_num(c, item) : 0;
            if (num > 0 && !path.insert(num).second)
                continue;                       // cyclic /Order: MuPDF stops here too
            layerUiWalk(c, pdf_is_indirect(c, item) ? pdf_resolve_indirect(c, item) : item,
                        ocgNums, path, out);
            if (num > 0)
                path.erase(num);
        } else if (pdf_is_string(c, item)) {
            out.push_back({ -1, 0 });
        } else if (pdf_is_indirect(c, item)) {
            const int num = pdf_to_num(c, item);
            if (num > 0 && ocgNums.count(num))
                out.push_back({ num, pdf_to_gen(c, item) });
        }
    }
}

} // namespace

std::vector<LayerInfo> Document::layers() const
{
    std::vector<LayerInfo> out;
    if (!isOpen())
        return out;
    int count = 0;
    guarded(m_impl->ctx->get(), [&](fz_context* c) { count = pdf_count_layer_config_ui(c, pdfOf(m_impl->doc.get())); });
    for (int i = 0; i < count; ++i) {
        LayerInfo l;
        guarded(m_impl->ctx->get(), [&](fz_context* c) {
            pdf_layer_config_ui info;
            pdf_layer_config_ui_info(c, pdfOf(m_impl->doc.get()), i, &info);
            if (info.text)
                l.uiName = info.text;
            l.name = l.uiName;
            l.visible = info.selected != 0;
            l.locked = info.locked != 0;
            l.header = info.type == PDF_LAYER_UI_LABEL;
            l.depth = info.depth;
        });
        out.push_back(std::move(l));
    }
    // Authoring identity per row (see layerUiWalk). Only trusted when the walk and MuPDF's
    // UI agree in length; otherwise rows stay unaddressed (ocgNum -1) and authoring skips them.
    std::vector<std::pair<int, int>> uiOcg;
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        pdf_document* doc = pdfOf(m_impl->doc.get());
        pdf_obj* props = pdf_dict_get(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)), PDF_NAME(OCProperties));
        if (!props)
            return;
        if (pdf_is_indirect(c, props))
            props = pdf_resolve_indirect(c, props);
        if (!pdf_is_dict(c, props))
            return;
        std::set<int> ocgNums;
        pdf_obj* ocgs = pdf_dict_get(c, props, PDF_NAME(OCGs));
        if (ocgs && pdf_is_indirect(c, ocgs))
            ocgs = pdf_resolve_indirect(c, ocgs);
        if (ocgs && pdf_is_array(c, ocgs)) {
            for (int i = 0; i < pdf_array_len(c, ocgs); ++i) {
                pdf_obj* ref = pdf_array_get(c, ocgs, i);
                if (pdf_is_indirect(c, ref))
                    ocgNums.insert(pdf_to_num(c, ref));
            }
        }
        pdf_obj* config = pdf_dict_get(c, props, PDF_NAME(D));
        if (config && pdf_is_indirect(c, config))
            config = pdf_resolve_indirect(c, config);
        if (!config || !pdf_is_dict(c, config))
            return;
        std::set<int> path;
        layerUiWalk(c, pdf_dict_get(c, config, PDF_NAME(Order)), ocgNums, path, uiOcg);
    });
    if (uiOcg.size() == out.size()) {
        for (size_t i = 0; i < out.size(); ++i) {
            out[i].ocgNum = uiOcg[i].first;
            out[i].ocgGen = uiOcg[i].second;
        }
    }
    return out;
}

bool Document::isEncrypted() const
{
    // MuPDF reports the encryption in the "encryption" metadata ("None" when plain).
    const std::string enc = metadata(meta::kEncryption);
    return !enc.empty() && enc != "None";
}

Document::PageLayout Document::pageLayout() const
{
    PageLayout layout = PageLayout::Default;
    if (!isOpen())
        return layout;
    std::string name;
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, pdfOf(m_impl->doc.get())), PDF_NAME(Root));
        pdf_obj* value = root ? pdf_dict_gets(c, root, "PageLayout") : nullptr;   // not in MuPDF's name table
        const char* n = value ? pdf_to_name(c, value) : nullptr;
        if (n)
            name = n;
    });
    if (name == "SinglePage") layout = PageLayout::SinglePage;
    else if (name == "OneColumn") layout = PageLayout::OneColumn;
    else if (name == "TwoPageLeft") layout = PageLayout::TwoPageLeft;
    else if (name == "TwoPageRight") layout = PageLayout::TwoPageRight;
    else if (name == "TwoColumnLeft") layout = PageLayout::TwoColumnLeft;
    else if (name == "TwoColumnRight") layout = PageLayout::TwoColumnRight;
    return layout;
}

bool Document::isTagged() const
{
    if (!isOpen())
        return false;
    int tagged = 0;
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, pdfOf(m_impl->doc.get())), PDF_NAME(Root));
        pdf_obj* markInfo = root ? pdf_dict_gets(c, root, "MarkInfo") : nullptr;   // not in MuPDF's name table
        tagged = markInfo ? pdf_to_bool_default(c, pdf_dict_gets(c, markInfo, "Marked"), 0) : 0;
    });
    return tagged != 0;
}

std::vector<SearchHit> Document::search(int pageIndex, const std::string& needle, bool caseSensitive,
                                        bool wholeWords, int maxHits, bool ignoreDiacritics) const
{
    std::vector<SearchHit> out;
    if (!isOpen() || needle.empty())
        return out;
    pdf_page* pageRaw = nullptr;
    guarded(m_impl->ctx->get(), [&](fz_context* c) { pageRaw = pdf_load_page(c, pdfOf(m_impl->doc.get()), pageIndex); });
    PageRef page(m_impl->ctx->get(), &pageRaw->super);
    const int cap = std::max(16, maxHits);
    std::vector<int> marks(static_cast<size_t>(cap));
    std::vector<fz_quad> quads(static_cast<size_t>(cap));
    fz_search_options options = caseSensitive ? FZ_SEARCH_EXACT : FZ_SEARCH_IGNORE_CASE;
    if (ignoreDiacritics)
        options = static_cast<fz_search_options>(options | FZ_SEARCH_IGNORE_DIACRITICS);
    if (wholeWords) {
        // MuPDF has no whole-word flag: approximate by requiring non-word characters around the
        // needle, which the caller checks against the page text later. Kept for parity of the API.
    }
    int n = 0;
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        n = fz_match_page(c, &pageRaw->super, needle.c_str(), marks.data(), quads.data(), cap, options);
    });
    if (n > cap)
        n = cap;
    for (int i = 0; i < n; ++i) {
        SearchHit h;
        const fz_quad& q = quads[static_cast<size_t>(i)];
        h.x0 = std::min({ q.ul.x, q.ur.x, q.ll.x, q.lr.x });
        h.y0 = std::min({ q.ul.y, q.ur.y, q.ll.y, q.lr.y });
        h.x1 = std::max({ q.ul.x, q.ur.x, q.ll.x, q.lr.x });
        h.y1 = std::max({ q.ul.y, q.ur.y, q.ll.y, q.lr.y });
        h.quads = { q.ul.x, q.ul.y, q.ur.x, q.ur.y, q.lr.x, q.lr.y, q.ll.x, q.ll.y };
        out.push_back(std::move(h));
    }
    (void)wholeWords;
    return out;
}

namespace {

// Appends one Unicode code point to `s` as UTF-8 (invalid values are skipped).
void appendCodepoint(std::string& s, int cp)
{
    if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        return;
    if (cp < 0x80) {
        s += static_cast<char>(cp);
    } else if (cp < 0x800) {
        s += static_cast<char>(0xC0 | (cp >> 6));
        s += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        s += static_cast<char>(0xE0 | (cp >> 12));
        s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        s += static_cast<char>(0xF0 | (cp >> 18));
        s += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

} // namespace

std::vector<TextLine> Document::textLines(int pageIndex) const
{
    std::vector<TextLine> out;
    if (!isOpen())
        return out;
    fz_stext_page* textRaw = nullptr;
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        pdf_page* raw = pdf_load_page(c, pdfOf(m_impl->doc.get()), pageIndex);
        PageRef page(c, &raw->super);
        const fz_stext_options options{};
        textRaw = fz_new_stext_page_from_page(c, &raw->super, &options);
    });
    STextRef text(m_impl->ctx->get(), textRaw);
    for (const fz_stext_block* b = textRaw->first_block; b; b = b->next) {
        if (b->type != FZ_STEXT_BLOCK_TEXT)
            continue;
        for (const fz_stext_line* l = b->u.t.first_line; l; l = l->next) {
            TextLine line;
            line.x0 = l->bbox.x0;
            line.y0 = l->bbox.y0;
            line.x1 = l->bbox.x1;
            line.y1 = l->bbox.y1;
            for (const fz_stext_char* ch = l->first_char; ch; ch = ch->next)
                appendCodepoint(line.text, ch->c);
            if (!line.text.empty())
                out.push_back(std::move(line));
        }
    }
    return out;
}

std::shared_ptr<const text::PageText> Document::textLayer(int pageIndex) const
{
    if (!isOpen())
        return {};
    const auto cached = m_impl->textCache.find(pageIndex);
    if (cached != m_impl->textCache.end())
        return cached->second;
    // No page of the document: no text layer (MuPDF's `fz_load_page` would throw "invalid page
    // number"), so a selection whose end runs past the last page copies what the pages hold.
    if (pageIndex < 0 || pageIndex >= pageCount())
        return {};

    auto layer = std::make_shared<text::PageText>();
    fz_stext_page* textRaw = nullptr;
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        pdf_page* raw = pdf_load_page(c, pdfOf(m_impl->doc.get()), pageIndex);
        PageRef page(c, &raw->super);
        // Default options: MuPDF puts a space where it sees a word gap and decomposes ligatures,
        // so the glyph list carries the word breaks the Select tool needs.
        const fz_stext_options options{};
        textRaw = fz_new_stext_page_from_page(c, &raw->super, &options);
    });
    STextRef text(m_impl->ctx->get(), textRaw);
    uint32_t line = 0;
    bool spaceBefore = false;
    for (const fz_stext_block* b = textRaw->first_block; b; b = b->next) {
        if (b->type != FZ_STEXT_BLOCK_TEXT)
            continue;
        for (const fz_stext_line* l = b->u.t.first_line; l; l = l->next) {
            ++line;
            for (const fz_stext_char* ch = l->first_char; ch; ch = ch->next) {
                const int c = ch->c;
                if (c < 0x21 || c == 0x7f || (c >= 0x80 && c <= 0xa0)) {
                    // Whitespace (and MuPDF's -1 markers): not a glyph, but a word break before
                    // the next one (pdfcraft `space_before`).
                    spaceBefore = true;
                    continue;
                }
                text::TextGlyph g;
                appendCodepoint(g.text, c);
                const fz_rect r = fz_rect_from_quad(ch->quad);
                g.x0 = r.x0;
                g.y0 = r.y0;
                g.x1 = r.x1;
                g.y1 = r.y1;
                // fz_quad is ul, ur, ll, lr; the selection walks the corners as a cycle.
                static const int order[4] = { 0, 1, 3, 2 };
                const fz_point corners[4] = { ch->quad.ul, ch->quad.ur, ch->quad.ll, ch->quad.lr };
                for (int k = 0; k < 4; ++k) {
                    g.qx[k] = corners[order[k]].x;
                    g.qy[k] = corners[order[k]].y;
                }
                const float len = std::sqrt(l->dir.x * l->dir.x + l->dir.y * l->dir.y);
                if (len > 0.0f) {
                    g.dirX = l->dir.x / len;
                    g.dirY = l->dir.y / len;
                }
                layer->glyphs.push_back(std::move(g));
                layer->lineOf.push_back(line);
                layer->spaceBefore.push_back(spaceBefore);
                spaceBefore = false;
            }
        }
    }
    // A selection may wander over many pages; keep the cache bounded (the layer is cheap to rebuild).
    if (m_impl->textCache.size() >= 64)
        m_impl->textCache.clear();
    m_impl->textCache[pageIndex] = layer;
    return layer;
}

std::vector<LinkInfo> Document::links(int pageIndex) const
{
    std::vector<LinkInfo> out;
    if (!isOpen())
        return out;
    fz_link* head = nullptr;
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        pdf_page* raw = pdf_load_page(c, pdfOf(m_impl->doc.get()), pageIndex);
        PageRef page(c, &raw->super);
        head = fz_load_links(c, &raw->super);
    });
    LinkRef list(m_impl->ctx->get(), head);   // owns the whole list
    for (const fz_link* l = head; l; l = l->next) {
        LinkInfo info;
        info.x0 = l->rect.x0;
        info.y0 = l->rect.y0;
        info.x1 = l->rect.x1;
        info.y1 = l->rect.y1;
        if (l->uri && l->uri[0] == '#') {
            // Internal destination ("#page=5&zoom=..." or "#name"): resolve to a page number.
            fz_location loc{ -1, -1 };
            guardedIgnore(m_impl->ctx->get(), [&](fz_context* c) {
                float xp = 0.0f, yp = 0.0f;
                loc = fz_resolve_link(c, m_impl->doc.get(), l->uri, &xp, &yp);
            });
            if (loc.page >= 0)
                info.page = loc.page;
            else
                info.uri = l->uri;          // unresolved named destination: nothing to follow
        } else if (l->uri) {
            info.uri = l->uri;
        }
        out.push_back(std::move(info));
    }
    return out;
}

void Document::setJavaScriptEnabled(bool enabled)
{
    if (!isOpen())
        return;
    pdf_document* pdf = pdfOf(m_impl->doc.get());
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        if (enabled)
            pdf_enable_js(c, pdf);
        else
            pdf_disable_js(c, pdf);
    });
}

} // namespace pdfbin
