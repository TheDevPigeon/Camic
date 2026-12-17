// Camic: phone audio written by camic.exe to \\.\CamicMic, read by the mic capture stream.
// Plain C++ with no kernel calls so windows/core_test.cpp can test it; callers hold the lock.
#pragma once
#include <string.h>

struct CamicRing {
    static const unsigned kSize = 65536;            // power of two, > kCap
    static const unsigned kFrame = 8;               // 48 kHz stereo int32: the mic pin's only format
    static const unsigned kCap = 48 * kFrame * 60;  // keep at most 60 ms so latency cannot grow
    static const unsigned kStart = 48 * kFrame * 20;  // after running dry, buffer 20 ms so Wi-Fi jitter doesn't click

    unsigned char data[kSize];
    unsigned long long head, tail;  // total bytes written / read
    bool playing;

    void Write(const unsigned char* p, unsigned n) {
        n -= n % kFrame;
        if (n > kCap) {
            p += n - kCap;
            n = kCap;
        }
        for (unsigned i = 0; i < n;) {
            unsigned at = (unsigned)(head % kSize), run = n - i < kSize - at ? n - i : kSize - at;
            memcpy(data + at, p + i, run);
            head += run;
            i += run;
        }
        if (head - tail > kCap) tail = head - kCap;  // drop the oldest audio
    }

    // Fills all n bytes: buffered audio first, silence for the rest.
    void Read(unsigned char* p, unsigned n) {
        unsigned have = (unsigned)(head - tail);
        if (!playing && have < kStart) have = 0;
        unsigned m = n < have ? n : have;
        m -= m % kFrame;
        playing = m == n;
        for (unsigned i = 0; i < m;) {
            unsigned at = (unsigned)(tail % kSize), run = m - i < kSize - at ? m - i : kSize - at;
            memcpy(p + i, data + at, run);
            tail += run;
            i += run;
        }
        memset(p + m, 0, n - m);
    }
};
