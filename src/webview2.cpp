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
    if (HMODULE h = LoadLibraryW(L"WebView2Loader.dll")) {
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
        if (FAILED(error) || !controller)
            return S_OK;
        Popup* p = reinterpret_cast<Popup*>(GetWindowLongPtrW(m_hwnd, GWLP_USERDATA));
        if (!p)
            return S_OK;
        p->controller = controller;   // the controller's initial reference is ours
        RECT rc{};
        GetClientRect(m_hwnd, &rc);
        controller->put_Bounds(rc);
        controller->put_IsVisible(TRUE);
        if (SUCCEEDED(controller->get_CoreWebView2(&p->web)) && p->web && !p->url.empty())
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
        if (SUCCEEDED(error) && env)
            env->CreateCoreWebView2Controller(m_hwnd, new ControllerHandler(m_hwnd));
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
    const HMODULE h = loadLoader();
    return h && GetProcAddress(h, "CreateCoreWebView2EnvironmentWithOptions") != nullptr;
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
    createEnv(g_browserDir.empty() ? nullptr : g_browserDir.c_str(), userData.empty() ? nullptr : userData.c_str(), nullptr, new EnvHandler(hwnd));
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
    createEnv(g_browserDir.empty() ? nullptr : g_browserDir.c_str(), userData.empty() ? nullptr : userData.c_str(), nullptr, new EnvHandler(hwnd));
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
