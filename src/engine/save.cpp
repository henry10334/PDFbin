// Saving, reverting and protection: pdfcraft engine/src/session/save.rs, protection.rs and the
// crypt crate over MuPDF's writer (pdf-write.c) and the undo journal (pdf-object.c).
//
// pdfcraft keeps every undo step as a snapshot of the file's bytes, so `mark_saved` reopens the
// saved bytes and the history survives as it was. MuPDF's journal is a list of object fragments
// inside the live document, so a save keeps the document as it is: an incremental save appends
// the changed objects to the file as last opened or saved (MuPDF copies the original prefix
// itself), and a full rewrite (a new document, a repaired or redacted file, a changed
// encryption, garbage collection) writes the whole graph. Either way the journal stays valid.
#include "engine/impl.h"
#include "engine/organize.h"
#include "util.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>
#include <random>

namespace pdfbin {

using mupdf::Error;
using mupdf::guarded;
using mupdf::guardedIgnore;
using mupdf::Owner;

namespace {

[[noreturn]] void fail(const std::string& message) { throw Error(message); }

void checkOpen(const Document::Impl& impl)
{
    if (!impl.doc)
        fail("no document is open");
}

// `n` random bytes as hex (the owner password nobody needs, pdfcraft `cx.entropy()`).
std::string randomHex(size_t n)
{
    static const char* digits = "0123456789abcdef";
    std::random_device random;
    std::string out;
    for (size_t i = 0; i < n; ++i) {
        const unsigned b = random();
        out.push_back(digits[b & 15]);
        out.push_back(digits[(b >> 4) & 15]);
    }
    return out;
}

// The journal position of `impl`'s document (0 when none is open).
int undoPosition(const Document::Impl& impl)
{
    if (!impl.doc)
        return 0;
    int steps = 0, position = 0;
    guarded(impl.ctx->get(), [&](fz_context* c) { position = pdf_undoredo_state(c, pdfOf(impl.doc.get()), &steps); });
    return position;
}

// The protection a save keeps: what the session set (pdfcraft `Keys`: Edit::Protect /
// RemoveProtection), which the write applies in the file's place, else the file's own.
void applySessionProtection(pdf_write_options& opts, const Document::Impl& impl)
{
    const Document::Impl::ProtectionStep* step = protectionStepAt(impl, undoPosition(impl));
    if (!step || step->remove) {
        if (step)
            opts.do_encrypt = PDF_ENCRYPT_NONE;
        return;
    }
    const Document::ProtectionSettings& p = *step->protection;
    switch (p.algorithm) {
    case Document::SaveOptions::Encryption::Rc4_40: opts.do_encrypt = PDF_ENCRYPT_RC4_40; break;
    case Document::SaveOptions::Encryption::Rc4_128: opts.do_encrypt = PDF_ENCRYPT_RC4_128; break;
    case Document::SaveOptions::Encryption::Aes_128: opts.do_encrypt = PDF_ENCRYPT_AES_128; break;
    default: opts.do_encrypt = PDF_ENCRYPT_AES_256; break;
    }
    opts.permissions = p.permissionBits();
    // Without a permissions password nothing is restricted, so the owner password is a random
    // one nobody needs.
    const std::string owner = p.permissionsPassword ? *p.permissionsPassword : randomHex(32);
    const std::string user = p.openPassword ? *p.openPassword : std::string();
    std::snprintf(opts.opwd_utf8, sizeof opts.opwd_utf8, "%s", owner.c_str());
    std::snprintf(opts.upwd_utf8, sizeof opts.upwd_utf8, "%s", user.c_str());
}

void writeOptions(pdf_write_options& opts, const Document::SaveOptions& options, const Document::Impl& impl)
{
    opts = pdf_default_write_options;
    opts.do_incremental = options.incremental ? 1 : 0;
    opts.do_garbage = std::clamp(options.garbage, 0, 3);
    opts.do_compress = options.compress ? 1 : 0;
    opts.do_compress_images = options.compress ? 1 : 0;
    opts.do_compress_fonts = options.compress ? 1 : 0;
    opts.do_pretty = options.pretty ? 1 : 0;
    opts.do_ascii = 0;
    opts.do_clean = 0;
    opts.do_sanitize = 0;
    opts.do_appearance = 0;
    opts.do_use_objstms = 0;
    switch (options.encryption) {
    case Document::SaveOptions::Encryption::Keep: opts.do_encrypt = PDF_ENCRYPT_KEEP; break;
    case Document::SaveOptions::Encryption::None: opts.do_encrypt = PDF_ENCRYPT_NONE; break;
    case Document::SaveOptions::Encryption::Rc4_40: opts.do_encrypt = PDF_ENCRYPT_RC4_40; break;
    case Document::SaveOptions::Encryption::Rc4_128: opts.do_encrypt = PDF_ENCRYPT_RC4_128; break;
    case Document::SaveOptions::Encryption::Aes_128: opts.do_encrypt = PDF_ENCRYPT_AES_128; break;
    case Document::SaveOptions::Encryption::Aes_256: opts.do_encrypt = PDF_ENCRYPT_AES_256; break;
    }
    opts.permissions = options.permissions;
    std::snprintf(opts.opwd_utf8, sizeof opts.opwd_utf8, "%s", options.ownerPassword.c_str());
    std::snprintf(opts.upwd_utf8, sizeof opts.upwd_utf8, "%s", options.userPassword.c_str());
    if (options.encryption == Document::SaveOptions::Encryption::Keep)
        applySessionProtection(opts, impl);
}

// The document-information dictionary of the trailer as a direct dict (created under /Info when
// missing); the caller is inside an operation.
pdf_obj* ensureInfo(fz_context* c, pdf_document* doc)
{
    pdf_obj* trailer = pdf_trailer(c, doc);
    pdf_obj* info = pdf_dict_get(c, trailer, PDF_NAME(Info));
    if (info && pdf_is_indirect(c, info))
        info = pdf_resolve_indirect(c, info);
    if (pdf_is_dict(c, info))
        return info;
    info = pdf_new_dict(c, doc, 4);
    pdf_dict_put_drop(c, trailer, PDF_NAME(Info), pdf_add_object_drop(c, doc, info));
    return info;
}

// pdfcraft writes /ModDate into the saved bytes only (`SaveOptions::mod_date`): the working copy
// and the undo history never see it. An implicit operation that is abandoned again does the same
// here: the change is made, the file is written, and the fragments are swapped back so neither
// the document nor the journal keeps it.
struct ModDateStamp {
    fz_context* ctx;
    pdf_document* doc;
    bool active = false;
    ModDateStamp(fz_context* c, pdf_document* d) : ctx(c), doc(d) {}
    void begin()
    {
        guarded(ctx, [&](fz_context* c) { pdf_begin_implicit_operation(c, doc); });
        active = true;
    }
    void abandon()
    {
        if (!active)
            return;
        active = false;
        guardedIgnore(ctx, [&](fz_context* c) { pdf_abandon_operation(c, doc); });
    }
};

void stampModDate(fz_context* ctx, pdf_document* doc, const char* stamp)
{
    guarded(ctx, [&](fz_context* c) { pdf_dict_puts_drop(c, ensureInfo(c, doc), "ModDate", pdf_new_text_string(c, stamp)); });
}

// Writes the document to a new buffer (the caller owns it). An incremental write has MuPDF copy
// the original file's bytes in front and append what changed since; a clean document then
// reproduces the file as opened (pdfcraft `save_bytes` returns `editor.saved` for it).
fz_buffer* writeToBuffer(fz_context* ctx, pdf_document* doc, const pdf_write_options& opts)
{
    fz_buffer* buf = nullptr;
    fz_output* out = nullptr;
    guarded(ctx, [&](fz_context* c) {
        buf = fz_new_buffer(c, 0);
        out = fz_new_output_with_buffer(c, buf);
    });
    Owner<fz_buffer, fz_drop_buffer> keep(ctx, buf);
    try {
        guarded(ctx, [&](fz_context* c) { pdf_write_document(c, doc, out, &opts); });
        guarded(ctx, [&](fz_context* c) { fz_close_output(c, out); });
    } catch (...) {
        guardedIgnore(ctx, [&](fz_context* c) { fz_drop_output(c, out); });
        throw;
    }
    guardedIgnore(ctx, [&](fz_context* c) { fz_drop_output(c, out); });
    return keep.release();
}

// The bytes of the file the document was opened from (empty when it cannot be read).
std::vector<uint8_t> readFileBytes(fz_context* ctx, const std::wstring& path)
{
    if (path.empty())
        return {};
    const std::string utf8 = util::wideToUtf8(path);
    const char* raw = utf8.c_str();
    fz_buffer* rawBuf = nullptr;
    guarded(ctx, [&](fz_context* c) { rawBuf = fz_read_file(c, raw); });
    Owner<fz_buffer, fz_drop_buffer> buf(ctx, rawBuf);
    if (!buf)
        return {};
    const uint8_t* data = buf->data;
    const size_t len = buf->len;
    return std::vector<uint8_t>(data, data + len);
}

// Writes `bytes` to `path` atomically: a temporary file in the same folder, then replaced (pdfcraft
// persist/files.rs `replace_file`). Throws with the OS error code when that fails.
void replaceFile(const std::vector<uint8_t>& bytes, const std::wstring& path)
{
    const std::wstring temp = path + L".pdfbin-tmp-" + std::to_wstring(GetCurrentProcessId());
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        fail("the file could not be written (Windows error " + std::to_string(GetLastError()) + ")");
    bool ok = true;
    size_t at = 0;
    while (ok && at < bytes.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - at, size_t{1} << 30));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + at, chunk, &written, nullptr) || written != chunk)
            ok = false;
        at += written;
    }
    if (ok)
        ok = FlushFileBuffers(file) != 0;
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(temp.c_str());
        fail("the file could not be written (Windows error " + std::to_string(GetLastError()) + ")");
    }
    // One rename replaces the old file (or lands under a new name); the data is flushed first.
    // The document's own handle lets its file be replaced (openSharedFile); another program
    // holding it without that sharing refuses the replace (error 32).
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD why = GetLastError();
        DeleteFileW(temp.c_str());
        fail("the file could not be replaced (Windows error " + std::to_string(why) + (why == ERROR_SHARING_VIOLATION ? "; another program has it open)" : ")"));
    }
}

