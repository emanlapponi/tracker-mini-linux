// eve.cpp — see eve.h. Word bitfields taken from core/libs/FT812/FT81x.h;
// expansion semantics (text/number/gradient/setbitmap) replicate
// core/libs/FT812/DisplayList.cpp, which is core's own verified model of the
// chip coprocessor. Transform coefficients are 16.8 fixed point (256 = 1 px):
// gradient's `dx*65536/len²` maps a line to ramp u=256 and rotate270's
// `-256/+255` map to ∓1 px — both only work out in that scale.
#include "eve.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "FT81x.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#include "3rdparty/stb_image.h"

namespace
{
// (w >> 24) & 0x3F opcodes — values read off the FT81x.h macros
enum Opcode : uint32_t
{
    OP_DISPLAY = 0,
    OP_BITMAP_SOURCE = 1,
    OP_CLEAR_COLOR_RGB = 2,
    OP_TAG = 3,
    OP_COLOR_RGB = 4,
    OP_BITMAP_HANDLE = 5,
    OP_CELL = 6,
    OP_BITMAP_LAYOUT = 7,
    OP_BITMAP_SIZE = 8,
    OP_ALPHA_FUNC = 9,
    OP_STENCIL_FUNC = 10,
    OP_BLEND_FUNC = 11,
    OP_STENCIL_OP = 12,
    OP_POINT_SIZE = 13,
    OP_LINE_WIDTH = 14,
    OP_CLEAR_COLOR_A = 15,
    OP_COLOR_A = 16,
    OP_CLEAR_STENCIL = 17,
    OP_CLEAR_TAG = 18,
    OP_STENCIL_MASK = 19,
    OP_TAG_MASK = 20,
    OP_TRANSFORM_A = 21,
    OP_TRANSFORM_B = 22,
    OP_TRANSFORM_C = 23,
    OP_TRANSFORM_D = 24,
    OP_TRANSFORM_E = 25,
    OP_TRANSFORM_F = 26,
    OP_SCISSOR_XY = 27,
    OP_SCISSOR_SIZE = 28,
    OP_CALL = 29,
    OP_JUMP = 30,
    OP_BEGIN = 31,
    OP_COLOR_MASK = 32,
    OP_END = 33,
    OP_SAVE_CONTEXT = 34,
    OP_RESTORE_CONTEXT = 35,
    OP_RETURN = 36,
    OP_MACRO = 37,
    OP_CLEAR = 38,
    OP_VERTEX_FORMAT = 39,
    OP_BITMAP_LAYOUT_H = 40,
    OP_BITMAP_SIZE_H = 41,
    OP_PALETTE_SOURCE = 42,
    OP_VERTEX_TRANSLATE_X = 43,
    OP_VERTEX_TRANSLATE_Y = 44,
};

enum Formats : uint32_t
{
    FMT_ARGB1555 = 0,
    FMT_L1 = 1,
    FMT_L4 = 2,
    FMT_L8 = 3,
    FMT_RGB332 = 4,
    FMT_ARGB2 = 5,
    FMT_ARGB4 = 6,
    FMT_RGB565 = 7,
};

int16_t coord15(uint32_t v) { return static_cast<int16_t>(v & 0x7FFFu); }

int32_t signExt17(uint32_t v)
{
    v &= 0x1FFFF;
    if (v & 0x10000)
        v -= 0x20000;
    return static_cast<int32_t>(v);
}

int32_t signExt24(uint32_t v)
{
    v &= 0xFFFFFF;
    if (v & 0x800000)
        v -= 0x1000000;
    return static_cast<int32_t>(v);
}

uint32_t metricU32(const uint8_t* b, int o)
{
    return b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (static_cast<uint32_t>(b[o + 3]) << 24);
}
} // namespace

Eve::Eve()
{
    m_ramG = new uint8_t[kRamGSize]();
    m_imgBuf = new uint8_t[1 << 20];
    // BT81x ROM ramp bitmap (BITMAP_SOURCE 0x200065, LAYOUT L8 ls=512 h=1):
    // the line starts sampling at u=128, so the ascending part lives at
    // 128..383 and is clamped outside (DisplayList::gradient c-offset proves the
    // 128 phase; ends saturated to match the chip's border handling).
    for (int i = 0; i < 128; i++)
        m_ramG[0x200065 + i] = 0;
    for (int i = 0; i < 256; i++)
        m_ramG[0x200065 + 128 + i] = static_cast<uint8_t>(i);
    for (int i = 384; i < 512; i++)
        m_ramG[0x200065 + i] = 255;
}

Eve::~Eve()
{
    delete[] m_ramG;
    delete[] m_imgBuf;
}

// ------------------------------------------------------------------ banks & FIFO
void Eve::writeBank(uint32_t offsetBytes, const uint32_t* words, uint32_t count)
{
    const int back = m_front ^ 1;
    if (offsetBytes / 4 + count > kBankWords)
        return;
    memcpy(&m_bank[back][offsetBytes / 4], words, count * 4);
    m_bankWords[back] = std::max(m_bankWords[back], offsetBytes / 4 + count);
}

void Eve::swap()
{
    m_front ^= 1;
    runList(m_bank[m_front], m_bankWords[m_front]);
}

