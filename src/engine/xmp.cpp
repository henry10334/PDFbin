// PDFbin - the catalog's XMP metadata packet kept in step with the document information
// (pdfcraft organize xmp.rs).
//
// Files that carry XMP state the title and author twice, and viewers that read XMP first show
// the packet's value, so changing only /Info leaves the file disagreeing with itself. Each
// information key maps to the XMP property PDF/A pairs it with (ISO 19005-1 §6.7.3): Title →
// dc:title, Author → dc:creator, Subject → dc:description, Keywords → pdf:Keywords, Creator →
// xmp:CreatorTool, Producer → pdf:Producer. A custom property is kept as pdfx:<name>, plain text
// in the http://ns.adobe.com/pdfx/1.3/ schema where Acrobat keeps them; one whose name can't be
// an XML element name stays in /Info only, and a PDF/A packet gets no new one.
//
// The packet is edited as text, touching only the property that changed: everything else in it
// (other schemas, padding, unknown properties) stays byte for byte. A file without XMP gets
// none, and a packet that can't be edited safely (not UTF-8, no rdf:RDF, too large to decode)
// is left as it was.
#include "engine/organize.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace pdfbin::organize {

using mupdf::StreamRef;

namespace {

// One code point as UTF-8.
void appendUtf8(std::string& out, uint32_t cp)
{
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// `s` without whitespace at its ends (ASCII whitespace: what an XMP packet holds).
bool isSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

std::string trim(const std::string& s)
{
    size_t b = 0, e = s.size();
    while (b < e && isSpace(s[b])) ++b;
    while (e > b && isSpace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

// Decoding limit for an XMP packet (they are a few kB; padding rarely takes them past 100 kB).
constexpr size_t MAX_XMP = 16u << 20;

const char* const DC = "http://purl.org/dc/elements/1.1/";
const char* const PDF = "http://ns.adobe.com/pdf/1.3/";
const char* const XMP = "http://ns.adobe.com/xap/1.0/";
// Adobe's PDF extension schema: custom document properties, each under its own name.
const char* const PDFX = "http://ns.adobe.com/pdfx/1.3/";

// How an XMP property holds its value.
enum class Shape {
    LangAlt,   // a language alternative: rdf:Alt with an x-default item
    Seq,       // an ordered array: rdf:Seq (the authors)
    Text,      // plain text
};

// The XMP property (qualified name, namespace) that mirrors a document information key.
struct Property {
    const char* name;
    const char* ns;
    Shape shape;
};

std::optional<Property> propertyFor(const std::string& key)
{
    if (key == "Title")    return Property{ "dc:title", DC, Shape::LangAlt };
    if (key == "Author")   return Property{ "dc:creator", DC, Shape::Seq };
    if (key == "Subject")  return Property{ "dc:description", DC, Shape::LangAlt };
    if (key == "Keywords") return Property{ "pdf:Keywords", PDF, Shape::Text };
    if (key == "Creator")  return Property{ "xmp:CreatorTool", XMP, Shape::Text };
    if (key == "Producer") return Property{ "pdf:Producer", PDF, Shape::Text };
    return std::nullopt;
}

// The standard document-information keys XMP does not mirror (the dates, Trapped) or does.
bool isStandardInfoKey(const std::string& key)
{
    static const char* const standard[] = { "Title", "Author", "Subject", "Keywords", "Creator", "Producer", "CreationDate", "ModDate", "Trapped" };
    for (const char* k : standard)
        if (key == k)
            return true;
    return false;
}

// The next code point of `s` at `at` (byte index) and its length; 0xFFFD for a malformed byte.
std::pair<uint32_t, size_t> nextChar(const std::string& s, size_t at)
{
    const unsigned char c = static_cast<unsigned char>(s[at]);
    if (c < 0x80)
        return { c, 1 };
    auto cont = [&](size_t i) { return at + i < s.size() && (static_cast<unsigned char>(s[at + i]) & 0xC0) == 0x80; };
    if ((c & 0xE0) == 0xC0 && cont(1))
        return { ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[at + 1]) & 0x3F), 2 };
    if ((c & 0xF0) == 0xE0 && cont(1) && cont(2))
        return { ((c & 0x0F) << 12) | ((static_cast<unsigned char>(s[at + 1]) & 0x3F) << 6) | (static_cast<unsigned char>(s[at + 2]) & 0x3F), 3 };
    if ((c & 0xF8) == 0xF0 && cont(1) && cont(2) && cont(3))
        return { ((c & 0x07) << 18) | ((static_cast<unsigned char>(s[at + 1]) & 0x3F) << 12) | ((static_cast<unsigned char>(s[at + 2]) & 0x3F) << 6) | (static_cast<unsigned char>(s[at + 3]) & 0x3F), 4 };
    return { 0xFFFD, 1 };
}

bool isXmlSpace(uint32_t c)
{
    return c == 0x20 || c == 0x9 || c == 0xA || c == 0xD;
}

// Whether `name` can follow `pdfx:` in an element name: an XML name without a colon (XML 1.0
// §2.3 NameStartChar then NameChars; Namespaces in XML NCName). Custom property names may hold
// characters XML names can't (`1st`, `Q&A`, `a:b`); those are not mirrored rather than written
// under an escaped name of our own.
bool isXmlName(const std::string& name)
{
    const auto start = [](uint32_t c) {
        return (c >= 'A' && c <= 'Z') || c == '_' || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c <= 0xD6) || (c >= 0xD8 && c <= 0xF6)
            || (c >= 0xF8 && c <= 0x2FF) || (c >= 0x370 && c <= 0x37D) || (c >= 0x37F && c <= 0x1FFF) || (c >= 0x200C && c <= 0x200D)
            || (c >= 0x2070 && c <= 0x218F) || (c >= 0x2C00 && c <= 0x2FEF) || (c >= 0x3001 && c <= 0xD7FF) || (c >= 0xF900 && c <= 0xFDCF)
            || (c >= 0xFDF0 && c <= 0xFFFD) || (c >= 0x10000 && c <= 0xEFFFF);
    };
    const auto rest = [&](uint32_t c) {
        return start(c) || c == '-' || c == '.' || (c >= '0' && c <= '9') || c == 0xB7 || (c >= 0x300 && c <= 0x36F) || (c >= 0x203F && c <= 0x2040);
    };
    if (name.empty())
        return false;
    size_t at = 0;
    bool first = true;
    while (at < name.size()) {
        const auto [c, n] = nextChar(name, at);
        if (!(first ? start(c) : rest(c)))
            return false;
        first = false;
        at += n;
    }
    return true;
}

// Where the element `name` is in `xmp`, from its `<` to past its end tag (or past `/>`); none
// when there is none.
std::optional<std::pair<size_t, size_t>> elementSpan(const std::string& xmp, const std::string& name)
{
    const std::string open = "<" + name;
    size_t from = 0;
    while (true) {
        const size_t i = xmp.find(open, from);
        if (i == std::string::npos)
            return std::nullopt;
        const size_t after = i + open.size();
        from = after;
        // `<dc:title` must end there: not `<dc:titles>`.
        if (after < xmp.size()) {
            const char c = xmp[after];
            if (c != '>' && c != '/' && !isSpace(c))
                continue;
        }
        const size_t tagEnd = xmp.find('>', after);
        if (tagEnd == std::string::npos)
            return std::nullopt;
        if (tagEnd > 0 && xmp[tagEnd - 1] == '/')
            return std::make_pair(i, tagEnd + 1);
        const std::string close = "</" + name + ">";
        const size_t endAt = xmp.find(close, tagEnd);
        if (endAt == std::string::npos)
            return std::nullopt;
        return std::make_pair(i, endAt + close.size());
    }
}

// Where the attribute `name` is in `xmp`: its start (including the whitespace before it), the
// start and end of its value, and its quote character. Only matches inside a start tag.
struct AttributeSpan {
    size_t start, valueStart, valueEnd;
    char quote;
};

std::optional<AttributeSpan> attributeSpan(const std::string& xmp, const std::string& name)
{
    size_t from = 0;
    // Track tag and quote state in one pass rather than searching back from every match.
    size_t scanned = 0;
    bool inTag = false;
    char quote = 0;
    while (true) {
        const size_t i = xmp.find(name, from);
        if (i == std::string::npos)
            return std::nullopt;
        from = i + name.size();
        for (size_t at = scanned; at < i; ++at) {
            const char c = xmp[at];
            if (quote) {
                if (c == quote)
                    quote = 0;
            } else if (c == '<') {
                inTag = true;
            } else if (c == '>' && inTag) {
                inTag = false;
            } else if ((c == '\'' || c == '"') && inTag) {
                quote = c;
            }
        }
        scanned = i;
        // Preceded by whitespace, and inside a start tag.
        if (i == 0 || !isSpace(xmp[i - 1]) || !inTag || quote)
            continue;
        size_t rest = from;
        while (rest < xmp.size() && isSpace(xmp[rest]))
            ++rest;
        if (rest >= xmp.size() || xmp[rest] != '=')
            continue;
        ++rest;
        while (rest < xmp.size() && isSpace(xmp[rest]))
            ++rest;
        if (rest >= xmp.size() || (xmp[rest] != '"' && xmp[rest] != '\''))
            continue;
        const char q = xmp[rest];
        const size_t valueStart = rest + 1;
        const size_t valueEnd = xmp.find(q, valueStart);
        if (valueEnd == std::string::npos)
            return std::nullopt;
        size_t start = i;
        while (start > 0 && isSpace(xmp[start - 1]))
            --start;
        return AttributeSpan{ start, valueStart, valueEnd, q };
    }
}

// Whether `xmp` has the property `name`, as an element or an attribute, whatever its value.
bool hasProperty(const std::string& xmp, const std::string& name)
{
    return elementSpan(xmp, name).has_value() || attributeSpan(xmp, name).has_value();
}

// Whether `xmp` declares `prefix` for a namespace other than `ns` anywhere (`xmlns:pdfx="…"` on
// any element), so a property written with that prefix may belong to another schema. A
// declaration whose value never ends counts as another namespace.
bool bindsPrefixElsewhere(const std::string& xmp, const std::string& prefix, const std::string& ns)
{
    const std::string attr = "xmlns:" + prefix;
    size_t from = 0;
    // Each declaration is read only up to its closing quote, and the first other value stops the
    // search, so this is linear in the packet.
    while (true) {
        const size_t i = xmp.find(attr, from);
        if (i == std::string::npos)
            return false;
        // `xmlns:pdfx` must end there (not `xmlns:pdfxid`), then `=` and a quoted value.
        size_t rest = i + attr.size();
        while (rest < xmp.size() && isSpace(xmp[rest]))
            ++rest;
        if (rest >= xmp.size() || xmp[rest] != '=') {
            from = i + attr.size();
            continue;
        }
        ++rest;
        while (rest < xmp.size() && isSpace(xmp[rest]))
            ++rest;
        if (rest >= xmp.size() || (xmp[rest] != '"' && xmp[rest] != '\'')) {
            from = i + attr.size();
            continue;
        }
        const char quote = xmp[rest];
        const size_t valueStart = rest + 1;
        const size_t close = xmp.find(quote, valueStart);
        if (close == std::string::npos)
            return true;
        if (xmp.compare(valueStart, close - valueStart, ns) != 0)
            return true;
        from = close;
    }
}

// XML text with its character and entity references resolved (an unknown one is kept as is).
std::string unescape(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    size_t rest = 0;
    while (true) {
        const size_t i = text.find('&', rest);
        if (i == std::string::npos)
            break;
        out.append(text, rest, i - rest);
        const size_t semi = text.find(';', i);
        if (semi == std::string::npos || semi - i > 12) {
            out += '&';
            rest = i + 1;
            continue;
        }
        const std::string entity = text.substr(i + 1, semi - i - 1);
        std::optional<uint32_t> c;
        if (entity == "amp") c = '&';
        else if (entity == "lt") c = '<';
        else if (entity == "gt") c = '>';
        else if (entity == "quot") c = '"';
        else if (entity == "apos") c = '\'';
        else if (entity.rfind("#x", 0) == 0 || entity.rfind("#X", 0) == 0) {
            const std::string hex = entity.substr(2);
            bool digits = !hex.empty();
            for (char ch : hex)
                if (!std::isxdigit(static_cast<unsigned char>(ch)))
                    digits = false;
            if (digits) {
                uint32_t v = 0;
                for (char ch : hex) {
                    int d = std::isdigit(static_cast<unsigned char>(ch)) ? ch - '0' : (std::tolower(ch) - 'a' + 10);
                    if (v > 0x10FFFF) { digits = false; break; }
                    v = v * 16 + static_cast<uint32_t>(d);
                }
                if (digits && v <= 0x10FFFF && !(v >= 0xD800 && v <= 0xDFFF))
                    c = v;
            }
        } else if (!entity.empty() && entity[0] == '#') {
            const std::string dec = entity.substr(1);
            bool digits = !dec.empty();
            uint64_t v = 0;
            for (char ch : dec) {
                if (!std::isdigit(static_cast<unsigned char>(ch))) { digits = false; break; }
                v = v * 10 + static_cast<uint64_t>(ch - '0');
                if (v > 0x10FFFF) { digits = false; break; }
            }
            if (digits && !(v >= 0xD800 && v <= 0xDFFF))
                c = static_cast<uint32_t>(v);
        }
        if (c) {
            appendUtf8(out, *c);
            rest = semi + 1;
        } else {
            out += '&';
            rest = i + 1;
        }
    }
    out.append(text, rest, std::string::npos);
    return out;
}

// Character data `text` as a value, unescaped; none when it still holds markup (a `<`, which a
// value escapes as `&lt;`), so a structure the reader doesn't take apart never shows as text.
std::optional<std::string> textValue(const std::string& text)
{
    const std::string trimmed = trim(text);
    if (trimmed.find('<') != std::string::npos)
        return std::nullopt;
    return unescape(trimmed);
}

// One `rdf:li` item of a property's content: its xml:lang (if any) and its text.
struct ListItem {
    std::optional<std::string> lang;
    std::string text;
};

std::vector<ListItem> listItems(const std::string& inner)
{
    std::vector<ListItem> items;
    size_t from = 0;
    while (true) {
        const size_t i = inner.find("<rdf:li", from);
        if (i == std::string::npos)
            break;
        const size_t after = i + 7;
        // `<rdf:li` must end there: not `<rdf:link`.
        if (after >= inner.size() || (inner[after] != '>' && inner[after] != '/' && !isSpace(inner[after]))) {
            from = after;
            continue;
        }
        const size_t tagEnd = inner.find('>', after);
        if (tagEnd == std::string::npos)
            break;
        const std::string tag = inner.substr(after, tagEnd - after);
        ListItem item;
        const size_t langAt = tag.find("xml:lang=");
        if (langAt != std::string::npos) {
            const size_t v = langAt + 9;
            if (v < tag.size() && (tag[v] == '"' || tag[v] == '\'')) {
                const size_t close = tag.find(tag[v], v + 1);
                if (close != std::string::npos)
                    item.lang = tag.substr(v + 1, close - v - 1);
            }
        }
        if (tagEnd + 1 >= inner.size())
            break;
        if (!tag.empty() && tag.back() == '/') {
            items.push_back(std::move(item));
            from = tagEnd + 1;
            continue;
        }
        const size_t close = inner.find("</rdf:li>", tagEnd + 1);
        if (close == std::string::npos)
            break;
        item.text = inner.substr(tagEnd + 1, close - tagEnd - 1);
        items.push_back(std::move(item));
        from = close;
    }
    return items;
}

// The text of the property `name` in `xmp`, element or attribute form.
std::optional<std::string> getProperty(const std::string& xmp, const std::string& name, Shape shape)
{
    std::string value;
    if (auto span = elementSpan(xmp, name)) {
        const std::string element = xmp.substr(span->first, span->second - span->first);
        const size_t openEnd = element.find('>');
        if (openEnd == std::string::npos)
            return std::nullopt;
        // `<dc:title/>`: no value.
        if (openEnd > 0 && element[openEnd - 1] == '/')
            return std::nullopt;
        const std::string close = "</" + name + ">";
        if (element.size() < openEnd + 1 + close.size() || element.compare(element.size() - close.size(), close.size(), close) != 0)
            return std::nullopt;
        const std::string inner = element.substr(openEnd + 1, element.size() - openEnd - 1 - close.size());
        const std::vector<ListItem> items = listItems(inner);
        if (items.empty()) {
            // An empty `<rdf:Alt/>` or `<rdf:Seq></rdf:Seq>` has no value, not its markup.
            auto t = textValue(inner);
            if (!t)
                return std::nullopt;
            value = *t;
        } else if (shape == Shape::LangAlt) {
            const ListItem* chosen = &items.front();
            for (const ListItem& item : items)
                if (item.lang && *item.lang == "x-default") {
                    chosen = &item;
                    break;
                }
            auto t = textValue(chosen->text);
            if (!t)
                return std::nullopt;
            value = *t;
        } else {
            bool first = true;
            for (const ListItem& item : items) {
                auto t = textValue(item.text);
                if (!t || t->empty())
                    continue;
                if (!first)
                    value += "; ";
                value += *t;
                first = false;
            }
        }
    } else {
        auto attr = attributeSpan(xmp, name);
        if (!attr)
            return std::nullopt;
        value = unescape(trim(xmp.substr(attr->valueStart, attr->valueEnd - attr->valueStart)));
    }
    if (trim(value).empty())
        return std::nullopt;
    return value;
}

// `xmp` with a new `rdf:Description` holding `element` (and declaring its namespace) as the last
// description of the packet.
std::optional<std::string> insertDescription(const std::string& xmp, const std::string& name, const std::string& ns, const std::string& element)
{
    const size_t colon = name.find(':');
    if (colon == std::string::npos)
        return std::nullopt;
    const std::string prefix = name.substr(0, colon);
    const size_t at = xmp.rfind("</rdf:RDF>");
    if (at == std::string::npos)
        return std::nullopt;
    // Every description of a packet describes the same resource (XMP: one `rdf:about` value).
    std::string about;
    if (auto span = attributeSpan(xmp, "rdf:about"))
        about = xmp.substr(span->valueStart, span->valueEnd - span->valueStart);
    for (size_t i = 0; (i = about.find('"', i)) != std::string::npos; i += 6)
        about.replace(i, 1, "&quot;");
    std::string out;
    out.reserve(xmp.size() + element.size() + 128);
    out.append(xmp, 0, at);
    out += "<rdf:Description rdf:about=\"" + about + "\" xmlns:" + prefix + "=\"" + ns + "\">" + element + "</rdf:Description>\n";
    out.append(xmp, at, std::string::npos);
    return out;
}

// `xmp` with the property `name` (namespace `ns`) set to `value`, or removed when `value` is
// empty; none when nothing changes or the packet has no `rdf:RDF` to add the property to.
std::optional<std::string> setProperty(const std::string& xmp, const std::string& name, const std::string& ns, Shape shape, const std::string& value)
{
    std::optional<std::string> element;
    if (!value.empty()) {
        switch (shape) {
        case Shape::LangAlt:
            element = "<" + name + "><rdf:Alt><rdf:li xml:lang=\"x-default\">" + xmlEscape(value) + "</rdf:li></rdf:Alt></" + name + ">";
            break;
        case Shape::Seq:
            element = "<" + name + "><rdf:Seq><rdf:li>" + xmlEscape(value) + "</rdf:li></rdf:Seq></" + name + ">";
            break;
        case Shape::Text:
            element = "<" + name + ">" + xmlEscape(value) + "</" + name + ">";
            break;
        }
    }
    // The element form, `<dc:title>…</dc:title>` (or `<dc:title/>`): replaced where it stands, so
    // it keeps the namespace declaration of the description around it.
    if (auto span = elementSpan(xmp, name)) {
        return xmp.substr(0, span->first) + element.value_or("") + xmp.substr(span->second);
    }
    // The attribute form, `pdf:Keywords="…"` on an `rdf:Description`: only simple text can be
    // written there; a structured value moves to an element of its own.
    if (auto span = attributeSpan(xmp, name)) {
        if (shape == Shape::Text && !value.empty()) {
            std::string escaped = xmlEscape(value);
            if (span->quote == '\'') {
                for (size_t i = 0; (i = escaped.find('\'', i)) != std::string::npos; i += 6)
                    escaped.replace(i, 1, "&apos;");
            }
            return xmp.substr(0, span->valueStart) + escaped + xmp.substr(span->valueEnd);
        }
        std::string out = xmp.substr(0, span->start) + xmp.substr(span->valueEnd + 1);
        if (!element)
            return out;
        return insertDescription(out, name, ns, *element);
    }
    if (!element)
        return std::nullopt;
    return insertDescription(xmp, name, ns, *element);
}

// `xmp` without any occurrence of the properties `names`; none when none was there.
std::optional<std::string> removeAll(const std::string& xmp, const std::vector<std::string>& names)
{
    std::optional<std::string> out;
    for (const std::string& name : names) {
        // Each removal shortens the packet, so this ends.
        while (auto next = setProperty(out.value_or(xmp), name, "", Shape::Text, ""))
            out = std::move(*next);
    }
    return out;
}

// Whether `bytes` is well-formed UTF-8 (so it can be edited as text).
bool isValidUtf8(const std::string& bytes)
{
    size_t i = 0;
    const auto cont = [&](size_t k) { return i + k < bytes.size() && (static_cast<unsigned char>(bytes[i + k]) & 0xC0) == 0x80; };
    while (i < bytes.size()) {
        const unsigned char c = static_cast<unsigned char>(bytes[i]);
        if (c < 0x80) { ++i; continue; }
        if ((c & 0xE0) == 0xC0 && cont(1)) { i += 2; continue; }
        if ((c & 0xF0) == 0xE0 && cont(1) && cont(2)) { i += 3; continue; }
        if ((c & 0xF8) == 0xF0 && cont(1) && cont(2) && cont(3)) { i += 4; continue; }
        return false;
    }
    return true;
}

// The catalog's /Metadata as an indirect reference to a stream (a metadata stream is always
// indirect, §7.3.8; anything else is left alone): its object number, or 0.
int metadataStreamNum(fz_context* ctx, pdf_document* doc)
{
    int num = 0;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* root = catalog(c, doc);
        if (!root)
            return;
        pdf_obj* meta = pdf_dict_get(c, root, PDF_NAME(Metadata));
        if (!pdf_is_indirect(c, meta))
            return;
        if (pdf_obj_num_is_stream(c, doc, pdf_to_num(c, meta)))
            num = pdf_to_num(c, meta);
    });
    return num;
}

