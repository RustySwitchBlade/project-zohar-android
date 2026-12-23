#include "update_http.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#else
#include <dlfcn.h>
#endif

struct UpdateHttpCancel {
    std::atomic<bool> cancelled{false};
#ifdef _WIN32
    HANDLE event = nullptr; /* set while cancelled: a wait for WinHTTP ends on it */
#endif
};

UpdateHttpCancel *update_http_cancel_create() {
    UpdateHttpCancel *c = new UpdateHttpCancel;
#ifdef _WIN32
    c->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
#endif
    return c;
}

void update_http_cancel_destroy(UpdateHttpCancel *c) {
    if (!c)
        return;
#ifdef _WIN32
    if (c->event)
        CloseHandle(c->event);
#endif
    delete c;
}

void update_http_cancel(UpdateHttpCancel *c) {
    if (!c)
        return;
    c->cancelled.store(true);
#ifdef _WIN32
    if (c->event)
        SetEvent(c->event);
#endif
}

void update_http_cancel_reset(UpdateHttpCancel *c) {
    if (!c)
        return;
    c->cancelled.store(false);
#ifdef _WIN32
    if (c->event)
        ResetEvent(c->event);
#endif
}

namespace {

bool is_https(const std::string &url) {
    return url.compare(0, 8, "https://") == 0;
}

#ifdef _WIN32

std::wstring widen(const std::string &text) {
    if (text.empty())
        return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

std::string narrow(const wchar_t *text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1)
        return std::string();
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
    return out;
}

/* What the request's notifications tell the thread that waits for it. */
struct Wait {
    HANDLE step = nullptr, closed = nullptr; /* a step has ended; the request's handle is gone */
    DWORD error = 0;                         /* of the step that ended */
};

void CALLBACK http_notify(HINTERNET, DWORD_PTR context, DWORD status, LPVOID info, DWORD) {
    Wait *w = reinterpret_cast<Wait *>(context);
    if (!w)
        return; /* the session's and the connection's own notifications */
    switch (status) {
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: SetEvent(w->step); break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        w->error = static_cast<WINHTTP_ASYNC_RESULT *>(info)->dwError;
        SetEvent(w->step);
        break;
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING: SetEvent(w->closed); break;
    default: break;
    }
}

/* Waits for the step that was started: false when it failed or the request was cancelled. */
bool step_done(BOOL started, Wait &w, UpdateHttpCancel *cancel, std::string *why) {
    if (!started) {
        *why = "no answer came (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    const HANDLE events[2] = {cancel->event, w.step};
    if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
        *why = "the check was cancelled";
        return false;
    }
    if (w.error) {
        *why = "no answer came (error " + std::to_string(w.error) + ")";
        return false;
    }
    return true;
}

/* Closes a WinHTTP handle at the end of its scope. */
struct Handle {
    HINTERNET h = nullptr;
    ~Handle() {
        if (h)
            WinHttpCloseHandle(h);
    }
};

int exchange(HINTERNET request, Wait &wait, UpdateHttpCancel *cancel, std::string *location, std::string *why) {
    if (!step_done(WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0,
                                      reinterpret_cast<DWORD_PTR>(&wait)),
                   wait, cancel, why) ||
        !step_done(WinHttpReceiveResponse(request, nullptr), wait, cancel, why))
        return 0;
    DWORD code = 0, size = sizeof(code);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &code, &size, WINHTTP_NO_HEADER_INDEX);
    wchar_t where[2048] = {};
    DWORD where_size = sizeof(where);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, where, &where_size,
                            WINHTTP_NO_HEADER_INDEX))
        *location = narrow(where);
    return static_cast<int>(code);
}

int request(const std::string &url, const std::string &user_agent, UpdateHttpCancel *cancel, std::string *location,
            std::string *why) {
    const std::wstring wide = widen(url);
    wchar_t host[256] = {}, path[2048] = {};
    URL_COMPONENTS parts = {};
    parts.dwStructSize = sizeof(parts);
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) {
        *why = "the address is not HTTPS";
        return 0;
    }
    if (!cancel || !cancel->event) {
        *why = "the request cannot be made";
        return 0;
    }
    /* Asynchronous, so that a cancel ends a wait for the network at once. */
    Handle session{WinHttpOpen(widen(user_agent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC)};
    if (!session.h || WinHttpSetStatusCallback(session.h, &http_notify, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS, 0) ==
                          WINHTTP_INVALID_STATUS_CALLBACK) {
        *why = "WinHTTP cannot be opened";
        return 0;
    }
    WinHttpSetTimeouts(session.h, 10000, 10000, 10000, 10000);
    Handle connection{WinHttpConnect(session.h, host, parts.nPort, 0)};
    HINTERNET req = connection.h ? WinHttpOpenRequest(connection.h, L"HEAD", path, nullptr, WINHTTP_NO_REFERER,
                                                      WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                 : nullptr;
    if (!req) {
        *why = "the request cannot be made";
        return 0;
    }
    Wait wait;
    wait.step = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    wait.closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(&wait);
    DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    int status = 0;
    if (wait.step && wait.closed && WinHttpSetOption(req, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) &&
        WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof(off))) {
        status = exchange(req, wait, cancel, location, why);
        /* After this notification no call writes the wait any more: then it may go. */
        if (WinHttpCloseHandle(req))
            WaitForSingleObject(wait.closed, INFINITE);
    } else {
        *why = "the request cannot be made";
        WinHttpCloseHandle(req);
    }
    if (wait.step)
        CloseHandle(wait.step);
    if (wait.closed)
        CloseHandle(wait.closed);
    return status;
}

