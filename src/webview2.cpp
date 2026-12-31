// PDFbin - embedded Chromium (WebView2) overlay. See webview2.h for the mechanism
// (build 56 rewrite, modeled on SumatraPDF's src/gui/win/WebView.cpp).
#include "webview2.h"

#include <objbase.h>   // `interface` macro, IID_IUnknown - before the WebView2 SDK header
#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#include "../third_party/webview2/WebView2.h"
#include "../third_party/webview2/WebView2EnvironmentOptions.h"
#include <wrl/client.h>   // Microsoft::WRL::ComPtr (Make<> comes via the options header)
#include "core/app_log.h"

namespace pdfbin::wv {

namespace {

// Build 61: WebView2 diagnostics go through the app-wide logger
// (%APPDATA%\PDFbin\logs\pdfbin.log, category "webview2") instead of the
// standalone webview2.log of builds 57-60. The logger also mirrors to
// OutputDebugString, keeps a ring buffer for crash reports, and honours the
// Preferences diagnostic-logging toggle.
void debugLog(const std::wstring& msg)
{
    pdfbin::log::write(pdfbin::log::Level::Info, L"webview2", msg);
}

// Error-status names for the log (enumerators verified against the SDK header).
const wchar_t* webErrorStatusName(COREWEBVIEW2_WEB_ERROR_STATUS s)
{
    switch (s) {
    case COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN: return L"UNKNOWN";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_COMMON_NAME_IS_INCORRECT: return L"CERTIFICATE_COMMON_NAME_IS_INCORRECT";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_EXPIRED: return L"CERTIFICATE_EXPIRED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_IS_INVALID: return L"CERTIFICATE_IS_INVALID";
    case COREWEBVIEW2_WEB_ERROR_STATUS_SERVER_UNREACHABLE: return L"SERVER_UNREACHABLE";
    case COREWEBVIEW2_WEB_ERROR_STATUS_TIMEOUT: return L"TIMEOUT";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_ABORTED: return L"CONNECTION_ABORTED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_RESET: return L"CONNECTION_RESET";
    case COREWEBVIEW2_WEB_ERROR_STATUS_DISCONNECTED: return L"DISCONNECTED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CANNOT_CONNECT: return L"CANNOT_CONNECT";
    case COREWEBVIEW2_WEB_ERROR_STATUS_HOST_NAME_NOT_RESOLVED: return L"HOST_NAME_NOT_RESOLVED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED: return L"OPERATION_CANCELED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_REDIRECT_FAILED: return L"REDIRECT_FAILED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_UNEXPECTED_ERROR: return L"UNEXPECTED_ERROR";
    case COREWEBVIEW2_WEB_ERROR_STATUS_VALID_PROXY_AUTHENTICATION_REQUIRED: return L"VALID_PROXY_AUTHENTICATION_REQUIRED";
    default: return L"(other)";
    }
}

const wchar_t* processFailedKindName(COREWEBVIEW2_PROCESS_FAILED_KIND k)
{
    switch (k) {
    case COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED: return L"BROWSER_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED: return L"RENDER_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE: return L"RENDER_PROCESS_UNRESPONSIVE";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_FRAME_RENDER_PROCESS_EXITED: return L"FRAME_RENDER_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_UTILITY_PROCESS_EXITED: return L"UTILITY_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_SANDBOX_HELPER_PROCESS_EXITED: return L"SANDBOX_HELPER_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_GPU_PROCESS_EXITED: return L"GPU_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_PPAPI_PLUGIN_PROCESS_EXITED: return L"PPAPI_PLUGIN_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_PPAPI_BROKER_PROCESS_EXITED: return L"PPAPI_BROKER_PROCESS_EXITED";
    case COREWEBVIEW2_PROCESS_FAILED_KIND_UNKNOWN_PROCESS_EXITED: return L"UNKNOWN_PROCESS_EXITED";
    default: return L"(other)";
    }
}

// The URL with its query/fragment stripped - enough to see where navigation went
// in the log without writing the user's selected text into it (build 57).
std::wstring urlTargetForLog(const std::wstring& url)
{
    const size_t q = url.find_first_of(L"?#");
    return q == std::wstring::npos ? url : url.substr(0, q);
}

void logHr(const wchar_t* what, HRESULT hr)
{
    wchar_t buf[192] = {};
    swprintf_s(buf, L"%s: HRESULT 0x%08lX", what, static_cast<unsigned long>(hr));
    debugLog(buf);
}

// Posted to a view window to destroy it *later*, from the message loop. WebView2
// completion callbacks and paint-time button handling must never DestroyWindow
// synchronously: destroying the window re-enters window destruction (and
// controller Close()) inside Chromium's callback frame or inside WM_PAINT
// rendering, which is how the app used to crash.
constexpr UINT kMsgDestroyView = WM_APP + 0x2A1;

void postDestroyView(HWND hwnd)
{
    if (hwnd && IsWindow(hwnd))
        PostMessageW(hwnd, kMsgDestroyView, 0, 0);
}

// Deferred destroy for every WebView2-side failure (environment/controller
// creation failed, navigation failed, browser process died): the shell notices
// the dead HWND and falls back to its "open in browser" panel.
void FailView(HWND hwnd)
{
    postDestroyView(hwnd);
}

struct Popup {
    ICoreWebView2Controller* controller = nullptr;   // initial reference from the completion handler
    ICoreWebView2* web = nullptr;                    // owned reference (get_CoreWebView2)
    std::wstring url;                                // pending/current navigation target
    bool dead = false;                               // set by WM_DESTROY before anything is released
    bool ready = false;                              // a navigation completed successfully
    bool shown = false;                              // host window + controller made visible
    EventRegistrationToken navToken{};
    bool navTokenSet = false;
    EventRegistrationToken navStartToken{};            // build 65 diagnostic
    bool navStartTokenSet = false;
    ULONGLONG navStartTick = 0;                        // build 65: load duration in logs
    EventRegistrationToken failToken{};
    bool failTokenSet = false;
    int lastW = -1, lastH = -1;                      // last bounds given to the controller
    bool navPending = false;                         // a navigation is in flight (build 59)
    std::wstring navUrl;                             // target of the in-flight navigation
    std::wstring queuedUrl;                          // target queued by navigate() during load
};

// The Popup for a live view window, or nullptr when the window is gone (closed
// while environment/controller creation was still in flight). Every callback
// must go through this before touching Chromium APIs.
Popup* popupFor(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd))
        return nullptr;
    return reinterpret_cast<Popup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

// The one shared user-data folder for the process-wide environment (a signed-in
// Google session is kept between runs). APPDATA normally; temp when APPDATA is
// missing (so a Program Files install stays writable). Mutable since build 57:
// if environment creation keeps failing on this folder (the classic cause is the
// folder being locked by orphaned browser processes from an earlier crash, or
// otherwise wedged), GiveUpEnvironment rotates once to a fresh per-process temp
// folder instead of failing the feature for the rest of the run.
std::wstring g_userDataDir;
bool g_userDataRotated = false;

std::wstring primaryUserDataFolder()
{
    wchar_t buf[MAX_PATH] = {};
    std::wstring base;
    if (GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH) && buf[0])
        base = buf;
    else if (GetTempPathW(MAX_PATH, buf) && buf[0])
        base = buf;
    if (base.empty())
        return {};
    const std::wstring appDir = base + L"\\PDFbin";
    CreateDirectoryW(appDir.c_str(), nullptr);
    const std::wstring dir = appDir + L"\\WebView2";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

const std::wstring& userDataFolder()
{
    if (g_userDataDir.empty())
        g_userDataDir = primaryUserDataFolder();
    return g_userDataDir;
}

std::wstring rotatedUserDataFolder()
{
    wchar_t buf[MAX_PATH] = {};
    if (!GetTempPathW(MAX_PATH, buf) || !buf[0])
        return {};
    const std::wstring appDir = std::wstring(buf) + L"PDFbin";
    CreateDirectoryW(appDir.c_str(), nullptr);
    static volatile LONG s_rotation = 0;
    const LONG rotation = InterlockedIncrement(&s_rotation);
    wchar_t pid[40] = {};
    swprintf_s(pid, L"-%lu-%ld", GetCurrentProcessId(), rotation);
    const std::wstring dir = appDir + L"\\WebView2" + pid;
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

// ── Shared environment state machine (SumatraPDF's pattern) ──────────────────
// One ICoreWebView2Environment per process, created lazily and reused. Creation
// can fail transiently (HRESULT_FROM_WIN32(ERROR_INVALID_STATE) while another
// process/instance still holds the user-data folder with different options), so
// failures retry on a timer - never Sleep() on the UI thread - and only give up
// after kMaxEnvAttempts; a later open may try again after a cooldown instead of
// the feature staying dead until restart.
enum class EnvState { NotStarted, Creating, Ready, Failed };

constexpr int    kMaxEnvAttempts   = 10;
constexpr DWORD  kEnvRetryDelayMs  = 300;
constexpr ULONGLONG kEnvFailedCooldownMs = 10 * 1000;
constexpr UINT_PTR kEnvRetryTimerId = 0x5EB1;
constexpr UINT_PTR kNavTimerId = 0x5EB2;
// A navigation that has not completed within this is treated as failed (build 59;
// the shell's 45 s watchdog remains as backstop). 15 s is far beyond a healthy
// search load, short enough to not feel like a hang. (Build 65 temporarily raised
// this to 60 s for diagnosis; the field test showed loads never even start on the
// affected machine, so the original value is restored.)
constexpr DWORD kNavTimeoutMs = 15000;

// Appended browser arguments for the environment (the documented
// ICoreWebView2EnvironmentOptions channel, replacing the old env-var hack):
//   --disable-gpu: a hung GPU process is a classic forever-blank WebView2.
//   --disable-blink-features=AutomationControlled: avoid bot-detection pages.
//   --disable-features=CalculateNativeWinOcclusion: stop Chromium throttling
//     rendering when it believes the child window is occluded (flip-model
//     parents can trigger exactly that false positive).
constexpr const wchar_t* kBrowserArguments =
    L"--disable-gpu --disable-blink-features=AutomationControlled "
    L"--disable-features=CalculateNativeWinOcclusion";

EnvState g_envState = EnvState::NotStarted;
ICoreWebView2Environment* g_env = nullptr;   // owned (AddRef'd on arrival)
std::vector<ICoreWebView2Environment*> g_envRetired;   // reset envs held until live popups drain (build 63)
int g_livePopups = 0;                                  // popups created but not yet torn down (build 63)
std::vector<HWND> g_pending;                 // views waiting for the environment
int g_envAttempts = 0;
ULONGLONG g_envFailedAt = 0;
UINT_PTR g_retryTimerId = 0;
HWND g_retryTimerHwnd = nullptr;

void OnEnvironmentReady(HRESULT hr, ICoreWebView2Environment* env);
bool StartEnvironmentCreation();
void GiveUpEnvironment();
void CreateControllerFor(HWND hwnd);

bool ShouldBeVisible(HWND hwnd)
{
    if (!hwnd)
        return false;
    HWND parent = GetParent(hwnd);
    if (parent && !IsWindowVisible(parent))
        return false;
    HWND root = GetAncestor(hwnd, GA_ROOT);
    if (root && IsIconic(root))
        return false;
    return true;
}

// Show the host window + controller once everything is ready (Sumatra does the
// same: the callback respects the host's desired visibility instead of flipping
// it visible unconditionally, which paints stale/zero surfaces).
void MaybeShow(Popup* p, HWND hwnd)
{
    if (!p || p->shown || !p->web || !p->controller)
        return;
    if (!ShouldBeVisible(hwnd))
        return;
    ShowWindow(hwnd, SW_SHOW);
    p->controller->put_IsVisible(TRUE);
    p->shown = true;
}

void CancelEnvRetryTimer()
{
    if (g_retryTimerId && g_retryTimerHwnd && IsWindow(g_retryTimerHwnd))
        KillTimer(g_retryTimerHwnd, kEnvRetryTimerId);
    g_retryTimerId = 0;
    g_retryTimerHwnd = nullptr;
}

void ScheduleEnvRetry()
{
    CancelEnvRetryTimer();
    for (HWND hwnd : g_pending) {
        if (hwnd && IsWindow(hwnd)) {
            g_retryTimerHwnd = hwnd;
            g_retryTimerId = SetTimer(hwnd, kEnvRetryTimerId, kEnvRetryDelayMs, nullptr);
            if (g_retryTimerId)
                return;
            break;
        }
    }
    // Nothing to host the timer on (all waiters gone): let the next
    // showEmbedded start over with a fresh attempt budget rather than leaving
    // the state stuck in Creating forever.
    g_envState = EnvState::NotStarted;
    g_envAttempts = 0;
}

void RemovePendingView(HWND hwnd)
{
    const auto it = std::find(g_pending.begin(), g_pending.end(), hwnd);
    if (it != g_pending.end())
        g_pending.erase(it);
    // The retry timer lives on a pending view's hwnd; move it if this was the
    // host, or the shared environment stays stuck in Creating forever.
    if (hwnd == g_retryTimerHwnd) {
        CancelEnvRetryTimer();
        if (g_envState == EnvState::Creating) {
            if (g_pending.empty()) {
                g_envState = EnvState::NotStarted;
                g_envAttempts = 0;
            } else {
                ScheduleEnvRetry();
            }
        }
    }
}

// Build 63: a retired environment is released only once no live popup remains.
// Releasing it earlier destroys the controllers created from it (EBWebView does
// not keep the environment alive from the client side), and the deferred-destroy
// teardown then calls Close()/Release() on freed objects - the build-62 field
// crash (AV reading a clobbered controller vtable in popupProc's WM_DESTROY).
void ReleaseRetiredEnvironmentsIfDrained()
{
    if (g_livePopups > 0 || g_envRetired.empty())
        return;
    const size_t count = g_envRetired.size();
    for (ICoreWebView2Environment* env : g_envRetired)
        env->Release();
    g_envRetired.clear();
    debugLog(L"WebView2 retired environment(s) released (" + std::to_wstring(count) + L")");
}

void ResetEnvironment(const wchar_t* why)
{
    if (g_env) {
        g_envRetired.push_back(g_env);   // retire, don't release under live controllers
        g_env = nullptr;
    }
    g_envState = EnvState::NotStarted;
    g_envAttempts = 0;
    debugLog(L"WebView2 shared environment reset (" + std::wstring(why) + L")");
    ReleaseRetiredEnvironmentsIfDrained();
}

// Build 59: abandon the current profile folder (and the shared environment
// attached to it) so the NEXT open builds a brand-new environment on a fresh
// folder. The field evidence: environment creation completed in ~4 ms - i.e. it
// attached instantly to an already-running browser process for the profile -
// navigation was accepted but never completed, a second Navigate() was rejected
// synchronously, and controller Close() AV'd. That is a wedged shared browser
// process (orphaned by an earlier crash) holding the profile folder; rotating
// to a fresh folder spawns a healthy browser instead of re-attaching to the wedge.
void RotateUserDataFolder(const wchar_t* reason)
{
    const std::wstring fresh = rotatedUserDataFolder();
    if (!fresh.empty() && fresh != g_userDataDir) {
        g_userDataRotated = true;
        g_userDataDir = fresh;
        debugLog(L"WebView2: rotating user-data folder (" + std::wstring(reason) + L") -> " + fresh);
    }
    ResetEnvironment(reason);
}

// Starts a navigation now (the controller is ready): arms the timeout timer and
// logs the outcome. On synchronous rejection the view is failed (deferred
// destroy) after rotating the profile folder - same treatment as a failed load.
void StartNavigation(Popup* p, HWND hwnd, const std::wstring& url)
{
    KillTimer(hwnd, kNavTimerId);
    p->navUrl = url;
    p->queuedUrl.clear();
    p->navPending = true;
    p->ready = false;
    p->navStartTick = GetTickCount64();   // build 65: duration in completion logs
    const HRESULT hr = p->web->Navigate(url.c_str());
    if (FAILED(hr)) {
        p->navPending = false;
        logHr(L"WebView2 Navigate() rejected", hr);
        debugLog(L"WebView2 navigation target: " + urlTargetForLog(url));
        RotateUserDataFolder(L"navigate rejected");
        FailView(hwnd);
        return;
    }
    debugLog(L"WebView2 navigation request accepted: " + urlTargetForLog(url));
    SetTimer(hwnd, kNavTimerId, kNavTimeoutMs, nullptr);
}

// ── COM completion/event handlers ────────────────────────────────────────────
// Real refcounting: created with one reference, the creator Releases it right
// after handing the handler to the runtime (which AddRefs during the call), and
// the handler deletes itself when the last reference goes away. (The pre-build-56
// code leaked every handler deliberately; with a shared environment the handlers
// are long-lived enough that correct lifetimes matter.)

class EnvHandler : public ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = InterlockedDecrement(&m_ref);
        if (n == 0)
            delete this;
        return static_cast<ULONG>(n);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown ||
            riid == __uuidof(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler)) {
            *ppv = static_cast<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT error, ICoreWebView2Environment* env) override
    {
        OnEnvironmentReady(error, env);
        return S_OK;
    }
private:
    volatile LONG m_ref = 1;
};