bool hasUnsavedChanges(fz_context* ctx, pdf_document* doc)
{
    int changed = 0;
    guarded(ctx, [&](fz_context* c) { changed = pdf_has_unsaved_changes(c, doc); });
    return changed != 0;
}

// The document's permission bits as MuPDF reports them: all granted when not encrypted, all
// granted for the owner (`pdf_document_permissions`), else the file's bits (pdfcraft
// `permissions()`); whether the owner password is known (`access & 4`) is `owner`. `revision` is
// the handler's /R (2 reads Table 22's bits 3-6 only).
struct PermissionBits { int bits = -1; bool owner = false; bool encrypted = false; int revision = 0; };

// `bits`: the file's permission bits (PDF_PERM_*), -1 when the document is not encrypted;
// `owner`: every right is granted (not encrypted, or unlocked with the owner password: MuPDF's
// `pdf_document_permissions` then reports all bits set).
PermissionBits permissionBits(fz_context* ctx, pdf_document* doc)
{
    PermissionBits out;
    int all = 0;
    guarded(ctx, [&](fz_context* c) { all = pdf_document_permissions(c, doc); });
    const int everything = static_cast<int>(0xFFFFFFFC);
    if (all == everything) {
        // Not encrypted, or the owner: told apart by the encryption metadata ("None").
        char method[256] = {};
        guarded(ctx, [&](fz_context* c) { fz_lookup_metadata(c, reinterpret_cast<fz_document*>(doc), FZ_META_ENCRYPTION, method, sizeof method); });
        out.encrypted = std::strcmp(method, "None") != 0;
        out.owner = true;
        out.bits = out.encrypted ? everything : -1;
        std::sscanf(method, "Standard V%*d R%d", &out.revision);
        return out;
    }
    out.encrypted = true;
    out.owner = false;
    out.bits = all;
    char method[256] = {};
    guarded(ctx, [&](fz_context* c) { fz_lookup_metadata(c, reinterpret_cast<fz_document*>(doc), FZ_META_ENCRYPTION, method, sizeof method); });
    std::sscanf(method, "Standard V%*d R%d", &out.revision);
    return out;
}

} // namespace

