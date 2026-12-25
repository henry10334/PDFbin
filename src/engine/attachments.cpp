// Document-level file attachments (pdfcraft organize/src/attachments.rs; the listing follows
// render/inspect core.rs `attachment` and the bytes resources.rs `attachment_data`): the
// /Names /EmbeddedFiles name tree of file specifications, each with its embedded stream. A
// FileAttachment annotation (a paper clip on a page) is a comment and lives with the
// annotations; this is the document level only.
#include "engine/organize.h"
#include "util.h"

namespace pdfbin {

using mupdf::Error;
using mupdf::guarded;
using organize::AttachmentEntry;
using organize::addObject;
using organize::attachmentEntries;
using organize::checkOpen;
using organize::embeddedFilesTree;
using organize::fail;
using organize::keyBytesOf;
using organize::keyText;
using organize::localPdfDate;
using organize::nameTreeEntries;
using organize::setAttachments;

namespace {

constexpr size_t kMaxAttachment = size_t{ 1 } << 30;   // 1 GiB, to defuse decompression bombs

std::string trimmed(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return s.substr(a, b - a);
}

// The last path component of `name`, trimmed: a dragged-in path or a folder part never becomes
// the attachment's name (pdfcraft file_name).
std::string fileNameOf(const std::string& name)
{
    const size_t cut = name.find_last_of("/\\");
    return trimmed(cut == std::string::npos ? name : name.substr(cut + 1));
}

// The text of `d`'s string entry `key`, none when it is not a string.
std::optional<std::string> textEntry(fz_context* ctx, pdf_obj* d, const char* key)
{
    const char* text = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* v = pdf_dict_gets(c, d, key);
        if (pdf_is_string(c, v))
            text = pdf_to_text_string(c, v);
    });
    if (!text)
        return std::nullopt;
    return std::string(text);
}

// The embedded stream of file specification `spec` (/EF /UF, else /EF /F) as its reference,
// null when there is none: pdf_is_stream and pdf_to_num read the reference, not the stream.
pdf_obj* embeddedStream(fz_context* ctx, pdf_obj* spec)
{
    pdf_obj* stream = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* ef = pdf_resolve_indirect(c, pdf_dict_gets(c, spec, "EF"));
        if (!pdf_is_dict(c, ef))
            return;
        stream = pdf_dict_gets(c, ef, "UF");
        if (!stream)
            stream = pdf_dict_gets(c, ef, "F");
    });
    return stream;
}

// What the panel shows of one file specification.
struct SpecInfo {
    std::string name;           // /UF, else /F, else the key
    std::string description;    // /Desc
    std::string mime;           // the embedded stream's /Subtype
    int64_t size = -1;          // the embedded stream's /Params /Size, else its /Length
};

SpecInfo specInfo(fz_context* ctx, const std::string& key, pdf_obj* spec)
{
    SpecInfo info;
    const bool dict = spec && pdf_is_dict(ctx, spec);
    std::optional<std::string> name = dict ? textEntry(ctx, spec, "UF") : std::nullopt;
    if (!name && dict)
        name = textEntry(ctx, spec, "F");
    info.name = name ? *name : key;
    if (!dict)
        return info;
    if (auto d = textEntry(ctx, spec, "Desc"))
        info.description = *d;
    pdf_obj* stream = embeddedStream(ctx, spec);
    if (!stream || !pdf_is_stream(ctx, stream))
        return info;
    int64_t size = -1, length = -1;
    const char* sub = nullptr;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* sd = pdf_resolve_indirect(c, stream);
        if (!pdf_is_dict(c, sd))
            return;
        pdf_obj* s = pdf_dict_get(c, pdf_dict_get(c, sd, PDF_NAME(Params)), PDF_NAME(Size));
        if (pdf_is_int(c, s))
            size = pdf_to_int64(c, s);
        pdf_obj* l = pdf_resolve_indirect(c, pdf_dict_get(c, sd, PDF_NAME(Length)));
        if (pdf_is_int(c, l))
            length = pdf_to_int64(c, l);
        pdf_obj* t = pdf_dict_get(c, sd, PDF_NAME(Subtype));
        if (pdf_is_name(c, t))
            sub = pdf_to_name(c, t);
    });
    info.size = size >= 0 ? size : length;
    if (sub)
        info.mime = sub;
    return info;
}