class NavCompletedHandler : public ICoreWebView2NavigationCompletedEventHandler {
public:
    explicit NavCompletedHandler(HWND hwnd) : m_hwnd(hwnd) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = InterlockedDecrement(&m_ref);
        if (n == 0)
            delete this;
        return static_cast<ULONG>(n);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown ||
            riid == __uuidof(ICoreWebView2NavigationCompletedEventHandler)) {
            *ppv = static_cast<ICoreWebView2NavigationCompletedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args) override
    {
        Popup* p = popupFor(m_hwnd);
        if (!p || p->dead || !args)
            return S_OK;
        KillTimer(m_hwnd, kNavTimerId);
        p->navPending = false;
        // Build 65 diagnostic: where the load actually ended up (Source) and how
        // long it took - distinguishes slow loads from stalls at a redirect/page.
        std::wstring sourceStr = L"(unavailable)";
        if (sender) {
            OLECHAR* src = nullptr;
            if (SUCCEEDED(sender->get_Source(&src)) && src) {
                sourceStr = src;
                // Deliberately leaked (build 67): SysFreeString on this BSTR
                // heap-corrupted the process in the field (build-65 timeout
                // diagnostic, 0xC0000374 in OLEAUT32). EBWebView BSTRs are
                // treated as process-lifetime allocations - a few per
                // navigation, bounded by view lifetime. Do not "fix" to free.
            }
        }
        const ULONGLONG tookMs = p->navStartTick ? (GetTickCount64() - p->navStartTick) : 0;
        BOOL ok = FALSE;
        args->get_IsSuccess(&ok);
        if (ok) {
            p->ready = true;
            debugLog(L"WebView2 navigation completed in " + std::to_wstring(tookMs) + L" ms: " +
                     urlTargetForLog(p->navUrl) + L" (source: " + sourceStr + L")");
            // A toggle during load queued a different URL (build 59): go there
            // now instead of rejecting a second Navigate() against a busy load.
            if (!p->queuedUrl.empty() && p->queuedUrl != p->navUrl) {
                const std::wstring next = p->queuedUrl;
                StartNavigation(p, m_hwnd, next);
            }
        } else {
            COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
            args->get_WebErrorStatus(&status);
            debugLog(L"WebView2 navigation failed in " + std::to_wstring(tookMs) + L" ms: " +
                     std::wstring(webErrorStatusName(status))
                     + L" (" + std::to_wstring(static_cast<int>(status)) + L"): " + urlTargetForLog(p->navUrl) +
                     L" (source: " + sourceStr + L")");
            RotateUserDataFolder(L"navigation failed");
            FailView(m_hwnd);   // the shell falls back to its browser panel
        }
        return S_OK;
    }