// =========================================================================================
// Saving
// =========================================================================================

bool Document::canSaveIncrementally() const
{
    if (!isOpen() || m_impl->path.empty())
        return false;
    // Only a document opened from bytes has them to copy in front (a new document has none).
    if (!pdfOf(m_impl->doc.get())->file)
        return false;
    // Protection set in this session changes the file's encryption: a full rewrite.
    if (protectionStepAt(*m_impl, undoPosition(*m_impl)))
        return false;
    int ok = 0;
    guarded(m_impl->ctx->get(), [&](fz_context* c) { ok = pdf_can_be_saved_incrementally(c, pdfOf(m_impl->doc.get())); });
    return ok != 0;
}

bool Document::isSigned() const
{
    if (!isOpen())
        return false;
    bool signed_ = false;
    guarded(m_impl->ctx->get(), [&](fz_context* c) {
        pdf_document* doc = pdfOf(m_impl->doc.get());
        pdf_obj* acro = pdf_dict_get(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root)), PDF_NAME(AcroForm));
        if (acro && pdf_is_indirect(c, acro))
            acro = pdf_resolve_indirect(c, acro);
        pdf_obj* fields = pdf_dict_get(c, acro, PDF_NAME(Fields));
        int n = pdf_array_len(c, fields);
        for (int i = 0; i < n && !signed_; ++i) {
            pdf_obj* field = pdf_array_get(c, fields, i);
            if (!pdf_name_eq(c, pdf_dict_get(c, field, PDF_NAME(FT)), PDF_NAME(Sig)))
                continue;
            pdf_obj* value = pdf_dict_get(c, field, PDF_NAME(V));
            if (pdf_is_dict(c, value) && pdf_dict_gets(c, value, "Contents") && pdf_dict_gets(c, value, "ByteRange"))
                signed_ = true;
        }
    });
    return signed_;
}