// The decoded packet of stream object `num`, at most MAX_XMP bytes and valid UTF-8; none
// otherwise.
std::optional<std::string> decodedPacket(fz_context* ctx, pdf_document* doc, int num)
{
    std::optional<std::string> text;
    guarded(ctx, [&](fz_context* c) {
        fz_stream* stm = pdf_open_stream_number(c, doc, num);
        StreamRef ref(c, stm);
        std::string bytes;
        unsigned char chunk[65536];
        while (true) {
            const size_t got = fz_read(c, stm, chunk, sizeof chunk);
            if (got == 0)
                break;
            if (bytes.size() + got > MAX_XMP)
                return;
            bytes.append(reinterpret_cast<const char*>(chunk), got);
        }
        if (isValidUtf8(bytes))
            text = std::move(bytes);
    });
    return text;
}

// Rewrite the catalog's XMP packet with `edit` (none: unchanged); whether it changed. Files
// without XMP and packets that can't be edited safely are left alone.
bool editPacket(fz_context* ctx, pdf_document* doc, const std::function<std::optional<std::string>(const std::string&)>& edit)
{
    const int num = metadataStreamNum(ctx, doc);
    if (!num)
        return false;
    const std::optional<std::string> xmp = decodedPacket(ctx, doc, num);
    if (!xmp)
        return false;
    const std::optional<std::string> updated = edit(*xmp);
    if (!updated)
        return false;
    // Written unfiltered, as PDF/A asks of metadata streams, so other tools can read it.
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* ref = pdf_new_indirect(c, doc, num, 0);
        pdf_dict_del(c, ref, PDF_NAME(DL));
        fz_buffer* buf = fz_new_buffer_from_copied_data(c, reinterpret_cast<const unsigned char*>(updated->data()), updated->size());
        pdf_update_stream(c, doc, ref, buf, 0);
        fz_drop_buffer(c, buf);
        pdf_drop_obj(c, ref);
    });
    return true;
}

} // namespace

