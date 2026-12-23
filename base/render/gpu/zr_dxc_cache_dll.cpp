/* Windows DirectX Shader Compiler (DXC) caching proxy DLL.
 *
 * wgpu-native's DX12 backend compiles WGSL -> HLSL -> DXIL via dxcompiler.dll on every process
 * startup without caching DXIL bytecode on disk. Passing this proxy DLL as WGPUInstanceExtras::dxcPath
 * intercepts IDxcCompiler3::Compile, caches compiled DXIL blobs on disk keyed by
 * (dxcompiler.dll identity, HLSL source, encoding, arguments), and serves verified cached blobs on
 * subsequent launches while forwarding all other COM calls (such as IDxcVersionInfo) untouched to
 * the real dxcompiler.dll. */
#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <unknwn.h>
#include <objbase.h>

#define DXC_API_IMPORT __declspec(dllexport)
#include <dxcapi.h>

#include "zr_dxc_cache_store.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

static_assert(sizeof(wchar_t) == sizeof(uint16_t), "Windows wchar_t must be UTF-16");

namespace {

std::mutex g_mutex;
std::string g_real_dxc_path_utf8;
std::string g_cache_dir_utf8;
HMODULE g_real_module = nullptr;
DxcCreateInstanceProc g_real_create = nullptr;
DxcCreateInstance2Proc g_real_create2 = nullptr;
uint64_t g_real_file_size = 0;
uint64_t g_real_mtime = 0;

std::atomic<uint64_t> g_hits{0};
std::atomic<uint64_t> g_misses{0};
std::atomic<uint64_t> g_writes{0};

std::wstring utf8_to_wide(const std::string &s) {
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::wstring default_real_dxc_path() {
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&default_real_dxc_path), &self)) {
        return L"dxcompiler.dll";
    }
    std::wstring path(1024, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(self, path.data(), static_cast<DWORD>(path.size()));
        if (len == 0)
            return L"dxcompiler.dll";
        if (len < path.size()) {
            path.resize(len);
            break;
        }
        path.resize(path.size() * 2);
    }
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos)
        return L"dxcompiler.dll";
    path.resize(slash + 1);
    path += L"dxcompiler.dll";
    return path;
}

bool ensure_real_dxc_locked() {
    if (g_real_module && g_real_create)
        return true;

    const std::wstring wpath = g_real_dxc_path_utf8.empty() ? default_real_dxc_path() : utf8_to_wide(g_real_dxc_path_utf8);
    if (wpath.empty())
        return false;

    WIN32_FILE_ATTRIBUTE_DATA attrs = {};
    if (GetFileAttributesExW(wpath.c_str(), GetFileExInfoStandard, &attrs)) {
        g_real_file_size = (static_cast<uint64_t>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow;
        g_real_mtime =
            (static_cast<uint64_t>(attrs.ftLastWriteTime.dwHighDateTime) << 32) | attrs.ftLastWriteTime.dwLowDateTime;
    }

    HMODULE mod = nullptr;
    if (wpath.find_first_of(L"\\/") != std::wstring::npos)
        mod = LoadLibraryExW(wpath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!mod)
        mod = LoadLibraryW(wpath.c_str());
    if (!mod)
        return false;

    auto create = reinterpret_cast<DxcCreateInstanceProc>(
        reinterpret_cast<void *>(GetProcAddress(mod, "DxcCreateInstance")));
    if (!create) {
        FreeLibrary(mod);
        return false;
    }
    auto create2 = reinterpret_cast<DxcCreateInstance2Proc>(
        reinterpret_cast<void *>(GetProcAddress(mod, "DxcCreateInstance2")));

    g_real_module = mod;
    g_real_create = create;
    g_real_create2 = create2;
    return true;
}

class CachedDxcBlob final : public IDxcBlob {
public:
    explicit CachedDxcBlob(std::vector<uint8_t> data) : data_(std::move(data)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IDxcBlob))) {
            AddRef();
            *ppv = static_cast<IDxcBlob *>(this);
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0)
            delete this;
        return n;
    }

    LPVOID STDMETHODCALLTYPE GetBufferPointer() override { return data_.data(); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return data_.size(); }

