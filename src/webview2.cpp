// PDFbin - embedded Chromium (WebView2) popup. See webview2.h for the approach.
#include "webview2.h"

#include <objbase.h>   // `interface` macro, IID/IUnknown types - before the WebView2 SDK header
#include <algorithm>
#include <string>
#include <vector>

#include "../third_party/webview2/WebView2.h"

#pragma comment(lib, "shlwapi.lib")

namespace pdfbin::wv {

namespace {

// IID_IUnknown without pulling in uuid.lib/INITGUID: {00000000-0000-0000-C000-000000000046}.
const GUID kIUnknown = { 0x00000000, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };

typedef HRESULT(STDAPICALLTYPE* PFNCreateEnvWithOptions)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
                                                         ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

HMODULE g_loader = nullptr;
std::wstring g_browserDir;   // folder with msedgewebview2.exe when a fixed-version runtime is used

// Directory of the running exe, so a bundled runtime in <exe>\WebView2\ can be found.
std::wstring exeDir()
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p = path;
    const size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring(L".") : p.substr(0, slash);
}

// Adds every <base>\<sub> version folder (newest first) to `versions`.
void addVersionFolders(const std::wstring& base, std::vector<std::wstring>& versions)
{
    const std::wstring pattern = base + L"*";
    WIN32_FIND_DATAW fd{};
    if (HANDLE f = FindFirstFileW(pattern.c_str(), &fd); f != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.')
                versions.push_back(base + fd.cFileName);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
}

// ---- runtime folder discovery -------------------------------------------------
// A folder counts as a usable fixed-version runtime only when it holds BOTH
// WebView2Loader.dll and msedgewebview2.exe (the completeness check also used by
// tools/fetch_webview2_runtime.ps1). Accepting a loader-only folder would pin
// g_browserDir to a folder with no browser executable, environment creation would
// then fail silently, and the user would be left with a blank overlay.

bool fileExists(const std::wstring& path)
{
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring withSep(std::wstring dir)
{
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/')
        dir += L'\\';
    return dir;
}

bool isRuntimeFolder(const std::wstring& dir)
{
    const std::wstring d = withSep(dir);
    return fileExists(d + L"WebView2Loader.dll") && fileExists(d + L"msedgewebview2.exe");
}

void addIfRuntime(std::vector<std::wstring>& out, const std::wstring& dir)
{
    if (isRuntimeFolder(dir))
        out.push_back(withSep(dir));
}

// Adds every complete runtime in a <base><version> subfolder, newest version first.
void addVersionRuntimes(const std::wstring& base, std::vector<std::wstring>& out)
{
    std::vector<std::wstring> subs;
    addVersionFolders(base, subs);
    std::sort(subs.rbegin(), subs.rend());
    for (const std::wstring& s : subs)
        addIfRuntime(out, s);
}

// Case-insensitive "does this folder name mention WebView2 / FixedVersion".
bool nameMentionsRuntime(const std::wstring& name)
{
    std::wstring n = name;
    for (wchar_t& c : n)
        if (c >= L'A' && c <= L'Z')
            c = static_cast<wchar_t>(c + (L'a' - L'A'));
    return n.find(L"webview2") != std::wstring::npos || n.find(L"fixedversion") != std::wstring::npos;
}

// Scans the direct subfolders of `base` (must end with a separator):
//   - any complete runtime folder, whatever its name (a loose fixed-version runtime
//     dropped beside the app, e.g. in a folder named only by its version), and
//   - <version> subfolders of a WebView2/FixedVersion-named folder
//     (e.g. WebView2Runtime\<version>\, Microsoft.WebView2.FixedVersionRuntime.*\).
void addDirectRuntimes(const std::wstring& base, std::vector<std::wstring>& out)
{
    WIN32_FIND_DATAW fd{};
    if (HANDLE f = FindFirstFileW((base + L"*").c_str(), &fd); f != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.') {
                const std::wstring sub = base + fd.cFileName;
                addIfRuntime(out, sub);
                if (nameMentionsRuntime(fd.cFileName))
                    addVersionRuntimes(withSep(sub), out);
            }
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
}

// Loads WebView2Loader.dll from the first complete runtime found, in this order:
//   1. bundled in the app folder:      <exe>\WebView2\<version>\   (installer layout),
//      a loose <exe>\WebView2\, the exe's own folder, or any complete runtime folder
//      inside <exe>\;
//   2. portable layout - BESIDE the main folder (a sibling of it):
//      <parent>\WebView2\<version>\, <parent>\WebView2\, or any complete runtime folder
//      directly under <parent>\, so a portable copy shows results in-app without a
//      system-wide runtime install;
//   3. the installed Evergreen runtime (registry version, else the newest folder under
//      the Application dir);
//   4. last resort: a loader DLL next to the exe / on PATH with the default (registry)
//      browser lookup. Tried last so a loader-only copy beside the exe cannot shadow a
//      bundled/sibling fixed-version runtime.
HMODULE loadLoader()
{
    if (g_loader)
        return g_loader;
    const std::wstring exe = exeDir();
    const std::wstring exeRoot = withSep(exe);
    std::vector<std::wstring> candidates;
    // 1. Bundled / loose runtime inside the app folder.
    addVersionRuntimes(exeRoot + L"WebView2\\", candidates);
    addIfRuntime(candidates, exeRoot + L"WebView2");
    addDirectRuntimes(exeRoot, candidates);
    addIfRuntime(candidates, exe);
    // 2. Portable: a fixed-version runtime placed beside (a sibling of) the main folder.
    if (const size_t sl = exe.find_last_of(L"\\/"); sl != std::wstring::npos && sl > 0) {
        const std::wstring parentRoot = withSep(exe.substr(0, sl));
        addVersionRuntimes(parentRoot + L"WebView2\\", candidates);
        addIfRuntime(candidates, parentRoot + L"WebView2");
        addDirectRuntimes(parentRoot, candidates);
    }
    // 3. Installed Evergreen runtime.
    const wchar_t* kEdgeKey = L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
    const wchar_t* kBases[] = { L"C:\\Program Files (x86)\\Microsoft\\EdgeWebView\\Application\\",
                                L"C:\\Program Files\\Microsoft\\EdgeWebView\\Application\\" };
    for (const wchar_t* base : kBases) {
        wchar_t pv[64] = {};
        DWORD sz = sizeof(pv);
        for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE }) {
            sz = sizeof(pv);
            if (RegGetValueW(root, kEdgeKey, L"pv", RRF_RT_REG_SZ, nullptr, pv, &sz) == ERROR_SUCCESS && pv[0]) {
                addIfRuntime(candidates, std::wstring(base) + pv);
                break;
            }
        }
        addVersionRuntimes(base, candidates);
    }
    for (const std::wstring& v : candidates) {
        if (HMODULE h = LoadLibraryW((v + L"WebView2Loader.dll").c_str())) {
            g_browserDir = v;   // fixed-version runtime: the browser folder must be passed explicitly
            g_loader = h;
            return h;
        }
    }
    if (HMODULE h = LoadLibraryW(L"WebView2Loader.dll")) {
        g_loader = h;           // default (registry) browser lookup
        return h;
    }
    return nullptr;
}

PFNCreateEnvWithOptions loaderCreateEnv()
{
    if (!g_loader)
        g_loader = loadLoader();
    if (!g_loader)
        return nullptr;
    return reinterpret_cast<PFNCreateEnvWithOptions>(GetProcAddress(g_loader, "CreateCoreWebView2EnvironmentWithOptions"));
}

struct Popup {
    ICoreWebView2Controller* controller = nullptr;
    ICoreWebView2* web = nullptr;
    std::wstring url;
};

// Minimal COM handlers. Only Invoke is ever called by WebView2; QueryInterface answers IUnknown.
class ControllerHandler : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
public:
    explicit ControllerHandler(HWND hwnd) : m_hwnd(hwnd) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override { return --m_ref; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualGUID(riid, kIUnknown)) {
            *ppv = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT error, ICoreWebView2Controller* controller) override
    {
        if (FAILED(error) || !controller) {
            DestroyWindow(m_hwnd);   // drop the blank view; the shell shows its fallback panel
            return S_OK;
        }
        Popup* p = reinterpret_cast<Popup*>(GetWindowLongPtrW(m_hwnd, GWLP_USERDATA));
        if (!p)
            return S_OK;
        p->controller = controller;   // the controller's initial reference is ours
        RECT rc{};
        GetClientRect(m_hwnd, &rc);
        controller->put_Bounds(rc);
        controller->put_IsVisible(TRUE);
        if (FAILED(controller->get_CoreWebView2(&p->web)) || !p->web) {
            DestroyWindow(m_hwnd);   // WM_DESTROY releases controller/web and deletes the Popup
            return S_OK;
        }
        if (!p->url.empty())
            p->web->Navigate(p->url.c_str());
        return S_OK;
    }
private:
    HWND m_hwnd;
    ULONG m_ref = 1;
};

