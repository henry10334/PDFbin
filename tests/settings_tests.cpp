// Checks for core::Settings (INI round trip, parsing) and core::AppSettings (clamping). Portable:
// compiled into geom_tests and run on the host as well as on Windows.
#include "core/app_settings.h"
#include "core/settings.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

std::wstring tempFile()
{
    static int n = 0;
    const std::filesystem::path p = std::filesystem::temp_directory_path() /
                                    ("pdfbin-settings-test-" + std::to_string(++n) + ".ini");
    return p.wstring();
}

} // namespace

// Returns the number of failed checks.
int runSettingsTests()
{
    using namespace pdfbin::core;

    // A missing file leaves the store untouched and reports failure.
    const std::wstring missing = tempFile();
    {
        Settings s;
        s.setInteger("General", "Keep", 7);
        CHECK(!s.loadFrom(missing));
        CHECK(s.integer("General", "Keep", 0) == 7);
    }

    // Round trip through the file, including quoting of awkward values and UTF-8.
    const std::wstring path = tempFile();
    {
        Settings s;
        s.setText("General", "Name", L"Zo\u00e9 = \"pdf\"; ok");
        s.setInteger("Documents", "Zoom", 2);
        s.setFlag("Documents", "Gaps", false);
        s.setText("Window", "Empty", L"");
        s.setInteger("Window", "Neg", -1230);
        CHECK(s.saveTo(path));
        Settings r;
        CHECK(r.loadFrom(path));
        CHECK(r.text("General", "Name") == L"Zo\u00e9 = \"pdf\"; ok");
        CHECK(r.integer("Documents", "Zoom", 9) == 2);
        CHECK(r.flag("Documents", "Gaps", true) == false);
        CHECK(r.text("Window", "Empty", L"x") == L"");
        CHECK(r.integer("Window", "Neg", 0) == -1230);
        CHECK(r.integer("Documents", "Missing", 42) == 42);
        CHECK(r.text("Nope", "Key", L"dflt") == L"dflt");
        CHECK(!std::filesystem::exists(std::filesystem::path(path + L".tmp")));
    }

    // A hand-edited file: comments, blank lines, CRLF, stray spaces, junk lines.
    {
        std::ofstream out(std::filesystem::path(path), std::ios::binary);
        out << "; comment\r\n[Appearance]\r\n  Theme = 2  \r\n\r\n[Documents]\r\nDefaultZoom = abc\r\n"
               "Gaps = 0\r\nno equals sign here\r\n# another comment\r\n";
        out.close();
        Settings r;
        CHECK(r.loadFrom(path));
        CHECK(r.integer("Appearance", "Theme", 0) == 2);
        CHECK(r.integer("Documents", "DefaultZoom", 5) == 5);     // junk -> fallback
        CHECK(r.flag("Documents", "Gaps", true) == false);
    }

    // AppSettings round trip.
    {
        AppSettings a;
        a.theme = 2;
        a.openInNewTab = false;
        a.crashRecovery = false;
        a.defaultZoom = 1;
        a.defaultDisplay = 1;
        a.continuousScrolling = false;
        a.showGaps = false;
        a.alwaysDefaultView = true;
        a.scrollSpeed = 2;
        a.toolsPane = false;
        a.windowX = 10;
        a.windowY = 20;
        a.windowWidth = 1300;
        a.windowHeight = 800;
        a.windowMaximized = true;
        Settings s;
        a.save(s);
        CHECK(s.saveTo(path));
        Settings r;
        CHECK(r.loadFrom(path));
        AppSettings b;
        b.load(r);
        CHECK(b == a);
    }

    // Out-of-range values fall back to the defaults instead of corrupting the UI state.
    {
        Settings s;
        s.setInteger("Appearance", "Theme", 9);
        s.setInteger("Documents", "DefaultDisplay", -1);
        AppSettings a;
        a.load(s);
        CHECK(a.theme == AppSettings{}.theme);
        CHECK(a.defaultDisplay == AppSettings{}.defaultDisplay);
    }
    // Builds before 20 stored the display and scrolling together: 2 / 3 meant continuous.
    {
        Settings s;
        s.setInteger("Documents", "DefaultDisplay", 3);
        AppSettings a;
        a.load(s);
        CHECK(a.defaultDisplay == 1 && a.continuousScrolling);
        s.setInteger("Documents", "DefaultDisplay", 2);
        a.load(s);
        CHECK(a.defaultDisplay == 0 && a.continuousScrolling);
        s.setInteger("Documents", "DefaultDisplay", 1);
        a.load(s);
        CHECK(a.defaultDisplay == 1 && !a.continuousScrolling);
        s.setFlag("Documents", "ContinuousScrolling", true);
        a.load(s);
        CHECK(a.defaultDisplay == 1 && a.continuousScrolling);
    }

    // Path helpers.
    CHECK(Settings::directoryOf(Settings::join(L"base", L"settings.ini")) == L"base");

    std::error_code ec;
    std::filesystem::remove(std::filesystem::path(path), ec);
    return g_failures;
}