// Whether a save with `options` appends to the file as opened (pdfcraft `write_incremental`):
// asked for, the document was opened from a file MuPDF can save incrementally (not a new or
// repaired one), and neither garbage collection nor a change of encryption forces a rewrite.
bool Document::isIncrementalWrite(const SaveOptions& options) const
{
    if (!options.incremental || options.garbage != 0 || options.encryption != SaveOptions::Encryption::Keep)
        return false;
    return canSaveIncrementally();
}

// Writes the document (pdfcraft `write_incremental` / `write_full`): an incremental write has
// MuPDF copy the file's bytes in front and append every change since it was opened, a clean
// document then is the file itself (pdfcraft `save_bytes` returns `editor.saved`).
std::vector<uint8_t> Document::writeBytes(const SaveOptions& options) const
{
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    pdf_write_options opts;
    writeOptions(opts, options, *m_impl);
    // A compact rewrite would break the signatures (pdfcraft `save_full_bytes` -> Signed).
    if (isSigned() && (opts.do_garbage > 0 || opts.do_encrypt != PDF_ENCRYPT_KEEP))
        fail("the document is signed: a rewrite would break its signatures; save it incrementally");
    const bool incremental = isIncrementalWrite(options);
    opts.do_incremental = incremental ? 1 : 0;
    if (incremental) {
        // MuPDF's snapshot write: the appended sections do not move the document's startxref
        // (a plain incremental save points it into the file it wrote, so a second save's /Prev
        // would lead nowhere), and the changed objects stay counted as unwritten. The options
        // it forbids (compression, layout) only shape a rewrite.
        opts.do_snapshot = 1;
        opts.do_compress = opts.do_compress_images = opts.do_compress_fonts = opts.do_pretty = 0;
    }
    // The document as opened with nothing to append is the file itself (pdfcraft returns
    // `editor.saved`); a repaired file is rewritten in full even then (#1937).
    if (incremental && !isDirty()) {
        if (std::vector<uint8_t> original = readFileBytes(ctx, m_impl->path); !original.empty())
            return original;
    }
    const std::string stamp = localPdfDate(std::time(nullptr));
    ModDateStamp modDate(ctx, doc);
    modDate.begin();
    stampModDate(ctx, doc, stamp.c_str());
    // Every save writes the file as opened plus every change since: MuPDF's own save counts the
    // changed objects as written (`num_incremental_sections`, its viewer then reopens the file);
    // here the history stays, so the sections stay too.
    const int sections = doc->num_incremental_sections;
    fz_buffer* raw = nullptr;
    try {
        raw = writeToBuffer(ctx, doc, opts);
        // Before the stamp is taken back: undoing a change looks for the section to record it
        // in, and with none counted it would open another, ahead of the ones that exist.
        if (incremental)
            doc->num_incremental_sections = sections;
        modDate.abandon();
    } catch (...) {
        modDate.abandon();
        throw;
    }
    Owner<fz_buffer, fz_drop_buffer> buffer(ctx, raw);
    return std::vector<uint8_t>(buffer->data, buffer->data + buffer->len);
}

std::vector<uint8_t> Document::saveBytes(const SaveOptions& options) const
{
    checkOpen(*m_impl);
    // Garbage collection with renumbering rewrites the live document's object numbers, which no
    // undo step records: those bytes come from a copy reopened from a plain write of it, so the
    // document and its history stay as they are (pdfcraft writes a clone).
    if (options.garbage >= 2) {
        SaveOptions plain;
        plain.incremental = false;
        Document copy;
        copy.openBytes(writeBytes(plain), password());
        SaveOptions compact;
        compact.incremental = false;
        compact.garbage = options.garbage;
        compact.compress = options.compress;
        compact.pretty = options.pretty;
        return copy.writeBytes(compact);
    }
    return writeBytes(options);
}

