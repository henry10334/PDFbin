// Persisted application settings: an ordered section / key / value store saved as INI-style
// text (UTF-8 with a BOM, "key = value", ';' comments). Portable: no Win32 here - the shell
// decides the file path (%APPDATA%\PDFbin\settings.ini) and owns when to read and write it.
#pragma once
#include <map>
#include <string>

namespace pdfbin::core {

class Settings {
public:
    using Section = std::map<std::string, std::wstring>;
    using Store = std::map<std::string, Section>;

    // Reads the file. Returns false when it is missing or unreadable; the store is unchanged then,
    // so a fresh installation simply keeps the defaults.
    bool loadFrom(const std::wstring& path);
    // Writes <path>.tmp first, then replaces <path> with it, so a crash never leaves a torn file.
    bool saveTo(const std::wstring& path) const;

    void clear() noexcept { m_sections.clear(); }
    bool empty() const noexcept { return m_sections.empty(); }
    const Store& sections() const noexcept { return m_sections; }

    std::wstring text(const char* section, const char* key, const std::wstring& fallback = L"") const;
    int integer(const char* section, const char* key, int fallback) const;       // fallback unless the value parses
    bool flag(const char* section, const char* key, bool fallback) const;

    void setText(const char* section, const char* key, const std::wstring& value);
    void setInteger(const char* section, const char* key, int value) { setText(section, key, std::to_wstring(value)); }
    void setFlag(const char* section, const char* key, bool value) { setInteger(section, key, value ? 1 : 0); }

    static std::wstring directoryOf(const std::wstring& path);                   // no trailing separator
    static std::wstring join(const std::wstring& directory, const std::wstring& name);

private:
    Store m_sections;
};

} // namespace pdfbin::core