void Eve::fifoBegin()
{
    m_fifoLen = 0;
    m_fifoOpen = true;
}

void Eve::fifoWord(uint32_t w)
{
    if (m_fifoLen < kFifoWords)
        m_fifo[m_fifoLen++] = w;
}

void Eve::fifoString(const char* s, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++)
        fifoWord(static_cast<uint8_t>(s[i]));
    fifoWord(0);
}

void Eve::fifoData(const uint8_t* d, uint32_t len)
{
    if (m_imgPending)
    {
        // streamed LOADIMAGE payload (arrives outside the co-pro list)
        const size_t n = std::min<size_t>(len, m_imgCap - m_imgLen);
        memcpy(&m_imgBuf[m_imgLen], d, n);
        m_imgLen += n;
        return;
    }
    for (uint32_t i = 0; i + 3 < len; i += 4)
        fifoWord(d[i] | (d[i + 1] << 8) | (d[i + 2] << 16) |
                 (static_cast<uint32_t>(d[i + 3]) << 24));
}

void Eve::fifoEnd()
{
    m_fifoOpen = false;
    runList(m_fifo, m_fifoLen);
}

bool Eve::getImgProps(uint32_t& addr, uint32_t& width, uint32_t& height)
{
    addr = m_imgEndAddr;
    width = m_imgW;
    height = m_imgH;
    return true;
}

// ------------------------------------------------------------------ RAM_G + fonts
void Eve::writeFontRamG(const uint8_t* data, uint32_t size, uint32_t address)
{
    if (address >= kRamGSize)
        return;
    const uint32_t n = std::min<uint32_t>(size, kRamGSize - address);
    memcpy(&m_ramG[address], data, n);
    if (n >= 148)
    {
        // chip fix-up: the sheet's dword @144 points at its own glyph cells
        const uint32_t src = address + 148;
        uint8_t* b = &m_ramG[address + 144];
        b[0] = src;
        b[1] = src >> 8;
        b[2] = src >> 16;
        b[3] = src >> 24;
    }
    noteFontUpload(&m_ramG[address], n, address);
}

void Eve::noteFontUpload(const uint8_t* data, uint32_t size, uint32_t address)
{
    if (size < 148)
        return;

    // registry: upload order == handle-1 (fonts[i].handle = i+1 in loadFont)
    for (size_t k = 0; k < m_uploads.size(); k++)
        if (m_uploads[k].addr == address)
            m_uploads[k] = {data, size, address};
    if (m_uploads.size() < 5)
        m_uploads.push_back({data, size, address});

    // alias ROM handles 16..31 onto the smallest-height embedded sheet
    const FontUpload* best = nullptr;
    uint32_t bestH = 0xFFFFFFFF;
    for (const auto& u : m_uploads)
    {
        const uint32_t h = metricU32(u.metrics, 140);
        if (h <= bestH)
        {
            bestH = h;
            best = &u;
        }
    }
    if (best == nullptr)
        return;
    constexpr uint32_t kTableAddr = 0x2FF000;
    for (int handle = 16; handle <= 31; handle++)
    {
        uint8_t* block = &m_ramG[kTableAddr + (handle - 16) * 148];
        memcpy(block, best->metrics, 148);
        const uint32_t src = best->addr + 148;
        block[144] = src;
        block[145] = src >> 8;
        block[146] = src >> 16;
        block[147] = src >> 24;
    }
    uint8_t* ptr = &m_ramG[0x2FFFFC];
    ptr[0] = static_cast<uint8_t>(kTableAddr);
    ptr[1] = static_cast<uint8_t>(kTableAddr >> 8);
    ptr[2] = static_cast<uint8_t>(kTableAddr >> 16);
    ptr[3] = static_cast<uint8_t>(kTableAddr >> 24);
}

// ------------------------------------------------------------------ execution
void Eve::runList(const uint32_t* words, uint32_t count)
{
    uint32_t i = 0;
    while (i < count)
    {
        const uint32_t before = i;
        execWord(words, i, count);
        if (i <= before)
            i = before + 1;
    }
}

