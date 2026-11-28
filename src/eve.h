// eve.h — FT812/BT81x display-list software renderer for tracker-mini-linux.
// Executes the GPU word stream core composes (core/libs/FT812 DisplayList.cpp
// + FT81x.h encodings) into an 800x480 RGBA framebuffer, plus the live
// coprocessor FIFO paths (CMD_LOADIMAGE jpeg, CMD_GETPROPS, CMD_SNAPSHOT2).
#pragma once

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

class Eve
{
  public:
    static constexpr int kW = 800, kH = 480;
    static constexpr uint32_t kRamGSize = 1024 * 1024 * 4; // 22-bit wrap window (chip adder wraps; bindFonts uses negative sources)
    static constexpr int kBankWords = 2048;

    Eve();
    ~Eve();

    uint8_t* ramG() { return m_ramG; }

    // display-list banks (DisplayDriver)
    void writeBank(uint32_t offsetBytes, const uint32_t* words, uint32_t count);
    void swap(); // render the just-displayed bank

    // coprocessor FIFO (DisplayDriver)
    void fifoBegin();
    void fifoEnd();
    void fifoWord(uint32_t w);
    void fifoString(const char* s, uint32_t len);
    void fifoData(const uint8_t* d, uint32_t len);
    bool getImgProps(uint32_t& addr, uint32_t& width, uint32_t& height);

    // RAM_G uploads; font uploads additionally patch the dword at offset 144
    // with the glyph-sheet address (chip behaviour, see API_Layer::writeFontRAMG)
    void writeFontRamG(const uint8_t* data, uint32_t size, uint32_t address);

    // ROM aliasing (handles 16..31): our synthetic metric blocks alias the
    // smallest embedded sheet.
    // shortcut: sizes approximate the real BT81x ROM fonts (8/12/16/20/24 px);
    // upgrade by extracting the real ROM metric blocks + sheets.
    void noteFontUpload(const uint8_t* data, uint32_t size, uint32_t address);

    const uint8_t* fb() const { return m_fb; }

  private:
    struct BitmapReg
    {
        uint32_t source = 0;
        uint32_t format = 3; // L8
        uint32_t linestride = 0;
        uint32_t height = 0;
        uint32_t width = 0;
        uint32_t filter = 0, wrapx = 0, wrapy = 0;
        int32_t A = 256, B = 0, C = 0, D = 0, E = 256, F = 0; // 16.8, 256 = 1 px
        int32_t tx = 0, ty = 0;
    };

    struct State
    {
        uint8_t rgb[3] = {255, 255, 255};
        uint8_t a = 255;
        uint8_t clearRgb[3] = {};
        uint8_t clearA = 0;
        int srcFn = 2, dstFn = 4; // BLEND_FUNC(SRC_ALPHA, ONE_MINUS_SRC_ALPHA)
        uint8_t colorMask = 0x0F;
        int lineWidth = 1, pointSize = 1;
        int alphaFunc = 7, alphaRef = 255;
        int32_t scissor[4] = {0, 0, kW, kH};
        int vertexFmt = 0; // 0: 15-bit int pair; 2: 1/4-pixel pair
        int handle = 0;
        int cell = 0;
        uint8_t tag = 0;
        bool tagMask = true;
    };

    struct Pixel
    {
        uint8_t r = 0, g = 0, b = 0, a = 0;
    };

    struct Vert
    {
        int32_t x = 0, y = 0;
    };

    void runList(const uint32_t* words, uint32_t count);
    bool execGpu(uint32_t w); // one GPU word; returns false at FT_DISPLAY
    void execFifo();          // byte-stream RAM_CMD parser
    uint32_t rd32(uint32_t& cursor) const;

    void beginPrim(int prim);
    void endPrim();
    void vertexPixel(int32_t xq, int32_t yq, bool ii, int cellArg, int handleArg);
    void drawBitmapAt(int32_t xq, int32_t yq, int cell, const BitmapReg& r);
    Pixel sampleBitmap(const BitmapReg& r, uint32_t cell, int32_t u, int32_t v) const;
    void blendPixel(int x, int y, const Pixel& p);
    void fillRect(int32_t x0, int32_t y0, int32_t x1, int32_t y1, const Pixel& p);
    void drawLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, const Pixel& p);

    void drawText(int32_t x, int32_t y, int handle, uint16_t options, const std::string& s);
    void drawNumber(int32_t x, int32_t y, int handle, uint16_t options, int32_t n);
    void drawGradient(int32_t x0, int32_t y0, uint32_t rgb0, int32_t x1, int32_t y1, uint32_t rgb1);
    void decodePendingImage();
    void snapshotToRamG(uint32_t ptr, int32_t x, int32_t y, uint32_t w, uint32_t h);

    static uint32_t bitsPerPixel(uint32_t format);

    uint8_t* m_ramG = nullptr;
    uint8_t m_fb[kW * kH * 4] = {};
    uint32_t m_bank[2][kBankWords] = {};
    uint32_t m_bankWords[2] = {};
    int m_front = 0;

    static constexpr int kFifoBytes = 16384; // RAM_CMD byte queue (FT812: 4KB; generous)
    uint8_t m_fifo[kFifoBytes] = {};
    uint32_t m_fifoByteLen = 0;
    uint32_t m_fifoCount = 0; // dword counter = the chip's REG_CMD_DL value
    bool m_fifoOpen = false;

    // LOADIMAGE state
    uint8_t* m_imgBuf = nullptr;
    size_t m_imgLen = 0, m_imgCap = 1 << 20;
    uint32_t m_imgPtr = 0;
    bool m_imgPending = false;
    uint32_t m_imgEndAddr = 0, m_imgW = 0, m_imgH = 0;

    State m_st;
    State m_stack[32];
    int m_sp = 0;
    BitmapReg m_h[32];

    int m_prim = -1;
    Vert m_verts[2048];
    int m_vertCount = 0;

    int m_numberBase = 10;

    // embedded sheet registry: upload order == handle-1 (core packs fonts 1..5
    // sequentially; custom SD fonts re-upload in place, same rule).
    struct FontUpload
    {
        const uint8_t* metrics;
        uint32_t size, addr;
    };
    std::vector<FontUpload> m_uploads;
};
