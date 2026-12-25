// Document::Impl: the MuPDF handles behind the facade, shared by the engine's translation units
// (document.cpp reads, edit.cpp / graft.cpp / outline_edit.cpp / save.cpp write). Nothing outside
// engine/ includes this header.
#pragma once
#include "engine/document.h"
#include "engine/mupdf_raii.h"
#include <map>
#include <memory>
#include <string>

namespace pdfbin {

// The pdf_document* behind the facade (every PDF-specific call needs it).
inline pdf_document* pdfOf(fz_document* doc) noexcept { return reinterpret_cast<pdf_document*>(doc); }

// One owned pdf_obj reference (MuPDF's "get" functions return borrowed references: pdf_keep_obj
// the value to own it). Build one *after* guarded() has returned: see the discipline in
// mupdf_raii.h.
using ObjRef = mupdf::Owner<pdf_obj, pdf_drop_obj>;

// Calls fn(ctx) under fz_try; fn returns a *new* pdf_obj reference, which the caller owns.
template <typename Fn>
ObjRef obj(fz_context* ctx, Fn&& fn)
{
    pdf_obj* raw = nullptr;
    mupdf::guarded(ctx, [&](fz_context* c) { raw = fn(c); });
    return ObjRef(ctx, raw);
}

struct Document::Impl {
    mupdf::Context* ctx = nullptr;   // shared, not owned
    mupdf::DocumentRef doc;
    std::wstring path;
    std::map<int, std::shared_ptr<const text::PageText>> textCache;   // page -> text layer
    // The edit session (pdfcraft history::Editor over MuPDF's undo journal): the journal position
    // of the file as last opened or saved - the document is dirty when the current position
    // differs from it - and whether the document was never written where it belongs (a new,
    // combined, extracted or recovered document): it stays unsaved until a save, whatever undo
    // brings back.
    int savedPosition = 0;
    bool unsavedFile = false;
    // Operations open on the document (runEdit): an edit begun inside another one (Replace pages
    // deleting its temporary copies) is part of that step - the journal can't be read, and a
    // second operation would only nest, while an operation is open.
    int editNesting = 0;
    // The password the document was opened with ("" = none), kept so saving and recovering
    // reopen the file with the same rights (pdfcraft `Keys`).
    std::string password;
    // The password the file itself needs (pdfcraft's keys before any Protect step; the saved
    // file's after a save): the one `password` goes back to when such a step is undone, and the
    // one Revert reopens the file with.
    std::string filePassword;
    // The document was opened with its password (MuPDF's `pdf_needs_password` tries the empty
    // password, which locks an authenticated document again: not to be asked once past that).
    bool authenticated = false;
    // Protection set in this session (pdfcraft history `Keys`: Edit::Protect and
    // RemoveProtection change no object, so their steps are kept here, keyed by the journal
    // position the step reached, and Undo and Redo move with the journal). The next save writes
    // it, as a full rewrite; `written` once a save did.
    struct ProtectionStep {
        std::optional<Document::ProtectionSettings> protection;
        bool remove = false;
        // What the file needs after the step: the permissions (owner) password when there is
        // one, so a reopen never downgrades the session's rights (pdfcraft `Keys::reopen`).
        std::string password;
        bool written = false;          // a save wrote it: the step's protection is the file's
    };
    std::map<int, ProtectionStep> protectionSteps;
};

} // namespace pdfbin
