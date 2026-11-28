// Linux implementations of the tracker-ce `Platform` interfaces (core/include/Platform.h).
// Phase 0: hardware stubs mirroring the real Tracker Mini platform, which stubs
// Radio/Pads/Leds/Encoder out as well (see platforms/imx/source/*Impl.cpp, TRACKER_MINI).
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unistd.h>

#include "Platform.h"
#include "ConfigManager.h"
#include "DisplayDriver.h"
#include "SdPaths.h"

// ---------------------------------------------------------------- Timer
class TimerLinux : public Timer
{
  public:
    uint32_t millis() override { return static_cast<uint32_t>(micros() / 1000u); }
    uint32_t micros() override
    {
        struct timespec ts
        {
            0, 0
        };
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<uint32_t>(ts.tv_sec * 1000000ull + ts.tv_nsec / 1000ull);
    }
    void delay(int ms) override { usleep(static_cast<useconds_t>(ms) * 1000u); }
    uint32_t clockCycles() override { return micros(); }
    uint32_t clockCyclesPerUs() override { return 1; }
};

// ---------------------------------------------------------------- Input
class SwitchGroupLinux : public SwitchGroup
{
  public:
    void setHoldTime(int timeMs) override { holdTimeMs = timeMs; }
    bool isButtonPressed(int buttonIdx) override
    {
        return buttonIdx >= 0 && buttonIdx < 64 && pressed[buttonIdx];
    }
    void setActionCallback(ActionType action, void (*callback)(uint8_t)) override
    {
        if (action >= 0 && action < 3)
            callbacks[action] = callback;
    }
    int holdTimeMs = 0;
    void (*callbacks[3])(uint8_t) = {};
    bool pressed[64] = {};

    void setButtonPressed(uint8_t button, bool down)
    {
        if (button < 64)
            pressed[button] = down;
    }
    void dispatch(ActionType action, uint8_t button)
    {
        if (action >= 0 && action < 3 && callbacks[action] != nullptr)
            callbacks[action](button);
    }
};

class EncoderLinux : public Encoder
{
  public:
    void setAcceleration(int) override {}
    void setResolution(int) override {}
};

class LedsLinux : public Leds
{
  public:
    void setLed(int, bool, int) override {}
};

class RadioLinux : public Radio
{
  public:
    void enableLineInput(bool) override {}
    void enable(bool) override {}
    bool setFrequency(float) override { return false; }
    void setSeekCallback(void (*)()) override {}
    void seek(SeekDirection) override {}
    void updateSeek() override {}
    bool updateRDS() override { return false; }
    float getFrequency() override { return 0.0f; }
    float getBaseFrequency() override { return 0.0f; }
    float getSpacing() override { return 0.0f; }
    bool isinitialized() override { return false; }
    void clearRDS() override {}
    void setRegion(Region) override {}
    bool isRegionChanged() override { return false; }
    char* getStationName() override { return stationName; }
    char stationName[1] = {};
};

class BatteryLinux : public Battery
{
  public:
    void enableMonitoring() override {}
    int getLevel() override { return 100; }
    float getVoltage() override { return 4.0f; }
    bool getCharging() override { return false; } // device reports its real state; never "empty"
    int getTimeTo() override { return 0; }
    bool getState() override { return true; }
    bool isEmpty() override { return false; }
};

// ---------------------------------------------------------------- Audio/codec
class CodecLinux : public Sgtl5000
{
  public:
    void init() override {}
    void setInputType(InputType) override {}
    void setHeadphoneSource(HeadphoneSource) override {}
    void setLineInLevel(int) override {}
    void setMicGain(int) override {}
    void setHeadphoneMuted(bool) override {}
    void setMasterVolume(float) override {}
    void setAutoVolumeEnabled(bool) override {}
    void configureAutoVolume(AutoVolumeParams*) override {}
    void setEnhanceBassEnabled(bool) override {}
    void configureEnhanceBass(EnhanceBassParams*) override {}
    void setEqualizerType(EqualizerType) override {}
    void configureFiveBandEqualizer(float*) override {}
    void enableSurroundSound(bool) override {}
    void configureSurroundSound(SurroundSoundParams*) override {}
    void enableHardwareProcessor(bool) override {}
};