// Drop /EmbeddedFiles from the catalog's /Names (and /Names itself when nothing is left), as
// pdfcraft clear_embedded_files does for a /Names dictionary stored either way.
void clearEmbeddedFiles(fz_context* ctx, pdf_document* doc)
{
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Root));
        pdf_obj* names = pdf_resolve_indirect(c, pdf_dict_gets(c, root, "Names"));
        if (!pdf_is_dict(c, names))
            return;
        pdf_dict_dels(c, names, "EmbeddedFiles");
        if (pdf_dict_len(c, names) == 0)
            pdf_dict_dels(c, root, "Names");
    });
}

// The entry whose key reads `key` (as pdfcraft name_tree_find compares it), or end.
std::vector<AttachmentEntry>::const_iterator findByKey(fz_context* ctx, const std::vector<AttachmentEntry>& entries, const std::string& key)
{
    for (auto it = entries.begin(); it != entries.end(); ++it)
        if (keyText(ctx, it->key) == key)
            return it;
    return entries.end();
}

// The entry of `key`'s file specification (resolved), or null (with `tree` null when the
// document has no /EmbeddedFiles tree).
struct Found { pdf_obj* tree = nullptr; pdf_obj* spec = nullptr; };

Found findSpec(fz_context* ctx, pdf_document* doc, const std::string& key)
{
    Found f;
    f.tree = embeddedFilesTree(ctx, doc);
    if (!f.tree)
        return f;
    std::vector<std::pair<std::string, pdf_obj*>> pairs;
    nameTreeEntries(ctx, f.tree, pairs);
    for (const auto& [k, value] : pairs) {
        if (keyText(ctx, k) != key)
            continue;
        guarded(ctx, [&](fz_context* c) { f.spec = pdf_resolve_indirect(c, value); });
        break;
    }
    return f;
}

} // namespace

// =========================================================================================
// Document members
// =========================================================================================

// A media type from the file's extension, for the embedded file's /Subtype (pdfcraft
// mime_for_name); empty when it is not one of the common kinds.
std::string Document::mimeTypeForName(const std::string& name)
{
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos)
        return {};
    std::string ext = name.substr(dot + 1);
    for (char& ch : ext)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    static const struct { const char* ext; const char* mime; } TABLE[] = {
        { "pdf", "application/pdf" },
        { "txt", "text/plain" }, { "log", "text/plain" }, { "md", "text/plain" },
        { "csv", "text/csv" },
        { "htm", "text/html" }, { "html", "text/html" },
        { "xml", "text/xml" },
        { "json", "application/json" },
        { "zip", "application/zip" },
        { "png", "image/png" },
        { "jpg", "image/jpeg" }, { "jpeg", "image/jpeg" },
        { "gif", "image/gif" },
        { "tif", "image/tiff" }, { "tiff", "image/tiff" },
        { "svg", "image/svg+xml" },
        { "doc", "application/msword" },
        { "docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document" },
        { "xls", "application/vnd.ms-excel" },
        { "xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet" },
        { "ppt", "application/vnd.ms-powerpoint" },
        { "pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation" },
        { "rtf", "application/rtf" },
        { "eml", "message/rfc822" },
        { "msg", "application/vnd.ms-outlook" },
    };
    for (const auto& row : TABLE)
        if (ext == row.ext)
            return row.mime;
    return {};
}