private:
    std::atomic<ULONG> refs_{1};
    std::vector<uint8_t> data_;
};

class EmptyDxcBlobUtf8 final : public IDxcBlobUtf8 {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IDxcBlob)) ||
            IsEqualIID(riid, __uuidof(IDxcBlobEncoding)) || IsEqualIID(riid, __uuidof(IDxcBlobUtf8))) {
            AddRef();
            *ppv = static_cast<IDxcBlobUtf8 *>(this);
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0)
            delete this;
        return n;
    }

    LPVOID STDMETHODCALLTYPE GetBufferPointer() override { return const_cast<char *>(""); }
    SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return 0; }

    HRESULT STDMETHODCALLTYPE GetEncoding(BOOL *pKnown, UINT32 *pCodePage) override {
        if (pKnown)
            *pKnown = TRUE;
        if (pCodePage)
            *pCodePage = DXC_CP_UTF8;
        return S_OK;
    }

    LPCSTR STDMETHODCALLTYPE GetStringPointer() override { return ""; }
    SIZE_T STDMETHODCALLTYPE GetStringLength() override { return 0; }

private:
    std::atomic<ULONG> refs_{1};
};

class CachedDxcResult final : public IDxcResult {
public:
    explicit CachedDxcResult(CachedDxcBlob *object) : object_(object) {}
    ~CachedDxcResult() {
        if (object_)
            object_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IDxcOperationResult)) ||
            IsEqualIID(riid, __uuidof(IDxcResult))) {
            AddRef();
            *ppv = static_cast<IDxcResult *>(this);
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0)
            delete this;
        return n;
    }

    HRESULT STDMETHODCALLTYPE GetStatus(HRESULT *pStatus) override {
        if (!pStatus)
            return E_POINTER;
        *pStatus = S_OK;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetResult(IDxcBlob **ppResult) override {
        if (!ppResult)
            return E_POINTER;
        object_->AddRef();
        *ppResult = object_;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetErrorBuffer(IDxcBlobEncoding **ppErrors) override {
        if (!ppErrors)
            return E_POINTER;
        *ppErrors = new (std::nothrow) EmptyDxcBlobUtf8();
        return *ppErrors ? S_OK : E_OUTOFMEMORY;
    }

    BOOL STDMETHODCALLTYPE HasOutput(DXC_OUT_KIND dxcOutKind) override {
        return dxcOutKind == DXC_OUT_OBJECT ? TRUE : FALSE;
    }

    HRESULT STDMETHODCALLTYPE GetOutput(DXC_OUT_KIND dxcOutKind, REFIID iid, void **ppvObject,
                                        IDxcBlobWide **ppOutputName) override {
        if (ppOutputName)
            *ppOutputName = nullptr;
        if (ppvObject)
            *ppvObject = nullptr;
        if (dxcOutKind == DXC_OUT_OBJECT) {
            if (!ppvObject)
                return S_OK;
            return object_->QueryInterface(iid, ppvObject);
        }
        if (dxcOutKind == DXC_OUT_ERRORS) {
            if (!ppvObject)
                return S_OK;
            EmptyDxcBlobUtf8 *empty = new (std::nothrow) EmptyDxcBlobUtf8();
            if (!empty)
                return E_OUTOFMEMORY;
            const HRESULT hr = empty->QueryInterface(iid, ppvObject);
            empty->Release();
            return hr;
        }
        return E_INVALIDARG;
    }

    UINT32 GetNumOutputs() override { return 1; }
    DXC_OUT_KIND GetOutputByIndex(UINT32 index) override { return index == 0 ? DXC_OUT_OBJECT : DXC_OUT_NONE; }
    DXC_OUT_KIND PrimaryOutput() override { return DXC_OUT_OBJECT; }

private:
    std::atomic<ULONG> refs_{1};
    CachedDxcBlob *object_ = nullptr;
};

class CachingDxcCompiler3 final : public IDxcCompiler3 {
public:
    CachingDxcCompiler3(IDxcCompiler3 *real, zr_dxc_cache::CompilerIdentity identity, std::string cache_dir)
        : real_(real), identity_(identity), cache_dir_(std::move(cache_dir)) {}

    ~CachingDxcCompiler3() {
        if (real_)
            real_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv)
            return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IDxcCompiler3))) {
            AddRef();
            *ppv = static_cast<IDxcCompiler3 *>(this);
            return S_OK;
        }
        return real_->QueryInterface(riid, ppv);
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1, std::memory_order_relaxed) + 1; }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0)
            delete this;
        return n;
    }

    HRESULT STDMETHODCALLTYPE Compile(const DxcBuffer *pSource, LPCWSTR *pArguments, UINT32 argCount,
                                      IDxcIncludeHandler *pIncludeHandler, REFIID riid, LPVOID *ppResult) override {
        if (cache_dir_.empty() || !pSource || !pSource->Ptr || pSource->Size == 0 || pIncludeHandler != nullptr ||
            !ppResult || !IsEqualIID(riid, __uuidof(IDxcResult))) {
            return real_->Compile(pSource, pArguments, argCount, pIncludeHandler, riid, ppResult);
        }

        std::vector<const uint16_t *> arg_ptrs;
        std::vector<size_t> arg_lens;
        arg_ptrs.reserve(argCount);
        arg_lens.reserve(argCount);
        for (UINT32 i = 0; i < argCount; i++) {
            const LPCWSTR a = pArguments ? pArguments[i] : nullptr;
            arg_ptrs.push_back(reinterpret_cast<const uint16_t *>(a));
            arg_lens.push_back(a ? std::wcslen(a) : 0);
        }

        if (!zr_dxc_cache::args_cacheable(arg_ptrs.data(), arg_lens.data(), argCount)) {
            return real_->Compile(pSource, pArguments, argCount, pIncludeHandler, riid, ppResult);
        }

        const std::string key = zr_dxc_cache::make_key(identity_, pSource->Encoding, pSource->Ptr, pSource->Size,
                                                       arg_ptrs.data(), arg_lens.data(), argCount);
        if (key.empty()) {
            return real_->Compile(pSource, pArguments, argCount, pIncludeHandler, riid, ppResult);
        }

        std::vector<uint8_t> cached;
        if (zr_dxc_cache::read_blob(cache_dir_, key, cached)) {
            CachedDxcBlob *blob = new (std::nothrow) CachedDxcBlob(std::move(cached));
            if (blob) {
                CachedDxcResult *res = new (std::nothrow) CachedDxcResult(blob);
                if (res) {
                    g_hits.fetch_add(1, std::memory_order_relaxed);
                    *ppResult = static_cast<IDxcResult *>(res);
                    return S_OK;
                }
                blob->Release();
            }
        }

        g_misses.fetch_add(1, std::memory_order_relaxed);
        const HRESULT hr = real_->Compile(pSource, pArguments, argCount, pIncludeHandler, riid, ppResult);
        if (SUCCEEDED(hr) && *ppResult) {
            IDxcResult *res = static_cast<IDxcResult *>(*ppResult);
            HRESULT status = E_FAIL;
            if (SUCCEEDED(res->GetStatus(&status)) && SUCCEEDED(status) && res->HasOutput(DXC_OUT_OBJECT)) {
                IDxcBlob *obj = nullptr;
                if (SUCCEEDED(res->GetOutput(DXC_OUT_OBJECT, __uuidof(IDxcBlob), reinterpret_cast<void **>(&obj),
                                             nullptr)) &&
                    obj) {
                    if (obj->GetBufferPointer() && obj->GetBufferSize() > 0 &&
                        zr_dxc_cache::write_blob(cache_dir_, key, obj->GetBufferPointer(), obj->GetBufferSize())) {
                        g_writes.fetch_add(1, std::memory_order_relaxed);
                    }
                    obj->Release();
                }
            }
        }
        return hr;
    }

    HRESULT STDMETHODCALLTYPE Disassemble(const DxcBuffer *pObject, REFIID riid, LPVOID *ppResult) override {
        return real_->Disassemble(pObject, riid, ppResult);
    }

