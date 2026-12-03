#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <objbase.h>
#include <propsys.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <thumbcache.h>

#include <atomic>
#include <new>
#include <string>

#include "decoders.h"

namespace {

// {B7D9E2C4-6A31-4F8B-9C4D-2E8A1F5B7C90}
const GUID kClsidLimeThumb = {
    0xB7D9E2C4,
    0x6A31,
    0x4F8B,
    {0x9C, 0x4D, 0x2E, 0x8A, 0x1F, 0x5B, 0x7C, 0x90}};

const wchar_t kClsidStr[] = L"{B7D9E2C4-6A31-4F8B-9C4D-2E8A1F5B7C90}";
const wchar_t kThumbHandlerCategory[] =
    L"{E357FCCD-A995-4576-B01F-234630154E96}";

const wchar_t* const kExtensions[] = {
    L".psd", L".psb", L".tga", L".icb", L".vda",
    L".vst", L".exr", L".hdr", L".jxl"};

std::atomic<long> g_dll_ref{0};
HINSTANCE g_hinstance = nullptr;

class LimeThumbProvider final : public IInitializeWithStream,
                                public IThumbnailProvider {
 public:
  LimeThumbProvider() {
    InitializeSRWLock(&lock_);
    g_dll_ref.fetch_add(1, std::memory_order_relaxed);
  }

  ~LimeThumbProvider() {
    if (stream_) {
      stream_->Release();
      stream_ = nullptr;
    }
    g_dll_ref.fetch_sub(1, std::memory_order_relaxed);
  }

  // IUnknown
  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (riid == IID_IUnknown || riid == IID_IInitializeWithStream) {
      *ppv = static_cast<IInitializeWithStream*>(this);
    } else if (riid == IID_IThumbnailProvider) {
      *ppv = static_cast<IThumbnailProvider*>(this);
    } else {
      return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
  }

  IFACEMETHODIMP_(ULONG) AddRef() override {
    return static_cast<ULONG>(ref_.fetch_add(1, std::memory_order_relaxed) + 1);
  }

  IFACEMETHODIMP_(ULONG) Release() override {
    const long n = ref_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (n == 0) delete this;
    return static_cast<ULONG>(n);
  }

  // IInitializeWithStream
  IFACEMETHODIMP Initialize(IStream* pstream, DWORD /*grfMode*/) override {
    if (!pstream) return E_INVALIDARG;
    AcquireSRWLockExclusive(&lock_);
    if (stream_) {
      ReleaseSRWLockExclusive(&lock_);
      return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
    }
    stream_ = pstream;
    stream_->AddRef();
    ReleaseSRWLockExclusive(&lock_);
    return S_OK;
  }

  // IThumbnailProvider
  IFACEMETHODIMP GetThumbnail(
      UINT cx,
      HBITMAP* phbmp,
      WTS_ALPHATYPE* pdwAlpha) override {
    if (!phbmp || !pdwAlpha) return E_INVALIDARG;
    *phbmp = nullptr;
    *pdwAlpha = WTSAT_UNKNOWN;

    AcquireSRWLockExclusive(&lock_);
    IStream* s = stream_;
    if (s) s->AddRef();
    ReleaseSRWLockExclusive(&lock_);

    if (!s) return E_UNEXPECTED;
    const HRESULT hr = DecodeThumbnailFromStream(s, cx, phbmp, pdwAlpha);
    s->Release();
    return hr;
  }

 private:
  std::atomic<long> ref_{1};
  SRWLOCK lock_{};
  IStream* stream_ = nullptr;
};

class LimeThumbClassFactory final : public IClassFactory {
 public:
  LimeThumbClassFactory() {
    g_dll_ref.fetch_add(1, std::memory_order_relaxed);
  }
  ~LimeThumbClassFactory() {
    g_dll_ref.fetch_sub(1, std::memory_order_relaxed);
  }

  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (riid == IID_IUnknown || riid == IID_IClassFactory) {
      *ppv = static_cast<IClassFactory*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  IFACEMETHODIMP_(ULONG) AddRef() override {
    return static_cast<ULONG>(ref_.fetch_add(1, std::memory_order_relaxed) + 1);
  }

  IFACEMETHODIMP_(ULONG) Release() override {
    const long n = ref_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (n == 0) delete this;
    return static_cast<ULONG>(n);
  }

  IFACEMETHODIMP CreateInstance(
      IUnknown* pUnkOuter,
      REFIID riid,
      void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (pUnkOuter) return CLASS_E_NOAGGREGATION;

    auto* provider = new (std::nothrow) LimeThumbProvider();
    if (!provider) return E_OUTOFMEMORY;

    const HRESULT hr = provider->QueryInterface(riid, ppv);
    provider->Release();
    return hr;
  }

  IFACEMETHODIMP LockServer(BOOL fLock) override {
    if (fLock) {
      g_dll_ref.fetch_add(1, std::memory_order_relaxed);
    } else {
      g_dll_ref.fetch_sub(1, std::memory_order_relaxed);
    }
    return S_OK;
  }

 private:
  std::atomic<long> ref_{1};
};

HRESULT SetHkcuString(const std::wstring& subkey, const wchar_t* name, const std::wstring& value) {
  HKEY key = nullptr;
  const LSTATUS st = RegCreateKeyExW(
      HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr,
      REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr);
  if (st != ERROR_SUCCESS) return HRESULT_FROM_WIN32(st);
  const DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
  const LSTATUS w = RegSetValueExW(
      key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), bytes);
  RegCloseKey(key);
  return HRESULT_FROM_WIN32(w);
}

}  // namespace