void Eve::execWord(const uint32_t* p, uint32_t& i, uint32_t n)
{
    const uint32_t w = p[i];
    const auto take = [&](uint32_t k) -> uint32_t { return (i + k < n) ? p[i + k] : 0u; };

    // ---- coprocessor commands (FIFO stream only) ----
    if (w == CMD_TEXT)
    {
        const int32_t x = coord15(take(1));
        const int32_t y = coord15(take(2));
        const int16_t font = static_cast<int16_t>(take(3));
        const uint16_t options = static_cast<uint16_t>(take(4));
        i += 5;
        std::string str;
        while (i < n)
        {
            const char c = static_cast<char>(p[i++]);
            if (c == '\0')
                break;
            str.push_back(c);
        }
        while (((i - 5) & 3) && i < n)
            i++; // pad to dword
        drawText(x, y, font & 31, options, str);
        return;
    }
    if (w == CMD_NUMBER)
    {
        const int32_t x = coord15(take(1));
        const int32_t y = coord15(take(2));
        const int16_t font = static_cast<int16_t>(take(3));
        const uint16_t options = static_cast<uint16_t>(take(4));
        const int32_t value = static_cast<int32_t>(take(5));
        i += 6;
        drawNumber(x, y, font & 31, options, value);
        return;
    }
    if (w == CMD_GRADIENT)
    {
        const int32_t x0 = coord15(take(1));
        const int32_t y0 = coord15(take(2));
        const uint32_t rgb0 = take(3);
        const int32_t x1 = coord15(take(4));
        const int32_t y1 = coord15(take(5));
        const uint32_t rgb1 = take(6);
        i += 7;
        drawGradient(x0, y0, rgb0, x1, y1, rgb1);
        return;
    }
    if (w == CMD_SETBITMAP)
    {
        BitmapReg& r = m_h[m_st.handle];
        r.source = take(1);
        r.format = take(2) & 31;
        r.width = take(3);
        r.height = take(4);
        r.linestride = (r.width * bitsPerPixel(r.format) + 7) / 8;
        i += 5;
        return;
    }
    if (w == CMD_SETBASE)
    {
        m_numberBase = std::clamp<int>(static_cast<int>(take(1)), 2, 16);
        i += 2;
        return;
    }
    if (w == CMD_LOADIMAGE)
    {
        m_imgPtr = take(1);
        i += 3; // ptr + options
        m_imgLen = 0;
        m_imgPending = true; // jpeg bytes stream in via fifoData()
        return;
    }
    if (w == CMD_GETPROPS)
    {
        i += 4; // three result slots (dummy args on the core side)
        decodePendingImage();
        return;
    }
    if (w == CMD_SNAPSHOT2)
    {
        const uint32_t ptr = take(1);
        i += 5; // ptr, format, w, h
        snapshotToRamG(ptr, kW, kH);
        return;
    }
    if (w == CMD_MEMSET)
    {
        const uint32_t ptr = take(1);
        const uint32_t val = take(2);
        const uint32_t num = take(3);
        i += 4;
        if (ptr < kRamGSize)
            memset(&m_ramG[ptr], val & 0xFF, std::min<size_t>(num, kRamGSize - ptr));
        return;
    }
    if (w == CMD_MEMCPY)
    {
        const uint32_t dst = take(1);
        const uint32_t src = take(2);
        const uint32_t num = take(3);
        i += 4;
        if (dst < kRamGSize && src < kRamGSize)
            memcpy(&m_ramG[dst], &m_ramG[src],
                   std::min<size_t>(num, kRamGSize - std::max(dst, src)));
        return;
    }
    if (w == CMD_MEMZERO)
    {
        const uint32_t ptr = take(1);
        const uint32_t num = take(2);
        i += 3;
        if (ptr < kRamGSize)
            memset(&m_ramG[ptr], 0, std::min<size_t>(num, kRamGSize - ptr));
        return;
    }
    if (w == CMD_DLSTART || w == CMD_SWAP || w == CMD_EXECUTE || w == CMD_SYNC ||
        w == CMD_INTERRUPT)
    {
        i++;
        return;
    }

    // ---- GPU words ----
    const uint32_t hi = w >> 30;
    if (hi == 1) // VERTEX2F: two packed 15-bit fields; VERTEX_FORMAT(f) gives f
                 // fraction bits (FMT0 = integer px, FMT2 = 1/4 px as the
                 // glyph expansion writes). Normalize to 1/4 px units.
    {
        int32_t x = coord15(w >> 15);
        int32_t y = coord15(w);
        const int f = m_st.vertexFmt;
        if (f <= 2)
        {
            x <<= (2 - f);
            y <<= (2 - f);
        }
        else
        {
            x >>= (f - 2);
            y >>= (f - 2);
        }
        vertexPixel(x, y, false, m_st.cell, m_st.handle);
        i++;
        return;
    }
    if (hi == 2) // VERTEX2II(x, y, handle, cell)
    {
        vertexPixel(((w >> 21) & 511) * 4, ((w >> 12) & 511) * 4, true, w & 127,
                    (w >> 7) & 31);
        i++;
        return;
    }

    switch ((w >> 24) & 0x3F)
    {
        case OP_DISPLAY: // FT_DISPLAY (word 0): end of list; anything after it in
                         // the bank is stale from a previous, longer frame
            i = n;
            break;
        case OP_BITMAP_SOURCE:
            m_h[m_st.handle].source = w & 0x3FFFFF;
            i++;
            break;
        case OP_CLEAR_COLOR_RGB:
            m_st.clearRgb[0] = (w >> 16) & 0xFF;
            m_st.clearRgb[1] = (w >> 8) & 0xFF;
            m_st.clearRgb[2] = w & 0xFF;
            i++;
            break;
        case OP_TAG:
            m_st.tag = w & 0xFF;
            i++;
            break;
        case OP_COLOR_RGB:
            m_st.rgb[0] = (w >> 16) & 0xFF;
            m_st.rgb[1] = (w >> 8) & 0xFF;
            m_st.rgb[2] = w & 0xFF;
            i++;
            break;
        case OP_BITMAP_HANDLE:
            m_st.handle = w & 31;
            i++;
            break;
        case OP_CELL:
            m_st.cell = w & 127;
            i++;
            break;
        case OP_BITMAP_LAYOUT:
            m_h[m_st.handle].format = (w >> 19) & 31;
            m_h[m_st.handle].linestride =
                (m_h[m_st.handle].linestride & ~0x3FFu) | ((w >> 9) & 0x3FF);
            m_h[m_st.handle].height = (m_h[m_st.handle].height & ~0x1FFu) | (w & 0x1FF);
            i++;
            break;
        case OP_BITMAP_SIZE:
            m_h[m_st.handle].filter = (w >> 20) & 1;
            m_h[m_st.handle].wrapx = (w >> 19) & 1;
            m_h[m_st.handle].wrapy = (w >> 18) & 1;
            m_h[m_st.handle].width = (m_h[m_st.handle].width & ~0x1FFu) | ((w >> 9) & 0x1FF);
            m_h[m_st.handle].height = (m_h[m_st.handle].height & ~0x1FFu) | (w & 0x1FF);
            i++;
            break;
        case OP_ALPHA_FUNC:
            m_st.alphaFunc = (w >> 8) & 7;
            m_st.alphaRef = w & 255;
            i++;
            break;
        case OP_BLEND_FUNC:
            m_st.srcFn = (w >> 3) & 7;
            m_st.dstFn = w & 7;
            i++;
            break;
        case OP_POINT_SIZE:
            m_st.pointSize = w & 0xFFF;
            i++;
            break;
        case OP_LINE_WIDTH:
            m_st.lineWidth = w & 0xFFF;
            i++;
            break;
        case OP_CLEAR_COLOR_A:
            m_st.clearA = w & 0xFF;
            i++;
            break;
        case OP_COLOR_A:
            m_st.a = w & 0xFF;
            i++;
            break;
        case OP_TAG_MASK:
            m_st.tagMask = w & 1;
            i++;
            break;
        case OP_TRANSFORM_A:
            m_h[m_st.handle].A = signExt17(w);
            i++;
            break;
        case OP_TRANSFORM_B:
            m_h[m_st.handle].B = signExt17(w);
            i++;
            break;
        case OP_TRANSFORM_C:
            m_h[m_st.handle].C = signExt24(w);
            i++;
            break;
        case OP_TRANSFORM_D:
            m_h[m_st.handle].D = signExt17(w);
            i++;
            break;
        case OP_TRANSFORM_E:
            m_h[m_st.handle].E = signExt17(w);
            i++;
            break;
        case OP_TRANSFORM_F:
            m_h[m_st.handle].F = signExt24(w);
            i++;
            break;
        case OP_SCISSOR_XY:
            m_st.scissor[0] = (w >> 11) & 0x7FF;
            m_st.scissor[1] = w & 0x7FF;
            i++;
            break;
        case OP_SCISSOR_SIZE:
            m_st.scissor[2] = (w >> 12) & 0xFFF;
            m_st.scissor[3] = w & 0xFFF;
            i++;
            break;
        case OP_BEGIN:
            beginPrim(w & 15);
            i++;
            break;
        case OP_COLOR_MASK:
            m_st.colorMask = w & 0xF;
            i++;
            break;
        case OP_END:
            endPrim();
            i++;
            break;
        case OP_SAVE_CONTEXT:
            if (m_sp < 32)
                m_stack[m_sp++] = m_st;
            i++;
            break;
        case OP_RESTORE_CONTEXT:
            if (m_sp > 0)
                m_st = m_stack[--m_sp];
            i++;
            break;
        case OP_CLEAR:
            if (w & 4)
            {
                for (int y = 0; y < kH; y++)
                {
                    uint8_t* row = &m_fb[(y * kW) * 4];
                    for (int x = 0; x < kW; x++)
                    {
                        row[x * 4 + 0] = m_st.clearRgb[0];
                        row[x * 4 + 1] = m_st.clearRgb[1];
                        row[x * 4 + 2] = m_st.clearRgb[2];
                        row[x * 4 + 3] = m_st.clearA;
                    }
                }
            }
            i++;
            break;
        case OP_VERTEX_FORMAT:
            m_st.vertexFmt = w & 7;
            i++;
            break;
        case OP_BITMAP_LAYOUT_H:
            m_h[m_st.handle].linestride =
                (m_h[m_st.handle].linestride & 0x3FF) | (((w >> 2) & 3) << 10);
            m_h[m_st.handle].height =
                (m_h[m_st.handle].height & 0x1FF) | ((w & 3) << 9);
            i++;
            break;
        case OP_BITMAP_SIZE_H:
            m_h[m_st.handle].width =
                (m_h[m_st.handle].width & 0x1FF) | (((w >> 2) & 3) << 9);
            m_h[m_st.handle].height =
                (m_h[m_st.handle].height & 0x1FF) | ((w & 3) << 9);
            i++;
            break;
        case OP_VERTEX_TRANSLATE_X:
            m_h[m_st.handle].tx = signExt17(w);
            i++;
            break;
        case OP_VERTEX_TRANSLATE_Y:
            m_h[m_st.handle].ty = signExt17(w);
            i++;
            break;
        case OP_PALETTE_SOURCE:
        case OP_STENCIL_FUNC:
        case OP_STENCIL_OP:
        case OP_STENCIL_MASK:
        case OP_CLEAR_STENCIL:
        case OP_CLEAR_TAG:
        case OP_CALL:
        case OP_JUMP:
        case OP_RETURN:
        case OP_MACRO:
            i++; // not emitted by core (verified against the planning-time grep)
            break;
        default:
            i++;
            break;
    }
}

