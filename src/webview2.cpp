// PDFbin - embedded Chromium (WebView2) popup. See webview2.h for the approach.
#include "webview2.h"

#include <objbase.h>   // `interface` macro, IID/IUnknown types - before the WebView2 SDK header
#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "../third_party/webview2/WebView2.h"

#pragma comment(lib, "shlwapi.lib")

namespace pdfbin::wv {

namespace {

// IID_IUnknown without pulling in uuid.lib/INITGUID: {00000000-0000-0000-C000-000000000046}.
const GUID kIUnknown = { 0x00000000, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
// The handlers' own IIDs, hardcoded from their MIDL_INTERFACE uuids in third_party/webview2/WebView2.h:
//   ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler  4e8a3389-c9d8-4bd2-b6b5-124fee6cc14d
//   ICoreWebView2CreateCoreWebView2ControllerCompletedHandler   6c4819f3-c9b7-4260-8127-c9f5bde7f68c
// (Referencing the SDK's IID_ variables would need an import library; the app loads the loader
// dynamically instead. Answering QI for the real IIDs matters: a runtime that QIs the handler for
// its interface and gets E_NOINTERFACE can fail the creation outright.)
const GUID kIidEnvHandler = { 0x4e8a3389, 0xc9d8, 0x4bd2, { 0xb6, 0xb5, 0x12, 0x4f, 0xee, 0x6c, 0xc1, 0x4d } };
const GUID kIidControllerHandler = { 0x6c4819f3, 0xc9b7, 0x4260, { 0x81, 0x27, 0xc9, 0xf5, 0xbd, 0xe7, 0xf6, 0x8c } };

// Posted to a view window to destroy it *later*, from the message loop. WebView2 completion
// callbacks and paint-time button handling must never DestroyWindow synchronously: destroying
// the window re-enters window destruction (and controller Close()) inside Chromium's callback
// frame or inside WM_PAINT rendering, which is how the app used to crash.
constexpr UINT kMsgDestroyView = WM_APP + 0x2A1;

void debugLog(const std::wstring& msg)
{
    OutputDebugStringW((L"[PDFbin] " + msg + L"\n").c_str());
}

void postDestroyView(HWND hwnd)
{
    if (hwnd && IsWindow(hwnd))
        PostMessageW(hwnd, kMsgDestroyView, 0, 0);
}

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
    if (!isRuntimeFolder(dir))
        return;
    const std::wstring d = withSep(dir);
    if (std::find(out.begin(), out.end(), d) == out.end())
        out.push_back(d);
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
//   1. the exe's own folder and each ancestor folder up to the drive root, nearest first.
//      At every level it tries <level>\WebView2\<version>\ (the installer layout
//      {app}\WebView2\<version>\, and the portable VS layout where PDFbin.exe sits in
//      <root>\x64\Release\ beside <root>\webview2\<version>\), a loose <level>\WebView2\,
//      the level folder itself, and any complete runtime folder directly under it;
//   2. the installed Evergreen runtime (registry version, else the newest folder under
//      the Application dir);
//   3. last resort: a loader DLL next to the exe / on PATH with the default (registry)
//      browser lookup. Tried last so a loader-only copy beside the exe cannot shadow a
//      bundled/sibling fixed-version runtime.
HMODULE loadLoader()
{
    if (g_loader)
        return g_loader;
    std::vector<std::wstring> candidates;
    // 1. Bundled / portable layouts: walk from the exe's folder up through its ancestors
    //    (exe folder, then parent, grandparent, ... up to the drive root). The installer
    //    puts the runtime in <exe>\WebView2\<version>\; a portable VS build puts the exe
    //    in <root>\x64\Release\ with the runtime in <root>\webview2\<version>\ (two levels
    //    up), and a hand-packed portable copy may keep it beside the main folder. Windows
    //    paths are case-insensitive, so a lowercase `webview2` folder matches `WebView2`.
    for (std::wstring dir = exeDir(); !dir.empty();) {
        const std::wstring root = withSep(dir);
        addVersionRuntimes(root + L"WebView2\\", candidates);
        addIfRuntime(candidates, root + L"WebView2");
        addIfRuntime(candidates, dir);
        addDirectRuntimes(root, candidates);
        if (const size_t sl = dir.find_last_of(L"\\/"); sl != std::wstring::npos && sl > 0)
            dir = dir.substr(0, sl);
        else
            break;
    }
    // 2. Installed Evergreen runtime.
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
            debugLog(L"WebView2 runtime folder: " + v);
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
    bool dead = false;   // set by WM_DESTROY before anything is released
};

// The Popup for a live view window, or nullptr when the window is gone (closed while a
// WebView2 environment/controller creation was still in flight). Every callback must go
// through this: touching Chromium APIs with a dead HWND used to crash the whole app.
Popup* popupFor(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd))
        return nullptr;
    return reinterpret_cast<Popup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

// Minimal COM handlers. QueryInterface answers IUnknown and the handler's own IID (see
// kIidEnvHandler/kIidControllerHandler above). Release never deletes `this`: the exact
// refcount transfer in the loader's async callbacks is not relied upon (freeing here risks
// a use-after-free if the runtime Releases again after Invoke returns), and one small leaked
// handler per view attempt is harmless - the shell reuses a live view via navigate().
class ControllerHandler : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
public:
    explicit ControllerHandler(HWND hwnd) : m_hwnd(hwnd) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override { return m_ref > 0 ? --m_ref : 0; }   // never deletes (see above)
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualGUID(riid, kIUnknown) || IsEqualGUID(riid, kIidControllerHandler)) {
            *ppv = static_cast<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT error, ICoreWebView2Controller* controller) override
    {
        if (FAILED(error) || !controller) {
            wchar_t buf[128] = {};
            swprintf_s(buf, L"WebView2 controller creation failed: 0x%08lX", static_cast<unsigned long>(error));
            debugLog(buf);
            if (controller)
                controller->Release();   // creation failed: hand the initial reference straight back
            postDestroyView(m_hwnd);     // deferred: destroying the window inside this callback is unsafe
            return S_OK;
        }
        Popup* p = popupFor(m_hwnd);
        if (!p) {   // the view window is gone (closed while creation was in flight)
            controller->Release();
            return S_OK;
        }
        p->controller = controller;   // the controller's initial reference is ours
        RECT rc{};
        GetClientRect(m_hwnd, &rc);
        controller->put_Bounds(rc);
        controller->put_IsVisible(TRUE);
        if (FAILED(controller->get_CoreWebView2(&p->web)) || !p->web) {
            debugLog(L"WebView2 controller has no CoreWebView2 instance");
            postDestroyView(m_hwnd);   // WM_DESTROY (later, from the message loop) releases controller/web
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
    ULONG STDMETHODCALLTYPE Release() override { return m_ref > 0 ? --m_ref : 0; }   // never deletes (see above)
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualGUID(riid, kIUnknown) || IsEqualGUID(riid, kIidEnvHandler)) {
            *ppv = static_cast<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT error, ICoreWebView2Environment* env) override
    {
        if (FAILED(error) || !env) {
            wchar_t buf[128] = {};
            swprintf_s(buf, L"WebView2 environment creation failed: 0x%08lX", static_cast<unsigned long>(error));
            debugLog(buf);
            // Deferred destroy instead of a blank overlay forever; the shell detects the
            // dead HWND and falls back to its "open in browser" panel.
            postDestroyView(m_hwnd);
            return S_OK;
        }
        // The view may have been closed while the environment was starting up: never call
        // CreateCoreWebView2Controller for a dead HWND (that used to crash the whole app).
        if (!popupFor(m_hwnd))
            return S_OK;
        if (FAILED(env->CreateCoreWebView2Controller(m_hwnd, new ControllerHandler(m_hwnd))))
            postDestroyView(m_hwnd);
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
    if (msg == kMsgDestroyView) {   // deferred destroy posted by a WebView2 callback or the shell
        DestroyWindow(hwnd);
        return 0;
    }
    Popup* p = reinterpret_cast<Popup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_SIZE:
        if (p && !p->dead && p->controller) {
            RECT rc{ 0, 0, LOWORD(lParam), HIWORD(lParam) };
            p->controller->put_Bounds(rc);
        }
        return 0;
    case WM_DESTROY:
        if (p) {
            // Detach first: any WebView2 callback re-entered from Close()/Release() below
            // (or fired later for this dead HWND) must find no Popup and bail out, instead
            // of dereferencing a deleted one.
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            p->dead = true;
            if (p->web) { p->web->Release(); p->web = nullptr; }
            if (p->controller) {
                ICoreWebView2Controller* c = p->controller;
                p->controller = nullptr;
                c->Close();
                c->Release();
            }
            delete p;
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

// The webview's own user-data folder, so a signed-in Google session is kept between runs.
// APPDATA normally; temp when APPDATA is missing (so a Program Files install stays writable).
std::wstring webViewUserDataFolder()
{
    wchar_t buf[MAX_PATH] = {};
    std::wstring base;
    if (GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH) && buf[0])
        base = buf;
    else if (GetTempPathW(MAX_PATH, buf) && buf[0])
        base = buf;
    if (base.empty())
        return {};
    CreateDirectoryW((withSep(base) + L"PDFbin").c_str(), nullptr);
    const std::wstring dir = withSep(base) + L"PDFbin\\WebView2";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

// Starts environment creation for a fresh view window. Note creation is async: S_OK here only
// means the request was accepted - real failures (bad runtime folder, user-data folder locked
// by another WebView2) arrive later in EnvHandler::Invoke, which posts a deferred destroy.
bool startEnvironment(HWND hwnd)
{
    PFNCreateEnvWithOptions createEnv = loaderCreateEnv();
    if (!createEnv)
        return false;
    const std::wstring userData = webViewUserDataFolder();
    return SUCCEEDED(createEnv(g_browserDir.empty() ? nullptr : g_browserDir.c_str(),
                               userData.empty() ? nullptr : userData.c_str(),
                               nullptr, new EnvHandler(hwnd)));
}

HWND showPopup(HINSTANCE inst, HWND owner, int x, int y, int w, int h, const std::wstring& url)
{
    if (!loaderCreateEnv() || !registerClass(inst))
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
    if (!startEnvironment(hwnd)) {
        DestroyWindow(hwnd);   // deletes the Popup via WM_DESTROY
        return nullptr;        // caller falls back to the external-browser panel
    }
    return hwnd;
}

HWND showEmbedded(HINSTANCE inst, HWND parent, int x, int y, int w, int h, const std::wstring& url)
{
    if (!loaderCreateEnv() || !parent || !registerClass(inst))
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
    if (!startEnvironment(hwnd)) {
        DestroyWindow(hwnd);   // deletes the Popup via WM_DESTROY
        return nullptr;        // caller falls back to the external-browser panel
    }
    return hwnd;
}

void move(HWND view, int x, int y, int w, int h)
{
    if (view && IsWindow(view))
        SetWindowPos(view, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void close(HWND view)
{
    if (view && IsWindow(view))
        DestroyWindow(view);
}

void closeDeferred(HWND view)
{
    postDestroyView(view);   // safe from paint code and WebView2 callbacks; close() is for command contexts
}

void navigate(HWND view, const std::wstring& url)
{
    Popup* p = popupFor(view);
    if (!p || p->dead)
        return;
    p->url = url;   // picked up by ControllerHandler::Invoke if the controller is still being created
    if (p->web)
        p->web->Navigate(url.c_str());
}

} // namespace pdfbin::wv