std::vector<uint8_t> Document::saveBytes() const
{
    return saveBytes(SaveOptions());
}

void Document::touchModificationDate()
{
    if (!isOpen())
        return;
    runEdit("Change modification date", Right::Modify, [&] {
        fz_context* ctx = m_impl->ctx->get();
        pdf_document* doc = pdfOf(m_impl->doc.get());
        const std::string stamp = localPdfDate(std::time(nullptr));
        const char* raw = stamp.c_str();
        guarded(ctx, [&](fz_context* c) { pdf_dict_puts_drop(c, ensureInfo(c, doc), "ModDate", pdf_new_text_string(c, raw)); });
    });
}

std::vector<uint8_t> Document::workingFileBytes() const
{
    checkOpen(*m_impl);
    // A full write keeps the encryption the document has (`Encryption::Keep`), so a protected
    // document never reaches disk as plaintext.
    SaveOptions options;
    options.incremental = false;
    return saveBytes(options);
}

void Document::saveBytesTo(const std::vector<uint8_t>& bytes, const std::wstring& path)
{
    if (bytes.empty())
        fail("nothing to save");
    replaceFile(bytes, path);
    m_impl->path = path;
    markSaved();
}

// Saves to `path` and makes it the document's file. The document in memory stays as it is,
// history included (pdfcraft `mark_saved`): every later save writes the file as opened plus
// every change since, encrypted as the protection step in force says - so what the file holds
// and the history always agree, through undo as well.
void Document::saveTo(const std::wstring& path, const SaveOptions& options)
{
    checkOpen(*m_impl);
    const std::vector<uint8_t> bytes = saveBytes(options);
    // Reopen the bytes before they reach the disk (pdfcraft `check_save`, #1698): a file that
    // does not reopen would leave the user with nothing after the replace.
    {
        std::string why;
        try {
            Document probe;
            probe.openBytes(bytes, password());
            if (probe.pageCount() != pageCount())
                why = "it has " + std::to_string(probe.pageCount()) + " pages, not " + std::to_string(pageCount());
        } catch (const std::exception& e) {
            why = e.what();
        }
        if (!why.empty())
            fail("the saved file could not be reopened: " + why);
    }
    replaceFile(bytes, path);
    m_impl->path = path;
    markSaved();
}

void Document::revert()
{
    checkOpen(*m_impl);
    if (m_impl->path.empty())
        fail("the document has no file to revert to");
    const std::wstring path = m_impl->path;
    // The saved file opens with the passwords it was saved with (pdfcraft `saved_keys`).
    const std::string password = m_impl->filePassword;
    // Reopening the file builds a new journal: the history is gone, as in Acrobat.
    open(path);
    if (needsPassword() && !password.empty())
        unlock(password);
    if (needsPassword())
        fail("the saved file can't be opened");
}

// =========================================================================================
// Protection (pdfcraft engine/src/protection.rs, crypt crate)
// =========================================================================================

const char* const Document::kPermissionNames[] = { "Print", "Copy", "Edit", "Annotate", "Form", "Extract", "Assemble", "Print hi-res" };

Document::Protection Document::protection() const
{
    Protection out;
    if (!isOpen())
        return out;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const PermissionBits bits = permissionBits(ctx, doc);
    out.encrypted = bits.encrypted;
    out.permissions = bits.bits;
    out.ownerUnlocked = bits.owner;
    if (!out.encrypted)
        return out;
    // MuPDF's "encryption" metadata: "Standard V2 R3 128-bit RC4", "Standard V4 R4 128-bit AES",
    // "Standard V5 R6 256-bit AES" (pdfcraft `method`: RC4-40, RC4-128, AES-128, AES-256).
    char method[128] = {};
    guarded(ctx, [&](fz_context* c) { fz_lookup_metadata(c, m_impl->doc.get(), FZ_META_ENCRYPTION, method, sizeof method); });
    std::string text = method;
    int version = 0, length = 0;
    std::sscanf(text.c_str(), "Standard V%d", &version);
    const size_t bit = text.find("-bit ");
    if (bit != std::string::npos)
        length = std::atoi(text.c_str() + bit + 5);
    if (version >= 5)
        out.method = "AES-256";
    else if (version == 4)
        out.method = length >= 256 ? "AES-256" : "AES-128";
    else
        out.method = length <= 40 ? "RC4-40" : "RC4-128";
    return out;
}