private:
    HWND m_hwnd;
    volatile LONG m_ref = 1;
};

// Logs every navigation start (initial + each redirect hop with IsRedirected), so
// a field log shows whether a load starts at all and where it gets redirected.
// (Build 65 diagnostic; proved decisive - kept, it is cheap.)
class NavStartingHandler : public ICoreWebView2NavigationStartingEventHandler {
public:
    explicit NavStartingHandler(HWND hwnd) : m_hwnd(hwnd) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = InterlockedDecrement(&m_ref);
        if (n == 0)
            delete this;
        return static_cast<ULONG>(n);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown ||
            riid == __uuidof(ICoreWebView2NavigationStartingEventHandler)) {
            *ppv = static_cast<ICoreWebView2NavigationStartingEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2NavigationStartingEventArgs* args) override
    {
        (void)sender;
        Popup* p = popupFor(m_hwnd);
        if (!p || p->dead || !args)
            return S_OK;
        OLECHAR* uri = nullptr;
        BOOL redirected = FALSE;
        args->get_Uri(&uri);
        args->get_IsRedirected(&redirected);
        std::wstring line = L"WebView2 navigation starting: " + std::wstring(uri ? uri : L"(null)");
        if (redirected)
            line += L" (redirect)";
        debugLog(line);
        // uri BSTR deliberately leaked - see NavCompletedHandler (build 67).
        return S_OK;
    }
