#include "core/settings.h"

#include <cwchar>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

namespace pdfbin::core {

namespace {

std::string trim(const std::string& s)
{
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r'))
        ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r'))
        --e;
    return s.substr(b, e - b);
}

std::wstring trimW(const std::wstring& s)
{
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == L' ' || s[b] == L'\t' || s[b] == L'\r'))
        ++b;
    while (e > b && (s[e - 1] == L' ' || s[e - 1] == L'\t' || s[e - 1] == L'\r'))
        --e;
    return s.substr(b, e - b);
}

// Minimal UTF-8 <-> UTF-16 conversion (file paths may contain any character).
std::wstring utf8ToWide(const std::string& s)
{
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        unsigned int cp = 0;
        int extra = 0;
        if (c < 0x80) { cp = c; extra = 0; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else { out.push_back(L'?'); ++i; continue; }
        if (extra && i + static_cast<size_t>(extra) >= s.size()) {   // truncated sequence at the end
            out.push_back(L'?');
            break;
        }
        bool bad = false;
        for (int k = 1; k <= extra; ++k) {
            const unsigned char cc = static_cast<unsigned char>(s[i + static_cast<size_t>(k)]);
            if ((cc & 0xC0) != 0x80) { bad = true; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (extra == 1 && cp < 0x80)
            bad = true;   // overlong encoding
        else if (extra == 2 && cp < 0x800)
            bad = true;
        else if (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF))
            bad = true;
        if (cp >= 0xD800 && cp <= 0xDFFF)
            bad = true;   // surrogate half encoded directly
        if (bad) { out.push_back(L'?'); ++i; continue; }
        i += static_cast<size_t>(extra) + 1;
        if (cp < 0x10000) {
            out.push_back(static_cast<wchar_t>(cp));
        } else {
            cp -= 0x10000;
            out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
        }
    }
    return out;
}

std::string wideToUtf8(const std::wstring& s)
{
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned int cp = static_cast<unsigned int>(s[i]) & 0xFFFF;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < s.size()) {
            const unsigned int lo = static_cast<unsigned int>(s[i + 1]) & 0xFFFF;
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                ++i;
            }
        }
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
    return out;
}

// Section and key names are ASCII identifiers; anything else is kept as '?'.
std::string narrow(const std::wstring& s)
{
    std::string out;
    for (wchar_t c : s)
        out.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    return out;
}

bool readAll(const std::wstring& path, std::string& out)
{
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    if (!in)
        return false;
    std::ostringstream bytes;
    bytes << in.rdbuf();
    out = bytes.str();
    return true;
}

bool writeAll(const std::wstring& path, const std::string& data)
{
    std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

} // namespace

bool Settings::loadFrom(const std::wstring& path)
{
    std::string bytes;
    if (!readAll(path, bytes))
        return false;
    std::wstring text = utf8ToWide(bytes);
    if (!text.empty() && text.front() == L'\uFEFF')
        text.erase(text.begin());

    m_sections.clear();
    std::string section;
    std::wistringstream lines(text);
    std::wstring line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        line = trimW(line);
        if (line.empty() || line.front() == L';' || line.front() == L'#')
            continue;
        if (line.front() == L'[' && line.back() == L']') {
            section = trim(narrow(line.substr(1, line.size() - 2)));
            continue;
        }
        const size_t eq = line.find(L'=');
        if (eq == std::wstring::npos)
            continue;
        const std::wstring key = trimW(line.substr(0, eq));
        std::wstring value = trimW(line.substr(eq + 1));
        if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
            value = value.substr(1, value.size() - 2);
        if (key.empty())
            continue;
        m_sections[section][narrow(key)] = value;
    }
    return true;
}

bool Settings::saveTo(const std::wstring& path) const
{
    std::string out = "\xEF\xBB\xBF";     // UTF-8 BOM: Notepad and editors detect the encoding
    out += "; PDFbin settings. Written by the application - edit it while PDFbin is closed.\n";
    for (const auto& [section, values] : m_sections) {
        out += "\n[" + section + "]\n";
        for (const auto& [key, value] : values) {
            const std::string v = wideToUtf8(value);
            const bool quote = v.empty() || v.front() == ' ' || v.back() == ' ' ||
                               v.find(';') != std::string::npos || v.find('#') != std::string::npos ||
                               v.find('"') != std::string::npos;
            out += key + " = " + (quote ? "\"" + v + "\"" : v) + "\n";
        }
    }
    const std::filesystem::path target(path);
    const std::filesystem::path temp(path + L".tmp");
    if (!writeAll(temp.wstring(), out))
        return false;
    std::error_code ec;
    std::filesystem::rename(temp, target, ec);
    if (ec) {
        std::filesystem::remove(temp, ec);
        return false;
    }
    return true;
}

std::wstring Settings::text(const char* section, const char* key, const std::wstring& fallback) const
{
    const auto s = m_sections.find(section);
    if (s == m_sections.end())
        return fallback;
    const auto v = s->second.find(key);
    return v == s->second.end() ? fallback : v->second;
}

int Settings::integer(const char* section, const char* key, int fallback) const
{
    const std::wstring v = text(section, key, L"");
    if (v.empty())
        return fallback;
    wchar_t* end = nullptr;
    const long n = std::wcstol(v.c_str(), &end, 10);
    return end && *end == L'\0' ? static_cast<int>(n) : fallback;
}

bool Settings::flag(const char* section, const char* key, bool fallback) const
{
    return integer(section, key, fallback ? 1 : 0) != 0;
}

void Settings::setText(const char* section, const char* key, const std::wstring& value)
{
    m_sections[section][key] = value;
}

std::wstring Settings::directoryOf(const std::wstring& path)
{
    const std::filesystem::path p(path);
    return p.has_parent_path() ? p.parent_path().wstring() : std::wstring();
}

std::wstring Settings::join(const std::wstring& directory, const std::wstring& name)
{
    std::filesystem::path p(directory);
    p /= name;
    return p.wstring();
}

} // namespace pdfbin::core