uint32_t Eve::bitsPerPixel(uint32_t format)
{
    switch (format)
    {
        case FMT_ARGB1555:
        case FMT_ARGB4:
        case FMT_RGB565: return 16;
        case FMT_L1: return 1;
        case FMT_L4: return 4;
        default: return 8; // L8 / RGB332
    }
}

// ------------------------------------------------------------------ rasterizer
void Eve::blendPixel(int x, int y, const Pixel& p)
{
    if (x < m_st.scissor[0] || y < m_st.scissor[1] ||
        x >= m_st.scissor[0] + m_st.scissor[2] || y >= m_st.scissor[1] + m_st.scissor[3] ||
        x < 0 || y < 0 || x >= kW || y >= kH)
        return;

    const int srcA = p.a;
    uint8_t* px = &m_fb[(y * kW + x) * 4];
    switch (m_st.alphaFunc)
    {
        case 0: return; // NEVER
        case 1: if (!(srcA < m_st.alphaRef)) return; break;
        case 2: if (!(srcA <= m_st.alphaRef)) return; break;
        case 3: if (!(srcA > m_st.alphaRef)) return; break;
        case 4: if (!(srcA >= m_st.alphaRef)) return; break;
        case 5: if (!(srcA == m_st.alphaRef)) return; break;
        case 6: if (!(srcA != m_st.alphaRef)) return; break;
        default: break; // ALWAYS
    }

    auto factor = [&](int f) -> int {
        switch (f)
        {
            case 0: return 0; // ZERO
            case 1: return 256; // ONE
            case 2: return srcA; // SRC_ALPHA
            case 3: return px[3]; // DST_ALPHA
            case 4: return 256 - srcA; // ONE_MINUS_SRC_ALPHA
            case 5: return 256 - px[3]; // ONE_MINUS_DST_ALPHA
            default: return 256;
        }
    };
    const int sf = factor(m_st.srcFn), df = factor(m_st.dstFn);

    if (m_st.colorMask & 0xE) // red/green/blue planes
    {
        px[0] = static_cast<uint8_t>((p.r * sf + px[0] * df + 255) >> 8);
        px[1] = static_cast<uint8_t>((p.g * sf + px[1] * df + 255) >> 8);
        px[2] = static_cast<uint8_t>((p.b * sf + px[2] * df + 255) >> 8);
    }
    if (m_st.colorMask & 0x1) // alpha plane
    {
        px[3] = static_cast<uint8_t>((srcA * sf + px[3] * df + 255) >> 8);
    }
}

