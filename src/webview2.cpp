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
// ICoreWebView2NavigationCompletedEventHandler (build 52): d33a35bf-1c49-4f98-93ab-006e0533fe1c
const GUID kIidNavCompletedHandler = { 0xd33a35bf, 0x1c49, 0x4f98, { 0x93, 0xab, 0x00, 0x6e, 0x05, 0x33, 0xfe, 0x1c } };

// Posted to a view window to destroy it *later*, from the message loop. WebView2 completion
// callbacks and paint-time button handling must never DestroyWindow synchronously: destroying
// the window re-enters window destruction (and controller Close()) inside Chromium's callback
// frame or inside WM_PAINT rendering, which is how the app used to crash.
constexpr UINT kMsgDestroyView = WM_APP + 0x2A1;

void debugLog(const std::wstring& msg)
{
    OutputDebugStringW((L"[PDFbin] " + msg + L"\r\n").c_str());
}

void postDestroyView(HWND hwnd)
{
    if (hwnd && IsWindow(hwnd))
        PostMessageW(hwnd, kMsgDestroyView, 0, 0);
}

// `dir` with a trailing separator (unless empty or already terminated).
std::wstring withSep(std::wstring dir)
{
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/')
        dir += L'\\';
    return dir;
}

typedef HRESULT(STDAPICALLTYPE* PFNCreateEnvWithOptions)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
                                                         ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);
// GetAvailableCoreWebView2BrowserVersionString: the loader export that reports
// whether a usable browser runtime actually exists (build 55).
typedef HRESULT(STDAPICALLTYPE* PFNGetAvailableBrowserVersionString)(PCWSTR, LPWSTR*);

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

