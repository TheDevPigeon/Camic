// camic_vcam.dll: the media source Windows Frame Server loads for the "Camic Camera" virtual camera.
// It serves the latest NV12 frame camic.exe left in shared memory (black until the first one).
#include <windows.h>
#include <sddl.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <ks.h>
#include <strmif.h>
#include <ksproxy.h>
#include <ksmedia.h>
#include <wrl/client.h>
#include <memory>
#include <new>
#include <string>
#include "core.h"

using Microsoft::WRL::ComPtr;

static HMODULE g_module;
static std::atomic<long> g_objects{0};

#define IUNKNOWN_IMPL                                                          \
    std::atomic<long> m_ref{1};                                                \
    STDMETHODIMP_(ULONG) AddRef() override { return ++m_ref; }                 \
    STDMETHODIMP_(ULONG) Release() override {                                  \
        long r = --m_ref;                                                      \
        if (!r) delete this;                                                   \
        return r;                                                              \
    }

// From the STATIC_ macros so no GUID library is needed on either MSVC or MinGW.
static const IID kIKsControl = {STATIC_IID_IKsControl};
static const GUID kPinVideoCapture = {STATIC_PINNAME_VIDEO_CAPTURE};

static HRESULT KsNotFound() { return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND); }

class Stream final : public IMFMediaStream2, public IKsControl {
public:
    IUNKNOWN_IMPL
    Stream(IMFMediaSourceEx* src, IMFStreamDescriptor* sd, Shared* shared) : m_source(src), m_sd(sd), m_shared(shared) {
        g_objects++;
        MFCreateEventQueue(&m_queue);
        m_last.reset(new uint8_t[kFrameBytes]);
        black_nv12(m_last.get());
    }
    ~Stream() { g_objects--; }

    STDMETHODIMP QueryInterface(REFIID iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (iid == IID_IUnknown || iid == __uuidof(IMFMediaEventGenerator) || iid == __uuidof(IMFMediaStream) ||
            iid == __uuidof(IMFMediaStream2)) *ppv = static_cast<IMFMediaStream2*>(this);
        else if (iid == kIKsControl) *ppv = static_cast<IKsControl*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }

    // IMFMediaEventGenerator
    STDMETHODIMP GetEvent(DWORD f, IMFMediaEvent** e) override { return Q() ? m_queue->GetEvent(f, e) : MF_E_SHUTDOWN; }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* c, IUnknown* s) override { return Q() ? m_queue->BeginGetEvent(c, s) : MF_E_SHUTDOWN; }
    STDMETHODIMP EndGetEvent(IMFAsyncResult* r, IMFMediaEvent** e) override { return Q() ? m_queue->EndGetEvent(r, e) : MF_E_SHUTDOWN; }
    STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT hr, const PROPVARIANT* v) override {
        return Q() ? m_queue->QueueEventParamVar(t, g, hr, v) : MF_E_SHUTDOWN;
    }

    // IMFMediaStream
    STDMETHODIMP GetMediaSource(IMFMediaSource** s) override {
        if (!s) return E_POINTER;
        if (!Q()) return MF_E_SHUTDOWN;
        return m_source.CopyTo(s);
    }
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** sd) override {
        if (!sd) return E_POINTER;
        *sd = m_sd.Get();
        (*sd)->AddRef();
        return S_OK;
    }
    STDMETHODIMP RequestSample(IUnknown* token) override {
        if (!Q()) return MF_E_SHUTDOWN;
        if (m_state != MF_STREAM_STATE_RUNNING) return MF_E_INVALIDREQUEST;
        if (m_shared) read_shared(m_shared, m_last.get());
        ComPtr<IMFMediaBuffer> buf;
        ComPtr<IMFSample> sample;
        BYTE* p;
        HRESULT hr = MFCreateMemoryBuffer(kFrameBytes, &buf);
        if (SUCCEEDED(hr)) hr = buf->Lock(&p, nullptr, nullptr);
        if (FAILED(hr)) return hr;
        memcpy(p, m_last.get(), kFrameBytes);
        buf->Unlock();
        buf->SetCurrentLength(kFrameBytes);
        if (FAILED(hr = MFCreateSample(&sample))) return hr;
        sample->AddBuffer(buf.Get());
        sample->SetSampleTime(MFGetSystemTime());
        sample->SetSampleDuration(333333);
        if (token) sample->SetUnknown(MFSampleExtension_Token, token);
        return m_queue->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
    }

    // IMFMediaStream2
    STDMETHODIMP SetStreamState(MF_STREAM_STATE s) override { m_state = s; return S_OK; }
    STDMETHODIMP GetStreamState(MF_STREAM_STATE* s) override {
        if (!s) return E_POINTER;
        *s = m_state;
        return S_OK;
    }

    // IKsControl: no custom properties.
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) override { return KsNotFound(); }
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) override { return KsNotFound(); }
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) override { return KsNotFound(); }

    void Start(const PROPVARIANT* pos) {
        m_state = MF_STREAM_STATE_RUNNING;
        QueueEvent(MEStreamStarted, GUID_NULL, S_OK, pos);
    }
    void Stop() {
        m_state = MF_STREAM_STATE_STOPPED;
        QueueEvent(MEStreamStopped, GUID_NULL, S_OK, nullptr);
    }
    void Shutdown() {
        m_shutdown = true;
        if (m_queue) m_queue->Shutdown();
        m_source.Reset();  // breaks the source <-> stream reference cycle
    }