// ---------------------------------------------------------------- USB / MIDI
class UsbAudioLinux : public UsbAudio
{
  public:
    void beginFillData() override {}
    void fillChannelData(void*, int, int) override {}
    void finishFillData() override {}
};

class UartMidiLinux : public UartMidi
{
  public:
    void init() override {}
    void setReceiveActions(MidiReceiveActions* actions) override { receivedActions = actions; }
    void setReceiveNoteOnAction(void (*action)(uint8_t, uint8_t, uint8_t)) override { noteOn = action; }
    bool isReadAvailable() override { return false; }
    void read() override {}
    void sendRealTime(MessageType) override {}
    void sendControlChange(uint8_t, uint8_t, uint8_t) override {}
    void sendProgramChange(uint8_t, uint8_t) override {}
    void sendAfterTouch(uint8_t, uint8_t) override {}
    void sendPolyPressure(uint8_t, uint8_t, uint8_t) override {}
    void sendPitchBend(int, uint8_t) override {}
    void sendNoteOn(uint8_t, uint8_t, uint8_t) override {}
    void sendNoteOff(uint8_t, uint8_t, uint8_t) override {}
    MidiReceiveActions* receivedActions = nullptr;
    void (*noteOn)(uint8_t, uint8_t, uint8_t) = nullptr;
};

class UsbMidiLinux : public UsbMidi
{
  public:
    void setReceiveActions(MidiReceiveActions* actions) override { receivedActions = actions; }
    bool isReadAvailable() override { return false; }
    void read() override {}
    void sendRealTime(MessageType) override {}
    void sendControlChange(uint8_t, uint8_t, uint8_t) override {}
    void sendProgramChange(uint8_t, uint8_t) override {}
    void sendAfterTouch(uint8_t, uint8_t) override {}
    void sendPolyPressure(uint8_t, uint8_t, uint8_t) override {}
    void sendPitchBend(int, uint8_t) override {}
    void sendNoteOn(uint8_t, uint8_t, uint8_t) override {}
    void sendNoteOff(uint8_t, uint8_t, uint8_t) override {}
    MidiReceiveActions* receivedActions = nullptr;
};

class UsbLinux : public Usb
{
  public:
    void init(void) override {}
    void reset(void) override {}
    void update(void) override {}
    void setClassState(ClassType type, bool enable) override { classState[static_cast<int>(type)] = enable; }
    bool getClassState(ClassType type) override { return classState[static_cast<int>(type)]; }
    bool isAttached() override { return false; }
    bool classState[5] = {};
};

// ---------------------------------------------------------------- Misc
class CrcLinux : public CrcCalculator
{
  public:
    uint32_t calculate32bitCrc(const uint8_t*, const uint16_t) override { return 0; } // IMX does the same
};

class ConfigManagerLinux : public ConfigManager
{
  public:
    void init(FileSystem* fs) { fileSystem = fs; }
    bool readData(int address, void* data, int size) override;
    void writeData(int address, void* data, int size) override;
    FileSystem* fileSystem = nullptr;
};

// ---------------------------------------------------------------- Display
// Phase 1: everything routes into the Eve FT812 software renderer (eve.h).
#include "eve.h"

class DisplayLinux : public DisplayDriver
{
  public:
    void setPowerState(bool) override {}
    void setBrightness(int) override {}
    void setRotation(int) override {}

    void getImgProps(uint32_t& addr, uint32_t& width, uint32_t& height) override
    {
        eve.getImgProps(addr, width, height);
    }
    uint32_t getDisplayListOffset() override { return 0; }
    void IncCMDOffset(uint16_t) override {}
    void WriteData32(uint32_t data) override { eve.fifoWord(data); }

    void beginCoProList() override { eve.fifoBegin(); }
    void beginCoProListNoCheck() override { eve.fifoBegin(); }
    void endCoProList() override { eve.fifoEnd(); }
    void awaitCoProEmpty() override {}
    uint8_t isCoProEmpty() override { return 1; }