bool prepare(std::string *) {
    return true;
}

#else

/* libcurl's interface, as much of it as the check uses. The numbers are those of curl.h. */
typedef void CURL;
typedef int64_t zcurl_off_t;
enum {
    ZCURLOPT_WRITEFUNCTION = 20011,
    ZCURLOPT_URL = 10002,
    ZCURLOPT_USERAGENT = 10018,
    ZCURLOPT_TIMEOUT = 13,
    ZCURLOPT_CONNECTTIMEOUT = 78,
    ZCURLOPT_NOPROGRESS = 43,
    ZCURLOPT_NOBODY = 44,
    ZCURLOPT_FOLLOWLOCATION = 52,
    ZCURLOPT_PROGRESSFUNCTION = 20056,
    ZCURLOPT_PROGRESSDATA = 10057, /* also the data of XFERINFOFUNCTION */
    ZCURLOPT_NOSIGNAL = 99,
    ZCURLOPT_PROTOCOLS = 181,
    ZCURLOPT_XFERINFOFUNCTION = 20219,
    ZCURLOPT_PROTOCOLS_STR = 10318,
    ZCURLINFO_RESPONSE_CODE = 0x200002,
    ZCURLINFO_REDIRECT_URL = 0x100000 + 31,
    ZCURL_GLOBAL_DEFAULT = 3,
    ZCURLE_ABORTED_BY_CALLBACK = 42
};
constexpr long ZCURLPROTO_HTTPS = 2L;

struct Curl {
    void *library = nullptr;
    bool tried = false;
    std::string why; /* when it cannot be used */
    int (*global_init)(long) = nullptr;
    CURL *(*easy_init)(void) = nullptr;
    int (*easy_setopt)(CURL *, int, ...) = nullptr;
    int (*easy_perform)(CURL *) = nullptr;
    int (*easy_getinfo)(CURL *, int, ...) = nullptr;
    void (*easy_cleanup)(CURL *) = nullptr;
    const char *(*easy_strerror)(int) = nullptr;
};
Curl g_curl;
std::mutex g_curl_lock;

/* Loads libcurl once, by the names the systems give it, and starts it. The reason it cannot be used is
 * kept for the next calls. libcurl stays loaded, as unloading it is not safe. */
