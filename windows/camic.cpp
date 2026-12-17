// camic.exe: connects to the phone, plays its audio into VB-CABLE and feeds its video to "Camic Camera".
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <mfvirtualcamera.h>
#include <wmcodecdsp.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include "core.h"
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>

using Microsoft::WRL::ComPtr;

constexpr wchar_t kPort[] = L"5555";
static HWND g_addr, g_button, g_status;
static std::atomic<SOCKET> g_sock{INVALID_SOCKET};
static std::atomic<bool> g_busy{false};  // a connection thread is running

static void status(const std::wstring& s) { SetWindowTextW(g_status, s.c_str()); }

static std::wstring hex(HRESULT hr) {
    wchar_t b[16];
    swprintf_s(b, L"0x%08X", unsigned(hr));
    return b;
}

// Plays 48 kHz mono PCM16 into the VB-CABLE render device.
struct Audio {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT32 frames = 0;

    bool init() {
        ComPtr<IMMDeviceEnumerator> en;
        ComPtr<IMMDeviceCollection> all;
        ComPtr<IMMDevice> cable;
        UINT n = 0;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
            FAILED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &all)) || FAILED(all->GetCount(&n)))
            return false;
        for (UINT i = 0; i < n && !cable; i++) {
            ComPtr<IMMDevice> d;
            ComPtr<IPropertyStore> props;
            PROPVARIANT name;
            PropVariantInit(&name);
            if (SUCCEEDED(all->Item(i, &d)) && SUCCEEDED(d->OpenPropertyStore(STGM_READ, &props)) &&
                SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR &&
                wcsstr(name.pwszVal, L"CABLE Input"))
                cable = d;
            PropVariantClear(&name);
        }
        if (!cable) return false;
        WAVEFORMATEX f{WAVE_FORMAT_PCM, 1, 48000, 96000, 2, 16, 0};
        return SUCCEEDED(cable->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) &&
               SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                            1000000 /* 100 ms */, 0, &f, nullptr)) &&
               SUCCEEDED(client->GetBufferSize(&frames)) && SUCCEEDED(client->GetService(IID_PPV_ARGS(&render))) &&
               SUCCEEDED(client->Start());
    }

    void play(const std::vector<uint8_t>& pcm) {
        UINT32 n = UINT32(pcm.size() / 2), queued;
        BYTE* p;
        if (!render || FAILED(client->GetCurrentPadding(&queued))) return;
        if (queued > 2880 || queued + n > frames) return;  // over 60 ms queued: drop so latency cannot grow
        if (SUCCEEDED(render->GetBuffer(n, &p))) {
            memcpy(p, pcm.data(), n * 2);
            render->ReleaseBuffer(n, 0);
        }
    }

    ~Audio() {
        if (client) client->Stop();
    }
};

// Decodes Annex-B H.264 to NV12 with the built-in Media Foundation decoder.
struct Decoder {
    ComPtr<IMFTransform> mft;
    UINT32 w = 0, h = 0, dw = 0, dh = 0;  // allocated size, displayed size
    LONGLONG time = 0;
    std::unique_ptr<uint8_t[]> scaled{new uint8_t[kFrameBytes]};