private:
    std::atomic<ULONG> refs_{1};
    IDxcCompiler3 *real_ = nullptr;
    zr_dxc_cache::CompilerIdentity identity_{};
    std::string cache_dir_;
};

HRESULT wrap_if_compiler3(REFCLSID rclsid, REFIID riid, HRESULT hr, LPVOID *ppv, const std::string &cache_dir,
                          uint64_t file_size, uint64_t mtime) {
    if (FAILED(hr) || !ppv || !*ppv || cache_dir.empty())
        return hr;
    if (!IsEqualCLSID(rclsid, CLSID_DxcCompiler) || !IsEqualIID(riid, __uuidof(IDxcCompiler3)))
        return hr;

    IDxcCompiler3 *real = static_cast<IDxcCompiler3 *>(*ppv);
    zr_dxc_cache::CompilerIdentity id;
    id.file_size = file_size;
    id.mtime = mtime;

    IDxcVersionInfo *ver = nullptr;
    if (SUCCEEDED(real->QueryInterface(__uuidof(IDxcVersionInfo), reinterpret_cast<void **>(&ver))) && ver) {
        UINT32 major = 0, minor = 0;
        if (SUCCEEDED(ver->GetVersion(&major, &minor))) {
            id.major = major;
            id.minor = minor;
        }
        ver->Release();
    }

    CachingDxcCompiler3 *wrapped = new (std::nothrow) CachingDxcCompiler3(real, id, cache_dir);
    if (!wrapped)
        return hr;
    *ppv = static_cast<IDxcCompiler3 *>(wrapped);
    return hr;
}

} // namespace

