// Host entry: boot tracker-ce core, run the X11 Mini UI and host audio output.
#include <atomic>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits.h>
#include <optional>
#include <signal.h>
#include <chrono>
#include <unistd.h>

#include "fs.h"
#include "audio.h"
#include "audio_input.h"
#include "platform.h"
#include "platform_math.h"
#include "SdPaths.h"
#include "Tracker.h"

#include <math.h>

// platforms/imx/config/config.h equivalents
constexpr const char kFirmwareInfoFilePath[] = "/Firmware/_fwinfo";
constexpr const char kTurnOnFilePath[] = "/Firmware/_turnon";
constexpr const char kConfigFilePath[] = "/trackerConfig";

#ifndef BUILD_TAG_STR
#define BUILD_TAG_STR "linux-dev"
#endif

std::atomic<bool> gQuitRequested{false};
std::atomic<bool> gAudioPaused{false};
std::atomic<int> gAudioActive{0};
thread_local bool gIsAudioThread = false;
thread_local unsigned gAudioGateDepth = 0;
static FileSystemLinux* gFs = nullptr;

// ---------------------------------------------------------------- platform impl bits
void PlatformLinux::setPowerMode(bool mode)
{
    if (!mode)
        gQuitRequested = true; // device powers off; host: shut the app down
}

void PlatformLinux::resetMCU()
{
    gQuitRequested = true; // wrapper script relaunches with (new) firmware
}

void PlatformLinux::runBootloader(char* fileName)
{
    FileSystem* fs = getFileSystem();
    if (fs->exists(kFirmwareInfoFilePath))
        fs->remove(kFirmwareInfoFilePath);
    auto [isOpen, fileHandle] = fs->openFile(kFirmwareInfoFilePath, FileSystem::kWriteCreateNew);
    if (isOpen)
    {
        fs->writeFile(fileName, strlen(fileName), fileHandle);
        fs->closeFile(fileHandle);
    }
    // same "start after flash" marker files as on hardware, then "reboot"
    auto [isOpen2, fileHandle2] = fs->openFile(kTurnOnFilePath, FileSystem::kWriteCreateNew);
    if (isOpen2)
    {
        constexpr char kTurnOnFileData[] = "start";
        fs->writeFile(kTurnOnFileData, strlen(kTurnOnFileData), fileHandle2);
        fs->closeFile(fileHandle2);
    }
    resetMCU();
}

void PlatformLinux::setPowerButtonCallback(PowerButtonCallback callback)
{
    powerButtonCallback = callback;
}

bool PlatformLinux::readForceStartUp()
{
    if (getFileSystem()->exists(kTurnOnFilePath))
    {
        getFileSystem()->remove(kTurnOnFilePath);
        return true;
    }
    return false;
}

bool ConfigManagerLinux::readData(int address, void* data, int size)
{
    std::string cfgPath = SdPaths::configFilePath(fileSystem);
    const char* readPath = cfgPath.c_str();
    if (!fileSystem->exists(readPath))
    {
        if (!fileSystem->exists(kConfigFilePath))
            return false;
        readPath = kConfigFilePath;
    }
    auto [isOpen, file] = fileSystem->openFile(readPath);
    if (!isOpen)
        return false;
    fileSystem->seekFile(address, file);
    fileSystem->readFile(data, size, file);
    fileSystem->closeFile(file);
    return true;
}

void ConfigManagerLinux::writeData(int address, void* data, int size)
{
    SdPaths::ensureDir(fileSystem, SdPaths::systemRoot(fileSystem));
    std::string cfgPath = SdPaths::configFilePath(fileSystem);
    auto [isOpen, file] = fileSystem->openFile(cfgPath.c_str(), FileSystem::kWriteOpen);
    if (!isOpen)
        return;
    fileSystem->seekFile(address, file);
    fileSystem->writeFile(data, size, file);
    fileSystem->closeFile(file);
}

// ---------------------------------------------------------------- core extern helpers
// core/config/polyassert.h maps assert() here
void assert_func_play(const char* file, int line)
{
    fprintf(stderr, "ASSERT: %s:%d\n", file, line);
    abort();
}

void _debuglog(const char* msg) { fprintf(stderr, "[fw] %s\n", msg); }