    bool init() {
        ComPtr<IMFAttributes> attrs;
        ComPtr<IMFMediaType> in;
        if (FAILED(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mft))))
            return false;
        if (SUCCEEDED(mft->GetAttributes(&attrs))) attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        if (FAILED(MFCreateMediaType(&in))) return false;
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        return SUCCEEDED(mft->SetInputType(0, in.Get(), 0)) && set_output() &&
               SUCCEEDED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
    }

    bool set_output() {
        for (DWORD i = 0;; i++) {
            ComPtr<IMFMediaType> t;
            GUID sub;
            if (FAILED(mft->GetOutputAvailableType(0, i, &t))) return false;
            if (FAILED(t->GetGUID(MF_MT_SUBTYPE, &sub)) || sub != MFVideoFormat_NV12) continue;
            if (FAILED(mft->SetOutputType(0, t.Get(), 0))) return false;
            MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h);
            MFVideoArea area;
            if (SUCCEEDED(t->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8*)&area, sizeof area, nullptr))) {
                dw = area.Area.cx;
                dh = area.Area.cy;
            } else {
                dw = w;
                dh = h;
            }
            return true;
        }
    }

    void decode(const std::vector<uint8_t>& au, Shared* out) {
        ComPtr<IMFMediaBuffer> buf;
        ComPtr<IMFSample> sample;
        BYTE* p;
        if (FAILED(MFCreateMemoryBuffer(DWORD(au.size()), &buf)) || FAILED(buf->Lock(&p, nullptr, nullptr))) return;
        memcpy(p, au.data(), au.size());
        buf->Unlock();
        buf->SetCurrentLength(DWORD(au.size()));
        if (FAILED(MFCreateSample(&sample))) return;
        sample->AddBuffer(buf.Get());
        sample->SetSampleTime(time += 333333);
        if (FAILED(mft->ProcessInput(0, sample.Get(), 0))) return;

        for (;;) {
            MFT_OUTPUT_STREAM_INFO info{};
            ComPtr<IMFSample> mine;
            ComPtr<IMFMediaBuffer> mbuf;
            mft->GetOutputStreamInfo(0, &info);
            bool provides = info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES);
            if (!provides) {
                if (FAILED(MFCreateSample(&mine)) || FAILED(MFCreateMemoryBuffer(info.cbSize, &mbuf))) return;
                mine->AddBuffer(mbuf.Get());
            }
            MFT_OUTPUT_DATA_BUFFER ob{0, mine.Get(), 0, nullptr};
            DWORD st;
            HRESULT hr = mft->ProcessOutput(0, 1, &ob, &st);
            if (ob.pEvents) ob.pEvents->Release();
            ComPtr<IMFSample> got;
            if (provides) got.Attach(ob.pSample);
            else got = mine;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                if (!set_output()) return;
                continue;
            }
            if (FAILED(hr)) return;  // MF_E_TRANSFORM_NEED_MORE_INPUT: frame done
            if (out && got) publish(got.Get(), out);
        }
    }

    void publish(IMFSample* s, Shared* out) {
        ComPtr<IMFMediaBuffer> b;
        ComPtr<IMF2DBuffer> b2;
        BYTE* p;
        LONG pitch;
        if (FAILED(s->ConvertToContiguousBuffer(&b))) return;
        if (SUCCEEDED(b.As(&b2)) && SUCCEEDED(b2->Lock2D(&p, &pitch))) {
            scale_nv12(p, pitch, int(h), int(dw), int(dh), scaled.get());
            b2->Unlock2D();
        } else if (SUCCEEDED(b->Lock(&p, nullptr, nullptr))) {
            scale_nv12(p, int(w), int(h), int(dw), int(dh), scaled.get());
            b->Unlock();
        } else return;
        write_frame(out, scaled.get());
    }
};

// Frame Server's media source creates the mapping when an app opens the camera; open it once it exists.
static Shared* shared() {
    static Shared* p;
    if (!p)
        if (HANDLE m = OpenFileMappingW(FILE_MAP_WRITE | FILE_MAP_READ, FALSE, kMapName))
            p = static_cast<Shared*>(MapViewOfFile(m, FILE_MAP_WRITE | FILE_MAP_READ, 0, 0, sizeof(Shared)));
    return p;
}

static SOCKET dial(const std::wstring& host) {
    ADDRINFOW hints{}, *res;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (GetAddrInfoW(host.c_str(), kPort, &hints, &res)) return INVALID_SOCKET;
    SOCKET s = INVALID_SOCKET;
    for (auto a = res; a && s == INVALID_SOCKET; a = a->ai_next) {
        s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s != INVALID_SOCKET && connect(s, a->ai_addr, int(a->ai_addrlen))) {
            closesocket(s);
            s = INVALID_SOCKET;
        }
    }
    FreeAddrInfoW(res);
    BOOL on = TRUE;
    if (s != INVALID_SOCKET) setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&on, sizeof on);
    return s;
}