void Eve::fillRect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, const Pixel& p)
{
    if (x1 < x0)
        std::swap(x0, x1);
    if (y1 < y0)
        std::swap(y0, y1);
    // early scissor reject keeps the chip-shaped double loops off the hot path
    if (x1 < m_st.scissor[0] || y1 < m_st.scissor[1] ||
        x0 >= m_st.scissor[0] + m_st.scissor[2] || y0 >= m_st.scissor[1] + m_st.scissor[3])
        return;
    x0 = std::max(x0, m_st.scissor[0]);
    y0 = std::max(y0, m_st.scissor[1]);
    x1 = std::min(x1, m_st.scissor[0] + m_st.scissor[2] - 1);
    y1 = std::min(y1, m_st.scissor[1] + m_st.scissor[3] - 1);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            blendPixel(x, y, p);
}

void Eve::drawLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, const Pixel& p)
{
    const int w = std::max(1, m_st.lineWidth / 16); // LINE_WIDTH has 4 fraction bits
    const int dx = std::abs(x1 - x0), dy = std::abs(y1 - y0);
    const int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx - dy;
    for (;;)
    {
        if (w == 1)
            blendPixel(x0, y0, p);
        else
            fillRect(x0 - w / 2, y0 - w / 2, x0 + w / 2, y0 + w / 2, p);
        if (x0 == x1 && y0 == y1)
            break;
        const int e2 = 2 * err;
        if (e2 > -dy)
        {
            err -= dy;
            x0 += sx;
        }
        if (e2 < dx)
        {
            err += dx;
            y0 += sy;
        }
    }
}