void _debuglogf(const char* format, ...)
{
    fprintf(stderr, "[fw] ");
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fprintf(stderr, "\n");
}

// core/Exporter + interface use these to silence output during export/keys
static std::atomic<bool> gMutedByKey{false};
void muteAudioOutByKey() { gMutedByKey = true; }
void unmuteAudioOutByKey() { gMutedByKey = false; }
uint8_t isAudioOutMuted() { return gMutedByKey.load() ? 1 : 0; }

// Keep UI-side audio edits from racing the host audio worker. Calls originating
// inside the audio worker are already inside the protected callback.
void enableAudioInterrupt()
{
    if (gIsAudioThread || gAudioGateDepth == 0)
        return;
    if (--gAudioGateDepth == 0)
        gAudioPaused = false;
}
void disableAudioInterrupt()
{
    if (gIsAudioThread)
        return;
    if (gAudioGateDepth++ == 0)
    {
        gAudioPaused = true;
        while (gAudioActive.load() != 0)
            usleep(50);
    }
}

// core/effector/mtEffectFlanger.cpp uses SIN_Q15 (platform_math.h). On device
// this forwards to CMSIS arm_sin_q15 (sin over one full turn, q15 phase in/out).
int16_t sin_q15(int16_t value)
{
    const float twoPi = 6.283185307179586f;
    float s = sinf((float)value * twoPi / 32768.0f) * 32767.0f;
    if (s > 32767.0f)
        s = 32767.0f;
    if (s < -32768.0f)
        s = -32768.0f;
    return (int16_t)s;
}

// ---------------------------------------------------------------- present
// Plain X11 (32-bit libX11 is present on this box; lib32-sdl2 is not).
#include <X11/Xlib.h>
#include <X11/XKBlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include <vector>

extern void onButtonPush(uint8_t button);
extern void onButtonRelease(uint8_t button);
extern void onButtonHold(uint8_t button);

struct TrkWindow
{
    Display* dpy = nullptr;
    ::Window xwin = 0;
    GC gc = 0;
    XImage* img = nullptr;
    Atom wmDelete = 0;
    bool ok = false;

    TrkWindow()
    {
        dpy = XOpenDisplay(nullptr);
        if (dpy == nullptr)
            return;
        const int screen = DefaultScreen(dpy);
        xwin = XCreateSimpleWindow(dpy, RootWindow(dpy, screen), 0, 0, Eve::kW, Eve::kH, 0,
                                  BlackPixel(dpy, screen), BlackPixel(dpy, screen));
        XSelectInput(dpy, xwin, ExposureMask | KeyPressMask | KeyReleaseMask | StructureNotifyMask);
        Bool detectable = False;
        XkbSetDetectableAutoRepeat(dpy, True, &detectable);
        XStoreName(dpy, xwin, "Tracker Mini (linux)");
        wmDelete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
        XSetWMProtocols(dpy, xwin, &wmDelete, 1);
        gc = XCreateGC(dpy, xwin, 0, nullptr);
        img = XCreateImage(dpy, DefaultVisual(dpy, screen), DefaultDepth(dpy, screen), ZPixmap,
                           0, nullptr, Eve::kW, Eve::kH, 32, 0);
        if (img != nullptr)
            img->data = static_cast<char*>(calloc(Eve::kW * Eve::kH, 4)); // freed by XDestroyImage
        ok = img != nullptr && img->data != nullptr;
        XMapWindow(dpy, xwin);
        XSync(dpy, False);
        XSetInputFocus(dpy, xwin, RevertToParent, CurrentTime);
    }
    void present(const uint8_t* rgba)
    {
        if (!ok)
            return;
        // copy RGBA -> X_BGRA32 with a swap of r/b
        uint32_t* dst = reinterpret_cast<uint32_t*>(img->data);
        for (int y = 0; y < Eve::kH; y++)
            for (int x = 0; x < Eve::kW; x++)
            {
                const uint8_t* p = &rgba[(y * Eve::kW + x) * 4];
                dst[y * Eve::kW + x] = (p[2] << 16) | (p[1] << 8) | p[0];
            }
        XPutImage(dpy, xwin, gc, img, 0, 0, 0, 0, Eve::kW, Eve::kH);
        XFlush(dpy);
    }
    bool pollEvents(void (*onKey)(unsigned int, KeySym, bool))
    {
        if (!ok)
            return false;
        while (XPending(dpy))
        {
            XEvent e;
            XNextEvent(dpy, &e);
            if (e.type == ClientMessage &&
                static_cast<Atom>(e.xclient.data.l[0]) == wmDelete)
            {
                return true;
            }
            if (e.type == KeyPress || e.type == KeyRelease)
            {
                const bool down = e.type == KeyPress;
                const KeySym key = XLookupKeysym(&e.xkey, 0);
                if (down && key == XK_q && (e.xkey.state & ControlMask))
                    return true;
                onKey(e.xkey.keycode, key, down);
            }
        }
        return false;
    }
};