extern "C" __declspec(dllexport) void zohar_dxc_cache_configure(const char *real_dxc_path_utf8,
                                                                const char *cache_dir_utf8) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_real_dxc_path_utf8 = real_dxc_path_utf8 ? real_dxc_path_utf8 : "";
    g_cache_dir_utf8 = cache_dir_utf8 ? cache_dir_utf8 : "";
}

extern "C" __declspec(dllexport) void zohar_dxc_cache_stats(uint64_t *hits, uint64_t *misses, uint64_t *writes) {
    if (hits)
        *hits = g_hits.load(std::memory_order_relaxed);
    if (misses)
        *misses = g_misses.load(std::memory_order_relaxed);
    if (writes)
        *writes = g_writes.load(std::memory_order_relaxed);
}

extern "C" DXC_API_IMPORT HRESULT __stdcall DxcCreateInstance(REFCLSID rclsid, REFIID riid, LPVOID *ppv) {
    DxcCreateInstanceProc create = nullptr;
    std::string cache_dir;
    uint64_t file_size = 0;
    uint64_t mtime = 0;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!ensure_real_dxc_locked())
            return E_FAIL;
        create = g_real_create;
        cache_dir = g_cache_dir_utf8;
        file_size = g_real_file_size;
        mtime = g_real_mtime;
    }
    const HRESULT hr = create(rclsid, riid, ppv);
    return wrap_if_compiler3(rclsid, riid, hr, ppv, cache_dir, file_size, mtime);
}

extern "C" DXC_API_IMPORT HRESULT __stdcall DxcCreateInstance2(IMalloc *pMalloc, REFCLSID rclsid, REFIID riid,
                                                               LPVOID *ppv) {
    DxcCreateInstance2Proc create2 = nullptr;
    std::string cache_dir;
    uint64_t file_size = 0;
    uint64_t mtime = 0;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!ensure_real_dxc_locked() || !g_real_create2)
            return E_FAIL;
        create2 = g_real_create2;
        cache_dir = g_cache_dir_utf8;
        file_size = g_real_file_size;
        mtime = g_real_mtime;
    }
    const HRESULT hr = create2(pMalloc, rclsid, riid, ppv);
    return wrap_if_compiler3(rclsid, riid, hr, ppv, cache_dir, file_size, mtime);
}

#endif