std::optional<std::string> xmpInfoValue(fz_context* ctx, pdf_document* doc, const std::string& key)
{
    const auto p = propertyFor(key);
    if (!p)
        return std::nullopt;
    const int num = metadataStreamNum(ctx, doc);
    if (!num)
        return std::nullopt;
    const auto xmp = decodedPacket(ctx, doc, num);
    if (!xmp)
        return std::nullopt;
    return getProperty(*xmp, p->name, p->shape);
}

bool syncXmpInfo(fz_context* ctx, pdf_document* doc, const std::string& key, const std::string& value)
{
    if (auto p = propertyFor(key)) {
        return editPacket(ctx, doc, [&](const std::string& xmp) { return setProperty(xmp, p->name, p->ns, p->shape, value); });
    }
    if (isStandardInfoKey(key) || !isXmlName(key))
        return false;
    const std::string name = "pdfx:" + key;
    return editPacket(ctx, doc, [&](const std::string& xmp) -> std::optional<std::string> {
        // A custom property is left alone where `pdfx:` would not mean Adobe's schema (a packet
        // binding the prefix to another namespace keeps its own property), and in a packet that
        // declares PDF/A one is changed or removed where it stands but never added: PDF/A-1 to -3
        // allow a schema only when the packet describes it in an extension schema (ISO 19005-2
        // §6.6.2.3), so a new `pdfx:` property would end the file's conformance. /Info keeps it
        // either way.
        if (bindsPrefixElsewhere(xmp, "pdfx", PDFX))
            return std::nullopt;
        // A declaration counts whatever its value says (CDATA, markup): it is the claim that matters.
        if (!hasProperty(xmp, name) && hasProperty(xmp, "pdfaid:part"))
            return std::nullopt;
        return setProperty(xmp, name, PDFX, Shape::Text, value);
    });
}

