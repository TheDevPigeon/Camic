// Pure C++ pieces shared by camic.exe, camic_vcam.dll and core_test (no Windows headers).
#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

enum : uint8_t { kAudio = 0, kVideo = 1, kConfig = 2 };
constexpr uint32_t kMaxPayload = 8 << 20;
constexpr int kW = 1920, kH = 1080, kFrameBytes = kW * kH * 3 / 2;  // NV12 the virtual camera exposes
constexpr wchar_t kClsid[] = L"{F6381241-BA1B-4278-BA54-71F39D336293}";
constexpr wchar_t kMapName[] = L"Global\\CamicFrame";

// Seqlock: odd seq = writer busy. Lives in shared memory between camic.exe and Frame Server.
struct Shared {
    std::atomic<uint32_t> seq;
    uint8_t nv12[kFrameBytes];
};

inline void write_frame(Shared* s, const uint8_t* nv12) {
    s->seq.fetch_add(1);
    memcpy(s->nv12, nv12, kFrameBytes);
    s->seq.fetch_add(1);
}

// Returns false if nothing was ever written; dst is then untouched.
inline bool read_shared(Shared* s, uint8_t* dst) {
    for (int i = 0; i < 3; i++) {
        uint32_t a = s->seq.load();
        if (a == 0) return false;
        if (a & 1) continue;
        memcpy(dst, s->nv12, kFrameBytes);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (s->seq.load() == a) return true;
    }
    return true;  // shortcut: may show a torn frame under heavy contention, add a second buffer if visible
}

// Wire format: [type u8][len u32 big-endian][payload]. read(p, n) must read exactly n bytes or return false.
template <class Read>
bool read_frame(Read&& read, uint8_t& type, std::vector<uint8_t>& payload) {
    uint8_t h[5];
    if (!read(h, 5)) return false;
    uint32_t len = uint32_t(h[1]) << 24 | uint32_t(h[2]) << 16 | uint32_t(h[3]) << 8 | h[4];
    if (h[0] > kConfig || len > kMaxPayload) return false;  // untrusted network input
    type = h[0];
    payload.resize(len);
    return len == 0 || read(payload.data(), len);
}

// Nearest-neighbour NV12 scale of a sw x sh image (rows `pitch` apart, UV plane at pitch*alloc_h) to kW x kH.
inline void scale_nv12(const uint8_t* src, int pitch, int alloc_h, int sw, int sh, uint8_t* dst) {
    const uint8_t* suv = src + pitch * alloc_h;
    uint8_t* duv = dst + kW * kH;
    for (int y = 0; y < kH; y++) {
        const uint8_t* r = src + (y * sh / kH) * pitch;
        uint8_t* d = dst + y * kW;
        if (sw == kW) memcpy(d, r, kW);
        else for (int x = 0; x < kW; x++) d[x] = r[x * sw / kW];
    }
    for (int y = 0; y < kH / 2; y++) {
        const uint8_t* r = suv + (y * sh / kH) * pitch;
        uint8_t* d = duv + y * kW;
        if (sw == kW) memcpy(d, r, kW);
        else for (int x = 0; x < kW / 2; x++) {
            int sx = (x * sw / kW) * 2;
            d[2 * x] = r[sx];
            d[2 * x + 1] = r[sx + 1];
        }
    }
}

// Phone audio (48 kHz mono int16) to the Camic mic driver's format (48 kHz stereo int32).
inline void pcm16_to_mic(const uint8_t* src, size_t bytes, std::vector<int32_t>& out) {
    out.resize(bytes / 2 * 2);
    for (size_t i = 0; i < bytes / 2; i++) {
        int16_t s;
        memcpy(&s, src + 2 * i, 2);
        out[2 * i] = out[2 * i + 1] = int32_t(s) * 65536;
    }
}

inline void black_nv12(uint8_t* dst) {
    memset(dst, 16, kW * kH);
    memset(dst + kW * kH, 128, kW * kH / 2);
}