private:
    bool Q() const { return !m_shutdown && m_queue; }
    ComPtr<IMFMediaSourceEx> m_source;
    ComPtr<IMFStreamDescriptor> m_sd;
    ComPtr<IMFMediaEventQueue> m_queue;
    Shared* m_shared;
    std::unique_ptr<uint8_t[]> m_last;
    std::atomic<MF_STREAM_STATE> m_state{MF_STREAM_STATE_STOPPED};
    std::atomic<bool> m_shutdown{false};
};

class Source final : public IMFMediaSourceEx, public IMFGetService, public IKsControl {
public:
    IUNKNOWN_IMPL
    Source() { g_objects++; }
    ~Source() {
        if (m_shared) UnmapViewOfFile(m_shared);
        if (m_map) CloseHandle(m_map);
        g_objects--;
    }

    HRESULT Init() {
        // Frame Server runs in session 0, so the mapping must be Global\ and open to the interactive user.
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;IU)",
                                                                 SDDL_REVISION_1, &sa.lpSecurityDescriptor, nullptr)) {
            m_map = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(Shared), kMapName);
            LocalFree(sa.lpSecurityDescriptor);
        }
        if (m_map) m_shared = static_cast<Shared*>(MapViewOfFile(m_map, FILE_MAP_READ, 0, 0, sizeof(Shared)));

        ComPtr<IMFMediaType> type;
        ComPtr<IMFStreamDescriptor> sd;
        ComPtr<IMFMediaTypeHandler> handler;
        HRESULT hr = MFCreateEventQueue(&m_queue);
        if (SUCCEEDED(hr)) hr = MFCreateAttributes(&m_attrs, 1);
        if (SUCCEEDED(hr)) hr = MFCreateMediaType(&type);
        if (FAILED(hr)) return hr;
        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, kW, kH);
        MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, 30, 1);
        MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        type->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
        type->SetUINT32(MF_MT_SAMPLE_SIZE, kFrameBytes);
        type->SetUINT32(MF_MT_DEFAULT_STRIDE, kW);
        IMFMediaType* types[] = {type.Get()};
        if (FAILED(hr = MFCreateStreamDescriptor(0, 1, types, &sd))) return hr;
        sd->GetMediaTypeHandler(&handler);
        handler->SetCurrentMediaType(type.Get());
        sd->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, kPinVideoCapture);
        sd->SetUINT32(MF_DEVICESTREAM_STREAM_ID, 0);
        sd->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
        sd->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color);
        IMFStreamDescriptor* sds[] = {sd.Get()};
        if (FAILED(hr = MFCreatePresentationDescriptor(1, sds, &m_pd))) return hr;
        m_pd->SelectStream(0);
        m_stream.Attach(new (std::nothrow) Stream(this, sd.Get(), m_shared));
        return m_stream ? S_OK : E_OUTOFMEMORY;
    }

    STDMETHODIMP QueryInterface(REFIID iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (iid == IID_IUnknown || iid == __uuidof(IMFMediaEventGenerator) || iid == __uuidof(IMFMediaSource) ||
            iid == __uuidof(IMFMediaSourceEx)) *ppv = static_cast<IMFMediaSourceEx*>(this);
        else if (iid == __uuidof(IMFGetService)) *ppv = static_cast<IMFGetService*>(this);
        else if (iid == kIKsControl) *ppv = static_cast<IKsControl*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }

    // IMFMediaEventGenerator
    STDMETHODIMP GetEvent(DWORD f, IMFMediaEvent** e) override { return Live() ? m_queue->GetEvent(f, e) : MF_E_SHUTDOWN; }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* c, IUnknown* s) override { return Live() ? m_queue->BeginGetEvent(c, s) : MF_E_SHUTDOWN; }
    STDMETHODIMP EndGetEvent(IMFAsyncResult* r, IMFMediaEvent** e) override { return Live() ? m_queue->EndGetEvent(r, e) : MF_E_SHUTDOWN; }
    STDMETHODIMP QueueEvent(MediaEventType t, REFGUID g, HRESULT hr, const PROPVARIANT* v) override {
        return Live() ? m_queue->QueueEventParamVar(t, g, hr, v) : MF_E_SHUTDOWN;
    }

    // IMFMediaSource
    STDMETHODIMP GetCharacteristics(DWORD* c) override {
        if (!c) return E_POINTER;
        *c = MFMEDIASOURCE_IS_LIVE;
        return Live() ? S_OK : MF_E_SHUTDOWN;
    }
    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** pd) override {
        if (!pd) return E_POINTER;
        return Live() ? m_pd->Clone(pd) : MF_E_SHUTDOWN;
    }
    STDMETHODIMP Start(IMFPresentationDescriptor* pd, const GUID* format, const PROPVARIANT* pos) override {
        if (!pd || !pos) return E_INVALIDARG;
        if (format && *format != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
        if (!Live()) return MF_E_SHUTDOWN;
        BOOL selected = FALSE;
        ComPtr<IMFStreamDescriptor> sd;
        HRESULT hr = pd->GetStreamDescriptorByIndex(0, &selected, &sd);
        if (FAILED(hr)) return hr;
        if (selected) {
            m_queue->QueueEventParamUnk(m_started ? MEUpdatedStream : MENewStream, GUID_NULL, S_OK,
                                        static_cast<IMFMediaStream2*>(m_stream.Get()));
            m_started = true;
            m_stream->Start(pos);
        }
        return m_queue->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, pos);
    }
    STDMETHODIMP Stop() override {
        if (!Live()) return MF_E_SHUTDOWN;
        m_stream->Stop();
        return m_queue->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
    }
    STDMETHODIMP Pause() override { return MF_E_INVALID_STATE_TRANSITION; }
    STDMETHODIMP Shutdown() override {
        if (m_shutdown.exchange(true)) return MF_E_SHUTDOWN;
        m_stream->Shutdown();
        m_queue->Shutdown();
        return S_OK;
    }

    // IMFMediaSourceEx
    STDMETHODIMP GetSourceAttributes(IMFAttributes** a) override {
        if (!a) return E_POINTER;
        *a = m_attrs.Get();
        (*a)->AddRef();
        return S_OK;
    }
    STDMETHODIMP GetStreamAttributes(DWORD id, IMFAttributes** a) override {
        if (!a) return E_POINTER;
        if (id != 0) return MF_E_INVALIDSTREAMNUMBER;
        ComPtr<IMFStreamDescriptor> sd;
        m_stream->GetStreamDescriptor(&sd);
        return sd.CopyTo(a);
    }
    STDMETHODIMP SetD3DManager(IUnknown*) override { return S_OK; }  // system-memory samples only

    // IMFGetService
    STDMETHODIMP GetService(REFGUID, REFIID, LPVOID*) override { return MF_E_UNSUPPORTED_SERVICE; }

    // IKsControl
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) override { return KsNotFound(); }
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) override { return KsNotFound(); }
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) override { return KsNotFound(); }