bool removeXmpProperties(fz_context* ctx, pdf_document* doc, const std::vector<std::string>& names)
{
    return editPacket(ctx, doc, [&](const std::string& xmp) { return removeAll(xmp, names); });
}

// The document's XMP packet as UTF-8 text (Document Properties, the CLI); none without one.
std::optional<std::string> xmpPacket(fz_context* ctx, pdf_document* doc)
{
    const int num = metadataStreamNum(ctx, doc);
    return num ? decodedPacket(ctx, doc, num) : std::nullopt;
}


bool removeXmpCustomProperties(fz_context* ctx, pdf_document* doc, const std::vector<std::string>& keys)
{
    std::vector<std::string> names;
    for (const std::string& k : keys)
        names.push_back("pdfx:" + k);
    return editPacket(ctx, doc, [&](const std::string& xmp) -> std::optional<std::string> {
        // Unless the packet binds `pdfx` to another namespace, whose properties are its own.
        if (bindsPrefixElsewhere(xmp, "pdfx", PDFX))
            return std::nullopt;
        return removeAll(xmp, names);
    });
}

// The value of a document-information entry as text: /Info (where it is not blank), else the XMP
// packet (pdfcraft lib.rs `info`).
std::optional<std::string> infoValue(fz_context* ctx, pdf_document* doc, const std::string& key)
{
    std::string inInfo;
    guarded(ctx, [&](fz_context* c) {
        pdf_obj* info = pdf_resolve_indirect(c, pdf_dict_get(c, pdf_trailer(c, doc), PDF_NAME(Info)));
        if (!pdf_is_dict(c, info))
            return;
        pdf_obj* v = pdf_resolve_indirect(c, pdf_dict_gets(c, info, key.c_str()));
        if (pdf_is_string(c, v))
            inInfo = pdf_to_text_string(c, v);
    });
    // Files that state it only in their XMP packet (#2373).
    std::string trimmed = inInfo;
    trimmed.erase(std::remove(trimmed.begin(), trimmed.end(), '\0'), trimmed.end());
    if (!trim(trimmed).empty())
        return inInfo;
    return xmpInfoValue(ctx, doc, key);
}

} // namespace pdfbin::organize