Eve::Pixel Eve::sampleBitmap(const BitmapReg& r, uint32_t cell, int32_t u, int32_t v) const
{
    const uint32_t ls = r.linestride ? r.linestride : 1;
    const uint32_t cellBytes = ls * (r.height ? r.height : 1);
    // the chip's 22-bit adder wraps; bindFonts relies on that for the
    // negative shifted sources (glyph 17 of the first sheet = addr 148)
    const uint32_t mask = kRamGSize - 1;
    uint32_t addr = (r.source + cell * cellBytes + static_cast<uint32_t>(v) * ls) & mask;

    Pixel out;
    switch (r.format)
    {
        case FMT_L4:
            addr = (addr + (u >> 1)) & (kRamGSize - 1);
            {
                const uint8_t nib = (u & 1) ? (m_ramG[addr] & 0x0F) : (m_ramG[addr] >> 4);
                out = {m_st.rgb[0], m_st.rgb[1], m_st.rgb[2],
                       static_cast<uint8_t>(nib * 17 * m_st.a / 255)};
            }
            return out;
        case FMT_L8:
            addr = (addr + u) & (kRamGSize - 1);
            out = {m_st.rgb[0], m_st.rgb[1], m_st.rgb[2],
                   static_cast<uint8_t>(m_ramG[addr] * m_st.a / 255)};
            return out;
        case FMT_L1:
            addr = (addr + (u >> 3)) & (kRamGSize - 1);
            out = {m_st.rgb[0], m_st.rgb[1], m_st.rgb[2],
                   static_cast<uint8_t>((m_ramG[addr] & (0x80 >> (u & 7))) ? m_st.a : 0)};
            return out;
        case FMT_RGB565:
            addr = (addr + u * 2) & (kRamGSize - 1);
            {
                const uint16_t v16 = m_ramG[addr] | (m_ramG[(addr + 1) & mask] << 8);
                out = {static_cast<uint8_t>(((v16 >> 11) & 31) * 255 / 31),
                       static_cast<uint8_t>(((v16 >> 5) & 63) * 255 / 63),
                       static_cast<uint8_t>((v16 & 31) * 255 / 31), 255};
            }
            return out;
        case FMT_ARGB1555:
            addr = (addr + u * 2) & (kRamGSize - 1);
            {
                const uint16_t v16 = m_ramG[addr] | (m_ramG[(addr + 1) & mask] << 8);
                out = {static_cast<uint8_t>(((v16 >> 10) & 31) * 255 / 31),
                       static_cast<uint8_t>(((v16 >> 5) & 31) * 255 / 31),
                       static_cast<uint8_t>((v16 & 31) * 255 / 31),
                       static_cast<uint8_t>((v16 & 0x8000) ? 255 : 0)};
            }
            return out;
        case FMT_ARGB4:
            addr = (addr + u * 2) & (kRamGSize - 1);
            {
                const uint16_t v16 = m_ramG[addr] | (m_ramG[(addr + 1) & mask] << 8);
                out = {static_cast<uint8_t>(((v16 >> 8) & 15) * 17),
                       static_cast<uint8_t>(((v16 >> 4) & 15) * 17),
                       static_cast<uint8_t>((v16 & 15) * 17),
                       static_cast<uint8_t>(((v16 >> 12) & 15) * 17)};
            }
            return out;
        default:
            out = {m_st.rgb[0], m_st.rgb[1], m_st.rgb[2], m_st.a};
            return out;
    }
}

void Eve::drawBitmapAt(int32_t xq, int32_t yq, int cell, const BitmapReg& r)
{
    // 1/4-pixel destination; sub-pixel phase dropped.
    // shortcut: subpixel bitmap filtering is nearest-neighbour; upgrade if
    // screenshot comparisons show visible aliasing in rotated or fractional UI.
    const int32_t x0 = xq >> 2, y0 = yq >> 2;

    const int32_t w = r.width ? static_cast<int32_t>(r.width) : 1;
    const int32_t h = r.height ? static_cast<int32_t>(r.height) : 1;

    if (r.A == 256 && r.B == 0 && r.C == 0 && r.D == 0 && r.E == 256 && r.F == 0)
    {
        for (int32_t py = 0; py < h; py++)
            for (int32_t px = 0; px < w; px++)
            {
                blendPixel(x0 + px, y0 + py, sampleBitmap(r, cell, px, py));
            }
        return;
    }

    // Non-identity transform: M maps destination px to source coords
    // (u,v) = (A*x + B*y + C, D*x + E*y + F) / 256. Iterate a destination
    // bbox: invertible M -> inverse-mapped src rect; degenerate M
    // (gradient ramp rows: D=E=F=0) -> the band's pre-image is unbounded,
    // scan the scissor instead.
    int32_t bx0, by0, bx1, by1;
    const int64_t det = static_cast<int64_t>(r.A) * r.E - static_cast<int64_t>(r.B) * r.D;
    if (det != 0)
    {
        // solve M*d = s - (C,F) for the 4 src-rect corners
        int32_t cornersX[4], cornersY[4];
        const int32_t su[2] = {0, w}, sv[2] = {0, h};
        int k = 0;
        for (int a = 0; a < 2; a++)
            for (int b = 0; b < 2; b++)
            {
                cornersX[k] =
                    x0 + static_cast<int32_t>((r.E * (su[a] - r.C) - r.B * (sv[b] - r.F)) / det);
                cornersY[k] =
                    y0 + static_cast<int32_t>((-r.D * (su[a] - r.C) + r.A * (sv[b] - r.F)) / det);
                k++;
            }
        bx0 = std::min({cornersX[0], cornersX[1], cornersX[2], cornersX[3]});
        bx1 = std::max({cornersX[0], cornersX[1], cornersX[2], cornersX[3]});
        by0 = std::min({cornersY[0], cornersY[1], cornersY[2], cornersY[3]});
        by1 = std::max({cornersY[0], cornersY[1], cornersY[2], cornersY[3]});
    }
    else
    {
        bx0 = m_st.scissor[0];
        by0 = m_st.scissor[1];
        bx1 = m_st.scissor[0] + m_st.scissor[2] - 1;
        by1 = m_st.scissor[1] + m_st.scissor[3] - 1;
    }
    bx0 = std::max(bx0, m_st.scissor[0]);
    by0 = std::max(by0, m_st.scissor[1]);
    bx1 = std::min(bx1, m_st.scissor[0] + m_st.scissor[2] - 1);
    by1 = std::min(by1, m_st.scissor[1] + m_st.scissor[3] - 1);

    for (int32_t px = bx0; px <= bx1; px++)
    {
        const int32_t lx = px - x0;
        for (int32_t py = by0; py <= by1; py++)
        {
            const int32_t ly = py - y0;
            const int32_t u = (r.A * lx + r.B * ly + r.C) / 256;
            const int32_t v = (r.D * lx + r.E * ly + r.F) / 256;
            if (u < 0 || v < 0 || u >= w || v >= h)
                continue;
            blendPixel(px, py, sampleBitmap(r, cell, u, v));
        }
    }
}

