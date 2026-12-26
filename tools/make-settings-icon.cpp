// Run from the repository root:
// c++ -std=c++17 -O2 tools/make-settings-icon.cpp -o build/make-settings-icon
// build/make-settings-icon firmware/main/settings_icon.bin
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace {
constexpr unsigned size = 128, samples = 16;
constexpr uint16_t rgb(unsigned c) {
    return ((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 31);
}
constexpr auto paper = rgb(0xffe0df), rose = rgb(0xb54974), rim = rgb(0xdb7995),
               plum = rgb(0x4b2942), ivory = rgb(0xfffbf5);

bool gear(double x, double y, double radius) {
    // Fold the eight teeth onto the positive x axis. Round the outer
    // corners, then fillet the seam where a tooth joins the circular body.
    double a = std::abs(x), b = std::abs(y);
    constexpr double diagonal = 0.7071067811865476;
    double u = std::max(a, b), v = std::min(a, b);
    if ((a + b) * diagonal > u) {
        u = (a + b) * diagonal;
        v = std::abs(a - b) * diagonal;
    }
    double dx = u - 46.5, dy = v - 6.25 + (u - 46.5) * 0.14;
    double tooth = std::hypot(std::max(dx, 0.0), std::max(dy, 0.0))
                 + std::min(std::max(dx, dy), 0.0) - 2.5;
    double body = radius - 40.0;
    double join = std::max(3.0 - std::abs(body - tooth), 0.0);
    return std::min(body, tooth) < join * join / 12.0;
}

uint16_t sample(double x, double y) {
    double r = std::sqrt(x*x + y*y);
    if (r >= 34) return gear(x, y, r) ? rose : paper;
    if (r >= 28) return rim;
    if (r >= 24) return plum;
    if (r < 4.5) return rose;
    // Round caps on the minute and hour hands, showing 4 o'clock.
    double m = y - std::clamp(y, -18.0, 0.0);
    if (x*x + m*m < 2.55*2.55) return plum;
    constexpr double cos30 = 0.8660254037844386;
    double t = std::clamp(x*cos30 + y*0.5, 0.0, 14.0);
    double dx = x - t*cos30, dy = y - t*0.5;
    return dx*dx + dy*dy < 2.8*2.8 ? plum : ivory;
}

uint16_t pixel(int x, int y) {
    unsigned r = 0, g = 0, b = 0;
    for (unsigned j = 0; j < samples; ++j) for (unsigned i = 0; i < samples; ++i) {
        auto c = sample(x + (i+0.5)/samples, y + (j+0.5)/samples);
        r += c >> 11;
        g += (c >> 5) & 63;
        b += c & 31;
    }
    constexpr unsigned n = samples*samples;
    auto average = [](unsigned v) { return (v+n/2)/n; };
    return (average(r) << 11) | (average(g) << 5) | average(b);
}
}

int main(int argc, char **argv) {
    if (argc != 2) {
        std::fprintf(stderr, "Usage: %s output.bin\n", argv[0]);
        return 2;
    }
    auto *out = std::fopen(argv[1], "wb");
    if (!out) { std::perror(argv[1]); return 1; }
    // The carousel consumes native little-endian RGB565, one row at a time.
    for (int y = 0; y < int(size); ++y) for (int x = 0; x < int(size); ++x) {
        auto c = pixel(x - int(size)/2, y - int(size)/2);
        std::fputc(c & 255, out);
        std::fputc(c >> 8, out);
    }
    bool failed = std::ferror(out);
    return std::fclose(out) || failed ? 1 : 0;
}