namespace
{
std::optional<uint8_t> buttonForKey(KeySym key)
{
    switch (key)
    {
        case XK_1: return 0;
        case XK_2: return 1;
        case XK_3: return 2;
        case XK_4: return 3;
        case XK_5: return 4;
        case XK_6: return 5;
        case XK_7: return 6;
        case XK_8: return 7;
        case XK_F5: return 8;  // Params
        case XK_F6: return 9;  // Performance
        case XK_F7: return 10; // File
        case XK_F8: return 11; // Config
        case XK_F9: return 12; // Master
        case XK_F1: return 35;
        case XK_F2: return 36;
        case XK_F3: return 37;
        case XK_F4: return 38;
        case XK_space: return 23; // Play
        case XK_r: case XK_R: return 28;
        case XK_c: case XK_C: return 24;
        case XK_i: case XK_I: return 25;
        case XK_BackSpace: case XK_Delete: return 27;
        case XK_Up: return 26;
        case XK_Left: return 30;
        case XK_Down: return 31;
        case XK_Right: return 32;
        case XK_Return: case XK_KP_Enter: return 33;
        case XK_Escape: case XK_Tab: return 34;
        case XK_Shift_L: case XK_Shift_R: return 29;
        case XK_bracketright: case XK_braceright: return 39; // +10
        case XK_equal: case XK_plus: return 40;               // +1
        case XK_minus: case XK_underscore: return 41;         // -1
        case XK_bracketleft: case XK_braceleft: return 42;    // -10
        case XK_F: case XK_f: return 16; // Sample Rec
        case XK_G: case XK_g: return 17; // Song
        case XK_N: case XK_n: return 18; // Note
        case XK_M: case XK_m: return 19; // Instrument
        case XK_V: case XK_v: return 20; // Volume
        case XK_B: case XK_b: return 21; // FX
        case XK_P: case XK_p: return 22; // Pattern
        case XK_Q: case XK_q: return 13; // Sample Load
        case XK_W: case XK_w: return 14; // Sample Play
        case XK_E: case XK_e: return 15; // Sample Edit
        default: return std::nullopt;
    }
}

std::array<bool, 256> keyDown{};
std::array<uint8_t, 256> keyButton{};
std::array<uint8_t, 64> buttonDownCount{};
SwitchGroupLinux* activeButtons = nullptr;
PlatformLinux* activePlatform = nullptr;

void onKeyEvent(unsigned int keycode, KeySym key, bool down)
{
    if (keycode >= keyDown.size() || activeButtons == nullptr)
        return;
    if (key == XK_F12) // device power button (Shift+F12 = screenshot, like hardware)
    {
        if (activePlatform->powerButtonCallback != nullptr)
            activePlatform->powerButtonCallback(down ? 1 : 0);
        return;
    }
    if (down)
    {
        if (keyDown[keycode])
        {
            activeButtons->dispatch(SwitchGroup::kHold, keyButton[keycode]);
            return;
        }
        const auto button = buttonForKey(key);
        if (!button)
            return;
        keyDown[keycode] = true;
        keyButton[keycode] = *button;
        if (buttonDownCount[*button]++ == 0)
        {
            activeButtons->setButtonPressed(*button, true);
            activeButtons->dispatch(SwitchGroup::kPress, *button);
        }
        return;
    }
    if (keyDown[keycode])
    {
        const uint8_t button = keyButton[keycode];
        keyDown[keycode] = false;
        if (--buttonDownCount[button] == 0)
        {
            activeButtons->setButtonPressed(button, false);
            activeButtons->dispatch(SwitchGroup::kRelease, button);
        }
    }
}
} // namespace