class EnvHandler : public ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
public:
    explicit EnvHandler(HWND hwnd) : m_hwnd(hwnd) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override { return --m_ref; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (IsEqualGUID(riid, kIUnknown)) {
            *ppv = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT error, ICoreWebView2Environment* env) override
    {
        if (SUCCEEDED(error) && env) {
            env->CreateCoreWebView2Controller(m_hwnd, new ControllerHandler(m_hwnd));
            return S_OK;
        }
        // Environment creation failed (e.g. the selected runtime folder has no usable
        // browser executable): destroy the just-created view window instead of leaving a
        // blank overlay up forever. WM_DESTROY deletes the Popup; the shell detects the
        // dead HWND and falls back to its "open in browser" panel.
        DestroyWindow(m_hwnd);
        return S_OK;
    }
private:
    HWND m_hwnd;
    ULONG m_ref = 1;
};

LRESULT CALLBACK popupProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_CREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return 0;
    }
    Popup* p = reinterpret_cast<Popup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_SIZE:
        if (p && p->controller) {
            RECT rc{ 0, 0, LOWORD(lParam), HIWORD(lParam) };
            p->controller->put_Bounds(rc);
        }
        return 0;
    case WM_DESTROY:
        if (p) {
            if (p->web) { p->web->Release(); p->web = nullptr; }
            if (p->controller) { p->controller->Close(); p->controller->Release(); p->controller = nullptr; }
            delete p;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

bool registerClass(HINSTANCE inst)
{
    WNDCLASSW wc{};
    if (GetClassInfoW(inst, L"PDFbinAiView", &wc))
        return true;
    wc.lpfnWndProc = popupProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"PDFbinAiView";
    return RegisterClassW(&wc) != 0;
}

} // namespace