private:
    HWND m_hwnd;
    volatile LONG m_ref = 1;
};

class ProcessFailedHandler : public ICoreWebView2ProcessFailedEventHandler {
public:
    explicit ProcessFailedHandler(HWND hwnd) : m_hwnd(hwnd) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = InterlockedDecrement(&m_ref);
        if (n == 0)
            delete this;
        return static_cast<ULONG>(n);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown ||
            riid == __uuidof(ICoreWebView2ProcessFailedEventHandler)) {
            *ppv = static_cast<ICoreWebView2ProcessFailedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2ProcessFailedEventArgs* args) override
    {
        (void)sender;
        Popup* p = popupFor(m_hwnd);
        if (!p || p->dead || !args)
            return S_OK;
        COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_UNKNOWN_PROCESS_EXITED;
        args->get_ProcessFailedKind(&kind);
        wchar_t buf[128] = {};
        swprintf_s(buf, L"WebView2 process failed: kind %d", static_cast<int>(kind));
        debugLog(buf);
        if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
            // The whole browser process is gone: every controller from this
            // environment is dead too, so the next open must build a new one.
            ResetEnvironment(L"browser process exited");
            FailView(m_hwnd);
        }
        // Renderer failures: log only - the navigation state machine (and the
        // shell watchdog) decides whether a fallback is needed.
        return S_OK;
    }