    void writeDataRAMG(const uint8_t* imgData, uint32_t dataSize, uint32_t destAddress) override
    {
        ramCopy(imgData, dataSize, destAddress, true);
    }
    void writeFontRAMG(const uint8_t* imgData, uint32_t dataSize, uint32_t destAddress) override
    {
        eve.writeFontRamG(imgData, dataSize, destAddress);
    }
    void readDataRAMG(uint8_t* imgData, uint32_t dataSize, uint32_t sourceAddress) override
    {
        ramCopy(imgData, dataSize, sourceAddress, false);
    }
    void readBackDataRAMG(uint8_t* imgData, uint32_t dataSize, uint32_t sourceAddress) override
    {
        readDataRAMG(imgData, dataSize, sourceAddress);
    }
    uint8_t sendString(const char* string, uint32_t length) override
    {
        eve.fifoString(string, length);
        return 0;
    }
    void writeDataToCMD(const uint8_t* imgData, uint32_t totalDataSize) override
    {
        eve.fifoData(imgData, totalDataSize);
    }

    void writeDisplayList(uint32_t offset, const uint32_t* words, uint32_t count) override
    {
        eve.writeBank(offset, words, count);
    }
    void swapDisplayList() override { eve.swap(); }
    bool isDisplayListSwapPending() override { return false; }

    Eve eve;

  private:
    void ramCopy(const uint8_t* side, uint32_t size, uint32_t addr, bool toRamG)
    {
        uint8_t* ram = eve.ramG();
        if (addr >= Eve::kRamGSize)
            return;
        if (static_cast<size_t>(addr) + size > Eve::kRamGSize)
            size = Eve::kRamGSize - addr;
        if (toRamG)
            memcpy(&ram[addr], side, size);
        else
            memcpy(const_cast<uint8_t*>(side), &ram[addr], size);
    }
};

// ---------------------------------------------------------------- Platform root
class PlatformLinux : public Platform
{
  public:
    PlatformLinux(FileSystem* fs) : fileSystem(fs) { configManager.init(fs); }

    void setPowerMode(bool mode) override;
    void resetMCU() override;
    void runBootloader(char* fileName) override;
    void setPowerButtonCallback(PowerButtonCallback) override;
    bool getPowerButtonState() override { return true; } // host launch == held power button (device: TRACKER_MINI autostart gate in Tracker.cpp)
    bool readForceStartUp() override;

    Sgtl5000* getCodecAudio() override { return &codec; }
    Radio* getRadio() override { return &radio; }
    SwitchGroup* getButtons() override { return &buttons; }
    SwitchGroup* getPads() override { return &pads; }
    Leds* getLeds() override { return &leds; }
    Battery* getBattery() override { return &battery; }
    Timer* getTimer() override { return &timer; }
    Encoder* getEncoder() override { return &encoder; }
    DisplayDriver* getDisplayDriver() override { return &display; }
    UsbAudio* getUsbAudio() override { return &usbAudio; }
    UartMidi* getUartMidi() override { return &uartMidi; }
    UsbMidi* getUsbMidi() override { return &usbMidi; }
    ConfigManager* getConfigManager() override { return &configManager; }
    FileSystem* getFileSystem() override { return fileSystem; }
    CrcCalculator* getCrcCalculator() override { return &crc; }
    SystemInfo* getSystemInfo() override { return &systemInfo; }
    Usb* getUsb() override { return &usb; }

    void update() {}

    TimerLinux timer;
    SwitchGroupLinux buttons;
    SwitchGroupLinux pads;
    EncoderLinux encoder;
    LedsLinux leds;
    RadioLinux radio;
    BatteryLinux battery;
    CodecLinux codec;
    UsbAudioLinux usbAudio;
    UartMidiLinux uartMidi;
    UsbMidiLinux usbMidi;
    UsbLinux usb;
    CrcLinux crc;
    ConfigManagerLinux configManager;
    DisplayLinux display;
    SystemInfo systemInfo;
    FileSystem* fileSystem;
    PowerButtonCallback powerButtonCallback = nullptr;
};

extern std::atomic<bool> gQuitRequested;
