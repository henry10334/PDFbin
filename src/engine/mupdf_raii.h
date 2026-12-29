// Thin RAII layer over MuPDF's C API.
//
// MuPDF reports errors with setjmp/longjmp (fz_try / fz_catch). longjmp does not run C++
// destructors, so the discipline is: between fz_try and a possible fz_throw there must be no C++
// object with a non-trivial destructor alive (no std::string, std::vector, std::unique_ptr,
// ComPtr, ...). Every fz_try in PDFbin lives in this header, inside guarded(), whose callback
// only calls MuPDF C functions and stores results in trivially-destructible slots. Build the RAII
// owners *after* guarded() has returned.
#pragma once
// The whole MuPDF C API (fitz + pdf) in one include; PDFbin's engine is the only place
// that includes it, so the shell never sees fz_* names.
#ifdef _MSC_VER
#pragma warning(push)             // MuPDF's own headers are not /W4-clean (C4100 in inline helpers)
#pragma warning(disable : 4100)
#endif
#include <mupdf/pdf.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <stdexcept>
#include <string>
#include <utility>

namespace pdfbin::mupdf {

// A MuPDF error, with the message from the context's error stack.
class Error : public std::runtime_error {
public:
    explicit Error(const std::string& message) : std::runtime_error(message) {}
};

// Runs body(ctx) under fz_try; an fz_throw inside becomes mupdf::Error.
// The body must obey the discipline at the top of this file.
//
// The body may itself call guarded() (an inner helper that throws mupdf::Error, or a MuPDF
// error caught deeper down): a C++ exception leaving the body would otherwise skip fz_catch and
// leave this fz_try frame on the context's error stack, and the next fz_throw would longjmp into
// this dead frame. The try/catch here pops the frame first (fz_do_catch is what fz_catch runs).
template <typename Body>
inline void guarded(fz_context* ctx, Body&& body)
{
    fz_try(ctx) {
        try {
            body(ctx);
        } catch (...) {
            (void)(fz_do_catch)(ctx);   // pop this frame; ctx->error.errcode is set too
            throw;
        }
    }
    fz_always(ctx) {
    }
    fz_catch(ctx) {
        // fz_caught_message returns a pointer into the context's error buffer (1.23+),
        // so copy it before the context is touched again.
        const char* message = fz_caught_message(ctx);
        throw Error(message ? std::string(message) : std::string("MuPDF error"));
    }
}

// Same, but errors are swallowed: for destructor paths where throwing is not an option.
template <typename Body>
inline void guardedIgnore(fz_context* ctx, Body&& body)
{
    fz_try(ctx) {
        try {
            body(ctx);
        } catch (...) {
            (void)(fz_do_catch)(ctx);
        }
    }
    fz_always(ctx) {
    }
    fz_catch(ctx) {
    }
}

// Owns the fz_context. One per process is plenty; see document.cpp.
class Context {
public:
    Context() : m_ctx(fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT))
    {
        if (!m_ctx)
            throw Error("fz_new_context failed (out of memory)");
        guarded(m_ctx, [](fz_context* ctx) { fz_register_document_handlers(ctx); });
    }
    ~Context() { fz_drop_context(m_ctx); }
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&& other) noexcept : m_ctx(std::exchange(other.m_ctx, nullptr)) {}
    Context& operator=(Context&& other) noexcept
    {
        if (this != &other) {
            fz_drop_context(m_ctx);
            m_ctx = std::exchange(other.m_ctx, nullptr);
        }
        return *this;
    }
    fz_context* get() const noexcept { return m_ctx; }

private:
    fz_context* m_ctx = nullptr;
};

// Unique ownership of one MuPDF reference (the caller's reference is taken over).
template <typename T, void (*Drop)(fz_context*, T*)>
class Owner {
public:
    Owner() = default;
    Owner(fz_context* ctx, T* raw) noexcept : m_ctx(ctx), m_ptr(raw) {}
    ~Owner() { reset(); }
    Owner(Owner&& other) noexcept : m_ctx(other.m_ctx), m_ptr(std::exchange(other.m_ptr, nullptr)) {}
    Owner& operator=(Owner&& other) noexcept
    {
        if (this != &other) {
            reset();
            m_ctx = other.m_ctx;
            m_ptr = std::exchange(other.m_ptr, nullptr);
        }
        return *this;
    }
    Owner(const Owner&) = delete;
    Owner& operator=(const Owner&) = delete;

    void reset() noexcept
    {
        if (m_ptr) {
            T* p = m_ptr;
            m_ptr = nullptr;
            guardedIgnore(m_ctx, [p](fz_context* ctx) { Drop(ctx, p); });
        }
    }
    T* get() const noexcept { return m_ptr; }
    T* release() noexcept { return std::exchange(m_ptr, nullptr); }   // the caller owns the reference
    T* operator->() const noexcept { return m_ptr; }
    explicit operator bool() const noexcept { return m_ptr != nullptr; }

private:
    fz_context* m_ctx = nullptr;
    T* m_ptr = nullptr;
};

using DocumentRef = Owner<fz_document, fz_drop_document>;
using PageRef      = Owner<fz_page, fz_drop_page>;
using PixmapRef    = Owner<fz_pixmap, fz_drop_pixmap>;
using DeviceRef    = Owner<fz_device, fz_drop_device>;
using StreamRef    = Owner<fz_stream, fz_drop_stream>;
using STextRef     = Owner<fz_stext_page, fz_drop_stext_page>;
using LinkRef      = Owner<fz_link, fz_drop_link>;

} // namespace pdfbin::mupdf
