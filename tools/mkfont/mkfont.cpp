// mkfont - generate the GUI's proportional font from the machine's own CP437 8x16
// ROM glyphs (include/computer/Cp437Font.h).
//
//   ./bin/mkfont programs/desk/DESK.FNT
//
// Each printable ASCII glyph ($20-$7E) is trimmed to its ink columns (leftmost to
// rightmost set pixel over its 16 rows) plus one blank column of spacing. A glyph with
// no ink (the space) is kBlankWidth columns wide. The glyphs are laid side by side in
// one wide 1-bit strip, the data format of GEOS fonts (per-character bit offsets into
// one wide bitmap, a strip width in bytes, a baseline offset). The output is
// reproducible: the committed programs/desk/DESK.FNT must equal this tool's output
// (the font_current test).
//
// File layout, all multi-byte values little-endian (also documented beside the
// renderer, src/kernel/gui/gui.asm):
//   +0   2   magic "PF"
//   +2   1   height in pixel rows (16)
//   +3   1   baseline offset: rows from the top of a glyph to its baseline (12)
//   +4   1   first character code ($20)
//   +5   1   last character code ($7E)
//   +6   2   strip width in bytes (under 256)
//   +8   2*(last-first+2)  bit offset of each glyph in a strip row; the final entry
//            is the strip's width in bits, so glyph c is
//            index[c-first+1] - index[c-first] columns wide
//   then height * stripwidth bytes: row 0 first; bit 7 of a row's first byte is column 0.
#include <cstdint>
#include <cstdio>
#include <vector>

#include "computer/Cp437Font.h"

namespace
{
    constexpr int kHeight = 16;
    constexpr int kBaseline = 12;
    constexpr int kFirst = 0x20;
    constexpr int kLast = 0x7E;
    constexpr int kBlankWidth = 4; // the space: no ink, so a fixed advance
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        std::fprintf(stderr, "usage: mkfont OUT.FNT\n");
        return 2;
    }
    const int n = kLast - kFirst + 1;
    std::vector<int> offset(n + 1, 0);
    std::vector<int> lo(n), inkWidth(n);
    for (int g = 0; g < n; ++g)
    {
        const uint8_t *rows = &Computer::kCp437Font[(kFirst + g) * 16];
        int l = 8, r = -1;
        for (int y = 0; y < kHeight; ++y)
            for (int x = 0; x < 8; ++x)
                if (rows[y] & (0x80 >> x))
                {
                    if (x < l) l = x;
                    if (x > r) r = x;
                }
        lo[g] = r < 0 ? 0 : l;
        inkWidth[g] = r < 0 ? 0 : r - l + 1;
        offset[g + 1] = offset[g] + (r < 0 ? kBlankWidth : inkWidth[g] + 1);
    }
    const int stripBytes = (offset[n] + 7) / 8;
    if (stripBytes > 255)
    {
        std::fprintf(stderr, "mkfont: strip is %d bytes, the renderer allows 255\n", stripBytes);
        return 1;
    }
    std::vector<uint8_t> out = {'P', 'F', kHeight, kBaseline, kFirst, kLast,
                                uint8_t(stripBytes), uint8_t(stripBytes >> 8)};
    for (int g = 0; g <= n; ++g)
    {
        out.push_back(uint8_t(offset[g] & 0xFF));
        out.push_back(uint8_t(offset[g] >> 8));
    }
    std::vector<uint8_t> strip(size_t(kHeight) * stripBytes, 0);
    for (int g = 0; g < n; ++g)
    {
        const uint8_t *rows = &Computer::kCp437Font[(kFirst + g) * 16];
        for (int y = 0; y < kHeight; ++y)
            for (int c = 0; c < inkWidth[g]; ++c)
                if (rows[y] & (0x80 >> (lo[g] + c)))
                {
                    const int bit = offset[g] + c;
                    strip[size_t(y) * stripBytes + bit / 8] |= uint8_t(0x80 >> (bit % 8));
                }
    }
    out.insert(out.end(), strip.begin(), strip.end());
    FILE *f = std::fopen(argv[1], "wb");
    if (!f)
    {
        std::perror(argv[1]);
        return 1;
    }
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
    return 0;
}