void Eve::vertexPixel(int32_t xq, int32_t yq, bool ii, int cellArg, int handleArg)
{
    if (m_prim == 1) // BITMAPS draws per vertex
    {
        drawBitmapAt(xq, yq, ii ? cellArg : m_st.cell, m_h[handleArg]);
        return;
    }
    if (m_vertCount < 2048)
    {
        m_verts[m_vertCount].x = xq + m_h[handleArg].tx;
        m_verts[m_vertCount].y = yq + m_h[handleArg].ty;
        m_vertCount++;
    }
}

void Eve::beginPrim(int prim)
{
    m_prim = prim;
    m_vertCount = 0;
}

void Eve::endPrim()
{
    const Pixel solid = {m_st.rgb[0], m_st.rgb[1], m_st.rgb[2], m_st.a};
    switch (m_prim)
    {
        case 9: // RECTS: vertex pairs
            for (int k = 0; k + 1 < m_vertCount; k += 2)
                fillRect(m_verts[k].x >> 2, m_verts[k].y >> 2, m_verts[k + 1].x >> 2,
                         m_verts[k + 1].y >> 2, solid);
            break;
        case 3: // LINES
            for (int k = 0; k + 1 < m_vertCount; k += 2)
                drawLine(m_verts[k].x >> 2, m_verts[k].y >> 2, m_verts[k + 1].x >> 2,
                         m_verts[k + 1].y >> 2, solid);
            break;
        case 4: // LINE_STRIP
            for (int k = 0; k + 1 < m_vertCount; k++)
                drawLine(m_verts[k].x >> 2, m_verts[k].y >> 2, m_verts[k + 1].x >> 2,
                         m_verts[k + 1].y >> 2, solid);
            break;
        case 0: // POINTS
        case 2: // FTPOINTS
        {
            const int s = std::max(1, m_st.pointSize / 16);
            for (int k = 0; k < m_vertCount; k++)
                fillRect(m_verts[k].x >> 2, m_verts[k].y >> 2,
                         (m_verts[k].x >> 2) + s - 1, (m_verts[k].y >> 2) + s - 1, solid);
            break;
        }
        default:
            break;
    }
    m_prim = -1;
    m_vertCount = 0;
}

// ------------------------------------------------------------------ text / gradient
void Eve::drawText(int32_t x, int32_t y, int handle, uint16_t options, const std::string& s)
{
    if (handle < 1 || handle > 31 || m_uploads.empty())
        return;

    const uint8_t* metrics = nullptr;
    if (handle >= 16)
    {
        const uint32_t table = metricU32(m_ramG, 0x2FFFFC);
        metrics = &m_ramG[table + (handle - 16) * 148];
    }
    else if (handle - 1 < static_cast<int>(m_uploads.size()))
    {
        metrics = m_uploads[handle - 1].metrics;
    }
    if (metrics == nullptr)
        return;

    const uint32_t ls = metricU32(metrics, 132);
    const uint32_t cellW = metricU32(metrics, 136);
    const uint32_t cellH = metricU32(metrics, 140);
    const uint32_t cells = metricU32(metrics, 144); // == upload + 148

    int32_t firstCharacter = 0;
    while (!metrics[firstCharacter] && firstCharacter < 127)
        firstCharacter++;

    int32_t width = -1;
    for (unsigned char c : s)
        width += metrics[c & 127];
    if (options & OPT_CENTERX)
        x -= width >> 1;
    if (options & OPT_RIGHTX)
        x -= width;
    if (options & OPT_CENTERY)
        y -= cellH / 2;

    BitmapReg r;
    r.source = cells - firstCharacter * ls * cellH; // as bindFonts shifts it
    r.format = metrics[128] & 31;
    r.linestride = ls;
    r.height = cellH;
    r.width = cellW;

    for (unsigned char c : s)
    {
        drawBitmapAt(x * 4, y * 4, c & 127, r);
        x += metrics[c & 127];
    }
}