private:
    HWND m_hwnd;
    volatile LONG m_ref = 1;
};

class ControllerHandler : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
public:
    explicit ControllerHandler(HWND hwnd) : m_hwnd(hwnd) {}
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_ref)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = InterlockedDecrement(&m_ref);
        if (n == 0)
            delete this;
        return static_cast<ULONG>(n);
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (riid == IID_IUnknown ||
            riid == __uuidof(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler)) {
            *ppv = static_cast<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT error, ICoreWebView2Controller* controller) override
    {
        Popup* p = popupFor(m_hwnd);
        if (FAILED(error) || !controller) {
            logHr(L"WebView2 controller creation failed", error);
            if (controller)
                controller->Release();   // creation failed: hand the initial reference straight back
            FailView(m_hwnd);
            return S_OK;
        }
        if (!p || p->dead) {
            // The window went away while the controller was being created.
            // Close() is what shuts the browser instance down; releasing only
            // would leave it bound to a destroyed HWND and hang the app on exit
            // (SumatraPDF learned this the hard way).
            controller->Close();
            controller->Release();
            return S_OK;
        }
        p->controller = controller;   // the completion's initial reference is ours

        // Configure invisible first, then bounds, then show (MaybeShow) - the
        // controller must never paint a zero/stale surface.
        controller->put_IsVisible(FALSE);
        RECT rc{};
        GetClientRect(m_hwnd, &rc);
        controller->put_Bounds(rc);
        p->lastW = rc.right - rc.left;
        p->lastH = rc.bottom - rc.top;

        if (FAILED(controller->get_CoreWebView2(&p->web)) || !p->web) {
            debugLog(L"WebView2 controller has no CoreWebView2 instance");
            FailView(m_hwnd);
            return S_OK;
        }
        debugLog(L"WebView2 controller ready (bounds " + std::to_wstring(p->lastW) + L"x"
                 + std::to_wstring(p->lastH) + L")");

        if (ICoreWebView2Settings* settings = nullptr;
            SUCCEEDED(p->web->get_Settings(&settings)) && settings) {
            settings->put_AreDevToolsEnabled(FALSE);
            settings->put_IsStatusBarEnabled(FALSE);
            settings->Release();
        }
        // Opaque white composition background so a resize/tab flash can never
        // reveal the black/gray canvas behind the page (ICoreWebView2Controller2).
        if (ICoreWebView2Controller2* c2 = nullptr;
            SUCCEEDED(controller->QueryInterface(IID_PPV_ARGS(&c2))) && c2) {
            COREWEBVIEW2_COLOR bg{};
            bg.A = 255;
            bg.R = bg.G = bg.B = 255;
            c2->put_DefaultBackgroundColor(bg);
            c2->Release();
        }

        {
            auto* handler = new NavCompletedHandler(m_hwnd);
            EventRegistrationToken token{};
            if (SUCCEEDED(p->web->add_NavigationCompleted(handler, &token))) {
                p->navToken = token;
                p->navTokenSet = true;
            } else {
                debugLog(L"WebView2 add_NavigationCompleted failed");
            }
            handler->Release();
        }
        {
            auto* handler = new ProcessFailedHandler(m_hwnd);
            EventRegistrationToken token{};
            if (SUCCEEDED(p->web->add_ProcessFailed(handler, &token))) {
                p->failToken = token;
                p->failTokenSet = true;
            } else {
                debugLog(L"WebView2 add_ProcessFailed failed");
            }
            handler->Release();
        }
        {   // build 65 diagnostic
            auto* handler = new NavStartingHandler(m_hwnd);
            EventRegistrationToken token{};
            if (SUCCEEDED(p->web->add_NavigationStarting(handler, &token))) {
                p->navStartToken = token;
                p->navStartTokenSet = true;
            } else {
                debugLog(L"WebView2 add_NavigationStarting failed");
            }
            handler->Release();
        }

        if (!p->url.empty())
            StartNavigation(p, m_hwnd, p->url);
        MaybeShow(p, m_hwnd);
        return S_OK;
    }