// The document-level attachments in name-tree order. Nothing is written: a file specification
// stored inline is read where it is.
std::vector<AttachmentInfo> Document::attachments() const
{
    std::vector<AttachmentInfo> out;
    if (!isOpen())
        return out;
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    pdf_obj* tree = embeddedFilesTree(ctx, doc);
    if (!tree)
        return out;
    std::vector<std::pair<std::string, pdf_obj*>> pairs;
    nameTreeEntries(ctx, tree, pairs);
    for (const auto& [key, value] : pairs) {
        AttachmentInfo info;
        info.key = keyText(ctx, key);
        pdf_obj* spec = nullptr;
        guarded(ctx, [&](fz_context* c) { spec = pdf_resolve_indirect(c, value); });
        const SpecInfo s = specInfo(ctx, info.key, spec);
        info.name = s.name;
        info.description = s.description;
        info.mimeType = s.mime;
        info.size = s.size;
        out.push_back(std::move(info));
    }
    return out;
}

// An attachment's bytes, decoded (pdfcraft attachment_data): at most 1 GiB.
std::vector<uint8_t> Document::attachmentContents(const std::string& key) const
{
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const Found f = findSpec(ctx, doc, key);
    if (!f.tree)
        fail("no /EmbeddedFiles");
    if (!f.spec)
        fail("attachment not found");
    if (!pdf_is_dict(ctx, f.spec))
        fail("bad file specification");
    pdf_obj* stream = embeddedStream(ctx, f.spec);
    if (!pdf_is_dict(ctx, pdf_resolve_indirect(ctx, pdf_dict_gets(ctx, f.spec, "EF"))) || !stream)
        fail("the file is not embedded (external reference)");
    if (!pdf_is_stream(ctx, stream))
        fail("no embedded stream");
    const int num = pdf_to_num(ctx, stream);
    std::vector<uint8_t> bytes;
    bool tooBig = false;
    guarded(ctx, [&](fz_context* c) {
        fz_stream* stm = pdf_open_stream_number(c, doc, num);
        mupdf::StreamRef ref(c, stm);
        unsigned char chunk[65536];
        while (true) {
            const size_t got = fz_read(c, stm, chunk, sizeof chunk);
            if (got == 0)
                break;
            if (bytes.size() + got > kMaxAttachment) {
                tooBig = true;
                return;
            }
            bytes.insert(bytes.end(), chunk, chunk + got);
        }
    });
    if (tooBig)
        fail("the attachment is larger than 1 GiB");
    return bytes;
}