void Document::unlockOwner(const std::string& password)
{
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const PermissionBits before = permissionBits(ctx, doc);
    if (before.owner)
        return;                                   // unencrypted, or already the owner
    const char* raw = password.c_str();
    int access = 0;
    guarded(ctx, [&](fz_context* c) { access = pdf_authenticate_password(c, doc, raw); });
    if (!(access & 4))
        fail("the permissions password is not correct");
    m_impl->password = password;                  // saving keeps the rights
    m_impl->filePassword = password;
    m_impl->authenticated = true;
}

// =========================================================================================
// Protect / remove security (pdfcraft engine protection.rs)
// =========================================================================================

// Opened as owner, or nothing is restricted (no permissions password was set): security may be
// changed, as in Acrobat (pdfcraft `unrestricted`).
bool unrestricted(const PermissionBits& bits)
{
    constexpr int ALL = 0xF3C;                    // bits 3-6 and 9-12
    return bits.owner || (bits.bits & ALL) == ALL;
}

bool Document::allows(Right right) const
{
    if (!isOpen())
        return false;
    const PermissionBits p = permissionBits(m_impl->ctx->get(), pdfOf(m_impl->doc.get()));
    if (!p.encrypted || p.owner)
        return true;
    // ISO 32000-2 Table 22, bit n; revision 2 (40-bit RC4) knows bits 3-6 only, so bit 4 covers
    // assembling and bit 6 form filling there (pdfcraft crypt `Permissions`).
    const auto bit = [&](int n) { return (p.bits >> (n - 1)) & 1; };
    const bool legacy = p.revision <= 2;
    const bool assemble = legacy ? bit(4) : bit(11);
    const bool copy = bit(5);
    switch (right) {
    case Right::Assemble: return assemble;
    case Right::AssembleAndCopy:
    case Right::ExtractPages: return assemble && copy;
    case Right::Annotate: return bit(6);
    case Right::FillForms: return legacy ? bit(6) : (bit(9) || bit(6));
    case Right::Modify: return bit(4);
    case Right::Security: return unrestricted(p);
    }
    return false;
}

// A page source (Extract, Split, Combine, Insert Pages, Replace Pages): its pages may be taken
// out into another file, which keeps none of its protection (pdfcraft `extract_pages`).
void requirePageSource(const Document& source)
{
    if (source.allows(Document::Right::ExtractPages))
        return;
    fail("its security settings don't allow copying pages");
}

// The /P permission bits (ISO 32000-2 Table 22), as Acrobat maps its choices.
int Document::ProtectionSettings::permissionBits() const
{
    const auto bit = [](int n) { return 1 << (n - 1); };
    if (!permissionsPassword)
        return -1;                                // nothing restricted without a permissions password
    int p = 0;
    switch (printing) {
    case Printing::None: break;
    case Printing::Low: p |= bit(3); break;
    case Printing::High: p |= bit(3) | bit(12); break;
    }
    switch (changes) {
    case Changes::None: break;
    case Changes::Pages: p |= bit(11); break;
    case Changes::FillSign: p |= bit(9); break;
    case Changes::CommentFillSign: p |= bit(6) | bit(9); break;
    case Changes::AnyExceptExtract: p |= bit(4) | bit(6) | bit(9); break;
    }
    if (copy)
        p |= bit(5) | bit(10);
    if (accessibility)
        p |= bit(10);
    return p;
}

// The bytes a password is keyed as (pdfcraft crypt `effective_password`, as MuPDF keys it): for
// R2-R4 its PDFDocEncoding, characters the encoding lacks dropped, 32 bytes at most (then padded
// alike); for R6 its UTF-8 as typed, 127 bytes at most (MuPDF applies no SASLprep).
std::vector<uint8_t> effectivePassword(Document::SaveOptions::Encryption algorithm, const std::string& password)
{
    std::vector<uint8_t> out;
    const size_t cap = algorithm == Document::SaveOptions::Encryption::Aes_256 ? 127 : 32;
    if (algorithm == Document::SaveOptions::Encryption::Aes_256) {
        for (size_t i = 0; i < password.size() && out.size() < cap && password[i] != '\0'; ++i)
            out.push_back(static_cast<uint8_t>(password[i]));
        return out;
    }
    size_t i = 0;
    while (i < password.size() && out.size() < cap && password[i] != '\0') {
        int rune = 0;
        i += static_cast<size_t>(fz_chartorune(&rune, password.c_str() + i));
        for (int k = 0; k < 256; ++k) {
            if (fz_unicode_from_pdf_doc_encoding[k] == static_cast<unsigned short>(rune)) {
                out.push_back(static_cast<uint8_t>(k));
                break;
            }
        }
    }
    return out;
}