// Loads WebView2Loader.dll, in order:
//   1. next to the exe (the installer ships the ~160 KB x64 loader there): the loader then
//      finds the machine's Evergreen runtime through the registry - the normal path.
//      Windows 11 ships that runtime and Microsoft updates it in place, so nothing else
//      needs bundling (the old fixed-version runtime folder was 250 MB+ per install).
//   2. a bundled fixed-version runtime under <exe>\WebView2\... (installs from before the
//      Evergreen switch, and any portable folder that still carries one).
//   3. the installed runtime's own folder (registry version, else the newest folder under
//      the Application dir), whose loader is paired with its explicit browser folder.
HMODULE loadLoader()
{
    if (g_loader)
        return g_loader;
    // Deterministic app-local lookup first (build 55): beside the exe, not
    // whatever the DLL search order happens to find elsewhere.
    if (HMODULE h = LoadLibraryW((exeDir() + L"\\WebView2Loader.dll").c_str())) {
        debugLog(L"WebView2 loader beside the exe (Evergreen registry lookup)");
        g_loader = h;             // Evergreen: no explicit browser folder (g_browserDir stays empty)
        return h;
    }
    std::vector<std::wstring> versions;
    // Bundled fixed-version runtime shipped inside the PDFbin install folder (older installs).
    addVersionFolders(exeDir() + L"\\WebView2\\", versions);
    if (const std::wstring direct = exeDir() + L"\\WebView2\\";
        GetFileAttributesW((direct + L"WebView2Loader.dll").c_str()) != INVALID_FILE_ATTRIBUTES)
        versions.push_back(direct);
    const wchar_t* kEdgeKey = L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
    const wchar_t* kBases[] = { L"C:\\Program Files (x86)\\Microsoft\\EdgeWebView\\Application\\",
                                L"C:\\Program Files\\Microsoft\\EdgeWebView\\Application\\" };
    for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE }) {
        wchar_t pv[64] = {};
        DWORD sz = sizeof(pv);
        if (RegGetValueW(root, kEdgeKey, L"pv", RRF_RT_REG_SZ, nullptr, pv, &sz) == ERROR_SUCCESS && pv[0]) {
            for (const wchar_t* base : kBases)
                versions.push_back(std::wstring(base) + pv);
        }
    }
    for (const wchar_t* base : kBases)
        addVersionFolders(base, versions);
    // Newest first (version folders sort naturally for the common 3-part versions).
    std::sort(versions.rbegin(), versions.rend());
    for (const std::wstring& v : versions) {
        const std::wstring p = v + (v.back() == L'\\' ? L"" : L"\\") + L"WebView2Loader.dll";
        if (HMODULE h = LoadLibraryW(p.c_str())) {
            g_loader = h;
            g_browserDir = v;   // fixed-version runtime: the browser folder must be passed explicitly
            debugLog(L"WebView2 runtime folder: " + v);
            return h;
        }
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
    bool ready = false;  // a navigation completed successfully (build 52)
    EventRegistrationToken navToken{};   // NavigationCompleted registration (build 52)
    bool navTokenSet = false;
    int mx = -1, my = -1, mw = -1, mh = -1;   // last bounds given to move() (build 53 dedupe)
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
// Navigation completion (build 52): marks the view ready on success; on failure
// destroys it (deferred) so the shell shows its "open in browser" panel instead
// of a permanently blank white view. Same never-delete handler idiom as below.
class NavCompletedHandler : public ICoreWebView2NavigationCompletedEventHandler {
public:
    explicit NavCompletedHandler(HWND hwnd) : m_hwnd(hwnd) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override { return m_ref > 0 ? --m_ref : 0; }   // never deletes (see below)
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualGUID(riid, kIUnknown) || IsEqualGUID(riid, kIidNavCompletedHandler)) {
            *ppv = static_cast<ICoreWebView2NavigationCompletedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args) override
    {
        (void)sender;
        Popup* p = popupFor(m_hwnd);
        if (!p || p->dead || !args)
            return S_OK;
        BOOL ok = FALSE;
        args->get_IsSuccess(&ok);
        if (ok) {
            p->ready = true;
            debugLog(L"WebView2 navigation completed");
        } else {
            COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
            args->get_WebErrorStatus(&status);
            wchar_t buf[128] = {};
            swprintf_s(buf, L"WebView2 navigation failed: status %d", static_cast<int>(status));
            debugLog(buf);
            postDestroyView(m_hwnd);   // the shell falls back to its browser panel
        }
        return S_OK;
    }
private:
    HWND m_hwnd;
    ULONG m_ref = 1;
};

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
        if (FAILED(controller->put_Bounds(rc))) {
            debugLog(L"WebView2 put_Bounds failed");
            postDestroyView(m_hwnd);
            return S_OK;
        }
        if (FAILED(controller->put_IsVisible(TRUE))) {
            debugLog(L"WebView2 put_IsVisible failed");
            postDestroyView(m_hwnd);
            return S_OK;
        }
        debugLog(L"WebView2 controller bounds+visible configured");
        if (FAILED(controller->get_CoreWebView2(&p->web)) || !p->web) {
            debugLog(L"WebView2 controller has no CoreWebView2 instance");
            postDestroyView(m_hwnd);   // WM_DESTROY (later, from the message loop) releases controller/web
            return S_OK;
        }
        debugLog(L"WebView2 controller ready");
        EventRegistrationToken token{};
        if (SUCCEEDED(p->web->add_NavigationCompleted(new NavCompletedHandler(m_hwnd), &token))) {
            p->navToken = token;
            p->navTokenSet = true;
        }
        if (!p->url.empty()) {
            if (FAILED(p->web->Navigate(p->url.c_str()))) {
                debugLog(L"WebView2 Navigate() rejected the request");
                postDestroyView(m_hwnd);
                return S_OK;
            }
            debugLog(L"WebView2 navigation request accepted");
        }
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
        debugLog(L"WebView2 environment ready");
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
            if (p->navTokenSet && p->web)
                p->web->remove_NavigationCompleted(p->navToken);
            // Release-only teardown (build 53): ICoreWebView2Controller::Close()
            // BLOCKS this UI thread until the browser process acknowledges -
            // with a wedged browser (the blank-overlay case) that wait is the
            // freeze users reported, and the loader's state afterwards is how
            // the crash followed. Releasing the last references instead lets
            // the browser process exit on its own as its pipes close, with no
            // acknowledgement wait on our thread. (It may linger a few seconds;
            // if a reopen races that, env creation fails busy and the shell
            // gracefully shows its browser panel.)
            if (p->web) { p->web->Release(); p->web = nullptr; }
            if (p->controller) { p->controller->Release(); p->controller = nullptr; }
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
    // Browser-process flags via the documented WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS
    // variable (read when the browser process launches; set once for the process,
    // appended to any value the user already set rather than clobbering it):
    //   --disable-gpu: a hung GPU process is a classic forever-blank WebView2.
    //   --disable-blink-features=AutomationControlled: avoid bot-detection pages.
    //   --disable-features=CalculateNativeWinOcclusion: stop Chromium throttling
    //     rendering when it believes the child window is occluded (flip-model
    //     parents can trigger exactly that false positive).
    static bool s_argsSet = false;
    if (!s_argsSet) {
        s_argsSet = true;
        const wchar_t* kFlags = L"--disable-gpu --disable-blink-features=AutomationControlled --disable-features=CalculateNativeWinOcclusion";
        wchar_t existing[512] = {};
        const DWORD n = GetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", existing, 512);
        if (n == 0) {
            SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", kFlags);
        } else {
            const std::wstring value(existing, std::min<DWORD>(n, 511));
            if (value.find(L"--disable-gpu") == std::wstring::npos)
                SetEnvironmentVariableW(L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS", (value + L" " + kFlags).c_str());
        }
    }
    const std::wstring userData = webViewUserDataFolder();
    debugLog(L"Starting WebView2 environment creation");
    const HRESULT hr = createEnv(g_browserDir.empty() ? nullptr : g_browserDir.c_str(),
                                  userData.empty() ? nullptr : userData.c_str(),
                                  nullptr, new EnvHandler(hwnd));
    if (FAILED(hr)) {
        // Synchronous rejection (bad folder/arguments) vs the async failure
        // EnvHandler reports later - log both distinctly (build 55).
        wchar_t buf[160] = {};
        swprintf_s(buf, L"CreateCoreWebView2EnvironmentWithOptions rejected: 0x%08lX", static_cast<unsigned long>(hr));
        debugLog(buf);
        return false;
    }
    return true;
}

} // namespace

