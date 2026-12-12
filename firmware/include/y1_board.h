#pragma once
#include <stdint.h>

// Recovered from the installed v1.0.6 image and official v1.0.7 image.
// These are ESP32 GPIO numbers, not physical package pin numbers.
namespace y1hw {
constexpr int EpdSck = 9;
constexpr int EpdMosi = 16;
constexpr int EpdCs = 21;
constexpr int EpdDc = 14;
constexpr int EpdReset = 13;
constexpr int EpdBusy = 15; // Low while busy, high when ready.
constexpr uint32_t EpdHz = 10000000;
constexpr int SdSck = 39;
constexpr int SdMiso = 40;
constexpr int SdMosi = 38;
constexpr int SdCs = 47;
constexpr char SdMountPath[] = "/sd";
constexpr uint32_t SdHz = 20000000;
constexpr int RtcSda = 7;
constexpr int RtcScl = 6;
constexpr uint8_t RtcAddress = 0x51;
constexpr int PowerHold = 3; // Original firmware drives HIGH to keep power on.
constexpr int BatteryAdc = 10;
constexpr int UsbSenseAdc = 11;
bool readUsbSenseMillivolts(unsigned& millivolts);
// V1.2 PDM footprint: both pins are boot straps; leave untouched outside capture.
constexpr int MicClock = 45;
constexpr int MicData = 46;
constexpr int StatusLedRed = 5;
constexpr int StatusLedGreen = 2;
constexpr int StatusLeds[] = {StatusLedRed, StatusLedGreen, 4}; // Red, green, blue; active low.
constexpr int Keys[] = {17, 18, 43, 44, 42, 41, 8};
constexpr const char* KeyNames[] = {
    "CONFIRM", "BACK", "PREV", "NEXT", "SIDE_UP", "SIDE_DOWN", "POWER"
};
constexpr int KeyCount = sizeof(Keys) / sizeof(Keys[0]);
constexpr int PowerKeyIndex = KeyCount - 1; // Active high; other six active low.
constexpr int Width = 568;
constexpr int Height = 758;
constexpr int LumaFrameBytes = Width * Height;
constexpr int GrayRowBytes = Width / 4;
constexpr int GrayFrameBytes = GrayRowBytes * Height;
// Uploaded .gray files contain two packed frames: grayscale, then black-and-white dither.
constexpr int SystemImageBytes = 2 * GrayFrameBytes;
constexpr int ControllerWidth = 760;
constexpr int ControllerHeight = 568;
constexpr int ControllerRowBytes = ControllerWidth / 4;
}