private:
    HWND m_hwnd;
    volatile LONG m_ref = 1;
};

void CreateControllerFor(HWND hwnd)
{
    Popup* p = popupFor(hwnd);
    if (!p || p->dead)
        return;
    if (!g_env) {
        FailView(hwnd);
        return;
    }
    auto* handler = new ControllerHandler(hwnd);
    const HRESULT hr = g_env->CreateCoreWebView2Controller(hwnd, handler);
    handler->Release();   // the runtime AddRef'd during the call
    if (FAILED(hr)) {
        logHr(L"CreateCoreWebView2Controller failed", hr);
        FailView(hwnd);
    }
}

// ── Host window ──────────────────────────────────────────────────────────────

void OnEnvRetryTimer()
{
    CancelEnvRetryTimer();
    if (g_envState != EnvState::Creating)
        return;
    if (g_pending.empty()) {
        g_envState = EnvState::NotStarted;
        g_envAttempts = 0;
        return;
    }
    if (!StartEnvironmentCreation())
        GiveUpEnvironment();
}

// debugLog from a literal without constructing a std::wstring temporary in the
// caller (such a temporary would itself trip C2712 inside an __except handler).
void logLiteral(const wchar_t* s)
{
    debugLog(std::wstring(s));
}

// SEH-guarded Close() (build 57): a wedged or already-dead browser process must
// not take the whole app down during teardown - log and continue. In its own
// function because popupProc itself cannot use __try (it deletes a Popup whose
// std::wstring member requires unwinding - C2712).
// Fault address of the last Close() raise, stashed by the filter below
// (GetExceptionInformation is only valid inside a filter expression).
const void* volatile g_closeFaultAddress = nullptr;

LONG WINAPI captureCloseFault(EXCEPTION_POINTERS* ep)
{
    g_closeFaultAddress = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionAddress : nullptr;
    return EXCEPTION_EXECUTE_HANDLER;
}

void SafeControllerClose(ICoreWebView2Controller* controller)
{
    __try {
        controller->Close();
    } __except (captureCloseFault(GetExceptionInformation())) {
        // POD-only reporting (build 62): name the exception code and fault address so the
        // log shows WHICH failure was swallowed. (Build 61's crash handler cannot see
        // SEH-swallowed raises.) A formatted std::wstring debugLog() temporary is exactly
        // what C2712 forbids in this frame, hence the fixed buffer + logLiteral.
        wchar_t buf[256] = {};
        swprintf_s(buf, L"WebView2 controller Close() raised during teardown (ignored): code 0x%08lX at %p",
                   GetExceptionCode(), g_closeFaultAddress);
        logLiteral(buf);
    }
}