private:
    bool Live() const { return !m_shutdown; }
    ComPtr<IMFMediaEventQueue> m_queue;
    ComPtr<IMFAttributes> m_attrs;
    ComPtr<IMFPresentationDescriptor> m_pd;
    ComPtr<Stream> m_stream;
    HANDLE m_map = nullptr;
    Shared* m_shared = nullptr;
    bool m_started = false;
    std::atomic<bool> m_shutdown{false};
};

static HRESULT CreateSource(REFIID iid, void** ppv) {
    ComPtr<Source> s;
    s.Attach(new (std::nothrow) Source());
    if (!s) return E_OUTOFMEMORY;
    HRESULT hr = s->Init();
    return SUCCEEDED(hr) ? s->QueryInterface(iid, ppv) : hr;
}

// Frame Server asks for IMFActivate and calls ActivateObject; IMFAttributes is forwarded to an inner store.
class Activate final : public IMFActivate {
public:
    IUNKNOWN_IMPL
    Activate() { g_objects++; MFCreateAttributes(&m_a, 1); }
    ~Activate() { g_objects--; }

    STDMETHODIMP QueryInterface(REFIID iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (iid == IID_IUnknown || iid == __uuidof(IMFAttributes) || iid == __uuidof(IMFActivate)) *ppv = static_cast<IMFActivate*>(this);
        else { *ppv = nullptr; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }

    STDMETHODIMP ActivateObject(REFIID iid, void** ppv) override {
        if (!m_source) {
            HRESULT hr = CreateSource(IID_PPV_ARGS(&m_source));
            if (FAILED(hr)) return hr;
        }
        return m_source->QueryInterface(iid, ppv);
    }
    STDMETHODIMP ShutdownObject() override {
        if (m_source) m_source->Shutdown();
        m_source.Reset();
        return S_OK;
    }
    STDMETHODIMP DetachObject() override { m_source.Reset(); return S_OK; }

    STDMETHODIMP GetItem(REFGUID k, PROPVARIANT* v) override { return m_a->GetItem(k, v); }
    STDMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE* t) override { return m_a->GetItemType(k, t); }
    STDMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL* r) override { return m_a->CompareItem(k, v, r); }
    STDMETHODIMP Compare(IMFAttributes* o, MF_ATTRIBUTES_MATCH_TYPE t, BOOL* r) override { return m_a->Compare(o, t, r); }
    STDMETHODIMP GetUINT32(REFGUID k, UINT32* v) override { return m_a->GetUINT32(k, v); }
    STDMETHODIMP GetUINT64(REFGUID k, UINT64* v) override { return m_a->GetUINT64(k, v); }
    STDMETHODIMP GetDouble(REFGUID k, double* v) override { return m_a->GetDouble(k, v); }
    STDMETHODIMP GetGUID(REFGUID k, GUID* v) override { return m_a->GetGUID(k, v); }
    STDMETHODIMP GetStringLength(REFGUID k, UINT32* n) override { return m_a->GetStringLength(k, n); }
    STDMETHODIMP GetString(REFGUID k, LPWSTR s, UINT32 n, UINT32* l) override { return m_a->GetString(k, s, n, l); }
    STDMETHODIMP GetAllocatedString(REFGUID k, LPWSTR* s, UINT32* l) override { return m_a->GetAllocatedString(k, s, l); }
    STDMETHODIMP GetBlobSize(REFGUID k, UINT32* n) override { return m_a->GetBlobSize(k, n); }
    STDMETHODIMP GetBlob(REFGUID k, UINT8* b, UINT32 n, UINT32* l) override { return m_a->GetBlob(k, b, n, l); }
    STDMETHODIMP GetAllocatedBlob(REFGUID k, UINT8** b, UINT32* n) override { return m_a->GetAllocatedBlob(k, b, n); }
    STDMETHODIMP GetUnknown(REFGUID k, REFIID i, LPVOID* p) override { return m_a->GetUnknown(k, i, p); }
    STDMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { return m_a->SetItem(k, v); }
    STDMETHODIMP DeleteItem(REFGUID k) override { return m_a->DeleteItem(k); }
    STDMETHODIMP DeleteAllItems() override { return m_a->DeleteAllItems(); }
    STDMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { return m_a->SetUINT32(k, v); }
    STDMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return m_a->SetUINT64(k, v); }
    STDMETHODIMP SetDouble(REFGUID k, double v) override { return m_a->SetDouble(k, v); }
    STDMETHODIMP SetGUID(REFGUID k, REFGUID v) override { return m_a->SetGUID(k, v); }
    STDMETHODIMP SetString(REFGUID k, LPCWSTR v) override { return m_a->SetString(k, v); }
    STDMETHODIMP SetBlob(REFGUID k, const UINT8* b, UINT32 n) override { return m_a->SetBlob(k, b, n); }
    STDMETHODIMP SetUnknown(REFGUID k, IUnknown* u) override { return m_a->SetUnknown(k, u); }
    STDMETHODIMP LockStore() override { return m_a->LockStore(); }
    STDMETHODIMP UnlockStore() override { return m_a->UnlockStore(); }
    STDMETHODIMP GetCount(UINT32* n) override { return m_a->GetCount(n); }
    STDMETHODIMP GetItemByIndex(UINT32 i, GUID* k, PROPVARIANT* v) override { return m_a->GetItemByIndex(i, k, v); }
    STDMETHODIMP CopyAllItems(IMFAttributes* d) override { return m_a->CopyAllItems(d); }