void Eve::drawNumber(int32_t x, int32_t y, int handle, uint16_t options, int32_t n)
{
    static const char kDigits[] = "0123456789ABCDEF";
    char buf[34];
    char* end = buf + sizeof(buf);
    char* out = end;
    uint32_t value = static_cast<uint32_t>(n);
    const bool negative = (options & OPT_SIGNED) && n < 0;
    if (negative)
        value = 0u - value;
    const uint32_t base = std::clamp<int>(m_numberBase, 2, 16);
    uint32_t wanted = options & 255;
    if (wanted > 32)
        wanted = 32;
    uint32_t produced = 0;
    do
    {
        *--out = kDigits[value % base];
        value /= base;
        produced++;
    } while (wanted != 0 ? produced < wanted : (value != 0 && produced < 32));
    if (negative)
        *--out = '-';
    drawText(x, y, handle, options, std::string(out, end - out));
}

void Eve::drawGradient(int32_t x0, int32_t y0, uint32_t rgb0, int32_t x1, int32_t y1,
                       uint32_t rgb1)
{
    // same numbers DisplayList::gradient() feeds the chip
    const int32_t dx = x1 - x0, dy = y1 - y0;
    const int32_t len2 = dx * dx + dy * dy;

    const State saved = m_st;
    BitmapReg r;
    r.source = 0x200065;
    r.format = FMT_L8;
    r.linestride = 512;
    r.height = 1;
    r.width = 512;
    if (len2 != 0)
    {
        r.A = dx * 65536 / len2;
        r.B = dy * 65536 / len2;
        const int64_t dot = static_cast<int64_t>(x0) * dx + static_cast<int64_t>(y0) * dy;
        r.C = static_cast<int32_t>((static_cast<int64_t>(0x8000) * len2 - dot * 65536) / len2);
    }
    r.D = r.E = r.F = 0;

    uint32_t low = 0, up = 0, down = 0;
    for (int shift = 24; shift >= 0; shift -= 8)
    {
        const uint32_t v0 = (rgb0 >> shift) & 255;
        const uint32_t v1 = (rgb1 >> shift) & 255;
        low |= (v0 < v1 ? v0 : v1) << shift;
        up |= (v1 > v0 ? v1 - v0 : 0) << shift;
        down |= (v0 > v1 ? v0 - v1 : 0) << shift;
    }

    auto pass = [&](uint32_t rgb, int srcFn, int dstFn, uint8_t mask) {
        m_st.rgb[0] = (rgb >> 16) & 0xFF;
        m_st.rgb[1] = (rgb >> 8) & 0xFF;
        m_st.rgb[2] = rgb & 0xFF;
        m_st.a = 255;
        m_st.srcFn = srcFn;
        m_st.dstFn = dstFn;
        m_st.colorMask = mask;
        drawBitmapAt(0, 0, 0, r);
    };

    pass(low, 1, 0, 0xF); // ONE, ZERO: ramp alpha + min colour everywhere
    if (up)
        pass(up, 3, 1, 0xE); // DST_ALPHA, ONE over colour planes
    if (down)
        pass(down, 5, 1, 0xE); // ONE_MINUS_DST_ALPHA, ONE

    m_st = saved;
}

// ------------------------------------------------------------------ images
void Eve::decodePendingImage()
{
    m_imgPending = false;
    if (m_imgLen == 0)
        return;
    int cw = 0, ch = 0, cn = 0;
    uint8_t* rgb = stbi_load_from_memory(m_imgBuf, static_cast<int>(m_imgLen), &cw, &ch, &cn, 3);
    if (rgb == nullptr)
    {
        stbi_image_free(rgb);
        return;
    }
    if (m_imgPtr + static_cast<size_t>(cw) * ch * 2 <= kRamGSize)
    {
        for (size_t k = 0; k < static_cast<size_t>(cw) * ch; k++)
        {
            const uint8_t* px = &rgb[k * 3];
            const uint16_t v = ((px[0] >> 3) << 11) | ((px[1] >> 2) << 5) | (px[2] >> 3);
            m_ramG[m_imgPtr + k * 2] = v & 0xFF;
            m_ramG[m_imgPtr + k * 2 + 1] = v >> 8;
        }
        m_imgEndAddr = m_imgPtr + static_cast<uint32_t>(cw) * ch * 2;
        m_imgW = static_cast<uint32_t>(cw);
        m_imgH = static_cast<uint32_t>(ch);
    }
    stbi_image_free(rgb);
}

void Eve::snapshotToRamG(uint32_t ptr, uint32_t w, uint32_t h)
{
    if (ptr + static_cast<size_t>(w) * h * 2 > kRamGSize)
        return;
    for (uint32_t y = 0; y < h && y < kH; y++)
    {
        for (uint32_t x = 0; x < w && x < kW; x++)
        {
            const uint8_t* px = &m_fb[(y * kW + x) * 4];
            const uint16_t v = ((px[0] >> 3) << 11) | ((px[1] >> 2) << 5) | (px[2] >> 3);
            m_ramG[ptr + (y * w + x) * 2] = v & 0xFF;
            m_ramG[ptr + (y * w + x) * 2 + 1] = v >> 8;
        }
    }
}