bool available()
{
    // The loader DLL existing does NOT prove a usable browser runtime: the
    // Evergreen loader loads successfully with no runtime installed, which is
    // the portable-on-a-clean-machine trap (blank overlay, then fallback).
    // Ask the loader for the browser version instead - it fails when no
    // runtime is present (build 55).
    const HMODULE h = loadLoader();
    if (!h) {
        debugLog(L"WebView2 unavailable: loader DLL not found");
        return false;
    }
    const auto getVersion = reinterpret_cast<PFNGetAvailableBrowserVersionString>(
        GetProcAddress(h, "GetAvailableCoreWebView2BrowserVersionString"));
    if (!getVersion) {
        debugLog(L"WebView2 unavailable: version detection export missing");
        return false;
    }
    LPWSTR version = nullptr;
    const HRESULT hr = getVersion(g_browserDir.empty() ? nullptr : g_browserDir.c_str(), &version);
    const bool installed = SUCCEEDED(hr) && version && version[0];
    if (installed) {
        debugLog(L"Detected WebView2 runtime: " + std::wstring(version));
    } else {
        wchar_t buf[160] = {};
        swprintf_s(buf, L"WebView2 runtime unavailable: HRESULT 0x%08lX", static_cast<unsigned long>(hr));
        debugLog(buf);
    }
    if (version)
        CoTaskMemFree(version);
    return installed;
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
    if (!view || !IsWindow(view))
        return;
    if (Popup* p = popupFor(view)) {
        if (p->mx == x && p->my == y && p->mw == w && p->mh == h)
            return;   // unchanged: skip the SetWindowPos + WM_SIZE + put_Bounds round-trip
        p->mx = x; p->my = y; p->mw = w; p->mh = h;
    }
    // No SWP_FRAMECHANGED (build 53): the borderless child needs no frame
    // recalculation, and forcing it per resize pixel fed a bounds storm.
    SetWindowPos(view, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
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

bool ready(HWND view)
{
    Popup* p = popupFor(view);
    return p && !p->dead && p->ready;
}

} // namespace pdfbin::wv