BOOL APIENTRY DllMain(HINSTANCE hinst, DWORD reason, LPVOID /*reserved*/) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_hinstance = hinst;
    DisableThreadLibraryCalls(hinst);
  }
  return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (rclsid != kClsidLimeThumb) return CLASS_E_CLASSNOTAVAILABLE;

  auto* factory = new (std::nothrow) LimeThumbClassFactory();
  if (!factory) return E_OUTOFMEMORY;

  const HRESULT hr = factory->QueryInterface(riid, ppv);
  factory->Release();
  return hr;
}

STDAPI DllCanUnloadNow(void) {
  return g_dll_ref.load(std::memory_order_acquire) == 0 ? S_OK : S_FALSE;
}

STDAPI DllRegisterServer(void) {
  wchar_t module_path[MAX_PATH] = {};
  const DWORD len = GetModuleFileNameW(g_hinstance, module_path, MAX_PATH);
  if (len == 0 || len >= MAX_PATH) return HRESULT_FROM_WIN32(GetLastError());

  const std::wstring clsid_key =
      std::wstring(L"Software\\Classes\\CLSID\\") + kClsidStr;
  HRESULT hr = SetHkcuString(clsid_key, nullptr, L"Lime Image Thumbnail Provider");
  if (FAILED(hr)) return hr;

  const std::wstring inproc_key = clsid_key + L"\\InprocServer32";
  hr = SetHkcuString(inproc_key, nullptr, module_path);
  if (FAILED(hr)) return hr;
  hr = SetHkcuString(inproc_key, L"ThreadingModel", L"Apartment");
  if (FAILED(hr)) return hr;

  for (const wchar_t* ext : kExtensions) {
    const std::wstring shellex_key =
        std::wstring(L"Software\\Classes\\") + ext + L"\\ShellEx\\" +
        kThumbHandlerCategory;
    hr = SetHkcuString(shellex_key, nullptr, kClsidStr);
    if (FAILED(hr)) return hr;
  }

  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  return S_OK;
}

STDAPI DllUnregisterServer(void) {
  for (const wchar_t* ext : kExtensions) {
    const std::wstring shellex_key =
        std::wstring(L"Software\\Classes\\") + ext + L"\\ShellEx\\" +
        kThumbHandlerCategory;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, shellex_key.c_str(), 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
      wchar_t buf[128] = {};
      DWORD bytes = sizeof(buf);
      DWORD type = 0;
      const LSTATUS q = RegQueryValueExW(key, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(buf), &bytes);
      RegCloseKey(key);
      if (q == ERROR_SUCCESS && _wcsicmp(buf, kClsidStr) == 0) {
        RegDeleteTreeW(HKEY_CURRENT_USER, shellex_key.c_str());
      }
    }
  }

  const std::wstring clsid_key =
      std::wstring(L"Software\\Classes\\CLSID\\") + kClsidStr;
  RegDeleteTreeW(HKEY_CURRENT_USER, clsid_key.c_str());

  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  return S_OK;
}
