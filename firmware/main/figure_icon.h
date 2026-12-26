#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>

// The first graphics bank starts with the character's two standing poses.
// Offsets in both tables are little-endian 24-bit values relative to 0x10.
struct FigureIcon {
    static constexpr unsigned Size = 20, Bytes = Size * Size / 4;
    uint8_t frames, packed[2][Bytes];

    unsigned pixel(unsigned pose, unsigned x, unsigned y) const {
        return (packed[pose][y * (Size / 4) + x / 4] >> (6 - 2 * (x % 4))) & 3;
    }

    void load(FILE *file, unsigned base, unsigned bytes, unsigned id) {
        frames = 0;
        auto read = [&](unsigned offset, uint8_t *out, unsigned length) {
            return file && offset <= bytes && length <= bytes - offset
                && !fseek(file, base + offset, SEEK_SET) && fread(out, 1, length, file) == length;
        };
        auto address = [](const uint8_t *p) {
            return 0x10u + p[0] + (unsigned(p[1]) << 8) + (unsigned(p[2]) << 16);
        };
        uint8_t header[0x26], offsets[6], sprite[2 + Bytes];
        if (!read(0, header, sizeof header) || header[1] != 0xaa || header[2] != 0x55
            || header[0x11] != 0xaa || header[0x12] != 0x55 || header[0x14] != id) return;
        unsigned table = address(header + 0x20), end = address(header + 0x23);
        if (table < sizeof header || end < table + sizeof offsets || end > bytes
            || !read(table, offsets, sizeof offsets)) return;
        for (unsigned i = 0; i < 2; ++i) {
            unsigned at = address(offsets + i * 3);
            if (at < end || !read(at, sprite, sizeof sprite) || sprite[0] != Size || sprite[1] != Size) break;
            memcpy(packed[i], sprite + 2, Bytes);
            ++frames;
        }
    }
};