private:
    ComPtr<IMFAttributes> m_a;
    ComPtr<IMFMediaSource> m_source;
};

class Factory : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (iid == IID_IUnknown || iid == IID_IClassFactory) { *ppv = this; return S_OK; }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }  // static instance
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID iid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        if (iid == __uuidof(IMFActivate) || iid == IID_IUnknown) {
            ComPtr<Activate> a;
            a.Attach(new (std::nothrow) Activate());
            return a ? a->QueryInterface(iid, ppv) : E_OUTOFMEMORY;
        }
        return CreateSource(iid, ppv);
    }
    STDMETHODIMP LockServer(BOOL lock) override { lock ? g_objects++ : g_objects--; return S_OK; }
};

static Factory g_factory;

static CLSID SourceClsid() {
    CLSID c{};
    CLSIDFromString(kClsid, &c);
    return c;
}

extern "C" BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = h;
        DisableThreadLibraryCalls(h);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** ppv) {
    if (clsid != SourceClsid()) return CLASS_E_CLASSNOTAVAILABLE;
    return g_factory.QueryInterface(iid, ppv);
}

STDAPI DllCanUnloadNow() { return g_objects == 0 ? S_OK : S_FALSE; }

static std::wstring KeyPath() { return std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + kClsid; }

// HKLM because Frame Server runs as a service and cannot see HKCU. Needs an elevated regsvr32.
STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(g_module, path, MAX_PATH);
    if (!n || n == MAX_PATH) return E_FAIL;
    std::wstring key = KeyPath() + L"\\InprocServer32";
    LSTATUS r = RegSetKeyValueW(HKEY_LOCAL_MACHINE, key.c_str(), nullptr, REG_SZ, path, (n + 1) * sizeof(wchar_t));
    if (r == ERROR_SUCCESS) {
        const wchar_t model[] = L"Both";
        r = RegSetKeyValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"ThreadingModel", REG_SZ, model, sizeof(model));
    }
    return HRESULT_FROM_WIN32(r);
}

STDAPI DllUnregisterServer() {
    LSTATUS r = RegDeleteTreeW(HKEY_LOCAL_MACHINE, KeyPath().c_str());
    return r == ERROR_FILE_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(r);
}
