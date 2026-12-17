#undef NDEBUG  // keep asserts in Release builds
#include <algorithm>
#include "core.h"
#include "driver/Source/Inc/camicmic.h"
#include <cassert>
#include <cstdio>
#include <memory>

int main() {
    // read_frame: two frames back to back, then a truncated stream.
    std::vector<uint8_t> wire = {kVideo, 0, 0, 0, 3, 'a', 'b', 'c', kAudio, 0, 0, 0, 0, kConfig, 0, 0, 0, 9, 'x'};
    size_t pos = 0;
    auto read = [&](uint8_t* p, size_t n) {
        if (pos + n > wire.size()) return false;
        memcpy(p, wire.data() + pos, n);
        pos += n;
        return true;
    };
    uint8_t type;
    std::vector<uint8_t> payload;
    assert(read_frame(read, type, payload) && type == kVideo && payload == std::vector<uint8_t>({'a', 'b', 'c'}));
    assert(read_frame(read, type, payload) && type == kAudio && payload.empty());
    assert(!read_frame(read, type, payload));

    // Unknown type and oversize length are rejected before allocating.
    wire = {7, 0, 0, 0, 1, 0};
    pos = 0;
    assert(!read_frame(read, type, payload));
    wire = {kVideo, 0xFF, 0xFF, 0xFF, 0xFF};
    pos = 0;
    assert(!read_frame(read, type, payload));

    // scale_nv12: same size with padded rows copies exactly; 960x540 upscales 2x.
    auto out = std::make_unique<uint8_t[]>(kFrameBytes);
    int pitch = kW + 64, alloc_h = kH + 8;
    std::vector<uint8_t> src(pitch * alloc_h * 3 / 2);
    for (int y = 0; y < kH; y++) src[y * pitch + 5] = uint8_t(y);
    src[pitch * alloc_h + 7 * pitch + 10] = 200;  // U of UV row 7, pixel pair 5
    scale_nv12(src.data(), pitch, alloc_h, kW, kH, out.get());
    assert(out[1000 * kW + 5] == uint8_t(1000));
    assert(out[kW * kH + 7 * kW + 10] == 200);

    std::vector<uint8_t> small(960 * 540 * 3 / 2);
    small[100 * 960 + 50] = 77;                  // Y (50,100) -> (100..101, 200..201)
    small[960 * 540 + 20 * 960 + 2 * 30 + 1] = 99;  // V of UV (30,20) -> UV (60..61, 40..41)
    scale_nv12(small.data(), 960, 540, 960, 540, out.get());
    assert(out[200 * kW + 100] == 77 && out[201 * kW + 101] == 77 && out[202 * kW + 100] != 77);
    assert(out[kW * kH + 41 * kW + 2 * 61 + 1] == 99);

    // Seqlock: nothing written -> false; after a write the reader sees it.
    auto shared = std::make_unique<Shared>();
    shared->seq = 0;
    assert(!read_shared(shared.get(), out.get()));
    black_nv12(out.get());
    write_frame(shared.get(), out.get());
    auto got = std::make_unique<uint8_t[]>(kFrameBytes);
    assert(read_shared(shared.get(), got.get()) && got[0] == 16 && got[kFrameBytes - 1] == 128);

    // pcm16_to_mic: mono int16 -> stereo int32 at full scale, odd trailing byte ignored.
    const uint8_t pcm[] = {0x01, 0x00, 0x00, 0x80, 0xFF, 0x7F, 0x42};
    std::vector<int32_t> mic;
    pcm16_to_mic(pcm, sizeof pcm, mic);
    assert(mic == std::vector<int32_t>({65536, 65536, INT32_MIN, INT32_MIN, 32767 * 65536, 32767 * 65536}));

    // CamicRing: FIFO order, silence on underrun, oldest dropped past kCap, wrap past kSize.
    auto ring = std::make_unique<CamicRing>();
    ring->head = ring->tail = 0;
    std::vector<uint8_t> in(CamicRing::kCap * 3), outb(CamicRing::kCap + 16, 0xAA);
    for (size_t i = 0; i < in.size(); i++) in[i] = uint8_t(i * 7);
    ring->Write(in.data(), 21);  // trimmed to 16 (whole frames), under kStart: still silent
    ring->Read(outb.data(), 24);
    assert(std::all_of(outb.begin(), outb.begin() + 24, [](uint8_t v) { return v == 0; }));
    ring->Write(in.data() + 16, CamicRing::kStart - 16);  // kStart buffered: plays from the first byte
    ring->Read(outb.data(), CamicRing::kStart / 2);
    ring->Read(outb.data() + CamicRing::kStart / 2, CamicRing::kStart / 2 + 8);  // keeps playing below kStart, then runs dry
    assert(memcmp(outb.data(), in.data(), CamicRing::kStart) == 0 && outb[CamicRing::kStart] == 0 && !ring->playing);
    for (int round = 0; round < 10; round++) {  // pushes head well past kSize
        ring->Write(in.data(), CamicRing::kCap);
        ring->Write(in.data() + CamicRing::kCap, 800);  // over cap: oldest 800 bytes dropped
        ring->Read(outb.data(), CamicRing::kCap + 16);
        assert(memcmp(outb.data(), in.data() + 800, CamicRing::kCap) == 0 && outb[CamicRing::kCap] == 0);
    }
    assert(ring->head > CamicRing::kSize && ring->head == ring->tail);
    ring->Write(in.data(), CamicRing::kCap * 3);  // one huge write keeps only its newest kCap bytes
    ring->Read(outb.data(), CamicRing::kCap);
    assert(memcmp(outb.data(), in.data() + CamicRing::kCap * 2, CamicRing::kCap) == 0);

    puts("core_test: all passed");
}
