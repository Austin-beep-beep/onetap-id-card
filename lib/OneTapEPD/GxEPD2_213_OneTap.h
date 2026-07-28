// GxEPD2_213_OneTap — Onetap Labs "Labs Id" panel driver.
//
// A fork of GxEPD2's GxEPD2_213_GDEY0213B74 (Jean-Marc Zingg, https://github.com/ZinggJM/GxEPD2)
// for the GDEY0213B74 / SSD1680. Forked rather than subclassed because the two
// things we need to change — _Update_Full and _Update_Part — are private and
// non-virtual in the original.
//
// Two changes against upstream, both taken from Good Display's own reference demo
// (A32-GDEY0213B74-2FP-20230616):
//
//  1. BORDER WAVEFORM. The vendor sets 0x3C=0x80 before every PARTIAL update and
//     0x05 for FULL. Upstream writes 0x3C exactly once, in _InitDisplay, as 0x05,
//     and never switches it — which lets the frame edge darken/flash across a run
//     of partial refreshes. We now track and switch it per update type.
//
//  2. SELECTABLE FULL-REFRESH SPEED (setFullMode, runtime):
//       FULL_NORMAL  0x22=0xF7                      ~2.6 s  full OTP waveform,
//                                                           widest temperature range
//       FULL_FAST    0x1A=100C then 0x22=0xD7       ~1.7 s  upstream's behaviour
//       FULL_FAST2   preload LUT at 90C, 0x22=0xC7  ~1.0 s  vendor "Fast refresh 2",
//                                                           not exposed by upstream
//     The fast modes work by writing a fake temperature into register 0x1A so the
//     controller picks a shorter waveform. That is also why they degrade in genuinely
//     cold ambient — FULL_NORMAL is the safe fallback.
//
// Controller : SSD1680 : https://v4.cecdn.yun300.cn/100001_1909185148/SSD1680.pdf

#ifndef _GxEPD2_213_ONETAP_H_
#define _GxEPD2_213_ONETAP_H_

#include <GxEPD2_EPD.h>

class GxEPD2_213_OneTap : public GxEPD2_EPD
{
  public:
    // attributes
    static const uint16_t WIDTH = 128;
    static const uint16_t WIDTH_VISIBLE = 122;
    static const uint16_t HEIGHT = 250;
    static const GxEPD2::Panel panel = GxEPD2::GDEY0213B74;
    static const bool hasColor = false;
    static const bool hasPartialUpdate = true;
    static const bool hasFastPartialUpdate = true;
    static const bool useFastFullUpdate = true; // set false for extended (low) temperature range
    static const uint16_t power_on_time = 100; // ms, e.g. 95000us
    static const uint16_t power_off_time = 150; // ms, e.g. 140000us
    static const uint16_t full_refresh_time = 2600; // ms — worst case (FULL_NORMAL);
                                                    // only a fallback delay when busy < 0
    static const uint16_t partial_refresh_time = 500; // ms, e.g. 457000us
    // Full-refresh waveform speed. Runtime-selectable so it can be A/B'd on the
    // badge (Settings > "Full refresh") without a reflash — important because the
    // fast modes trade cold-temperature contrast for speed.
    enum FullMode : uint8_t { FULL_NORMAL = 0, FULL_FAST = 1, FULL_FAST2 = 2 };
    void setFullMode(FullMode m);
    FullMode getFullMode() const { return _fullMode; }
    // constructor
    GxEPD2_213_OneTap(int16_t cs, int16_t dc, int16_t rst, int16_t busy);
    // methods (virtual)
    //  Support for Bitmaps (Sprites) to Controller Buffer and to Screen
    void clearScreen(uint8_t value = 0xFF); // init controller memory and screen (default white)
    void writeScreenBuffer(uint8_t value = 0xFF); // init controller memory (default white)
    void writeScreenBufferAgain(uint8_t value = 0xFF); // init previous buffer controller memory (default white)
    // write to controller memory, without screen refresh; x and w should be multiple of 8
    void writeImage(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImageForFullRefresh(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImageToPrevious(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImagePart(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                        int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImagePartToPrevious(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                                int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImage(const uint8_t* black, const uint8_t* color, int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImagePart(const uint8_t* black, const uint8_t* color, int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                        int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    // for differential update: set current and previous buffers equal (for fast partial update to work correctly)
    void writeImageAgain(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImagePartAgain(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                             int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    // write sprite of native data to controller memory, without screen refresh; x and w should be multiple of 8
    void writeNative(const uint8_t* data1, const uint8_t* data2, int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    // write to controller memory, with screen refresh; x and w should be multiple of 8
    void drawImage(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void drawImagePart(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                       int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void drawImage(const uint8_t* black, const uint8_t* color, int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void drawImagePart(const uint8_t* black, const uint8_t* color, int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                       int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    // write sprite of native data to controller memory, with screen refresh; x and w should be multiple of 8
    void drawNative(const uint8_t* data1, const uint8_t* data2, int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void refresh(bool partial_update_mode = false); // screen refresh from controller memory to full screen
    void refresh(int16_t x, int16_t y, int16_t w, int16_t h); // screen refresh from controller memory, partial screen
    void powerOff(); // turns off generation of panel driving voltages, avoids screen fading over time
    void hibernate(); // turns powerOff() and sets controller to deep sleep for minimum power use, ONLY if wakeable by RST (rst >= 0)
  private:
    void _writeScreenBuffer(uint8_t command, uint8_t value);
    void _writeImage(uint8_t command, const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void _writeImagePart(uint8_t command, const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                         int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void _setPartialRamArea(uint16_t x, uint16_t y, uint16_t w, uint16_t h);
    void _PowerOn();
    void _PowerOff();
    void _InitDisplay();
    void _Update_Full();
    void _Update_Part();
    void _setBorder(uint8_t value);   // 0x3C — 0x05 for full, 0x80 for partial
    void _loadFastLut(uint8_t tempC); // preload an OTP LUT at a faked temperature
    FullMode _fullMode;
    uint8_t  _border;                 // last value written to 0x3C (0xFF = unknown)
    bool     _fastLutLoaded;          // FULL_FAST2's LUT is currently resident
};

#endif