// Attach `bytes` under the file name `name`; returns the name-tree key (pdfcraft add_attachment).
std::string Document::addAttachment(const std::string& name, const std::vector<uint8_t>& bytes, const std::string& description, const std::string& mimeType)
{
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    const std::string file = fileNameOf(name);
    if (file.empty())
        fail("the attachment needs a file name");
    std::string key = file;
    std::vector<AttachmentEntry> all;
    runEdit(("Attach " + name).c_str(), Right::Modify, [&] {
        all = attachmentEntries(ctx, doc);
        // The key is the name, made unique with " (2)", " (3)"... when it is taken.
        std::vector<std::string> taken;
        for (const AttachmentEntry& e : all)
            taken.push_back(keyText(ctx, e.key));
        int n = 2;
        while (std::find(taken.begin(), taken.end(), key) != taken.end())
            key = file + " (" + std::to_string(n++) + ")";
        const std::string mime = trimmed(mimeType);
        const std::string desc = trimmed(description);
        const std::string date = localPdfDate(std::time(nullptr));
        AttachmentEntry entry;
        entry.key = keyBytesOf(ctx, key);
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* params = pdf_new_dict(c, doc, 2);
            pdf_dict_puts_drop(c, params, "Size", pdf_new_int(c, static_cast<int64_t>(bytes.size())));
            pdf_dict_puts_drop(c, params, "ModDate", pdf_new_text_string(c, date.c_str()));
            pdf_obj* ef = pdf_new_dict(c, doc, 3);
            pdf_dict_put(c, ef, PDF_NAME(Type), PDF_NAME(EmbeddedFile));
            if (!mime.empty())
                pdf_dict_puts_drop(c, ef, "Subtype", pdf_new_name(c, mime.c_str()));
            pdf_dict_puts_drop(c, ef, "Params", params);
            fz_buffer* buf = fz_new_buffer_from_copied_data(c, bytes.data(), bytes.size());
            pdf_obj* ind = pdf_add_stream(c, doc, buf, ef, 0);
            entry.value = pdf_to_num(c, ind);
            fz_drop_buffer(c, buf);
            pdf_drop_obj(c, ind);
            pdf_drop_obj(c, ef);
            pdf_obj* files = pdf_new_dict(c, doc, 2);
            pdf_dict_puts_drop(c, files, "F", pdf_new_indirect(c, doc, entry.value, 0));
            pdf_dict_puts_drop(c, files, "UF", pdf_new_indirect(c, doc, entry.value, 0));
            pdf_obj* spec = pdf_new_dict(c, doc, 5);
            pdf_dict_put(c, spec, PDF_NAME(Type), PDF_NAME(Filespec));
            pdf_dict_puts_drop(c, spec, "F", pdf_new_text_string(c, key.c_str()));
            pdf_dict_puts_drop(c, spec, "UF", pdf_new_text_string(c, key.c_str()));
            if (!desc.empty())
                pdf_dict_puts_drop(c, spec, "Desc", pdf_new_text_string(c, desc.c_str()));
            pdf_dict_puts_drop(c, spec, "EF", files);
            const int specNum = addObject(c, doc, spec);
            pdf_drop_obj(c, spec);
            entry.value = specNum;
        });
        all.push_back(std::move(entry));
        setAttachments(ctx, doc, all, true);
    });
    return key;
}

// Remove the attachment whose key is `key` (pdfcraft delete_attachment); the embedded stream is
// left for the writer's garbage collection, as with every other removal.
void Document::deleteAttachment(const std::string& key)
{
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    runEdit(("Delete attachment " + key).c_str(), Right::Modify, [&] {
        std::vector<AttachmentEntry> all = attachmentEntries(ctx, doc);
        const size_t before = all.size();
        std::vector<AttachmentEntry> kept;
        for (AttachmentEntry& e : all)
            if (keyText(ctx, e.key) != key)
                kept.push_back(std::move(e));
        if (kept.size() == before)
            fail("there is no attachment named " + key);
        if (kept.empty())
            clearEmbeddedFiles(ctx, doc);
        else
            setAttachments(ctx, doc, kept, true);
    });
}

// Set or clear the description of attachment `key` without replacing its file specification or
// stream (pdfcraft set_attachment_description).
void Document::setAttachmentDescription(const std::string& key, const std::string& description)
{
    checkOpen(*m_impl);
    fz_context* ctx = m_impl->ctx->get();
    pdf_document* doc = pdfOf(m_impl->doc.get());
    runEdit("Edit attachment description", Right::Modify, [&] {
        std::vector<AttachmentEntry> all = attachmentEntries(ctx, doc);
        const auto it = findByKey(ctx, all, key);
        if (it == all.end())
            fail("there is no attachment named " + key);
        const std::string desc = trimmed(description);
        const int num = it->value;
        bool isDict = false;
        guarded(ctx, [&](fz_context* c) {
            pdf_obj* spec = peekObj(c, doc, num);
            isDict = pdf_is_dict(c, spec);
            if (!isDict)
                return;
            if (desc.empty())
                pdf_dict_dels(c, spec, "Desc");
            else
                pdf_dict_puts_drop(c, spec, "Desc", pdf_new_text_string(c, desc.c_str()));
        });
        if (!isDict)
            fail("attachment " + key + " has an invalid file specification");
    });
}

} // namespace pdfbin