// Whether `password` comes out as the empty one: a string of characters a password ignores (for
// AES-256 SASLprep drops soft hyphens and other non-characters, RFC 3454 B.1), so the file
// would open without asking.
bool effectivePasswordEmpty(const std::string& password)
{
    if (password.empty())
        return true;
    // Code points commonly mapped to nothing: U+00AD, U+034F, U+1806, U+180B-U+180D,
    // U+200B-U+200D, U+2060, U+FE00-U+FE0F, U+FEFF.
    size_t i = 0;
    while (i < password.size()) {
        const unsigned char c = static_cast<unsigned char>(password[i]);
        unsigned cp = c;
        size_t len = 1;
        if (c & 0x80) {
            if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
            else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
            else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
            else
                return false;                       // not UTF-8: not something a password ignores
        }
        if (i + len > password.size())
            return false;
        for (size_t k = 1; k < len; ++k) {
            const unsigned char cc = static_cast<unsigned char>(password[i + k]);
            if ((cc & 0xC0) != 0x80)
                return false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        const bool ignored = cp == 0x00AD || cp == 0x034F || cp == 0x1806 || (cp >= 0x180B && cp <= 0x180D)
            || (cp >= 0x200B && cp <= 0x200D) || cp == 0x2060 || (cp >= 0xFE00 && cp <= 0xFE0F) || cp == 0xFEFF;
        if (!ignored)
            return false;
        i += len;
    }
    return true;
}

std::optional<std::string> Document::ProtectionSettings::problem(const ProtectionSettings& p)
{
    if (!p.openPassword && !p.permissionsPassword)
        return std::string("enter a password to open the document, a permissions password, or both");
    if (p.openPassword && p.permissionsPassword && *p.openPassword == *p.permissionsPassword)
        return std::string("the open password and the permissions password must be different");
    if ((p.openPassword && p.openPassword->empty()) || (p.permissionsPassword && p.permissionsPassword->empty()))
        return std::string("passwords can't be empty");
    if (p.algorithm != SaveOptions::Encryption::Aes_256) {
        const auto plain = [](const std::string& s) {
            for (unsigned char ch : s)
                if (ch < 0x20 || ch > 0x7E)
                    return false;
            return true;
        };
        if ((p.openPassword && !plain(*p.openPassword)) || (p.permissionsPassword && !plain(*p.permissionsPassword)))
            return std::string("this compatibility level supports only plain ASCII passwords; use AES-256 (Acrobat X and later)");
    }
    // One that comes out as the empty password opens the file without asking, and an open
    // password that comes out as the permissions password lifts the restrictions.
    const auto empty = [&](const std::string& s) {
        return effectivePassword(p.algorithm, s).empty() || (p.algorithm == SaveOptions::Encryption::Aes_256 && effectivePasswordEmpty(s));
    };
    if ((p.openPassword && empty(*p.openPassword)) || (p.permissionsPassword && empty(*p.permissionsPassword)))
        return std::string("passwords can't be empty or made only of characters that passwords ignore, such as soft hyphens");
    if (p.openPassword && p.permissionsPassword && effectivePassword(p.algorithm, *p.openPassword) == effectivePassword(p.algorithm, *p.permissionsPassword))
        return std::string("the open password and the permissions password must be different (PDF readers treat these two as the same password)");
    return std::nullopt;
}

// The step changes no object (the protection is written by the save), so the catalog's /Type is
// written again with its value: the journal keeps the step, as a place for it.
void touchForProtectionStep(fz_context* ctx, pdf_document* doc)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        pdf_dict_put(c, root, PDF_NAME(Type), PDF_NAME(Catalog));
    });
}

void Document::protect(const ProtectionSettings& settings)
{
    checkOpen(*m_impl);
    if (auto why = ProtectionSettings::problem(settings))
        fail(*why);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    if (!unrestricted(permissionBits(ctx, doc)))
        fail("the document's security settings don't allow changing security; open it with the owner password to make this change");
    runEdit("Protect with password", [&] { touchForProtectionStep(ctx, doc); });
    Impl::ProtectionStep step;
    step.protection = settings;
    step.password = settings.permissionsPassword ? *settings.permissionsPassword : (settings.openPassword ? *settings.openPassword : std::string());
    m_impl->protectionSteps[undoPosition(*m_impl)] = step;
    syncProtectionPassword(*m_impl, undoPosition(*m_impl));
}