static void run(std::wstring host) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        status(L"Connecting to " + host + L"...");
        SOCKET s = dial(host);
        if (s == INVALID_SOCKET) {
            status(L"Could not connect to " + host + L":5555");
            SetWindowTextW(g_button, L"Connect");
            g_busy = false;
            CoUninitialize();
            return;
        }
        g_sock = s;
        Audio audio;
        Decoder dec;
        bool audio_ok = audio.init(), video_ok = dec.init();
        status(std::wstring(L"Connected. ") + (audio_ok ? L"Mic -> CABLE Output. " : L"VB-CABLE not found, no audio. ") +
               (video_ok ? L"" : L"H.264 decoder failed, no video."));

        auto read = [s](uint8_t* p, size_t n) {
            while (n) {
                int r = recv(s, (char*)p, int(n), 0);
                if (r <= 0) return false;
                p += r;
                n -= r;
            }
            return true;
        };
        uint8_t type;
        std::vector<uint8_t> payload, config;
        while (read_frame(read, type, payload)) {
            if (type == kAudio && audio_ok) audio.play(payload);
            else if (type == kConfig) config = payload;
            else if (type == kVideo && video_ok) {
                payload.insert(payload.begin(), config.begin(), config.end());  // SPS/PPS go in front of the keyframe
                config.clear();
                dec.decode(payload, shared());
            }
        }
        g_sock = INVALID_SOCKET;
        closesocket(s);
        if (Shared* out = shared()) {
            black_nv12(dec.scaled.get());
            write_frame(out, dec.scaled.get());
        }
        status(L"Disconnected");
        SetWindowTextW(g_button, L"Connect");
        g_busy = false;
    }
    CoUninitialize();
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COMMAND && LOWORD(wp) == IDOK) {  // button click or Enter
        if (g_busy) {
            if (SOCKET s = g_sock; s != INVALID_SOCKET) shutdown(s, SD_BOTH);  // run() cleans up and resets the button
        } else {
            g_busy = true;
            wchar_t host[256];
            GetWindowTextW(g_addr, host, 256);
            SetWindowTextW(g_button, L"Disconnect");
            std::thread(run, std::wstring(host)).detach();
        }
        return 0;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);

    WNDCLASSW wc{};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"Camic";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowW(L"Camic", L"Camic", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                              CW_USEDEFAULT, CW_USEDEFAULT, 460, 170, nullptr, nullptr, inst, nullptr);
    CreateWindowW(L"STATIC", L"Phone address:", WS_CHILD | WS_VISIBLE, 12, 15, 110, 20, hwnd, nullptr, inst, nullptr);
    g_addr = CreateWindowW(L"EDIT", L"127.0.0.1", WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 125, 12,
                           180, 24, hwnd, (HMENU)3, inst, nullptr);
    g_button = CreateWindowW(L"BUTTON", L"Connect", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 315, 11, 115,
                             26, hwnd, (HMENU)IDOK, inst, nullptr);
    g_status = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE, 12, 50, 420, 60, hwnd, nullptr, inst, nullptr);
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    for (HWND c = GetWindow(hwnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);

    // Session lifetime: Windows removes the camera when this process exits.
    ComPtr<IMFVirtualCamera> vcam;
    HRESULT hr = MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_Session,
                                       MFVirtualCameraAccess_CurrentUser, L"Camic Camera", kClsid, nullptr, 0, &vcam);
    if (SUCCEEDED(hr)) hr = vcam->Start(nullptr);
    status(SUCCEEDED(hr) ? L"\"Camic Camera\" ready. Enter the phone address and connect."
                         : L"Virtual camera failed (" + hex(hr) + L"). Windows 11 and an elevated regsvr32 of camic_vcam.dll are required.");

    ShowWindow(hwnd, show);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        if (IsDialogMessageW(hwnd, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (SOCKET s = g_sock; s != INVALID_SOCKET) shutdown(s, SD_BOTH);
    if (vcam) {
        vcam->Remove();
        vcam->Shutdown();
    }
    return 0;
}
