/* The achievements module (zach.h): rcheevos' requests over HTTPS on a thread of their own, and the
 * sign-in token in the system's vault. Windows sends through WinHTTP; Linux, the Steam Deck and macOS
 * through the system's libcurl, loaded when the client is made. Nothing of either is shipped. Android sends
 * through the system's own classes (android_http.h). */
#include "zach.h"

#include "../../android_http.h"

#include <rc_api_runtime.h>
#include <rc_api_user.h>
#include <rc_client.h>

#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <cerrno>

/* The largest response taken; a real answer from the server is far smaller. */
constexpr size_t kMaxResponse = 16u * 1024u * 1024u;

/* Set when closing the client so any request in flight ends at once rather than waiting out its time-out. */
std::atomic<bool> g_cancel{false};

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincred.h>
#include <winhttp.h>
#else
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {

/* ---- Requests ---- */

/* Overwrites a string that held a password or a token, before its memory is given back. */
void wipe_text(std::string &text) {
    volatile char *p = text.empty() ? nullptr : &text[0];
    for (size_t i = 0; p && i < text.size(); i++)
        p[i] = 0;
}

struct Request {
    Request() = default;
    Request(const Request &) = default;
    Request(Request &&) = default;
    Request &operator=(const Request &) = default;
    Request &operator=(Request &&) = default;
    ~Request() { /* the query and the body can hold the password or the token */
        wipe_text(url);
        wipe_text(post);
    }

    std::string url, post, content_type;
    /* One of the two: an answer for rc_client, or a file to write. */
    rc_client_server_callback_t callback = nullptr;
    void *callback_data = nullptr;
    std::string path;
    ZachDownloadDone done = nullptr;
    void *done_user = nullptr;
};

struct Answer {
    Answer() = default;
    Answer(const Answer &) = default;
    Answer(Answer &&) = default;
    Answer &operator=(const Answer &) = default;
    Answer &operator=(Answer &&) = default;
    ~Answer() { wipe_text(body); } /* a sign-in's answer holds the token */

    Request request;
    int status = 0; /* the HTTP status, or 0 when nothing came back */
    std::string body;
};

/* One list being fetched (zach_fetch_list): the set first, then the user's unlocks. */
struct ListJob {
    struct Entry {
        uint32_t id, points;
        float rarity;
        std::string title, description, badge, url, locked_url;
    };
    std::string user, token, path;
    std::vector<Entry> entries;
    ZachDownloadDone done = nullptr;
    void *done_user = nullptr;
    int pictures = 0; /* still on their way */
    ~ListJob() { wipe_text(token); }
};

struct Module {
    struct DownloadCallback {
        ZachDownloadDone done = nullptr;
        void *user = nullptr;
    };
    std::vector<std::unique_ptr<ListJob>> lists; /* kept until the client goes */
    ZachSetup setup = {};
    std::string product, data_folder, dump_path, user_agent;
    rc_client_t *client = nullptr;
    std::mutex lock;
    std::condition_variable wake;
    std::deque<Request> waiting;
    std::deque<Answer> answered;
    std::string active_path;
    std::map<std::string, std::vector<DownloadCallback>> download_waiters;
    int in_flight = 0;
    int calls = 0; /* of those, the server calls, without the pictures */
    bool stopping = false;
    std::thread worker;
    std::atomic<bool> worker_ended{false};
};

Module *g_module = nullptr;

void log_line(int level, const std::string &text) {
    if (g_module && g_module->setup.log)
        g_module->setup.log(level, text.c_str());
}

/* The part of a URL before its query, for the log: the query can hold the user name and the token. */
std::string url_for_log(const std::string &url) {
    return url.substr(0, url.find('?'));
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

std::string system_text() {
    /* The version Windows reports to a program without a manifest entry for it is not the real one;
     * RtlGetVersion tells the truth. */
    using RtlGetVersionFn = LONG(WINAPI *)(OSVERSIONINFOW *);
    OSVERSIONINFOW info = {};
    info.dwOSVersionInfoSize = sizeof(info);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto get = ntdll ? reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void *>(GetProcAddress(ntdll, "RtlGetVersion")))
                     : nullptr;
    if (get && get(&info) == 0)
        return "Windows " + std::to_string(info.dwMajorVersion) + "." + std::to_string(info.dwMinorVersion) + "." +
               std::to_string(info.dwBuildNumber);
    return "Windows";
}

/* Set by closing the client: a request in flight gives up. The worker alone uses and closes its
 * handles, so none is closed under a call that runs on it. */
HANDLE g_cancel_event = nullptr;

/* What the request's notifications tell the worker. */
struct Wait {
    HANDLE step = nullptr, closed = nullptr; /* a step has ended; the handle is gone */
    DWORD error = 0, bytes = 0;              /* of the step that ended */
};

void CALLBACK http_notify(HINTERNET, DWORD_PTR context, DWORD status, LPVOID info, DWORD length) {
    Wait *w = reinterpret_cast<Wait *>(context);
    if (!w)
        return; /* the session's and the connection's own notifications */
    switch (status) {
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: SetEvent(w->step); break;
    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE:
        w->bytes = *static_cast<DWORD *>(info);
        SetEvent(w->step);
        break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
        w->bytes = length;
        SetEvent(w->step);
        break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
        w->error = static_cast<WINHTTP_ASYNC_RESULT *>(info)->dwError;
        SetEvent(w->step);
        break;
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING: SetEvent(w->closed); break;
    default: break;
    }
}

/* Waits for the step that was started; false when it failed or the client is closing. */
bool step_done(BOOL started, Wait &w) {
    if (!started)
        return false;
    const HANDLE events[2] = {g_cancel_event, w.step};
    return WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1 && !w.error;
}

struct Http {
    HINTERNET session = nullptr;
};
Http g_http;

bool http_open(const std::string &user_agent) {
    g_http.session = WinHttpOpen(widen(user_agent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                 WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    if (!g_http.session)
        return false;
    g_cancel_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_cancel_event || WinHttpSetStatusCallback(g_http.session, &http_notify, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS,
                                                    0) == WINHTTP_INVALID_STATUS_CALLBACK) {
        if (g_cancel_event) {
            CloseHandle(g_cancel_event);
            g_cancel_event = nullptr;
        }
        WinHttpCloseHandle(g_http.session);
        g_http.session = nullptr;
        return false;
    }
    WinHttpSetTimeouts(g_http.session, 10000, 10000, 30000, 30000);
    return true;
}

void http_close() {
    if (g_http.session) {
        WinHttpSetStatusCallback(g_http.session, nullptr, WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS, 0);
        WinHttpCloseHandle(g_http.session);
    }
    g_http.session = nullptr;
    if (g_cancel_event)
        CloseHandle(g_cancel_event); /* the worker has ended */
    g_cancel_event = nullptr;
}

/* Sends one request and returns its status, 0 when it could not be sent or no answer came. */
/* Sends the request and reads the answer; the HTTP status, or 0 when nothing came back. */
int exchange(HINTERNET request, Wait &wait, const Request &r, std::string &body) {
    std::wstring headers;
    if (!r.post.empty())
        headers = L"Content-Type: " +
                  widen(r.content_type.empty() ? std::string("application/x-www-form-urlencoded") : r.content_type);
    if (!step_done(WinHttpSendRequest(request, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                                      headers.empty() ? 0 : static_cast<DWORD>(-1),
                                      r.post.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char *>(r.post.data()),
                                      static_cast<DWORD>(r.post.size()), static_cast<DWORD>(r.post.size()),
                                      reinterpret_cast<DWORD_PTR>(&wait)),
                   wait) ||
        !step_done(WinHttpReceiveResponse(request, nullptr), wait))
        return 0;
    DWORD code = 0, size = sizeof(code);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &code, &size, WINHTTP_NO_HEADER_INDEX);
    for (;;) {
        if (!step_done(WinHttpQueryDataAvailable(request, nullptr), wait))
            return 0;
        const DWORD available = wait.bytes;
        if (available == 0)
            return static_cast<int>(code);
        if (body.size() + available > kMaxResponse)
            return 0;
        const size_t at = body.size();
        body.resize(at + available);
        if (!step_done(WinHttpReadData(request, body.data() + at, available, nullptr), wait))
            return 0; /* the body stays as it is until the handle is closed */
        body.resize(at + wait.bytes);
    }
}

void wipe_wide(wchar_t *p, size_t count) {
    if (p && count)
        SecureZeroMemory(p, count * sizeof(wchar_t));
}

void wipe_wide(std::wstring &text) {
    if (!text.empty())
        SecureZeroMemory(&text[0], text.size() * sizeof(wchar_t));
    text.clear();
}

int http_send(const Request &r, std::string &body) {
    if (!g_http.session || g_cancel.load())
        return 0;
    std::wstring url = widen(r.url);
    wchar_t host[256] = {}, path[4096] = {};
    std::wstring object;
    struct WipeBuffers {
        std::wstring &url;
        wchar_t (&path)[4096];
        std::wstring &object;
        ~WipeBuffers() {
            wipe_wide(url);
            wipe_wide(path, 4096);
            wipe_wide(object);
        }
    } wipe_buffers{url, path, object};
    URL_COMPONENTS parts = {};
    parts.dwStructSize = sizeof(parts);
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 4096;
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts))
        return 0;
    const size_t extra_len = parts.lpszExtraInfo ? parts.dwExtraInfoLength : 0;
    object.reserve(parts.dwUrlPathLength + extra_len);
    object.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.lpszExtraInfo)
        object.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    if (!secure)
        return 0; /* tokens and passwords go over HTTPS only */
    HINTERNET connection = WinHttpConnect(g_http.session, host, parts.nPort, 0);
    if (!connection)
        return 0;
    HINTERNET request = WinHttpOpenRequest(connection, r.post.empty() ? L"GET" : L"POST", object.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    Wait wait;
    wait.step = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    wait.closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    int status = 0;
    if (request) {
        DWORD_PTR context = reinterpret_cast<DWORD_PTR>(&wait);
        if (wait.step && wait.closed &&
            WinHttpSetOption(request, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) {
            status = exchange(request, wait, r, body);
            /* After this notification nothing writes the body or the wait any more. */
            if (WinHttpCloseHandle(request))
                WaitForSingleObject(wait.closed, INFINITE);
        } else {
            WinHttpCloseHandle(request);
        }
    }
    if (status == 0) {
        wipe_text(body);
        body.clear();
    }
    if (wait.step)
        CloseHandle(wait.step);
    if (wait.closed)
        CloseHandle(wait.closed);
    WinHttpCloseHandle(connection);
    return status;
}

struct HttpWorker {
    int send(const Request &r, std::string &body) { return http_send(r, body); }
};

#elif defined(__ANDROID__)

std::string system_text() {
    return "Android API " + std::to_string(SDL_GetAndroidSDKVersion());
}

std::string g_user_agent;

bool http_open(const std::string &user_agent) {
    g_user_agent = user_agent;
    return true;
}

void http_close() {
}

struct HttpWorker {
    int send(const Request &r, std::string &body) {
        /* Tokens and passwords go over HTTPS only. */
        if (r.url.compare(0, 8, "https://") != 0 || g_cancel.load())
            return 0;
        const int status = android_http::send(r.url, r.post, r.content_type, g_user_agent, kMaxResponse, body);
        if (status == 0 || g_cancel.load()) {
            wipe_text(body);
            body.clear();
            return 0;
        }
        return status;
    }
};

#else

std::string system_text() {
    struct utsname name;
    if (uname(&name) != 0)
        return "Unix";
    return std::string(name.sysname) + " " + name.release;
}

/* libcurl's interface, as much of it as the module uses. The numbers are those of curl.h. */
typedef void CURL;
enum {
    ZCURLOPT_WRITEDATA = 10001,
    ZCURLOPT_URL = 10002,
    ZCURLOPT_POSTFIELDS = 10015,
    ZCURLOPT_USERAGENT = 10018,
    ZCURLOPT_HTTPHEADER = 10023,
    ZCURLOPT_WRITEFUNCTION = 20011,
    ZCURLOPT_TIMEOUT = 13,
    ZCURLOPT_POSTFIELDSIZE = 60,
    ZCURLOPT_FOLLOWLOCATION = 52,
    ZCURLOPT_NOSIGNAL = 99,
    ZCURLOPT_CONNECTTIMEOUT = 78,
    ZCURLOPT_PROTOCOLS_STR = 10318,
    ZCURLOPT_REDIR_PROTOCOLS_STR = 10319,
    ZCURLOPT_NOPROGRESS = 43,
    ZCURLOPT_XFERINFOFUNCTION = 20219,
    ZCURLOPT_PROTOCOLS = 181,
    ZCURLOPT_REDIR_PROTOCOLS = 182,
    ZCURLINFO_RESPONSE_CODE = 0x200002,
    ZCURL_GLOBAL_DEFAULT = 3
};
constexpr long ZCURLPROTO_HTTPS = 2L;
struct curl_slist;
struct Curl {
    void *library = nullptr;
    bool initialized = false;
    int (*global_init)(long) = nullptr;
    CURL *(*easy_init)(void) = nullptr;
    int (*easy_setopt)(CURL *, int, ...) = nullptr;
    int (*easy_perform)(CURL *) = nullptr;
    int (*easy_getinfo)(CURL *, int, ...) = nullptr;
    void (*easy_reset)(CURL *) = nullptr;
    void (*easy_cleanup)(CURL *) = nullptr;
    curl_slist *(*slist_append)(curl_slist *, const char *) = nullptr;
    void (*slist_free_all)(curl_slist *) = nullptr;
};
Curl g_curl;
std::string g_user_agent;

bool http_open(const std::string &user_agent) {
    if (g_curl.initialized) {
        g_user_agent = user_agent;
        return true;
    }
#ifdef __APPLE__
    const char *names[] = {"libcurl.4.dylib", "libcurl.dylib"};
#else
    const char *names[] = {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so"};
#endif
    for (const char *name : names)
        if ((g_curl.library = dlopen(name, RTLD_NOW | RTLD_LOCAL)) != nullptr)
            break;
    if (!g_curl.library)
        return false;
    auto fail = []() {
        if (g_curl.library)
            dlclose(g_curl.library);
        g_curl = {};
        return false;
    };
#define ZCURL_FIND(field, symbol)                                                                                     \
    *reinterpret_cast<void **>(&g_curl.field) = dlsym(g_curl.library, symbol);                                         \
    if (!g_curl.field)                                                                                                 \
        return fail();
    ZCURL_FIND(global_init, "curl_global_init")
    ZCURL_FIND(easy_init, "curl_easy_init")
    ZCURL_FIND(easy_setopt, "curl_easy_setopt")
    ZCURL_FIND(easy_perform, "curl_easy_perform")
    ZCURL_FIND(easy_getinfo, "curl_easy_getinfo")
    ZCURL_FIND(easy_reset, "curl_easy_reset")
    ZCURL_FIND(easy_cleanup, "curl_easy_cleanup")
    ZCURL_FIND(slist_append, "curl_slist_append")
    ZCURL_FIND(slist_free_all, "curl_slist_free_all")
#undef ZCURL_FIND
    if (g_curl.global_init(ZCURL_GLOBAL_DEFAULT) != 0)
        return fail();
    g_curl.initialized = true;
    g_user_agent = user_agent;
    return true;
}

void http_close() {
    /* libcurl stays loaded: unloading it while its global state lives is not safe. */
}

size_t curl_write(char *data, size_t size, size_t count, void *user) {
    std::string *body = static_cast<std::string *>(user);
    if (body->size() + size * count > kMaxResponse)
        return 0; /* stops the transfer: a response this large is not taken */
    body->append(data, size * count);
    return size * count;
}

/* Answers the transfer to stop once the client is closed. */
int curl_progress(void *, int64_t, int64_t, int64_t, int64_t) {
    return g_cancel.load() ? 1 : 0;
}

int http_send(const Request &r, std::string &body, CURL *&curl) {
    /* Tokens and passwords go over HTTPS only. */
    if (r.url.compare(0, 8, "https://") != 0 || g_cancel.load())
        return 0;
    if (!curl) {
        curl = g_curl.easy_init();
        if (!curl)
            return 0;
    } else {
        g_curl.easy_reset(curl);
    }
    /* libcurl 7.85 names the protocols, older ones take a mask: a request that neither limits is not sent. */
    const bool named = g_curl.easy_setopt(curl, ZCURLOPT_PROTOCOLS_STR, "https") == 0 &&
                       g_curl.easy_setopt(curl, ZCURLOPT_REDIR_PROTOCOLS_STR, "https") == 0;
    if (!named && (g_curl.easy_setopt(curl, ZCURLOPT_PROTOCOLS, ZCURLPROTO_HTTPS) != 0 ||
                   g_curl.easy_setopt(curl, ZCURLOPT_REDIR_PROTOCOLS, ZCURLPROTO_HTTPS) != 0)) {
        g_curl.easy_reset(curl);
        return 0;
    }
    curl_slist *headers = nullptr;
    g_curl.easy_setopt(curl, ZCURLOPT_URL, r.url.c_str());
    g_curl.easy_setopt(curl, ZCURLOPT_USERAGENT, g_user_agent.c_str());
    g_curl.easy_setopt(curl, ZCURLOPT_NOSIGNAL, 1L);
    g_curl.easy_setopt(curl, ZCURLOPT_FOLLOWLOCATION, 1L);
    g_curl.easy_setopt(curl, ZCURLOPT_CONNECTTIMEOUT, 10L);
    g_curl.easy_setopt(curl, ZCURLOPT_TIMEOUT, 30L);
    g_curl.easy_setopt(curl, ZCURLOPT_WRITEFUNCTION, &curl_write);
    g_curl.easy_setopt(curl, ZCURLOPT_WRITEDATA, &body);
    g_curl.easy_setopt(curl, ZCURLOPT_NOPROGRESS, 0L);
    g_curl.easy_setopt(curl, ZCURLOPT_XFERINFOFUNCTION, &curl_progress);
    if (!r.post.empty()) {
        const std::string type =
            "Content-Type: " + (r.content_type.empty() ? std::string("application/x-www-form-urlencoded") : r.content_type);
        headers = g_curl.slist_append(nullptr, type.c_str());
        g_curl.easy_setopt(curl, ZCURLOPT_HTTPHEADER, headers);
        g_curl.easy_setopt(curl, ZCURLOPT_POSTFIELDSIZE, static_cast<long>(r.post.size()));
        g_curl.easy_setopt(curl, ZCURLOPT_POSTFIELDS, r.post.c_str());
    }
    long code = 0;
    const int result = g_curl.easy_perform(curl);
    if (result == 0)
        g_curl.easy_getinfo(curl, ZCURLINFO_RESPONSE_CODE, &code);
    /* Reset options before freeing headers/request buffers while keeping connection/TLS/DNS cache alive. */
    g_curl.easy_reset(curl);
    if (headers)
        g_curl.slist_free_all(headers);
    const int status = result == 0 ? static_cast<int>(code) : 0;
    if (status == 0) {
        wipe_text(body);
        body.clear();
    }
    return status;
}

struct HttpWorker {
    CURL *curl = nullptr;
    ~HttpWorker() {
        if (curl && g_curl.easy_cleanup)
            g_curl.easy_cleanup(curl);
    }
    int send(const Request &r, std::string &body) { return http_send(r, body, curl); }
};

#endif

void work(Module *m) {
    HttpWorker http;
    for (;;) {
        Request r;
        {
            std::unique_lock<std::mutex> hold(m->lock);
            m->wake.wait(hold, [m] { return m->stopping || !m->waiting.empty(); });
            if (m->stopping) {
                m->worker_ended = true;
                return;
            }
            r = std::move(m->waiting.front());
            m->waiting.pop_front();
            m->active_path = r.path;
        }
        Answer a;
        a.status = http.send(r, a.body);
        a.request = std::move(r);
        std::lock_guard<std::mutex> hold(m->lock);
        m->active_path.clear();
        m->answered.push_back(std::move(a));
    }
}

void queue_locked(Module *m, Request r) {
    /* The server calls go ahead of the pictures, so a list's badges do not hold back an unlock. */
    const bool before_is_call = r.callback != nullptr; /* read before r is moved away */
    auto before = m->waiting.end();
    if (before_is_call) {
        before = m->waiting.begin();
        while (before != m->waiting.end() && before->callback)
            ++before;
    }
    m->waiting.insert(before, std::move(r));
    m->in_flight++;
    if (before_is_call)
        m->calls++;
    m->wake.notify_one();
}

void queue(Module *m, Request r) {
    std::lock_guard<std::mutex> hold(m->lock);
    if (m->stopping)
        return;
    queue_locked(m, std::move(r));
}

void queue_request(const rc_api_request_t *request, rc_client_server_callback_t callback, void *callback_data) {
    Module *m = g_module;
    if (!m) {
        rc_api_server_response_t none = {};
        none.http_status_code = RC_API_SERVER_RESPONSE_CLIENT_ERROR;
        callback(&none, callback_data);
        return;
    }
    Request r;
    r.url = request->url ? request->url : "";
    r.post = request->post_data ? request->post_data : "";
    r.content_type = request->content_type ? request->content_type : "";
    r.callback = callback;
    r.callback_data = callback_data;
    queue(m, std::move(r));
}

void RC_CCONV server_call(const rc_api_request_t *request, rc_client_server_callback_t callback, void *callback_data,
                          rc_client_t *) {
    queue_request(request, callback, callback_data);
}

uint32_t RC_CCONV read_memory(uint32_t address, uint8_t *buffer, uint32_t size, rc_client_t *) {
    return g_module && g_module->setup.read_memory ? g_module->setup.read_memory(address, buffer, size) : 0;
}

void RC_CCONV log_message(const char *message, const rc_client_t *) {
    log_line(0, message ? message : "");
}

void RC_CCONV ignore_event(const rc_client_event_t *, rc_client_t *) {}

bool write_file(const std::string &path, const std::string &bytes) {
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f)
        return false;
    const bool written = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    const bool closed = std::fclose(f) == 0;
    if (!written || !closed) {
        std::remove(path.c_str());
        return false;
    }
    return true;
}

/* A badge name from the server becomes a file name, so only plain letters, digits, '_' and '-' pass. */
bool safe_badge_name(const std::string &name) {
    if (name.empty() || name.size() > 64)
        return false;
    for (const char c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
            return false;
    return true;
}

/* For developers (ZachSetup.dump_path): the answer that carries a game's set. Its request names the
 * user and the token in its query or its body, which are not written. */
void dump_answer(Module *m, const Answer &a) {
    if (m->dump_path.empty() || a.status != 200)
        return;
    const bool set = a.request.post.find("r=achievementsets") != std::string::npos ||
                     a.request.post.find("r=patch") != std::string::npos ||
                     a.request.url.find("r=achievementsets") != std::string::npos ||
                     a.request.url.find("r=patch") != std::string::npos;
    if (!set)
        return;
    if (write_file(m->dump_path, a.body))
        log_line(0, "the achievement set was written to " + m->dump_path);
    else
        log_line(1, "the achievement set could not be written to " + m->dump_path);
}

void list_done(ListJob *job, int result) {
    if (job->done)
        job->done(result, job->path.c_str(), job->done_user);
}

/* A field of the list's file: no tab or line break of its own. */
std::string field(const std::string &text) {
    std::string s = text;
    for (char &c : s)
        if (c == '\t' || c == '\n' || c == '\r')
            c = ' ';
    return s;
}

void picture_done(int, const char *, void *data) {
    ListJob *job = static_cast<ListJob *>(data);
    if (--job->pictures == 0)
        list_done(job, 0);
}

void RC_CCONV unlocks_fetched(const rc_api_server_response_t *server, void *data) {
    ListJob *job = static_cast<ListJob *>(data);
    rc_api_fetch_user_unlocks_response_t response = {};
    if (rc_api_process_fetch_user_unlocks_server_response(&response, server) != RC_OK || !response.response.succeeded) {
        rc_api_destroy_fetch_user_unlocks_response(&response);
        list_done(job, -1);
        return;
    }
    const std::set<uint32_t> unlocked(response.achievement_ids,
                                      response.achievement_ids + response.num_achievement_ids);
    rc_api_destroy_fetch_user_unlocks_response(&response);
    /* When each was unlocked, as far as the file there knows. */
    std::map<uint32_t, std::string> times;
    std::ifstream before(job->path, std::ios::binary);
    for (std::string line; std::getline(before, line);) {
        std::vector<std::string> fields;
        std::stringstream parts(line);
        for (std::string part; std::getline(parts, part, '\t');)
            fields.push_back(part);
        if (fields.size() >= 5)
            times[static_cast<uint32_t>(std::strtoul(fields[0].c_str(), nullptr, 10))] = fields[4];
    }
    before.close();
    /* The unlocked ones last: what is left to do comes first. */
    std::string out;
    const std::string folder = job->path.substr(0, job->path.find_last_of("/\\") + 1) + "badges/";
    for (const bool done : {false, true})
        for (const ListJob::Entry &e : job->entries) {
            if ((unlocked.count(e.id) != 0) != done)
                continue;
            const std::string time = done && times.count(e.id) ? times[e.id] : "0";
            out += std::to_string(e.id) + '\t' + (done ? "1" : "0") + '\t' + std::to_string(e.points) + '\t' +
                   std::to_string(e.rarity) + '\t' + time + '\t' + field(e.badge) + '\t' + field(e.title) + '\t' +
                   field(e.description) + '\n';
        }
    if (!write_file(job->path, out)) {
        list_done(job, -1);
        return;
    }
    for (const ListJob::Entry &e : job->entries) {
        const bool done = unlocked.count(e.id) != 0;
        const std::string &url = done ? e.url : e.locked_url;
        /* A name that is not one of a file is no badge. */
        if (url.empty() || !safe_badge_name(e.badge))
            continue;
        const std::string picture = folder + e.badge + (done ? ".png" : "_lock.png");
        if (std::ifstream(picture).good())
            continue;
        job->pictures++;
        zach_download(g_module->client, url.c_str(), picture.c_str(), &picture_done, job);
    }
    list_done(job, job->pictures ? 1 : 0);
}

void RC_CCONV set_fetched(const rc_api_server_response_t *server, void *data) {
    ListJob *job = static_cast<ListJob *>(data);
    rc_api_fetch_game_sets_response_t response = {};
    uint32_t game = 0;
    if (rc_api_process_fetch_game_sets_server_response(&response, server) == RC_OK && response.response.succeeded)
        for (uint32_t i = 0; i < response.num_sets; i++) {
            const rc_api_achievement_set_definition_t &set = response.sets[i];
            if (set.type != RC_ACHIEVEMENT_SET_TYPE_CORE)
                continue;
            game = set.game_id;
            for (uint32_t a = 0; a < set.num_achievements; a++) {
                const rc_api_achievement_definition_t &d = set.achievements[a];
                if (d.category == RC_ACHIEVEMENT_CATEGORY_CORE && d.id != 101000001)
                    job->entries.push_back({d.id, d.points, d.rarity, d.title ? d.title : "",
                                            d.description ? d.description : "", d.badge_name ? d.badge_name : "",
                                            d.badge_url ? d.badge_url : "",
                                            d.badge_locked_url ? d.badge_locked_url : ""});
            }
        }
    rc_api_destroy_fetch_game_sets_response(&response);
    rc_api_fetch_user_unlocks_request_t params = {};
    params.username = job->user.c_str();
    params.api_token = job->token.c_str();
    params.game_id = game;
    rc_api_request_t request = {};
    const bool ready = game && g_module && rc_api_init_fetch_user_unlocks_request(&request, &params) == RC_OK;
    wipe_text(job->token);
    job->token.clear();
    if (!ready) {
        list_done(job, -1);
        return;
    }
    server_call(&request, &unlocks_fetched, job, g_module->client);
    rc_api_destroy_request(&request);
}

#ifndef _WIN32
std::string token_path(const char *data_folder) {
#ifdef __ANDROID__
    /* The program's data folder is on the shared storage, which a computer reads over USB. */
    if (const char *own = SDL_GetAndroidInternalStoragePath())
        return std::string(own) + "/achievements.token";
#endif
    return std::string(data_folder ? data_folder : "") + "achievements.token";
}
#endif

} // namespace

extern "C" {

ZACH_API int zach_interface_version(void) {
    return ZACH_INTERFACE_VERSION;
}

ZACH_API rc_client_t *zach_client_create(const ZachSetup *setup) {
    if (g_module || !setup)
        return nullptr;
    Module *m = new Module;
    m->setup = *setup;
    m->product = setup->product ? setup->product : "ProjectZohar";
    m->data_folder = setup->data_folder ? setup->data_folder : "";
    m->dump_path = setup->dump_path ? setup->dump_path : "";
    m->setup.product = m->product.c_str();
    m->setup.data_folder = m->data_folder.c_str();
    m->setup.dump_path = nullptr;
    g_module = m;
    m->client = rc_client_create(&read_memory, &server_call);
    if (!m->client) {
        g_module = nullptr;
        delete m;
        return nullptr;
    }
    char clause[64] = {};
    rc_client_get_user_agent_clause(m->client, clause, sizeof(clause));
    m->user_agent = m->product + " (" + system_text() + ") " + clause;
    if (!http_open(m->user_agent)) {
        log_line(2, "the system's network library cannot be loaded");
        rc_client_destroy(m->client);
        g_module = nullptr;
        delete m;
        return nullptr;
    }
    rc_client_enable_logging(m->client, RC_CLIENT_LOG_LEVEL_WARN, &log_message);
    /* RetroAchievements takes unlocks of ports in casual mode only. */
    rc_client_set_hardcore_enabled(m->client, 0);
    g_cancel = false;
    m->worker = std::thread(work, m);
    log_line(0, "user agent " + m->user_agent);
    return m->client;
}

ZACH_API void zach_client_destroy(rc_client_t *client) {
    Module *m = g_module;
    if (!m || client != m->client)
        return;
    {
        std::lock_guard<std::mutex> hold(m->lock);
        m->stopping = true;
        m->waiting.clear();
        m->download_waiters.clear();
        m->wake.notify_all();
    }
    /* A request being sent ends now: its handle is closed, or its transfer is cancelled. */
    g_cancel = true;
#ifdef _WIN32
    if (g_cancel_event)
        SetEvent(g_cancel_event);
#elif defined(__ANDROID__)
    /* Until the worker has ended: a request that it was just about to send is not there to be cancelled yet. */
    while (!m->worker_ended.load()) {
        android_http::cancel(g_user_agent);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
#endif
    if (m->worker.joinable())
        m->worker.join();
    /* Silence callbacks before teardown; pending rcheevos server callbacks (e.g., award/ping) are
     * intentionally not invoked after/during destroy because they dereference client without checking
     * RC_CLIENT_ASYNC_DESTROYED. */
    rc_client_set_event_handler(m->client, &ignore_event);
    rc_client_enable_logging(m->client, RC_CLIENT_LOG_LEVEL_NONE, nullptr);
    m->answered.clear();
    rc_client_destroy(m->client);
    http_close();
    g_module = nullptr;
    delete m;
}

ZACH_API void zach_pump(rc_client_t *client) {
    Module *m = g_module;
    if (!m || client != m->client)
        return;
    std::deque<Answer> answers;
    std::vector<std::vector<Module::DownloadCallback>> extra_waiters;
    {
        std::lock_guard<std::mutex> hold(m->lock);
        answers.swap(m->answered);
        extra_waiters.resize(answers.size());
        m->in_flight -= static_cast<int>(answers.size());
        for (size_t i = 0; i < answers.size(); i++) {
            const Answer &a = answers[i];
            if (a.request.callback)
                m->calls--;
            else if (!a.request.path.empty()) {
                auto it = m->download_waiters.find(a.request.path);
                if (it != m->download_waiters.end()) {
                    extra_waiters[i] = std::move(it->second);
                    m->download_waiters.erase(it);
                }
            }
        }
    }
    for (size_t i = 0; i < answers.size(); i++) {
        Answer &a = answers[i];
        if (a.request.callback) {
            dump_answer(m, a);
            rc_api_server_response_t response = {};
            response.body = a.body.c_str();
            response.body_length = a.body.size();
            response.http_status_code = a.status ? a.status : RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR;
            if (!a.status)
                log_line(1, "no answer from " + url_for_log(a.request.url));
            a.request.callback(&response, a.request.callback_data);
        } else if (!a.request.path.empty()) {
            const bool ok = a.status == 200 && !a.body.empty() && write_file(a.request.path, a.body);
            if (a.request.done)
                a.request.done(ok ? 0 : -1, a.request.path.c_str(), a.request.done_user);
            for (const Module::DownloadCallback &w : extra_waiters[i])
                if (w.done)
                    w.done(ok ? 0 : -1, a.request.path.c_str(), w.user);
        }
    }
}

ZACH_API int zach_busy(rc_client_t *client) {
    Module *m = g_module;
    if (!m || client != m->client)
        return 0;
    std::lock_guard<std::mutex> hold(m->lock);
    return m->in_flight > 0;
}

ZACH_API int zach_calls_pending(rc_client_t *client) {
    Module *m = g_module;
    if (!m || client != m->client)
        return 0;
    std::lock_guard<std::mutex> hold(m->lock);
    return m->calls > 0;
}

ZACH_API void zach_download(rc_client_t *client, const char *url, const char *path, ZachDownloadDone done,
                            void *user) {
    Module *m = g_module;
    if (!m || client != m->client || !url || !*url || !path || !*path)
        return;
    std::lock_guard<std::mutex> hold(m->lock);
    if (m->stopping)
        return;
    bool duplicate = (!m->active_path.empty() && m->active_path == path);
    if (!duplicate)
        for (const Request &waiting : m->waiting)
            if (waiting.path == path) {
                duplicate = true;
                break;
            }
    if (!duplicate)
        for (const Answer &answered : m->answered)
            if (answered.request.path == path) {
                duplicate = true;
                break;
            }
    if (duplicate) {
        if (done)
            m->download_waiters[path].push_back({done, user});
        return;
    }
    Request r;
    r.url = url;
    r.path = path;
    r.done = done;
    r.done_user = user;
    queue_locked(m, std::move(r));
}

ZACH_API void zach_fetch_list(rc_client_t *client, const char *user, const char *token, const char *hash,
                              const char *path, ZachDownloadDone done, void *done_user) {
    Module *m = g_module;
    if (!m || client != m->client || !user || !token || !hash || !path)
        return;
    m->lists.push_back(std::make_unique<ListJob>());
    ListJob *job = m->lists.back().get();
    job->user = user;
    job->token = token;
    job->path = path;
    job->done = done;
    job->done_user = done_user;
    rc_api_fetch_game_sets_request_t params = {};
    params.username = job->user.c_str();
    params.api_token = job->token.c_str();
    params.game_hash = hash;
    rc_api_request_t request = {};
    if (rc_api_init_fetch_game_sets_request(&request, &params) != RC_OK) {
        wipe_text(job->token);
        job->token.clear();
        list_done(job, -1);
        return;
    }
    server_call(&request, &set_fetched, job, client);
    rc_api_destroy_request(&request);
}

#ifdef _WIN32

static const wchar_t kVaultTarget[] = L"ProjectZohar/RetroAchievements";

ZACH_API int zach_token_store(const char *, const char *user, const char *token) {
    if (!user || !token)
        return -1;
    std::wstring name = widen(user);
    CREDENTIALW c = {};
    c.Type = CRED_TYPE_GENERIC;
    c.TargetName = const_cast<wchar_t *>(kVaultTarget);
    c.UserName = name.data();
    c.CredentialBlobSize = static_cast<DWORD>(std::strlen(token));
    c.CredentialBlob = reinterpret_cast<BYTE *>(const_cast<char *>(token));
    c.Persist = CRED_PERSIST_LOCAL_MACHINE;
    return CredWriteW(&c, 0) ? 0 : -1;
}

ZACH_API int zach_token_load(const char *, char *user, size_t user_size, char *token, size_t token_size) {
    PCREDENTIALW c = nullptr;
    if (!user || !token || user_size == 0 || token_size == 0 ||
        !CredReadW(kVaultTarget, CRED_TYPE_GENERIC, 0, &c))
        return -1;
    int result = -1;
    if (c->UserName && c->CredentialBlob && c->CredentialBlobSize > 0 && c->CredentialBlobSize < token_size) {
        const int n = WideCharToMultiByte(CP_UTF8, 0, c->UserName, -1, user, static_cast<int>(user_size), nullptr,
                                          nullptr);
        if (n > 1) {
            std::memcpy(token, c->CredentialBlob, c->CredentialBlobSize);
            token[c->CredentialBlobSize] = '\0';
            result = 0;
        }
    }
    if (c->CredentialBlob && c->CredentialBlobSize > 0)
        SecureZeroMemory(c->CredentialBlob, c->CredentialBlobSize);
    CredFree(c);
    return result;
}

ZACH_API void zach_token_erase(const char *) {
    CredDeleteW(kVaultTarget, CRED_TYPE_GENERIC, 0);
}

#else

/* A file that only the user can read: "user\ntoken\n". The Steam Deck's game mode has no unlocked
 * vault to keep it in. */
ZACH_API int zach_token_store(const char *data_folder, const char *user, const char *token) {
    if (!user || !token)
        return -1;
    const std::string path = token_path(data_folder);
    /* O_NOFOLLOW: a link in the place of the token file is not written through. */
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, S_IRUSR | S_IWUSR);
    if (fd < 0)
        return -1;
    fchmod(fd, S_IRUSR | S_IWUSR);
    const size_t user_len = std::strlen(user);
    const size_t token_len = std::strlen(token);
    std::string text;
    text.reserve(user_len + token_len + 2);
    text.append(user, user_len);
    text.push_back('\n');
    text.append(token, token_len);
    text.push_back('\n');
    size_t done = 0;
    while (done < text.size()) {
        const ssize_t w = write(fd, text.data() + done, text.size() - done);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            break;
        done += static_cast<size_t>(w);
    }
    const bool ok = done == text.size();
    wipe_text(text);
    return close(fd) == 0 && ok ? 0 : -1;
}

ZACH_API int zach_token_load(const char *data_folder, char *user, size_t user_size, char *token, size_t token_size) {
    if (!user || !token || user_size == 0 || token_size == 0)
        return -1;
    const int fd = open(token_path(data_folder).c_str(), O_RDONLY | O_NOFOLLOW);
    if (fd < 0)
        return -1;
    char text[512] = {};
    struct Wipe { /* the user name and the token are overwritten when the function leaves */
        char *p;
        ~Wipe() {
            volatile char *v = p;
            for (size_t i = 0; i < 512; i++)
                v[i] = 0;
        }
    } wipe{text};
    size_t n = 0;
    while (n < sizeof(text) - 1) {
        const ssize_t r = read(fd, text + n, sizeof(text) - 1 - n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0) {
            close(fd);
            return -1;
        }
        if (r == 0)
            break;
        n += static_cast<size_t>(r);
    }
    close(fd);
    text[n] = '\0';
    char *line = std::strchr(text, '\n');
    if (!line)
        return -1;
    *line = '\0';
    char *rest = line + 1;
    char *end = std::strchr(rest, '\n');
    if (end)
        *end = '\0';
    if (std::strlen(text) >= user_size || std::strlen(rest) >= token_size || !*text || !*rest)
        return -1;
    std::strcpy(user, text);
    std::strcpy(token, rest);
    return 0;
}

ZACH_API void zach_token_erase(const char *data_folder) {
    std::remove(token_path(data_folder).c_str());
}

#endif

} // extern "C"
