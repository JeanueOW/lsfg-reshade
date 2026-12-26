#include "measure.hpp"

namespace lsfg {
namespace {
constexpr int w = 640 + 2 * margin, h = 240;
struct Picture {
    std::vector<unsigned> pixels = std::vector<unsigned>(w * h);
    explicit Picture(unsigned frame) {
        for (auto r : scene(w, h, frame)) {
            for (int y = r.y; y < r.y + r.h; ++y)
                for (int x = r.x; x < r.x + r.w; ++x)
                    pixels[y * w + x] = r.rgb;
        }
    }
    Image image() const { return {w, h, w * 4, reinterpret_cast<const unsigned char*>(pixels.data())}; }
    void blend_bar(const Picture& other) {
        for (int y = lane_top; y < h * 2 / 3; ++y)
            for (int x = 0; x < w; ++x) {
                auto i = y * w + x;
                if (pixels[i] != other.pixels[i]) pixels[i] = 0x808080;
            }
    }
};

void tests() {
    Picture a(79), b(80), mid = a;
    mid.blend_bar(b);
    unsigned frame = 0;
    require(mid.image().decode(frame) && frame == 79, "Inherited endpoint barcode lost");
    require(std::abs(mid.image().phase() - 79.5) < 0.001, "Wrapped gray stripe centroid incorrect");
    Picture corrupt = a;
    for (int y = 0; y < cell; ++y)
        for (int x = (bits - 1) * cell; x < bits * cell; ++x)
            corrupt.pixels[y * w + x] ^= white;
    require(!corrupt.image().decode(frame), "CRC bit flip missed");
    Criteria twice{50, 2, 0, true};
    Analysis ok(twice);
    ok.observe(a.image(), 0);
    auto sample = ok.observe(mid.image(), 100000);
    require(sample.valid && std::abs(sample.time - 79.5) < 0.001, "Generated picture misclassified");
    require(std::string_view(ok.observe(mid.image(), 150000).kind) == "repeat", "Duplicate interpolation counted");
    ok.observe(b.image(), 200000);
    require(ok.summary(false), "Valid interpolation rejected");
    Analysis fewer({50, 1, 25, true});
    fewer.observe(Picture(1).image(), 0);
    fewer.observe(Picture(3).image(), 400000);
    fewer.observe(Picture(5).image(), 800000);
    require(fewer.summary(false), "Adaptive endpoint skips rejected");
    Analysis fraction({50, 1.5, 0, true});
    Picture p1(1), p2(2), p3(3);
    auto shift_bar = [](Picture& pic, int offset) {
        for (int y = lane_top; y < h * 2 / 3; ++y) {
            auto first = pic.pixels.begin() + w * y;
            std::rotate(first, first + w - offset, first + w);
        }
    };
    fraction.observe(p1.image(), 0);
    shift_bar(p1, 5);
    fraction.observe(p1.image(), 133333);
    shift_bar(p2, 3);
    fraction.observe(p2.image(), 266666);
    fraction.observe(p3.image(), 400000);
    require(fraction.summary(false), "Fractional interpolation rejected");
    Analysis wrong_phase(twice);
    wrong_phase.observe(Picture(2).image(), 0);
    Picture late(2);
    shift_bar(late, 7);
    wrong_phase.observe(late.image(), 100000);
    wrong_phase.observe(Picture(3).image(), 200000);
    require(!wrong_phase.summary(false), "Wrong integer phase accepted");
    twice.allow = false;
    Analysis forbidden(twice);
    forbidden.observe(a.image(), 0);
    forbidden.observe(mid.image(), 100000);
    forbidden.observe(b.image(), 200000);
    require(!forbidden.summary(false), "Forbidden interpolation accepted");
    Criteria single{50};
    Analysis wrong(single);
    wrong.observe(a.image(), 0);
    b.pixels.back() ^= 1;
    require(wrong.observe(b.image(), 200000).errors == 1 && !wrong.summary(false), "Single pixel error missed");
    Analysis missing(single);
    missing.observe(a.image(), 0);
    missing.observe(Picture(81).image(), 200000);
    require(!missing.summary(false), "Missing frame accepted");
    for (unsigned next : {81u, 82u}) {
        Criteria resizing{50};
        resizing.variable = true;
        resizing.sdr = false;
        Analysis hidden(resizing);
        hidden.observe(a.image(), 0);
        Picture after(next);
        auto smaller = after.image();
        smaller.h -= 24;
        hidden.observe(smaller, 200000, 81);
        require(hidden.summary(false) == (next == 81), "Only the last frame before a resize may be hidden");
    }
    for (unsigned transition : {4u, 6u}) {
        Criteria restarting{50, 2, 0, true};
        restarting.variable = true;
        Analysis skip(restarting);
        Picture half(6), whole(7);
        shift_bar(half, step / 2);
        shift_bar(whole, step); // halfway between 7 and 9
        skip.observe(Picture(6).image(), 0, transition);
        skip.observe(half.image(), 100000, transition);
        skip.observe(Picture(7).image(), 200000, transition);
        skip.observe(whole.image(), 400000, transition);
        skip.observe(Picture(9).image(), 600000, transition);
        const bool allowed = transition == 6;
        require(!skip.summary(false) && skip.summary(false, true) == allowed, "Skipped frame needs a transition");
        require(skip.drop_checks() == std::vector<unsigned>(allowed, 8u), "Skipped frame needs proof");
    }
    Analysis rate(single);
    rate.observe(a.image(), 0);
    rate.observe(Picture(80).image(), 250000);
    require(!rate.summary(false), "Wrong output rate accepted");
}
} // namespace
} // namespace lsfg
int main() try {
    lsfg::tests();
    puts("Measurement tests passed");
    return 0;
} catch (const std::exception& e) {
    fprintf(stderr, "%s\n", e.what());
    return 1;
}