// SEH-guarded Release() (build 63): same rationale as SafeControllerClose - a
// controller/web object EBWebView has already torn down (clobbered vtable) must
// not fault the whole app during teardown. The build-62 field crash was exactly
// this: Close() raised (caught), then the unguarded controller Release() read a
// destroyed vtable and took the process down. Own function for the __try (C2712).
void SafeComRelease(IUnknown* unknown)
{
    if (!unknown)
        return;
    __try {
        unknown->Release();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        logLiteral(L"WebView2 Release() raised during teardown (ignored)");
    }
}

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
    if (msg == WM_TIMER && wParam == kEnvRetryTimerId) {
        OnEnvRetryTimer();
        return 0;
    }
    if (msg == WM_TIMER && wParam == kNavTimerId) {
        // Navigation never completed (build 59): treat like a failed load -
        // rotate the profile folder for the next attempt and fail this view.
        if (Popup* pp = popupFor(hwnd); pp && !pp->dead && pp->navPending) {
            debugLog(L"WebView2 navigation timed out after " +
                     std::to_wstring(kNavTimeoutMs / 1000) + L"s: " + urlTargetForLog(pp->navUrl));
            pp->navPending = false;
            // Build 65 diagnostic: where had the load got to when the timer fired?
            // (about:blank = never started; the target = loaded but never completed;
            // a /sorry or consent URL = bot mitigation.)
            if (pp->web) {
                OLECHAR* src = nullptr;
                if (SUCCEEDED(pp->web->get_Source(&src)) && src) {
                    debugLog(L"WebView2 timeout diagnostic: current source = " + std::wstring(src));
                    // src BSTR deliberately leaked - see NavCompletedHandler (build 67).
                } else {
                    debugLog(L"WebView2 timeout diagnostic: current source unavailable");
                }
            }
            RotateUserDataFolder(L"navigation timed out");
            FailView(hwnd);
        }
        return 0;
    }
    Popup* p = reinterpret_cast<Popup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;   // WebView2's composition surface owns the pixels; never erase under it
    case WM_SIZE:
        if (p && !p->dead && p->controller) {
            const int w = LOWORD(lParam);
            const int h = HIWORD(lParam);
            if (w != p->lastW || h != p->lastH) {
                p->lastW = w;
                p->lastH = h;
                const RECT rc{ 0, 0, w, h };
                p->controller->NotifyParentWindowPositionChanged();
                p->controller->put_Bounds(rc);
            }
            MaybeShow(p, hwnd);
        }
        return 0;
    case WM_DESTROY:
        if (p) {
            // Detach first: any WebView2 callback re-entered from Close() below
            // (or fired later for this dead HWND) must find no Popup and bail.
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            p->dead = true;
            RemovePendingView(hwnd);
            KillTimer(hwnd, kNavTimerId);
            if (p->web && p->navTokenSet)
                p->web->remove_NavigationCompleted(p->navToken);
            if (p->web && p->navStartTokenSet)
                p->web->remove_NavigationStarting(p->navStartToken);
            if (p->web && p->failTokenSet)
                p->web->remove_ProcessFailed(p->failToken);
            // Close() first (SumatraPDF: releasing alone leaves the browser
            // instance running against the dead window and hangs exit).
            // Destroy reaches here only via the message loop (deferred), never
            // from inside WM_PAINT or a WebView2 callback frame.
            if (p->controller)
                SafeControllerClose(p->controller);
            // SEH-guarded (build 63): never let a dead EBWebView object fault teardown.
            if (p->web) { SafeComRelease(p->web); p->web = nullptr; }
            if (p->controller) { SafeComRelease(p->controller); p->controller = nullptr; }
            delete p;
            --g_livePopups;   // balanced in showEmbedded (build 63)
            ReleaseRetiredEnvironmentsIfDrained();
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
    wc.hbrBackground = nullptr;   // no erase: WebView2 paints the whole client area
    wc.lpszClassName = L"PDFbinAiView";
    return RegisterClassW(&wc) != 0;
}

// ── Shared environment lifecycle ─────────────────────────────────────────────

void GiveUpEnvironment()
{
    CancelEnvRetryTimer();
    // Folder rescue (build 57): creation exhausted its retries on the current
    // user-data folder. Before failing the waiting views, rotate once to a fresh
    // per-process temp folder and run the whole creation again on it - a wedged
    // or locked profile folder (e.g. held by orphaned browser processes from an
    // earlier crash) is the classic cause of exactly this failure, and it would
    // otherwise poison every later attempt in this and future runs. Losing the
    // persisted Google sign-in is the acceptable price.
    if (!g_userDataRotated && !g_pending.empty()) {
        const std::wstring fresh = rotatedUserDataFolder();
        if (!fresh.empty() && fresh != g_userDataDir) {
            g_userDataRotated = true;
            g_userDataDir = fresh;
            g_envState = EnvState::Creating;
            g_envAttempts = 0;
            debugLog(L"WebView2: rotating user-data folder to " + fresh + L" and retrying");
            if (StartEnvironmentCreation())
                return;   // in flight (or timer-retrying) on the fresh folder
            debugLog(L"WebView2: retry on rotated folder rejected synchronously");
        }
    }
    g_envState = EnvState::Failed;
    g_envFailedAt = GetTickCount64();
    debugLog(L"WebView2 environment creation gave up; falling back to external browser");
    std::vector<HWND> pending;
    pending.swap(g_pending);
    for (HWND hwnd : pending)
        FailView(hwnd);
}

bool StartEnvironmentCreation()
{
    if (g_envState == EnvState::Ready && g_env)
        return true;
    const int attempt = ++g_envAttempts;

    Microsoft::WRL::ComPtr<CoreWebView2EnvironmentOptions> options =
        Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (options)
        options->put_AdditionalBrowserArguments(kBrowserArguments);

    const std::wstring& folder = userDataFolder();
    if (g_envAttempts == 1)
        debugLog(L"WebView2 user-data folder: " + folder);
    auto* handler = new EnvHandler();
    const HRESULT hr = ::CreateCoreWebView2EnvironmentWithOptions(
        nullptr, folder.empty() ? nullptr : folder.c_str(), options.Get(), handler);
    handler->Release();   // the loader AddRef'd during the call
    if (SUCCEEDED(hr)) {
        wchar_t buf[96] = {};
        swprintf_s(buf, L"WebView2 environment creation requested (attempt %d)", attempt);
        debugLog(buf);
        return true;
    }
    logHr(L"CreateCoreWebView2EnvironmentWithOptions rejected", hr);
    if (g_envAttempts < kMaxEnvAttempts) {
        ScheduleEnvRetry();
        return true;   // retry pending on the timer
    }
    return false;   // caller gives up (GiveUpEnvironment)
}

