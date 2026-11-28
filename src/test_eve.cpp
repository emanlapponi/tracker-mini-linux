// test_eve: standalone FT812 renderer check — uploads a real firmware font
// sheet, binds handles exactly like cDisplay::bindFonts, and draws a glyph
// grid + sample strings. Compare against the chipemu oracle screenshots.
#include <cstdio>
#include <cstring>
#include <vector>

#include "eve.h"
#include "FT81x.h"
#include "CompressionRLE.h"
#include "RobotoMono-Regular_12_L4.h"

namespace
{
constexpr uint32_t sheetAddr = 0;
uint8_t sheetBuf[24000];

std::vector<uint32_t> words;
void put(uint32_t w) { words.push_back(w); }

void bindFont(int handle, uint32_t addr, uint32_t size)
{
    const uint8_t* m = sheetBuf;
    uint32_t firstCharacter = 0;
    while (!m[firstCharacter] && firstCharacter < 127)
        firstCharacter++;
    const uint32_t fmt = m[128];
    uint32_t ls = m[132];
    const uint32_t w = m[136], h = m[140];
    if (!ls)
        ls = (w + 1) / 2; // L4 sheets: bytes per row of cells
    (void)size;
    const uint32_t source = addr + 148 - firstCharacter * ls * h;
    put(BITMAP_HANDLE(handle));
    put(BITMAP_SOURCE(source));
    put(BITMAP_LAYOUT_H(0, 0));
    put(BITMAP_LAYOUT(fmt, ls, h));
    put(BITMAP_SIZE_H(0, 0));
    put(BITMAP_SIZE(NEAREST, BORDER, BORDER, w, h));
}

void text(int x, int y, int handle, const char* s)
{
    // capture-path equivalent: DisplayList::glyphs() word sequence
    put(SAVE_CONTEXT());
    put(VERTEX_FORMAT(2));
    put(BITMAP_HANDLE(handle));
    put(BEGIN(BITMAPS));
    int cx = x;
    for (const char* c = s; *c; ++c)
    {
        put(VERTEX2II(cx, y, handle, static_cast<uint8_t>(*c)));
        cx += sheetBuf[static_cast<uint8_t>(*c)];
    }
    put(RESTORE_CONTEXT());
}
} // namespace

static void writeBmp(const char* path, const uint8_t* rgba)
{
    FILE* f = fopen(path, "wb");
    const int row = Eve::kW * 3;
    uint8_t hdr[54] = {};
    hdr[0] = 'B';
    hdr[1] = 'M';
    const uint32_t sz = 54 + row * Eve::kH;
    memcpy(&hdr[2], &sz, 4);
    hdr[10] = 54;
    hdr[14] = 40;
    hdr[18] = Eve::kW & 0xFF;
    hdr[19] = (Eve::kW >> 8) & 0xFF;
    hdr[22] = Eve::kH & 0xFF;
    hdr[23] = (Eve::kH >> 8) & 0xFF;
    hdr[26] = 1;
    hdr[28] = 24;
    fwrite(hdr, 1, 54, f);
    std::vector<uint8_t> r(row);
    for (int y = Eve::kH - 1; y >= 0; y--)
    {
        for (int x = 0; x < Eve::kW; x++)
        {
            const uint8_t* p = &rgba[(y * Eve::kW + x) * 4];
            r[x * 3 + 2] = p[0];
            r[x * 3 + 1] = p[1];
            r[x * 3 + 0] = p[2];
        }
        fwrite(r.data(), 1, row, f);
    }
    fclose(f);
}

int main(int argc, char** argv)
{
    Eve eve;
    // upload the sheet like cDisplay::loadFont (RLE decompress + writeFontRAMG)
    decompress(Roboto_Mono_Regular_12_L4_compressed, 3041, sheetBuf);
    int nz = 0;
    for (int i = 0; i < 128; i++)
        if (sheetBuf[i])
            nz++;
    const uint32_t sheetSize = 148 + (uint32_t)nz * sheetBuf[132] * sheetBuf[140];
    eve.writeFontRamG(sheetBuf, sheetSize, sheetAddr);

    put(CLEAR_COLOR_RGB(0, 0, 0));
    put(CLEAR(1, 1, 1));
    put(VERTEX_FORMAT(0));

    bindFont(1, sheetAddr, sheetSize);

    // glyph grid: every printable code, one row of cells
    put(COLOR_RGB(255, 255, 255));
    put(SAVE_CONTEXT());
    put(VERTEX_FORMAT(0));
    put(BITMAP_HANDLE(1));
    put(BEGIN(BITMAPS));
    for (int code = 32; code < 127; code++)
    {
        const int gx = 8 + (code - 32) % 24 * 16;
        const int gy = 8 + (code - 32) / 24 * 18;
        put(VERTEX2II(gx, gy, 1, code));
    }
    put(RESTORE_CONTEXT());

    put(COLOR_RGB(0, 255, 0));
    text(8, 130, 1, "Menu Undo Redo More");
    put(COLOR_RGB(255, 255, 0));
    text(8, 160, 1, "Pattern 32 Length 0-9");
    put(COLOR_RGB(255, 0, 0));
    text(8, 190, 1, "IIll0Oo8B&@");

    // direct cell sweep: every code 32..126 as one row via plain VERTEX2II
    put(COLOR_RGB(0, 200, 200));
    put(SAVE_CONTEXT());
    put(VERTEX_FORMAT(0));
    put(BITMAP_HANDLE(1));
    put(BEGIN(BITMAPS));
    for (int code = 32; code < 127; code++)
        put(VERTEX2II(4 + (code - 32) * 7, 220, 1, code));
    put(RESTORE_CONTEXT());
    put(COLOR_RGB(255, 128, 0));
    text(4, 250, 1, "Menu Undo Redo More 32");

    words.push_back(FT_DISPLAY());

    eve.writeBank(0, words.data(), static_cast<uint32_t>(words.size()));
    eve.swap();
    size_t litPixels = 0;
    const uint8_t* fb = eve.fb();
    for (size_t i = 0; i < Eve::kW * Eve::kH; ++i)
        litPixels += fb[i * 4] || fb[i * 4 + 1] || fb[i * 4 + 2];
    if (litPixels <= 1000)
    {
        fprintf(stderr, "renderer self-check failed: only %zu lit pixels\n", litPixels);
        return 2;
    }
    writeBmp(argc > 1 ? argv[1] : "/tmp/eve-test.bmp", eve.fb());
    printf("wrote %s (sheet %u bytes)\n", argc > 1 ? argv[1] : "/tmp/eve-test.bmp", sheetSize);
    return 0;
}