static void writeBmp(const char* path, const uint8_t* rgba)
{
    FILE* f = fopen(path, "wb");
    if (f == nullptr)
        return;
    const int rowBytes = Eve::kW * 3;
    const uint32_t imgSize = static_cast<uint32_t>(rowBytes) * Eve::kH;
    const uint8_t header[54] = {
        'B', 'M',
        54 + (imgSize & 0xFF), (imgSize >> 8) & 0xFF, (imgSize >> 16) & 0xFF, (imgSize >> 24) & 0xFF,
        0, 0, 0, 0, 54, 0, 0, 0,
        40, 0, 0, 0,
        Eve::kW & 0xFF, (Eve::kW >> 8) & 0xFF, 0, 0,
        Eve::kH & 0xFF, (Eve::kH >> 8) & 0xFF, 0, 0,
        1, 0, 24, 0,
    };
    fwrite(header, 1, sizeof(header), f);
    std::vector<uint8_t> row(rowBytes);
    for (int y = Eve::kH - 1; y >= 0; y--)
    {
        for (int x = 0; x < Eve::kW; x++)
        {
            const uint8_t* p = &rgba[(y * Eve::kW + x) * 4];
            row[x * 3 + 2] = p[0];
            row[x * 3 + 1] = p[1];
            row[x * 3 + 0] = p[2];
        }
        fwrite(row.data(), 1, rowBytes, f);
    }
    fclose(f);
}

// ---------------------------------------------------------------- main
int main(int argc, char** argv)
{
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);

    const char* sdArg = argc > 1 ? argv[1] : "SD";
    char sdAbs[PATH_MAX];
    if (realpath(sdArg, sdAbs) == nullptr)
    {
        fprintf(stderr, "SD folder not found: %s\n", sdArg);
        return 1;
    }

    gFs = new FileSystemLinux(std::string(sdAbs));
    static PlatformLinux platform(gFs);
    platform.systemInfo.buildId = BUILD_TAG_STR;

    Tracker* trackerInstance = Tracker::getInstance();

    platform.buttons.setActionCallback(SwitchGroup::kPress, onButtonPush);
    platform.buttons.setActionCallback(SwitchGroup::kRelease, onButtonRelease);
    platform.buttons.setActionCallback(SwitchGroup::kHold, onButtonHold);

    if (auto startDisplay = trackerInstance->getStartDisplayFunc())
        startDisplay(&platform);
    trackerInstance->init(&platform);

    // Prime like the device's first audio ISR (Profiler divides by block count
    // that the title bar reads before the audio thread exists in Phase 0).
    static int16_t primeLeft[128]{};
    static int16_t primeRight[128]{};
    trackerInstance->updateAudioBuffers(primeLeft, primeRight, 128);

    HostAudio audio(trackerInstance);
    if (!audio.start())
        fprintf(stderr, "[audio] output disabled; install/configure aplay for playback\n");

    HostAudioInput audioInput(trackerInstance);
    if (!audioInput.start())
        fprintf(stderr, "[audio_in] input disabled; install/configure arecord for capture\n");

    printf("[linux] boot reached update loop\n");

    const int ticks = argc > 2 ? atoi(argv[2]) : 0;
    const char* shotPath = argc > 3 ? argv[3] : nullptr;

    TrkWindow win;
    activeButtons = &platform.buttons;
    activePlatform = &platform;
    for (int i = 0; ticks == 0 || i < ticks; ++i)
    {
        trackerInstance->update();
        gFs->update();
        win.present(platform.display.eve.fb());
        if (win.pollEvents(onKeyEvent) || gQuitRequested)
        {
            printf("[linux] quit after %d ticks\n", i + 1);
            break;
        }
        usleep(1000);
    }

    audio.stop();
    audioInput.stop();

    if (shotPath != nullptr)
    {
        writeBmp(shotPath, platform.display.eve.fb());
        printf("[linux] screenshot: %s\n", shotPath);
    }
    if (ticks != 0)
        printf("[linux] OK: %d update ticks completed\n", ticks);
    return 0;
}