void OnEnvironmentReady(HRESULT hr, ICoreWebView2Environment* env)
{
    if (FAILED(hr) || !env) {
        wchar_t buf[160] = {};
        swprintf_s(buf, L"WebView2 environment creation failed: 0x%08lX (attempt %d/%d)",
                   static_cast<unsigned long>(hr), g_envAttempts, kMaxEnvAttempts);
        debugLog(buf);
        if (g_pending.empty()) {
            g_envState = EnvState::NotStarted;
            g_envAttempts = 0;
            return;
        }
        if (g_envAttempts < kMaxEnvAttempts) {
            ScheduleEnvRetry();
            return;
        }
        GiveUpEnvironment();
        return;
    }
    if (g_env) {   // already have one (should not happen); keep the first
        debugLog(L"WebView2 environment offered twice; keeping the first");
        env->Release();
        return;
    }
    env->AddRef();
    g_env = env;
    g_envState = EnvState::Ready;
    g_envAttempts = 0;
    CancelEnvRetryTimer();
    debugLog(L"WebView2 environment ready");

    std::vector<HWND> pending;
    pending.swap(g_pending);
    for (HWND hwnd : pending)
        CreateControllerFor(hwnd);
}

} // namespace

bool available()
{
    // Cached: whether an Evergreen runtime is installed does not change while
    // the app runs (SumatraPDF's HasWebView does the same).
    static int cached = -1;
    if (cached >= 0)
        return cached != 0;
    LPWSTR version = nullptr;
    const HRESULT hr = ::GetAvailableCoreWebView2BrowserVersionString(nullptr, &version);
    const bool ok = SUCCEEDED(hr) && version && version[0];
    if (ok)
        debugLog(L"Detected WebView2 runtime: " + std::wstring(version));
    else
        logHr(L"WebView2 runtime unavailable", hr);
    if (version)
        CoTaskMemFree(version);
    cached = ok ? 1 : 0;
    return ok;
}

HWND showEmbedded(HINSTANCE inst, HWND parent, int x, int y, int w, int h, const std::wstring& url)
{
    if (!parent || !registerClass(inst))
        return nullptr;
    Popup* p = new Popup();
    p->url = url;
    // Created HIDDEN (build 56): shown by MaybeShow once the controller is
    // ready - no white flash and no sizing churn while Chromium starts.
    HWND hwnd = CreateWindowExW(0, L"PDFbinAiView", L"",
                                WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                x, y, w, h, parent, nullptr, inst, p);
    if (!hwnd) {
        delete p;
        return nullptr;
    }
    ++g_livePopups;   // from here the window exists: WM_DESTROY will balance this (build 63)
    if (g_envState == EnvState::Ready && g_env) {
        CreateControllerFor(hwnd);
        return hwnd;
    }
    if (g_envState == EnvState::Failed) {
        if (GetTickCount64() - g_envFailedAt < kEnvFailedCooldownMs) {
            DestroyWindow(hwnd);   // deletes the Popup via WM_DESTROY; caller falls back
            return nullptr;
        }
        g_envState = EnvState::NotStarted;   // cooldown over: fresh attempt budget
        g_envAttempts = 0;
    }
    g_pending.push_back(hwnd);
    if (g_envState == EnvState::NotStarted) {
        g_envState = EnvState::Creating;
        g_envAttempts = 0;
        if (!StartEnvironmentCreation()) {
            // Synchronous give-up: GiveUpEnvironment fails the other waiters
            // (deferred) - unless its folder rescue (build 57) restarted creation
            // on a fresh folder, in which case this view is still pending/alive.
            GiveUpEnvironment();
            if (g_envState == EnvState::Creating && IsWindow(hwnd))
                return hwnd;   // rescued: creation in flight on the rotated folder
            if (IsWindow(hwnd))
                DestroyWindow(hwnd);
            return nullptr;
        }
    }
    return hwnd;
}

void move(HWND view, int x, int y, int w, int h)
{
    if (!view || !IsWindow(view))
        return;
    // No SWP_FRAMECHANGED: the borderless child needs no frame recalculation.
    // WM_SIZE on the child updates the controller bounds.
    SetWindowPos(view, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
}

void closeDeferred(HWND view)
{
    postDestroyView(view);   // safe from paint code and WebView2 callbacks
}

void navigate(HWND view, const std::wstring& url)
{
    Popup* p = popupFor(view);
    if (!p || p->dead)
        return;
    p->url = url;   // picked up by ControllerHandler::Invoke if still being created
    if (!p->web)
        return;
    if (p->navPending) {
        // Build 59: a second Navigate() against a still-loading view is rejected
        // synchronously by the runtime (seen in the field log) and used to
        // destroy the overlay when the user toggled AI/Search during load.
        // Queue the target instead; NavCompletedHandler goes there on settle.
        p->queuedUrl = url;
        debugLog(L"WebView2 navigation deferred (previous still loading): " + urlTargetForLog(url));
        return;
    }
    StartNavigation(p, view, url);
}

bool ready(HWND view)
{
    Popup* p = popupFor(view);
    return p && !p->dead && p->ready;
}

} // namespace pdfbin::wv
