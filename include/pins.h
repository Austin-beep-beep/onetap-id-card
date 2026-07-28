// ============================================================================
//  pins.h  —  GPIO map for the OneTap "Labs Id" card
//  Board: ESP32-S3-WROOM-1U-N4R8
//
//  Pins below are the REAL schematic assignments (confirmed 2026-07-15).
//  R8 octal PSRAM reserves GPIO35/36/37 — none are used here. Good.
// ============================================================================
#pragma once

// ---- E-paper (GDEY0213B74, 4-wire SPI) -------------------------------------
#define EPD_MOSI   11   // panel pin 14  SDA / SDI (DIN)
#define EPD_SCLK   12   // panel pin 13  SCL
#define EPD_CS      7   // panel pin 12  CS#
#define EPD_DC      6   // panel pin 11  D/C#
#define EPD_RST     5   // panel pin 10  RES#
#define EPD_BUSY    4   // panel pin  9  BUSY
// panel pin 8 (BS1) must be tied to GND on the PCB for 4-wire SPI — not a GPIO.

// ---- Buzzer8530SMD (magnetic, needs a square-wave drive) -------------------
#define PIN_BUZZER 40

// ---- 5 user buttons (active-LOW to GND, internal pull-ups) -----------------
//  Confirmed on hardware 2026-07-24 (bottom row: Home/Left/Right; side: Up/Down)
#define BTN_HOME    1
#define BTN_LEFT   41
#define BTN_RIGHT   2
#define BTN_UP     45   // ⚠ strapping pin (VDD_SPI sel) — must read LOW at boot; verified OK.
                        //   Never hold UP through a reset (incl. the reboot after an OTA
                        //   push): it selects 1.8V for flash and the board won't boot.
#define BTN_DOWN   42
// Index order: 0=HOME 1=LEFT 2=RIGHT 3=UP 4=DOWN
static const int BUTTON_PINS[] = { BTN_HOME, BTN_LEFT, BTN_RIGHT, BTN_UP, BTN_DOWN };
static const int BUTTON_COUNT  = sizeof(BUTTON_PINS) / sizeof(BUTTON_PINS[0]);
enum { B_HOME = 0, B_LEFT, B_RIGHT, B_UP, B_DOWN };

// ---- Qwiic (I2C) -----------------------------------------------------------
#define QWIIC_SDA   8   // ⚠ confirm SDA/SCL orientation on the Qwiic connector
#define QWIIC_SCL   9

// ---- Battery sense ---------------------------------------------------------
#define PIN_VBAT_ADC 18 // ⚠ GPIO18 = ADC2_CH7 — ADC2 is blocked while Wi-Fi is on
