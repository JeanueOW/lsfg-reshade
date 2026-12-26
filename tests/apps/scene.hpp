#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace lsfg {
constexpr int cell = 16, bits = 40, step = 8, bar_width = 24, lane_top = 32;
// Keep both ends of the track away from the screen boundary: optical
// flow has no samples outside the screen even before the stripe wraps.
constexpr int margin = 96;
constexpr unsigned sync = 0xa7;
constexpr unsigned white = 0xffffff;
constexpr wchar_t transition_property[] = L"Lsfg.FirstFrameAfterResize";
constexpr wchar_t window_class[] = L"Lsfg.FrameProbe";

struct Rect {
    int x, y, w, h;
    unsigned rgb;
};
using Scene = std::vector<Rect>;

inline unsigned crc8(unsigned frame) {
    // CRC-8/ATM, most significant byte first.
    unsigned crc = 0;
    for (int i = 23; i >= 0; --i) {
        unsigned feedback = ((crc >> 7) ^ (frame >> i)) & 1;
        crc = ((crc << 1) & 255) ^ (feedback ? 7 : 0);
    }
    return crc;
}

inline Scene scene(int w, int h, unsigned frame) {
    Scene rects;
    rects.reserve(88);
    rects.push_back({0, 0, w, h, 0});
    uint64_t word = (uint64_t(sync) << 32) | (uint64_t(frame) << 8) | crc8(frame);
    for (int i = 0; i < bits; ++i)
        if ((word >> (bits - 1 - i)) & 1)
            rects.push_back({cell * i, 0, cell, cell, white});

    // The lane is a ring. Paint both halves of a stripe crossing the seam.
    int track = w - margin * 2;
    int x = static_cast<int>(frame * step % track);
    int height = h * 2 / 3 - lane_top;
    int left = std::min(bar_width, track - x);
    rects.push_back({x + margin, lane_top, left, height, white});
    if (left < bar_width)
        rects.push_back({margin, lane_top, bar_width - left, height, white});

    constexpr unsigned palette[] = {0xff0000, 0xff00, 0xff, 0xff00ff, 0xffff00, 0xffff};
    for (int block = 0; block < 3; ++block) {
        int base =
            block * w / 3 + (block == 0 ? 0 : static_cast<int>(frame * (block == 1 ? 3 : 7) % (w / 3 - 120)));
        for (int j = 0; j < 4; ++j)
            for (int i = 0; i < 6; ++i)
                rects.push_back({base + i * 20, h - 80 + j * 20, 18, 18, palette[(i + j * 2 + block) % 6]});
    }
    return rects;
}
} // namespace lsfg