bool prepare(std::string *why) {
    std::lock_guard<std::mutex> hold(g_curl_lock);
    if (g_curl.tried) {
        if (!g_curl.library)
            *why = g_curl.why;
        return g_curl.library != nullptr;
    }
    g_curl.tried = true;
#ifdef __APPLE__
    const char *names[] = {"libcurl.4.dylib", "libcurl.dylib", "/usr/lib/libcurl.4.dylib"};
#else
    const char *names[] = {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so", "libcurl-nss.so.4"};
#endif
    void *library = nullptr;
    for (const char *name : names)
        if ((library = dlopen(name, RTLD_NOW | RTLD_LOCAL)) != nullptr)
            break;
    if (!library) {
        g_curl.why = *why = "libcurl is not installed";
        return false;
    }
    Curl c;
    c.library = library;
    c.tried = true;
    bool complete = true;
#define ZCURL_FIND(field, symbol)                                                                                      \
    *reinterpret_cast<void **>(&c.field) = dlsym(library, symbol);                                                     \
    complete = complete && c.field;
    ZCURL_FIND(global_init, "curl_global_init")
    ZCURL_FIND(easy_init, "curl_easy_init")
    ZCURL_FIND(easy_setopt, "curl_easy_setopt")
    ZCURL_FIND(easy_perform, "curl_easy_perform")
    ZCURL_FIND(easy_getinfo, "curl_easy_getinfo")
    ZCURL_FIND(easy_cleanup, "curl_easy_cleanup")
    ZCURL_FIND(easy_strerror, "curl_easy_strerror")
#undef ZCURL_FIND
    if (!complete || c.global_init(ZCURL_GLOBAL_DEFAULT) != 0) {
        dlclose(library);
        g_curl.why = *why = "libcurl cannot be used";
        return false;
    }
    g_curl = c;
    return true;
}

/* An answer's body is not wanted: a proxy that sends one to a HEAD request writes nowhere. */
size_t curl_discard(char *, size_t size, size_t count, void *) {
    return size * count;
}

int curl_xferinfo(void *data, zcurl_off_t, zcurl_off_t, zcurl_off_t, zcurl_off_t) {
    return static_cast<UpdateHttpCancel *>(data)->cancelled.load() ? 1 : 0;
}

/* For a libcurl older than 7.32, which has no XFERINFOFUNCTION. */
int curl_progress(void *data, double, double, double, double) {
    return static_cast<UpdateHttpCancel *>(data)->cancelled.load() ? 1 : 0;
}

int request(const std::string &url, const std::string &user_agent, UpdateHttpCancel *cancel, std::string *location,
            std::string *why) {
    if (!prepare(why))
        return 0;
    if (!cancel) {
        *why = "the request cannot be made";
        return 0;
    }
    CURL *curl = g_curl.easy_init();
    if (!curl) {
        *why = "libcurl cannot start a request";
        return 0;
    }
    /* libcurl 7.85 names the protocols, older ones take a mask: a request that neither limits is not sent. */
    if (g_curl.easy_setopt(curl, ZCURLOPT_PROTOCOLS_STR, "https") != 0 &&
        g_curl.easy_setopt(curl, ZCURLOPT_PROTOCOLS, ZCURLPROTO_HTTPS) != 0) {
        g_curl.easy_cleanup(curl);
        *why = "libcurl cannot be limited to HTTPS";
        return 0;
    }
    g_curl.easy_setopt(curl, ZCURLOPT_URL, url.c_str());
    g_curl.easy_setopt(curl, ZCURLOPT_USERAGENT, user_agent.c_str());
    g_curl.easy_setopt(curl, ZCURLOPT_NOBODY, 1L);
    g_curl.easy_setopt(curl, ZCURLOPT_FOLLOWLOCATION, 0L);
    g_curl.easy_setopt(curl, ZCURLOPT_NOSIGNAL, 1L);
    g_curl.easy_setopt(curl, ZCURLOPT_CONNECTTIMEOUT, 10L);
    g_curl.easy_setopt(curl, ZCURLOPT_TIMEOUT, 20L);
    g_curl.easy_setopt(curl, ZCURLOPT_WRITEFUNCTION, &curl_discard);
    /* A cancel ends the transfer at libcurl's next call of the progress function, at least once a second. */
    g_curl.easy_setopt(curl, ZCURLOPT_PROGRESSDATA, static_cast<void *>(cancel));
    if (g_curl.easy_setopt(curl, ZCURLOPT_XFERINFOFUNCTION, &curl_xferinfo) != 0)
        g_curl.easy_setopt(curl, ZCURLOPT_PROGRESSFUNCTION, &curl_progress);
    g_curl.easy_setopt(curl, ZCURLOPT_NOPROGRESS, 0L);
    long code = 0;
    const int result = cancel->cancelled.load() ? ZCURLE_ABORTED_BY_CALLBACK : g_curl.easy_perform(curl);
    if (result == 0) {
        g_curl.easy_getinfo(curl, ZCURLINFO_RESPONSE_CODE, &code);
        const char *where = nullptr;
        g_curl.easy_getinfo(curl, ZCURLINFO_REDIRECT_URL, &where);
        if (where)
            *location = where;
    } else if (result == ZCURLE_ABORTED_BY_CALLBACK) {
        *why = "the check was cancelled";
    } else {
        *why = std::string("no answer came: ") + (g_curl.easy_strerror ? g_curl.easy_strerror(result) : "");
    }
    g_curl.easy_cleanup(curl);
    return static_cast<int>(code);
}

#endif

} // namespace

bool update_http_prepare(std::string *why) {
    return prepare(why);
}

int update_http_redirect(const std::string &url, const std::string &user_agent, UpdateHttpCancel *cancel,
                         std::string *location, std::string *why) {
    location->clear();
    if (!is_https(url)) {
        *why = "the address is not HTTPS";
        return 0;
    }
    if (cancel && cancel->cancelled.load()) {
        *why = "the check was cancelled";
        return 0;
    }
    return request(url, user_agent, cancel, location, why);
}