void Document::removeSecurity()
{
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const PermissionBits bits = permissionBits(ctx, doc);
    const Impl::ProtectionStep* step = protectionStepAt(*m_impl, undoPosition(*m_impl));
    if (!bits.encrypted && !(step && step->protection))
        fail("the document isn't protected");
    if (!unrestricted(bits))
        fail("the document's security settings don't allow changing security; open it with the owner password to make this change");
    runEdit("Remove security", [&] { touchForProtectionStep(ctx, doc); });
    Impl::ProtectionStep next;
    next.remove = true;
    m_impl->protectionSteps[undoPosition(*m_impl)] = next;
    syncProtectionPassword(*m_impl, undoPosition(*m_impl));
}

// The method as the Security tab names it (pdfcraft `security_summary`): from the algorithm
// when protection is set in this session, else from MuPDF's "Standard V5 R6 256-bit AES".
std::string methodName(const Document::ProtectionSettings& p)
{
    switch (p.algorithm) {
    case Document::SaveOptions::Encryption::Rc4_40: return "RC4, 40-bit";
    case Document::SaveOptions::Encryption::Rc4_128: return "RC4, 128-bit";
    case Document::SaveOptions::Encryption::Aes_128: return "AES, 128-bit";
    default: return "AES, 256-bit";
    }
}

std::string methodOfEncryption(const std::string& text)
{
    int version = 0, length = 128;
    std::sscanf(text.c_str(), "Standard V%d", &version);
    const size_t bit = text.find("-bit ");
    if (bit != std::string::npos)
        length = std::atoi(text.c_str() + bit + 5);
    if (version >= 4 || text.find("AES") != std::string::npos)
        return std::string("AES, ") + (version >= 5 || length >= 256 ? "256" : "128") + "-bit";
    return std::string("RC4, ") + (length <= 40 ? "40" : "128") + "-bit";
}

Document::SecuritySummary Document::security() const
{
    SecuritySummary out;
    if (!isOpen())
        return out;
    const Impl::ProtectionStep* step = protectionStepAt(*m_impl, undoPosition(*m_impl));
    if (step && step->protection) {
        // Pending: the restrictions as they will apply to others. Written by a save: the file's
        // protection, which this session reopened with the owner password it knows.
        out.pending = !step->written;
        out.method = methodName(*step->protection);
        out.owner = step->written;
        out.permissions = step->written ? 0xF3C : (step->protection->permissionBits() & 0xF3C);
        return out;
    }
    if (step && step->remove)
        return out;                                 // written off by the next save
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const PermissionBits bits = permissionBits(ctx, doc);
    if (!bits.encrypted)
        return out;
    char method[128] = {};
    guarded(ctx, [&](fz_context* c) { fz_lookup_metadata(c, m_impl->doc.get(), FZ_META_ENCRYPTION, method, sizeof method); });
    out.method = methodOfEncryption(method);
    out.owner = bits.owner;
    out.permissions = bits.owner ? 0xF3C : (bits.bits & 0xF3C);
    return out;
}

// pdfcraft `SaveOptions::mod_date`: the local time as a PDF date, `D:YYYYMMDDHHmmSS+HH'mm'`.
std::string localPdfDate(std::time_t now)
{
    std::tm tm{};
    std::tm ut{};
#if defined(_MSC_VER)
    localtime_s(&tm, &now);
    gmtime_s(&ut, &now);
#else
    tm = *localtime(&now);
    ut = *gmtime(&now);
#endif
    char stamp[32] = {};
    std::snprintf(stamp, sizeof stamp, "D:%04d%02d%02d%02d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    // The UTC offset, without any platform global: how far the local wall clock is from the UTC
    // clock, DST included. mktime reads `ut` as local time; with the same DST assumption the
    // local clock makes, the difference is the offset (pdfcraft writes ISO 32000's Date syntax).
    ut.tm_isdst = tm.tm_isdst;
    long east = static_cast<long>(std::difftime(now, std::mktime(&ut)));
    if (east > 14 * 3600)
        east = 14 * 3600;
    else if (east < -12 * 3600)
        east = -12 * 3600;
    char zone[16] = {};
    if (east == 0)
        std::snprintf(zone, sizeof zone, "Z");
    else
        std::snprintf(zone, sizeof zone, "%c%02ld'%02ld'", east < 0 ? '-' : '+', std::labs(east) / 3600, (std::labs(east) % 3600) / 60);
    return std::string(stamp) + zone;
}


} // namespace pdfbin