bool available()
{
    // Go through loaderCreateEnv(), which caches g_loader. (Reading g_loader here after a
    // bare loadLoader() call returned false forever: loadLoader() assigned it only via
    // loaderCreateEnv(), so this GetProcAddress ran on a null module handle.)
    return loaderCreateEnv() != nullptr;
}

HWND showPopup(HINSTANCE inst, HWND owner, int x, int y, int w, int h, const std::wstring& url)
{
    PFNCreateEnvWithOptions createEnv = loaderCreateEnv();
    if (!createEnv || !registerClass(inst))
        return nullptr;
    Popup* p = new Popup();
    p->url = url;
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, L"PDFbinAiView", L"PDFbin - web / AI search", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                                x, y, w, h, owner, nullptr, inst, p);
    if (!hwnd) {
        delete p;
        return nullptr;
    }
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    // The webview's own user-data folder, so a signed-in Google session is kept between runs.
    wchar_t appData[MAX_PATH] = {};
    std::wstring userData;
    if (GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH))
        userData = std::wstring(appData) + L"\\PDFbin\\WebView2";
    CreateDirectoryW((std::wstring(appData) + L"\\PDFbin").c_str(), nullptr);
    if (!userData.empty())
        CreateDirectoryW(userData.c_str(), nullptr);
    if (FAILED(createEnv(g_browserDir.empty() ? nullptr : g_browserDir.c_str(),
                         userData.empty() ? nullptr : userData.c_str(), nullptr, new EnvHandler(hwnd)))) {
        DestroyWindow(hwnd);   // deletes the Popup via WM_DESTROY
        return nullptr;        // caller falls back to the external-browser panel
    }
    return hwnd;
}

HWND showEmbedded(HINSTANCE inst, HWND parent, int x, int y, int w, int h, const std::wstring& url)
{
    PFNCreateEnvWithOptions createEnv = loaderCreateEnv();
    if (!createEnv || !parent || !registerClass(inst))
        return nullptr;
    Popup* p = new Popup();
    p->url = url;
    // A child window: the view renders inside the app's own client area as an overlay.
    HWND hwnd = CreateWindowExW(0, L"PDFbinAiView", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                                x, y, w, h, parent, nullptr, inst, p);
    if (!hwnd) {
        delete p;
        return nullptr;
    }
    UpdateWindow(hwnd);
    wchar_t appData[MAX_PATH] = {};
    std::wstring userData;
    if (GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH))
        userData = std::wstring(appData) + L"\\PDFbin\\WebView2";
    CreateDirectoryW((std::wstring(appData) + L"\\PDFbin").c_str(), nullptr);
    if (!userData.empty())
        CreateDirectoryW(userData.c_str(), nullptr);
    if (FAILED(createEnv(g_browserDir.empty() ? nullptr : g_browserDir.c_str(),
                         userData.empty() ? nullptr : userData.c_str(), nullptr, new EnvHandler(hwnd)))) {
        DestroyWindow(hwnd);   // deletes the Popup via WM_DESTROY
        return nullptr;        // caller falls back to the external-browser panel
    }
    return hwnd;
}

void move(HWND view, int x, int y, int w, int h)
{
    if (view)
        SetWindowPos(view, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void close(HWND view)
{
    if (view)
        DestroyWindow(view);
}

} // namespace pdfbin::wv
