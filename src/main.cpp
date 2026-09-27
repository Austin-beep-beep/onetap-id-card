// ============================================================================
//  Onetap "Labs Id" card firmware
//  ESP32-S3-WROOM-1U-N4R8  +  GDEY0213B74 (2.13" 250x122 B/W, SSD1680)
//  Brand font: Aftika.
//
//  GLOBAL CONTROLS
//    Pages : LEFT/UP prev · RIGHT next · DOWN open menu · HOME -> ID card
//    Menu  : UP/DOWN move · RIGHT open · LEFT/HOME back up one level
//    In app: HOME -> back to menu   (per-app keys shown on screen)
//    Anywhere: LONG-PRESS HOME -> jump straight to the ID card
//
//  MENU TREE
//    Games : 2048 · Snake · Tic-Tac-Toe · Game of Life · Simon · Dice · Higher/Lower
//    Tools : QR Code · Clock · Stopwatch · Timer · Qwiic Scan · Wi-Fi Setup ·
//            WiFi/OTA · System Info · CPU & Memory · Battery Detail
//    Settings (persisted to NVS)
//
//  WI-FI, FOR A NORMAL USER  (Tools > Wi-Fi Setup > RIGHT)
//    The badge hosts its own hotspot and shows a QR code. Scanning it joins the
//    phone to that hotspot; the setup page then opens by itself, they pick their
//    network from a live scan and type the password. Saved to NVS — no secrets.h,
//    no reflash, no CLI. Once online, Tools > WiFi/OTA shows a second QR that
//    links straight to /update for drag-and-drop firmware upload from a browser.
//
//  REFRESH POLICY (see renderUI/renderGame/renderRegion)
//    Every state entry, menu and tool = FULL refresh (~1.7 s, zero ghosting).
//    In-game moves = fast partial (~0.5 s) with a de-ghost every FULL_EVERY.
//    Settings > "Menu refresh" switches menu moves between full and partial.
//
//  SLEEP (Settings > Sleep mode)
//    Deep (default)  after 30 s idle: parks on the default page, hibernates the
//                    panel, then ~10 uA. The e-paper keeps showing the ID card
//                    with no power. Wake = EN button (reset); optionally HOME.
//    Light           after the timeout: ~0.5 mA, retains all state, ANY button
//                    wakes it (deep sleep can't — 41/42/45 are not RTC pads).
//    Neither sleeps while USB-tethered, or while a timer/stopwatch/WiFi is live.
// ============================================================================
#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <Preferences.h>
#include <qrcode.h>
#include <WiFi.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <HTTPUpdateServer.h>
#include <Update.h>             // esp_ota_* behind an Arduino face; see otaInstall()
#include <ESPmDNS.h>
#include <WiFiClientSecure.h>   // badge <-> dashboard sync (TLS 1.2, pinned roots)
#include <HTTPClient.h>
#include <time.h>
#include <GxEPD2_BW.h>
#include <GxEPD2_213_OneTap.h>   // lib/OneTapEPD — our fork of the GDEY0213B74 driver
#include "esp_sleep.h"
#include "esp_flash.h"          // esp_flash_read_id — real (physical) flash size
#include "driver/gpio.h"
#include "driver/rtc_io.h"      // rtc_gpio_* — holding a pull-up through deep sleep
#include "soc/rtc_cntl_reg.h"
#ifdef BADGE_EDITION_LAB
// BadUSB. These come with the Arduino-ESP32 core under ARDUINO_USB_MODE=1. Guarded
// so ONLY the Lab image links the HID stack — the team/gift builds stay a plain CDC
// device. The device is COMPOSITE (CDC + HID): CDC is never dropped, so Serial, the
// heartbeat, and `pio run -t upload` keep working while the HID interface is added
// alongside. gKbd is the one keyboard instance; USB.begin() in setup() enumerates it.
#include "USB.h"
#include "USBHIDKeyboard.h"
static USBHIDKeyboard gKbd;
// On-flash storage (Phase 4). partitions_lab.csv carves a ~2.1 MB LittleFS region
// out of the space the base table gives to the second OTA slot. DuckyScripts live in
// /ducky/*.txt; NFC dumps and PCAPs get their own dirs as those phases land. Guarded
// so only the Lab image links the FS — team/gift/release never mount a filesystem.
#include <LittleFS.h>
// Raw WiFi driver — the promiscuous monitor (Phase 5) needs esp_wifi_set_promiscuous
// + the RX callback + esp_wifi_set_channel, which the Arduino WiFi wrapper doesn't
// expose. Guarded to the Lab image; the sniffer runs the driver in NULL mode (no STA
// association), so it never touches the connect path the rest of the firmware uses.
#include "esp_wifi.h"
// BLE observer (Phase 7). NimBLE, not Bluedroid — observer/scan only. Shares the
// 2.4 GHz radio with WiFi, so BLE and the WiFi monitor are mutually exclusive
// sessions (both go through radioAllowed()/gRadioUp). Lab image only.
#include <NimBLEDevice.h>
#endif

// WiFi/OTA credentials are user-supplied and deliberately optional: without
// include/secrets.h the firmware still builds and the network screen just says
// "not configured". Copy include/secrets.example.h to include/secrets.h to enable.
//
// BADGE_NO_EMBEDDED_WIFI (set by the release env) excludes it even when the file
// is present. That matters now that images are published for download: a
// #define'd password ends up in the .bin as a plain string literal and comes
// straight back out of it, so a release built on a developer's machine would
// otherwise ship the office PSK. Production badges are provisioned through the
// captive portal and never needed the compiled-in copy anyway.
#if __has_include("secrets.h") && !defined(BADGE_NO_EMBEDDED_WIFI)
  #include "secrets.h"
#endif
#ifndef WIFI_SSID
  #define WIFI_SSID ""
  #define WIFI_PASS ""
#endif
#ifndef OTA_PASS
  #define OTA_PASS  ""
#endif
#ifndef OTA_HOST
  #define OTA_HOST  "onetap-labsid"
#endif

// ---------------------------------------------------------------------------
//  DIAGNOSTIC LOG
// ---------------------------------------------------------------------------
//  The badge has five buttons, a 250x122 panel and no debugger. The screen can
//  only ever carry a short verdict ("Server error"), which is precisely the
//  information that does not help when something fails — so every network path
//  states its full reason here instead. Timestamps share the millis() clock
//  with the 1 Hz heartbeat, so a capture can be read as one timeline.
//
//  Never log a response body raw: /api/badge/pair/confirm returns the device
//  token, and a token pasted into a terminal is a token that has to be revoked.
//  logBody() below redacts it.
#define LOGT(tag, fmt, ...) \
  Serial.printf("[%7lu] " tag " " fmt "\n", (unsigned long)millis(), ##__VA_ARGS__)

// Print a wire-protocol body line by line, redacting the token line. Bodies are
// small and line-oriented, which is half the reason the format is not JSON.
static void logBody(const char* tag, const char* body) {
  if (!body || !*body) { LOGT("", "%s <empty>", tag); return; }
  char line[160];
  const char* p = body;
  while (*p) {
    const char* nl = strchr(p, '\n');
    size_t n = nl ? (size_t)(nl - p) : strlen(p);
    if (n >= sizeof(line)) n = sizeof(line) - 1;
    memcpy(line, p, n); line[n] = 0;
    // "K <token>" is the one secret that crosses this wire.
    if (line[0] == 'K' && line[1] == ' ')
      snprintf(line, sizeof(line), "K <token %u chars, redacted>", (unsigned)(n - 2));
    if (line[0]) LOGT("", "%s | %s", tag, line);
    if (!nl) break;
    p = nl + 1;
  }
}

// Marginal supply mitigations (brownout during e-paper refresh on small cell):
#define CPU_MHZ 80          // lower clock -> ~15 mA less MCU draw -> more rail headroom
#define DISABLE_BROWNOUT 0  // set 1 to override the brownout detector (masks resets; band-aid only)
#include "pins.h"
#include "onetap_root_ca.h"     // ISRG Root X1 + X2 — see that file before editing
#include "fonts/AftikaBold20pt7b.h"
#include "fonts/AftikaBold12pt7b.h"
#include "fonts/AftikaBold11pt7b.h"
#include "fonts/AftikaBold10pt7b.h"
#include "fonts/AftikaBold8pt7b.h"
#include "fonts/AftikaSemiBold9pt7b.h"
#include "fonts/AftikaRegular9pt7b.h"
#include "fonts/Micro5x7.h"

#define F_BANNER (&Aftika_Bold20pt7b)
#define F_NAME12 (&Aftika_Bold12pt7b)
#define F_NAME11 (&Aftika_Bold11pt7b)
#define F_NAME10 (&Aftika_Bold10pt7b)
#define F_BOLD8  (&Aftika_Bold8pt7b)
#define F_HEAD   (&Aftika_SemiBold9pt7b)
#define F_BODY   (&Aftika_Regular9pt7b)
#define F_MICRO5 (&Micro5x7)

// ---- Power management ------------------------------------------------------
//  Idle -> light sleep, wake on any button. LIGHT sleep (not deep) because it
//  retains RAM/state and can wake on non-RTC GPIOs 41/42/45 (deep-sleep EXT1
//  cannot).
//  Two modes, chosen in Settings:
//
//   LIGHT — retains RAM and every bit of state, wakes on ANY button (incl. the
//           non-RTC ones 41/42/45, which deep sleep physically cannot use).
//           Costs roughly 0.5 mA.
//
//   DEEP  — ~10 uA, but RAM is GONE: waking is a cold boot. That is fine here
//           because we deliberately park on the default screen first, so the
//           image already on the panel is exactly what boots back up. Wake is
//           the EN button (a hardware reset), optionally also HOME.
//
//  Dev guard for both: it will NOT sleep while a USB serial host is attached
//  ((bool)Serial). On this board Serial is USB-Serial-JTAG, so sleeping while
//  tethered would drop the monitor and look like a crash.
enum SleepMode : uint8_t { SLP_OFF = 0, SLP_LIGHT = 1, SLP_DEEP = 2 };
static uint8_t  gSleepMode    = SLP_DEEP;
static uint32_t gSleepAfterMs = 30000;          // idle before sleeping; set from Settings
static bool     gStayAwake    = false;          // true if booted via reset button / flash tool
static uint32_t gLastActivity = 0;
static const char* gResetReason = "?";
static void scoreSave(const char* key, uint32_t score);

// ---- Card contents ---------------------------------------------------------
// One version, two spellings, and the display string is DERIVED so they cannot
// drift apart.
//
// FW_SEMVER is the machine-readable half: dotted numerics only, no suffix, no
// `v`. It is what goes on the wire as `sv=` and what the dashboard compares to
// decide whether an update exists — so a version this side cannot parse is a
// badge that silently never updates.
//
// The image also has to *contain* FW_VERSION as a literal for
// scripts/publish-firmware.mjs to check, which is what catches the classic
// mistake of bumping the number and publishing yesterday's binary.
#define FW_SEMVER  "1.7.2"
#define FW_VERSION "Labs Id v" FW_SEMVER

// ---------------------------------------------------------------------------
//  GIFT EDITION  (-DBADGE_EDITION_GIFT, env:esp32s3_n4r8_gift)
// ---------------------------------------------------------------------------
// One badge, built for one person, given away rather than issued.
//
// This is NOT a team badge with a different name on it, and the difference is
// deliberate: a team badge is a thin client for the dashboard — it pairs to an
// account, pulls that person's tasks, and is useless the moment it cannot reach
// the API. A gift must not have that dependency. Someone will pick this up in
// two years, press a button, and it has to still say the right thing. So the
// gift image is self-contained: the identity, the words and the story are
// compiled in, and nothing on it phones home for content.
//
// Concretely, the gift build differs from the team build by:
//   * a presentation plaque instead of the ID card              (drawGiftCard)
//   * a five-card story deck on LEFT instead of the pipeline    (drawGift)
//   * no pairing, no task sync, no dashboard OTA — those rows are gone from
//     the menus entirely rather than left in to fail
//   * Wi-Fi kept, for exactly one thing: NTP, so the clock is right
//
// Why a build flag rather than a runtime setting: the failure this prevents is
// this badge quietly pulling a team member's task list, and a runtime toggle is
// one stray button press away from doing that. A flag cannot be flipped in the
// field.
#ifdef BADGE_EDITION_GIFT
// Split across two lines on purpose. "Rev. Dr. Praveen Martis SJ" measures
// 243 px at F_HEAD and 330 px at F_NAME12 against a 250 px panel, so the whole
// string only fits in the SMALLEST face on the badge — which is the wrong size
// for the one name this object exists to carry. Honorific small above, name
// large below is both what fits and what a plaque does anyway.
#define GIFT_HONORIFIC  "Rev. Dr."
#define GIFT_NAME       "Praveen Martis SJ"          // 227 px at F_NAME12
#define GIFT_TITLE      "Vice Chancellor"
#define GIFT_ORG        "St Aloysius, Mangaluru"     // 197 px at F_BOLD8
// The full legal name of the institution does not fit on the plaque at any
// readable size (324 px at F_BOLD8). It gets a line of its own on the
// dedication card, where there is room for it.
#define GIFT_ORG_FULL   "St Aloysius (Deemed to be University), Mangaluru"
#endif

// Identity is RUNTIME now, not compile-time. Once the badge is paired it pulls
// name/title/ID from that person's dashboard profile and caches them in NVS, so
// one firmware image serves every badge and whoever pairs it owns it. The
// defines below are only the pre-pairing fallback — what a freshly flashed,
// never-paired badge shows.
//
// On the gift build they are not a fallback, they are the whole story: nothing
// ever overwrites them, because nothing it talks to knows who he is.
#ifdef BADGE_EDITION_GIFT
#define CARD_NAME_DEFAULT  GIFT_HONORIFIC " " GIFT_NAME
#define CARD_TITLE_DEFAULT GIFT_TITLE
#define CARD_ID_DEFAULT    "GIFT 01"
#else
#define CARD_NAME_DEFAULT  "Melwin"
#define CARD_TITLE_DEFAULT "Product CIA"
#define CARD_ID_DEFAULT    "ID-200"
#endif
static char gCardName[40]  = CARD_NAME_DEFAULT;
static char gCardTitle[40] = CARD_TITLE_DEFAULT;
static char gCardId[20]    = CARD_ID_DEFAULT;
// The org never comes from the server — it is the brand, not the person.
static const char* CARD_ORG = "Onetap Labs";

// Panel-EXACT driver. The generic GxEPD2_213_BN also lights this panel up, but it
// drives partial updates from a hand-rolled LUT the library itself documents as
// "a compromise (ghosting)" — that was the cause of the double-selection-bar
// artifact in the menu. GDEY0213B74 is our actual panel: it uses the controller's
// OTP partial waveform and sets useFastFullUpdate, which also cuts a full refresh
// from 4100 ms to 1700 ms. Same geometry (128/122/250), so no layout changes.
//
// Verified command-for-command against Good Display's official GDEY0213B74 Arduino
// demo (A32-GDEY0213B74-2FP-20230616). Init matches exactly: 0x01=F9,00,00 ·
// 0x11=01 · 0x3C=05 · 0x21=00,80 · 0x18=80, SPI 10 MHz MODE0, sleep 0x10=01.
// Two deliberate library differences, neither a defect:
//   * partial 0x22: vendor FF, GxEPD2 FC — identical waveform bits; FC just leaves
//     the analog/clock powered so chained partials stay cheap.
//   * fast full: vendor writes temp 0x1A=0x64 then loads the LUT in a separate
//     step; GxEPD2 folds it into one 0x22=D7. Same 100 C forced waveform.
// ⚠ That 100 C figure is why GxEPD2's header says useFastFullUpdate "set false for
//   extended (low) temperature range" — in genuinely cold ambient the fast waveform
//   can under-drive and look washed out. Indoors it's the right trade.
//
// We now run lib/OneTapEPD's fork of that driver, which adds the two things upstream
// can't do (its _Update_* are private and non-virtual): the vendor's per-update
// BORDER WAVEFORM switch, and a runtime-selectable full-refresh speed including the
// vendor's ~1 s "Fast 2" mode. See GxEPD2_213_OneTap.h.
GxEPD2_BW<GxEPD2_213_OneTap, GxEPD2_213_OneTap::HEIGHT> display(
    GxEPD2_213_OneTap(/*CS=*/ EPD_CS, /*DC=*/ EPD_DC, /*RST=*/ EPD_RST, /*BUSY=*/ EPD_BUSY));

// ===========================================================================
//  BUZZER
// ===========================================================================
//  Buzzer8530SMD is a MAGNETIC transducer resonant near 2.7 kHz — tones far
//  outside ~2.0-3.5 kHz are barely audible, so keep game tones inside that band.
//  Three independent channels, so a game can make noise without also turning the
//  UI back into a clicker (UI clicks are the ones that cost battery, being on
//  every keypress). Settings (Phase 2) will persist these.
static const int BUZZER_HZ      = 2730;   // the resonant peak
static const int BUZZER_LEDC_CH = 0;
static bool gSndUi    = false;            // per-keypress feedback click  (off = power saving)
static bool gSndGame  = true;             // in-game tones
static bool gSndAlarm = true;             // timer alarm

static void buzzerInit() {
  ledcSetup(BUZZER_LEDC_CH, BUZZER_HZ, 8);
  ledcAttachPin(PIN_BUZZER, BUZZER_LEDC_CH);
  ledcWrite(BUZZER_LEDC_CH, 0);
}
// Blocking, so a tone can never overlap a panel refresh — they share a rail that
// is already marginal, and overlapping them is what browns the board out.
static void toneBlocking(int freq, int ms) {
  ledcWriteTone(BUZZER_LEDC_CH, freq);
  delay(ms);
  ledcWrite(BUZZER_LEDC_CH, 0);
}
static void uiBeep()                 { if (gSndUi)   toneBlocking(BUZZER_HZ, 30); }
static void gameTone(int f, int ms)  { if (gSndGame) toneBlocking(f, ms); }
static void alarmTone(int pulses = 4) {
  if (!gSndAlarm) return;
  for (int i = 0; i < pulses; ++i) { toneBlocking(BUZZER_HZ, 150); if (i < pulses - 1) delay(70); }
}

// ===========================================================================
//  DISPLAY helpers + power management
// ===========================================================================
static bool gPanelReady   = false;   // panel initialised & holding a valid RAM image
static bool gNeedFull     = true;    // next render must be a full refresh (fresh base)
static int  gPartialSince = 0;
// Good Display's own demo says: "After 5 partial refreshes, implement a full screen
// refresh to clear the ghosting caused by partial refreshes." 4 keeps us inside that.
static const int FULL_EVERY = 4;     // de-ghost this often during partial runs

// Menu/list refresh style. Full is crisp but ~1.7 s per keypress; partial redraws
// only the rows band (~0.4 s). Exposed in Settings (Phase 2) so it can be A/B'd
// on real hardware rather than argued about.
static bool gMenuFullRefresh = false;   // mirrors sMenuFull; see its default below

// Good Display's own example warns, in bold: "Please make sure that EPD enters
// sleep mode when refresh is completed ... Otherwise, this may result in a reduced
// lifespan of EPD." Their demo hibernates after literally every operation. We keep
// the panel merely powered-off between renders so chained partial refreshes stay
// valid (hibernating drops the controller RAM the differential waveform needs), but
// once nothing has been drawn for a while there is no partial left to protect — so
// hibernate properly. This matters most while USB-tethered or during a long OTA,
// where the normal sleep path that would have hibernated it never runs.
static const uint32_t PANEL_HIBERNATE_MS = 60000;
static uint32_t gLastRender = 0;

static void panelWake() { display.init(115200, false); gPanelReady = true; }
// powerOff drops the panel's boost rails but KEEPS controller RAM, so a following
// partial refresh is still valid. hibernate() puts the SSD1680 in deep sleep and
// loses that RAM — hence gNeedFull. Using hibernate between e.g. stopwatch ticks
// would force a 1.7 s full refresh every single second, so keep these distinct.
static void panelIdle()  { if (gPanelReady) display.powerOff(); }
static void panelSleep() { if (gPanelReady) { display.hibernate(); gPanelReady = false; } gNeedFull = true; }

static void drawCurrent();            // fwd: renders active screen from globals
static bool radioBusy();              // fwd: defined with the radio globals below

// Is a FULL refresh required right now?
//
// Two of these conditions are non-negotiable and one is cosmetic, and the
// difference is the whole point of this function. !gPanelReady and gNeedFull
// mean there is no valid partial base, so a full refresh MUST happen — the
// alternative is compositing onto garbage. The FULL_EVERY de-ghost is only
// cosmetic, so it is the one that can wait.
//
// And it has to wait while the radio is up. The e-paper boost converter and the
// radio's transmit peak are the two largest loads on this board and the rail
// cannot carry both — that overlap is a confirmed BROWNOUT, captured on hardware
// during Wi-Fi Setup. Deferring costs nothing: the de-ghost fires on the first
// repaint after the radio drops.
//
// This lives here, below every caller, because the rule was previously enforced
// by hand-counting partial refreshes at each call site against a shared global
// (see syncStep's "a sync spends 3" comment). That arithmetic had already
// silently failed: otaInstall's 100% progress callback landed on the 5th partial
// with FULL_EVERY at 4, firing a 1.78 s full refresh mid-download with TLS still
// streaming.
static bool fullRefreshNeeded() {
  if (!gPanelReady || gNeedFull) return true;
  return gPartialSince >= FULL_EVERY && !radioBusy();
}

// FULL refresh: pages, menus, tools, and every state entry. Clears ghosting and
// leaves a clean base for any partials that follow.
static void renderUI() {
  if (!gPanelReady) panelWake();
  display.setRotation(3);
  display.setTextWrap(false);
  display.setFullWindow();
  display.firstPage();
  do { display.fillScreen(GxEPD_WHITE); drawCurrent(); } while (display.nextPage());
  gPartialSince = 0; gNeedFull = false;     // GxEPD2 powers the panel off itself here
  gLastRender = millis();
}
// FAST partial, whole screen: in-game moves. No flashing, small current spike.
// Auto-promotes to a full refresh when there is no valid base or ghosting is due.
static void renderGame() {
  if (fullRefreshNeeded()) { renderUI(); return; }
  display.setRotation(3);
  display.setTextWrap(false);
  display.setPartialWindow(0, 0, display.width(), display.height());
  display.firstPage();
  do { display.fillScreen(GxEPD_WHITE); drawCurrent(); } while (display.nextPage());
  gPartialSince++;
  gLastRender = millis();
  panelIdle();
}
// FAST partial, sub-window: for repainting just a band (menu rows, clock digits).
// In rotation 3 the screen's y/h map onto the panel's x axis, which GxEPD2 snaps
// to multiples of 8 — so snap here too, or what commits to glass won't match what
// was drawn.
static void renderRegion(int16_t x, int16_t y, int16_t w, int16_t h) {
  if (fullRefreshNeeded()) { renderUI(); return; }
  int16_t y0 = y & ~7;
  int16_t y1 = (int16_t)((y + h + 7) & ~7);
  display.setRotation(3);
  display.setTextWrap(false);
  display.setPartialWindow(x, y0, w, y1 - y0);
  display.firstPage();
  do { display.fillScreen(GxEPD_WHITE); drawCurrent(); } while (display.nextPage());
  gPartialSince++;
  gLastRender = millis();
  panelIdle();
}

static void textAt(const char* s, const GFXfont* f, int16_t x, int16_t y, uint16_t color = GxEPD_BLACK) {
  display.setFont(f); display.setTextColor(color); display.setCursor(x, y); display.print(s);
}
static void drawCentered(const char* s, const GFXfont* f, int16_t yBaseline, uint16_t color = GxEPD_BLACK) {
  display.setFont(f);
  int16_t x1, y1; uint16_t w, h;
  display.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  int16_t x = (display.width() - (int16_t)w) / 2 - x1;
  display.setTextColor(color); display.setCursor(x, yBaseline); display.print(s);
}
static uint16_t textW(const char* s, const GFXfont* f) {
  display.setFont(f); int16_t x1, y1; uint16_t w, h;
  display.getTextBounds(s, 0, 0, &x1, &y1, &w, &h); return w;
}
// The action prompt at the bottom of a decision screen.
//
// Two separate draws rather than one string, for two reasons that turned out to
// be the same reason. Physically HOME is the left button and RIGHT is the right
// one, but every prompt was written "RIGHT = yes     HOME = no" — so the labels
// sat under the wrong buttons and read as a mirror image of the hardware. And
// because the gap between them was hand-counted spaces, the longer ones ran off
// the 250 px panel: "RIGHT = check again  HOME = back" measured 295 px and the
// tail was simply lost. Anchoring each label to its own edge fixes the order and
// makes overflow arithmetically impossible.
//
// Either label may be null for a one-button screen.
static void drawPrompt(const char* homeLabel, const char* rightLabel, int16_t y = 112) {
  if (homeLabel)  textAt(homeLabel, F_BOLD8, 8, y, GxEPD_BLACK);
  if (rightLabel) {
    int w = (int)textW(rightLabel, F_BOLD8);
    textAt(rightLabel, F_BOLD8, (int16_t)(display.width() - 8 - w), y, GxEPD_BLACK);
  }
}

// Defined much further down, next to the pipeline drawing. Parameters are
// deliberately left unnamed so this declaration does not match the marker
// test/host/mkharness.py greps for — grab() takes the first match, and matching
// here would have it lift a prototype and silently test nothing.
static const char* fitEllipsis(const char*, const GFXfont*, int, char*, size_t);

// textAt for a string whose length you do not control.
//
// Nothing on this device clips. Adafruit_GFX with setTextWrap(false) draws
// straight past the right edge of the panel and the rest of the glyphs are
// simply lost — which is what "the text is cut half way" actually is. Literal
// strings are checked at build time by test/host/measure.py, but a profile name,
// a project title or a server message arrives at runtime and can be anything, so
// those go through here and get an ellipsis instead of an amputation.
static void textAtFit(const char* s, const GFXfont* f, int16_t x, int16_t y,
                      int maxW, uint16_t color = GxEPD_BLACK) {
  char b[72];
  textAt(fitEllipsis(s, f, maxW, b, sizeof(b)), f, x, y, color);
}

// pick the largest name font that fits maxW
static const GFXfont* fitName(const char* s, int maxW) {
  const GFXfont* fonts[] = { F_NAME12, F_NAME11, F_NAME10, F_BOLD8, F_MICRO5 };
  for (auto f : fonts) if ((int)textW(s, f) <= maxW) return f;
  return F_MICRO5;
}

// A monogram has to fit both dimensions. Width-only fitting is not enough here:
// "AB" in the banner face is wider than the tile even though a single initial
// looks excellent at that size. Keep a 2 px breathing margin inside the white
// keyline as well as the keyline's own 2 px inset.
static const GFXfont* fitMonogram(const char* s, int maxW, int maxH) {
  const GFXfont* fonts[] = { F_BANNER, F_NAME12, F_NAME11, F_NAME10,
                             F_HEAD, F_BODY, F_BOLD8, F_MICRO5 };
  for (auto f : fonts) {
    display.setFont(f);
    int16_t x1, y1; uint16_t w, h;
    display.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
    if ((int)w <= maxW && (int)h <= maxH) return f;
  }
  return F_MICRO5;
}

// ===========================================================================
//  STATE MACHINE
// ===========================================================================
enum State { ST_PAGES, ST_MENU, ST_SETTINGS, ST_QR, ST_I2C, ST_SYSINFO,
             ST_HWINFO, ST_BATTADV,
             ST_STOPWATCH, ST_TIMER, ST_CLOCK, ST_NET, ST_SETUP,
             // The badge front and the auth mark used to be pages 1 and 2 of
             // the home rotation. Home is one page now — the ID card — so they
             // live in Tools, where you go when you actually want them.
             ST_BANNER, ST_AUTH,
             // Pipeline block sits before the games so the game states stay
             // contiguous — SF_GAME is set per row, but keeping them together
             // makes the SCREENS[] table readable. The three are one drill-down:
             // projects -> that project's tasks -> one task.
             ST_PIPELINE, ST_PROJECT, ST_TASK, ST_PAIR, ST_SYNC, ST_FWUP,
             ST_TTT, ST_DICE, ST_HILO, ST_2048, ST_SNAKE, ST_TTT2, ST_LIFE, ST_SIMON,
             ST_SOKOBAN, ST_PICROSS, ST_DUNGEON, ST_MUSIC,
             // Gift edition only: the story deck LEFT opens, where the pipeline
             // would be. LAST in the enum, not next to the pipeline it replaces,
             // so that compiling it out shifts no other state number and the team
             // image is unchanged to the byte. SCREENS[] is ordered by this enum
             // and a mismatch there is a jump through a function pointer into the
             // wrong screen — which is what the static_assert on ST_COUNT catches.
#ifdef BADGE_EDITION_GIFT
             ST_GIFT,
#endif
             // Lab edition only: the security-tool screens, plus the one-time
             // "authorized use" acknowledgment gate that stands in front of them.
             // LAST in the enum for the same reason ST_GIFT is — compiling the Lab
             // build out must renumber no other state, so the team image is
             // unchanged to the byte and SCREENS[] stays aligned (the static_assert
             // on ST_COUNT is what catches a misalignment).
#ifdef BADGE_EDITION_LAB
             ST_SEC_WIFI, ST_SEC_BLE, ST_SEC_SUBGHZ, ST_SEC_USB, ST_SEC_NFC,
             ST_SEC_LEGAL,
             // Phase 5: the promiscuous WiFi monitor, reached from the WiFi submenu
             // (alongside the Phase-2 scanner). Appended so no existing Lab state
             // renumbers.
             ST_SEC_SNIFF,
#endif
             ST_COUNT };
static State gState = ST_PAGES;

#ifdef BADGE_EDITION_LAB
// Authorized-use acknowledgment. RAM-only and false at every boot on purpose:
// re-prompting each power cycle is the honest posture for a tool that can sniff
// and transmit — there is no "remember my consent" for that. Set true only after
// the user confirms on ST_SEC_LEGAL; gates every disruptive Lab screen.
static bool gLabAck = false;
// Enter helpers reset each tool to a clean prompt on entry rather than showing a
// stale result from a previous visit. Defined down with each tool; forward-
// declared here so launchSelected() can call them.
static void enterSecWifi();
static void enterSecUsb();
static void enterSecSniff();
static void enterSecBle();
static void enterSecNfc();
#endif

// Per-screen behaviour flags. SF_NO_SLEEP is the important one: light sleep would
// freeze a running stopwatch and drop a WiFi session, so screens that own live
// state opt out of it.
enum ScreenFlags : uint8_t { SF_GAME = 1 << 0, SF_NO_SLEEP = 1 << 1, SF_TICK_1S = 1 << 2 };
struct Screen {
  void (*draw)();
  void (*key)(int idx, bool longPress);
  uint8_t flags;
};
// SCREENS[] is defined below the draw/key functions it points at; drawCurrent()
// and the sleep check are defined after it.

// Home is ONE page: the ID card. It used to be a four-page rotation driven by
// LEFT/RIGHT, but LEFT now opens the pipeline and RIGHT is deliberately inert on
// the home screen — which left no way to reach pages 2-4 and, worse, made "home"
// an ambiguous place. Banner and Auth moved to Tools; the pipeline summary page
// is gone entirely, superseded by the pipeline screen LEFT opens.
static int  gPage = 0;
static const int NUM_PAGES = 1;

#ifdef BADGE_EDITION_GIFT
// ---- the story deck --------------------------------------------------------
// Five cards, stepped with RIGHT, reached with LEFT from the plaque. This is
// the part of the gift that is not the plaque: what we are, who built it, and
// what it is made of.
//
// Every string here is ASCII on purpose. The Aftika headers cover codepoints
// 32..126 and nothing else, and Adafruit_GFX silently draws NOTHING for a glyph
// outside that range — so an em-dash or a curly quote pasted in from a document
// does not look wrong on the panel, it looks like a missing word. Hyphens and
// straight quotes only.
enum GiftCardId : int { GC_WHY, GC_LABS, GC_TEAM, GC_BADGE, GC_CONNECT, GC_N };
static int gGiftCard = GC_WHY;

// ⚠ FILL THIS IN before flashing the badge you actually hand over.
// These two are placeholders taken from what the repo already knew — the
// badge's own pre-pairing default and the dashboard's owner. The rest of the
// team is not something the source tree can tell me.
//
// Limits, both enforced by test/host/measure.py rather than left to be
// discovered on the hardware: five rows fit on the card, and a name has about
// 16 characters beside a short role before giftRow() ellipsises it. Run
//     python3 test/host/measure.py
// after editing this table; it prints the exact name and role that will not fit.
struct GiftPerson { const char* name; const char* role; };
static const GiftPerson GIFT_TEAM[] = {
  { "Austin Lawrence", "Founder" },
  { "Melwin",          "Product" },
};
static const int GIFT_TEAM_N = (int)(sizeof(GIFT_TEAM) / sizeof(GIFT_TEAM[0]));
#endif

// ---- reusable scrolling list (menus, settings, I2C scan results) ------------
struct ListView { int8_t sel, top, n; };
static const int LIST_ROWS = 5;     // rows that fit under the 22 px header

// `rows` is how many are actually visible. It defaults to LIST_ROWS because
// every list that predates the project screen shows five — but the project list
// shows four taller rows (name plus a progress bar), and a scroll window sized
// for five would leave the selection off the bottom of the screen.
static void listMove(ListView& v, int delta, int rows = LIST_ROWS) {
  if (v.n <= 0) return;
  v.sel = (int8_t)(((v.sel + delta) % v.n + v.n) % v.n);        // wraps both ways
  if (v.sel < v.top)                v.top = v.sel;              // scrolled off the top
  if (v.sel >= v.top + rows)        v.top = (int8_t)(v.sel - rows + 1);
  int8_t maxTop = (int8_t)(v.n > rows ? v.n - rows : 0);
  if (v.top > maxTop) v.top = maxTop;
  if (v.top < 0)      v.top = 0;
}

// ---- menu tree (two levels; a flat parent table is enough at this depth) ----
enum MenuId : uint8_t { MENU_ROOT, MENU_GAMES, MENU_TOOLS, MENU_TTT,
                        // Tools split into categories — see MENUS[] for why.
                        MENU_CARD, MENU_TIME, MENU_NET, MENU_SYS,
                        // Lab edition only, and LAST before MENU_COUNT so building
                        // the team image renumbers no existing menu.
#ifdef BADGE_EDITION_LAB
                        MENU_SEC,
                        // WiFi's own submenu (Scan / Monitor) — the first Lab
                        // subsystem to split out, exactly as the MENU_SEC comment
                        // anticipated. Still LAB-only, so the team image is unmoved.
                        MENU_SEC_WIFI,
#endif
                        MENU_COUNT };
static void openMenu(MenuId id = MENU_ROOT);
static void leaveState();
// `parent` is where LEFT/HOME and the "< Back" row go from here. It used to be
// implicit — keyMenu() sent every submenu straight to MENU_ROOT — which was
// already wrong for the tic-tac-toe submenu (HOME from it skipped Games) and
// would be wrong for every Tools category below. One field, and back is back at
// any depth.
struct MenuDef { const char* title; const char* const* items; int8_t n; MenuId parent; };

// Row 0 is the one contextual feature on the badge, and it is what LEFT opens
// from the home screen. On a team badge that is the work pipeline; on the gift
// there is no work, so the same slot holds the story. Same row count either way,
// so nothing below it renumbers.
#ifdef BADGE_EDITION_GIFT
static const char* const ITEMS_ROOT[]  = { "About This Gift", "Games", "Tools", "Settings",
                                           "Back to Card" };
#elif defined(BADGE_EDITION_LAB)
// One extra row — "Lab" — sits between Tools and Settings, so the two rows below
// it renumber but nothing above does. launchSelected()'s MENU_ROOT case keys off
// RootRow (below) rather than bare indices precisely so this insertion is a
// one-line change and not a hunt for every shifted number.
static const char* const ITEMS_ROOT[]  = { "Pipeline", "Games", "Tools", "Lab", "Settings",
                                           "Back to Card" };
#else
static const char* const ITEMS_ROOT[]  = { "Pipeline", "Games", "Tools", "Settings",
                                           "Back to Card" };
#endif
// Snake is kept. PR #1 removed it -- silently, with no mention in its
// description -- while adding Sokoban, Picross and Dungeon. Dropping a shipped
// game is a product decision, not a merge artefact, so the three new ones are
// added ALONGSIDE it rather than in place of it. Flash is at 57%; there is room.
//
// GameRow below is the single source of row order for this list, for exactly the
// reason the Tools list has ToolRow: the launcher used to switch on bare row
// numbers, and this PR's renumbering is what made that fragile again.
static const char* const ITEMS_GAMES[] = { "2048", "Snake", "Tic-Tac-Toe", "Game of Life",
                                           "Simon", "Dice Roll", "Higher / Lower",
                                           "Sokoban", "Picross", "Dungeon", "< Back" };
static const char* const ITEMS_TTT[]   = { "1 Player", "2 Players", "< Back" };
// Row indices for ITEMS_GAMES, in the same order, mirroring ToolRow below. The
// static_assert is the point: this list just grew from 8 rows to 11 in a single
// PR, and every row the launcher matched by bare number moved. That is a class
// of bug with no compile error and no crash — you press "Simon" and get Dice.
enum GameRow : int {
  GM_2048, GM_SNAKE, GM_TTT, GM_LIFE, GM_SIMON, GM_DICE, GM_HILO,
  GM_SOKOBAN, GM_PICROSS, GM_DUNGEON, GM_BACK, GM_COUNT
};
// The launcher used to switch on bare row numbers, so inserting an item here
// silently re-pointed every row below it. TL_* below is the single source of
// order: add a name to both lists and nothing else has to be renumbered.
// Tools is a CATEGORY chooser now, not a flat list.
//
// It had grown to fifteen rows. LIST_ROWS is five, so reaching the bottom of it
// meant three screens of scrolling, and every keypress on this panel costs a
// partial refresh — roughly 0.4 s of staring at e-paper per row. Getting to
// Battery Detail was twelve presses and about five seconds.
//
// Four categories plus Music, which stays at the top level because it is a
// single screen and a submenu holding one item is just an extra press. Every
// category below fits inside LIST_ROWS with nothing hidden, so once you are in
// one there is no scrolling at all. This list is six rows, one over — but the
// sixth is "< Back", which HOME already does, so in practice it never scrolls
// either.
// Order is chosen, not alphabetical. listMove() wraps, so in a six-row list the
// costs from the top are 0,1,2,3,2,1 — row 3 is the expensive seat and the ends
// are cheap. Music is a single destination, so it takes row 3 where it costs the
// least in total; the four-item categories sit near the top where their extra
// depth is paid for once. Card leads because the badge faces are the thing you
// actually hold up to someone.
//
// Measured over all fifteen destinations: worst case 6 presses, 66 total. The
// flat list was 9 and 78. A pure press-count optimum exists at 64 but buries
// Card in the middle, which is not worth two presses.
static const char* const ITEMS_TOOLS[] = { "Card", "Network", "System",
                                           "Music", "Time", "< Back" };

// The badge's own faces.
static const char* const ITEMS_CARD[]  = { "Badge Front",
#ifdef BADGE_EDITION_GIFT
                                           "Makers Mark",
#else
                                           "Auth Mark",
#endif
                                           "QR Code", "< Back" };
// Anything that counts.
static const char* const ITEMS_TIME[]  = { "Clock", "Stopwatch", "Timer", "< Back" };
// Anything that needs the radio.
static const char* const ITEMS_NET[]   = { "Wi-Fi Setup", "WiFi / OTA",
#ifndef BADGE_EDITION_GIFT
                                           // The two dashboard-facing items. Both
                                           // are absent from the gift build:
                                           // neither works without pairing the
                                           // badge to a team account, and pairing
                                           // would replace the name on the plaque
                                           // with whoever tapped Pair — so the rows
                                           // are removed rather than left in to
                                           // fail politely.
                                           "Pair Badge", "Check for Update",
#endif
                                           "< Back" };
// Anything that reports on the hardware.
static const char* const ITEMS_SYS[]   = { "System Info", "CPU & Memory",
                                           "Battery Detail", "Qwiic Scan", "< Back" };
#ifdef BADGE_EDITION_LAB
// The Lab category chooser. Order follows the build priority (WiFi and BadUSB are
// the first tools to gain real functionality); each row opens a placeholder screen
// for now. Ordering is deliberate, not alphabetical, matching ITEMS_TOOLS.
static const char* const ITEMS_SEC[]   = { "WiFi", "Bluetooth", "Sub-GHz",
                                           "BadUSB", "NFC / RFID", "< Back" };
// WiFi's submenu: the passive AP scanner (Phase 2) and the promiscuous monitor
// (Phase 5). Fits one screen, so it keeps the no-scroll assert the Tools categories
// carry. The handshake/PMKID park-on-channel tool slots in here as a third row later.
static const char* const ITEMS_SEC_WIFI[] = { "Scan APs", "Monitor", "< Back" };
#endif

// Counts derive from the arrays. They used to be written out three times — here,
// in gMenuView below, and in the launchSelected switch — and adding one item
// meant remembering all three. NELEM removes two of the three.
#define NELEM(a) ((int8_t)(sizeof(a) / sizeof((a)[0])))

// Row indices for ITEMS_TOOLS, in the same order. The static_assert is the point:
// add an item to one list and forget the other, and the build stops here rather
// than opening the wrong screen on the hardware.
enum ToolRow : int { TL_CARD, TL_NETWORK, TL_SYSTEM, TL_MUSIC, TL_TIME, TL_BACK, TL_COUNT };
enum CardRow : int { CR_BANNER, CR_AUTH, CR_QR, CR_BACK, CR_COUNT };
enum TimeRow : int { TR_CLOCK, TR_STOPWATCH, TR_TIMER, TR_BACK, TR_COUNT };
enum NetRow  : int {
  NR_SETUP, NR_OTA,
#ifndef BADGE_EDITION_GIFT
  NR_PAIR, NR_FWUP,
#endif
  NR_BACK, NR_COUNT
};
enum SysRow  : int { SR_SYSINFO, SR_HWINFO, SR_BATTADV, SR_I2C, SR_BACK, SR_COUNT };
#ifdef BADGE_EDITION_LAB
// Root gains a "Lab" row on this edition; naming the indices keeps launchSelected
// off bare numbers so the insertion can't silently re-point Settings/Back.
enum RootRow : int { ROOT_PIPELINE, ROOT_GAMES, ROOT_TOOLS, ROOT_LAB, ROOT_SETTINGS,
                     ROOT_BACK, ROOT_COUNT };
// The Lab category itself. Six rows — one over LIST_ROWS — so unlike the Tools
// categories this one scrolls; listMove()'s window already handles that, and the
// sixth row is "< Back" (which HOME also does), so in practice the wrap is cheap.
// No `<= LIST_ROWS` assert here for that reason; it was a fits-on-one-screen
// nicety for the Tools split, not an invariant.
enum SecRow  : int { SC_WIFI, SC_BLE, SC_SUBGHZ, SC_USB, SC_NFC, SC_BACK, SC_COUNT };
enum SecWifiRow : int { SW_SCAN, SW_MON, SW_BACK, SW_COUNT };
#endif

static_assert(TL_COUNT == NELEM(ITEMS_TOOLS), "ToolRow must match ITEMS_TOOLS");
static_assert(CR_COUNT == NELEM(ITEMS_CARD),  "CardRow must match ITEMS_CARD");
static_assert(TR_COUNT == NELEM(ITEMS_TIME),  "TimeRow must match ITEMS_TIME");
static_assert(NR_COUNT == NELEM(ITEMS_NET),   "NetRow must match ITEMS_NET");
static_assert(SR_COUNT == NELEM(ITEMS_SYS),   "SysRow must match ITEMS_SYS");
static_assert(GM_COUNT == NELEM(ITEMS_GAMES), "GameRow must match ITEMS_GAMES");
#ifdef BADGE_EDITION_LAB
static_assert(ROOT_COUNT == NELEM(ITEMS_ROOT), "RootRow must match ITEMS_ROOT (Lab)");
static_assert(SC_COUNT   == NELEM(ITEMS_SEC),  "SecRow must match ITEMS_SEC");
static_assert(SW_COUNT   == NELEM(ITEMS_SEC_WIFI), "SecWifiRow must match ITEMS_SEC_WIFI");
static_assert(SW_COUNT   <= LIST_ROWS, "WiFi submenu must fit without scrolling");
#endif
// Every category must fit the visible window, or the point of splitting Tools
// up is lost — you would be back to scrolling, just one level deeper.
static_assert(CR_COUNT <= LIST_ROWS, "Card category must fit without scrolling");
static_assert(TR_COUNT <= LIST_ROWS, "Time category must fit without scrolling");
static_assert(NR_COUNT <= LIST_ROWS, "Network category must fit without scrolling");
static_assert(SR_COUNT <= LIST_ROWS, "System category must fit without scrolling");

static const MenuDef MENUS[MENU_COUNT] = {
  { "MENU",        ITEMS_ROOT,  NELEM(ITEMS_ROOT),  MENU_ROOT  },
  { "GAMES",       ITEMS_GAMES, NELEM(ITEMS_GAMES), MENU_ROOT  },   // 11 rows, scrolls
  { "TOOLS",       ITEMS_TOOLS, NELEM(ITEMS_TOOLS), MENU_ROOT  },
  { "TIC-TAC-TOE", ITEMS_TTT,   NELEM(ITEMS_TTT),   MENU_GAMES },
  { "CARD",        ITEMS_CARD,  NELEM(ITEMS_CARD),  MENU_TOOLS },
  { "TIME",        ITEMS_TIME,  NELEM(ITEMS_TIME),  MENU_TOOLS },
  { "NETWORK",     ITEMS_NET,   NELEM(ITEMS_NET),   MENU_TOOLS },
  { "SYSTEM",      ITEMS_SYS,   NELEM(ITEMS_SYS),   MENU_TOOLS },
#ifdef BADGE_EDITION_LAB
  { "LAB",         ITEMS_SEC,      NELEM(ITEMS_SEC),      MENU_ROOT },   // 6 rows, scrolls
  { "WIFI",        ITEMS_SEC_WIFI, NELEM(ITEMS_SEC_WIFI), MENU_SEC  },
#endif
};
static MenuId   gMenuId = MENU_ROOT;
// Selection/scroll persist per menu, so stepping back up lands where you left.
// `.n` is filled from MENUS[] in setup() rather than duplicated here.
static ListView gMenuView[MENU_COUNT] = {};

// --- Tic-Tac-Toe ---
static uint8_t ttt[9];             // 0 empty, 1 = X (you), 2 = O (cpu)
static int  tttCur = 0;
static int  tttWinner = 0;         // 0 none, 1 X, 2 O, 3 draw
static void tttReset() { for (int i = 0; i < 9; ++i) ttt[i] = 0; tttCur = 0; tttWinner = 0; }
static int  tttLineWinner() {
  static const int L[8][3] = {{0,1,2},{3,4,5},{6,7,8},{0,3,6},{1,4,7},{2,5,8},{0,4,8},{2,4,6}};
  for (auto& l : L) if (ttt[l[0]] && ttt[l[0]] == ttt[l[1]] && ttt[l[1]] == ttt[l[2]]) return ttt[l[0]];
  return 0;
}
static bool tttFull() { for (int i = 0; i < 9; ++i) if (!ttt[i]) return false; return true; }
static int  tttTryLine(int who) {  // returns a cell that completes/blocks a line for 'who', else -1
  static const int L[8][3] = {{0,1,2},{3,4,5},{6,7,8},{0,3,6},{1,4,7},{2,5,8},{0,4,8},{2,4,6}};
  for (auto& l : L) {
    int cnt = 0, empty = -1;
    for (int k = 0; k < 3; ++k) { if (ttt[l[k]] == who) cnt++; else if (!ttt[l[k]]) empty = l[k]; }
    if (cnt == 2 && empty >= 0) return empty;
  }
  return -1;
}
static void tttCpuMove() {
  int m = tttTryLine(2);                       // win
  if (m < 0) m = tttTryLine(1);                // block
  if (m < 0 && !ttt[4]) m = 4;                 // center
  if (m < 0) { int c[4] = {0,2,6,8}; for (int i = 0; i < 4; ++i) if (!ttt[c[i]]) { m = c[i]; break; } }
  if (m < 0) for (int i = 0; i < 9; ++i) if (!ttt[i]) { m = i; break; }
  if (m >= 0) ttt[m] = 2;
}
static void tttPlace() {
  if (tttWinner || ttt[tttCur]) return;
  ttt[tttCur] = 1; gameTone(2730, 40);
  tttWinner = tttLineWinner();
  if (!tttWinner && !tttFull()) { tttCpuMove(); tttWinner = tttLineWinner(); }
  if (!tttWinner && tttFull()) tttWinner = 3;
  if (tttWinner == 1) { gameTone(2730, 90); delay(60); gameTone(3200, 120); }  // win fanfare
  else if (tttWinner == 2 || tttWinner == 3) gameTone(2100, 200);              // stay in band
}

// --- Dice ---
static int gDie = 1;

// --- Higher / Lower ---
static int  hiloCur = 50, hiloScore = 0; static bool hiloOver = false;
static void hiloReset() { hiloCur = (int)random(1, 101); hiloScore = 0; hiloOver = false; }
static void hiloGuess(bool higher) {
  if (hiloOver) return;
  int nxt = (int)random(1, 101);
  bool ok = higher ? (nxt > hiloCur) : (nxt < hiloCur);  // strictly higher/lower
  if (ok) { hiloScore++; hiloCur = nxt; gameTone(2730, 40); }
  else    { hiloOver = true; gameTone(2100, 250); }
}

// ===========================================================================
//  GAME: 2048   (best e-paper fit — fully turn-based, one refresh per move)
// ===========================================================================
static uint16_t g2048[16];          // stores the VALUE (2,4,8..), 0 = empty
static uint32_t g2048Score = 0, g2048Best = 0;
static bool     g2048Over = false;
static void g2048Spawn() {
  int free_[16], n = 0;
  for (int i = 0; i < 16; ++i) if (!g2048[i]) free_[n++] = i;
  if (!n) return;
  g2048[free_[random(0, n)]] = (random(0, 10) == 0) ? 4 : 2;   // 10% fours
}
static void g2048Reset() {
  for (int i = 0; i < 16; ++i) g2048[i] = 0;
  g2048Score = 0; g2048Over = false;
  g2048Spawn(); g2048Spawn();
}
// Collapse one line of 4 (already ordered in the direction of travel).
// Returns true if anything moved or merged.
static bool g2048Line(uint16_t* v) {
  uint16_t t[4] = {0,0,0,0}; int k = 0; bool changed = false;
  for (int i = 0; i < 4; ++i) if (v[i]) t[k++] = v[i];         // compact
  for (int i = 0; i < 3; ++i)                                   // merge once per pair
    if (t[i] && t[i] == t[i+1]) {
      t[i] = (uint16_t)(t[i] * 2); g2048Score += t[i];
      for (int j = i + 1; j < 3; ++j) t[j] = t[j+1];
      t[3] = 0;
    }
  for (int i = 0; i < 4; ++i) { if (v[i] != t[i]) changed = true; v[i] = t[i]; }
  return changed;
}
static bool g2048Move(int dir) {    // 0=left 1=right 2=up 3=down
  bool moved = false;
  for (int a = 0; a < 4; ++a) {
    uint16_t line[4];
    for (int b = 0; b < 4; ++b) {
      int idx = (dir < 2) ? a * 4 + (dir == 0 ? b : 3 - b)
                          : (dir == 2 ? b : 3 - b) * 4 + a;
      line[b] = g2048[idx];
    }
    if (g2048Line(line)) moved = true;
    for (int b = 0; b < 4; ++b) {
      int idx = (dir < 2) ? a * 4 + (dir == 0 ? b : 3 - b)
                          : (dir == 2 ? b : 3 - b) * 4 + a;
      g2048[idx] = line[b];
    }
  }
  return moved;
}
static bool g2048CanMove() {
  for (int i = 0; i < 16; ++i) if (!g2048[i]) return true;
  for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) {
    uint16_t v = g2048[r*4+c];
    if (c < 3 && v == g2048[r*4+c+1]) return true;
    if (r < 3 && v == g2048[(r+1)*4+c]) return true;
  }
  return false;
}
// Returns false for an illegal move, so the caller can skip a pointless refresh.
static bool g2048Do(int dir) {
  if (g2048Over) return false;
  if (!g2048Move(dir)) return false;            // nothing slid or merged
  g2048Spawn();
  if (g2048Score > g2048Best) { g2048Best = g2048Score; scoreSave("hs_2048", g2048Best); }
  if (!g2048CanMove()) g2048Over = true;
  return true;
}

// ===========================================================================
//  GAME: Tic-Tac-Toe  (2 Player)
// ===========================================================================
static int ttt2Board[9];    // 0=empty, 1=X, 2=O
static int ttt2Cursor = 0;  // 0-8
static int ttt2Turn = 1;    // 1=X, 2=O
static int ttt2Winner = 0;  // 0=none, 1=X, 2=O, 3=Draw

static void ttt2Reset() {
  memset(ttt2Board, 0, sizeof(ttt2Board));
  ttt2Cursor = 0;
  ttt2Turn = 1;
  ttt2Winner = 0;
}

static bool checkTicTacToeWin(int p) {
  const int wins[8][3] = {
    {0,1,2}, {3,4,5}, {6,7,8}, // Rows
    {0,3,6}, {1,4,7}, {2,5,8}, // Cols
    {0,4,8}, {2,4,6}           // Diags
  };
  for (int i = 0; i < 8; ++i) {
    if (ttt2Board[wins[i][0]] == p && ttt2Board[wins[i][1]] == p && ttt2Board[wins[i][2]] == p)
      return true;
  }
  return false;
}

// ===========================================================================
//  GAME: Snake  (TURN-BASED — one step per keypress)
// ===========================================================================
//  Deliberately not real-time: a partial refresh is ~0.5 s, so an arcade-paced
//  snake would be unplayable, would need a permanent wake lock, and would eat the
//  50 mAh cell. One step per press reads as a puzzle and costs nothing idle.
static const int SNK_W = 24, SNK_H = 11;        // 8 px cells over 192x88 play area
static uint8_t snkX[80], snkY[80];
static int     snkLen = 0, snkDir = 0;          // dir 0=R 1=D 2=L 3=U
static uint8_t snkFx = 0, snkFy = 0;
static int     snkScore = 0, snkBest = 0;
static bool    snkDead = false;
static void snkFood() {
  for (int tries = 0; tries < 200; ++tries) {
    uint8_t x = (uint8_t)random(0, SNK_W), y = (uint8_t)random(0, SNK_H);
    bool hit = false;
    for (int i = 0; i < snkLen; ++i) if (snkX[i] == x && snkY[i] == y) { hit = true; break; }
    if (!hit) { snkFx = x; snkFy = y; return; }
  }
}
static void snkReset() {
  snkLen = 3; snkDir = 0; snkScore = 0; snkDead = false;
  for (int i = 0; i < snkLen; ++i) { snkX[i] = (uint8_t)(3 - i); snkY[i] = SNK_H / 2; }
  snkFood();
}
static void snkStep() {
  if (snkDead) return;
  int nx = snkX[0], ny = snkY[0];
  if      (snkDir == 0) nx++; else if (snkDir == 1) ny++;
  else if (snkDir == 2) nx--; else                  ny--;
  if (nx < 0 || ny < 0 || nx >= SNK_W || ny >= SNK_H) { snkDead = true; gameTone(2100, 220); return; }
  for (int i = 0; i < snkLen; ++i)
    if (snkX[i] == nx && snkY[i] == ny) { snkDead = true; gameTone(2100, 220); return; }
  bool ate = (nx == snkFx && ny == snkFy);
  if (ate && snkLen < (int)sizeof(snkX)) snkLen++;
  for (int i = snkLen - 1; i > 0; --i) { snkX[i] = snkX[i-1]; snkY[i] = snkY[i-1]; }
  snkX[0] = (uint8_t)nx; snkY[0] = (uint8_t)ny;
  if (ate) { snkScore++; if (snkScore > snkBest) snkBest = snkScore; snkFood(); gameTone(2900, 40); }
}
static void snkTurn(int d) { if (!snkDead && (d + 2) % 4 != snkDir) snkDir = d; snkStep(); }

// ===========================================================================
//  GAME: Conway's Game of Life
// ===========================================================================
static const int LIFE_W = 40, LIFE_H = 18;      // 6 px cells over 240x108
static uint8_t lifeGrid[LIFE_H][LIFE_W];
static uint32_t lifeGen = 0;
static int      lifeSeed = 0;
static void lifeClear() { memset(lifeGrid, 0, sizeof(lifeGrid)); lifeGen = 0; }
static void lifeSet(int x, int y) { if (x>=0&&y>=0&&x<LIFE_W&&y<LIFE_H) lifeGrid[y][x] = 1; }
static void lifeSeedPattern(int which) {
  lifeClear();
  if (which == 0) {                             // random soup
    for (int y = 0; y < LIFE_H; ++y) for (int x = 0; x < LIFE_W; ++x)
      lifeGrid[y][x] = (uint8_t)(random(0, 100) < 32);
  } else if (which == 1) {                      // gliders
    for (int g = 0; g < 3; ++g) {
      int ox = 4 + g * 12, oy = 3 + g * 4;
      lifeSet(ox+1,oy); lifeSet(ox+2,oy+1); lifeSet(ox,oy+2); lifeSet(ox+1,oy+2); lifeSet(ox+2,oy+2);
    }
  } else {                                      // pulsar
    int ox = LIFE_W/2 - 6, oy = LIFE_H/2 - 6;
    const int p[][2] = {{2,0},{3,0},{4,0},{8,0},{9,0},{10,0}};
    for (auto& c : p) { lifeSet(ox+c[0],oy+c[1]); lifeSet(ox+c[0],oy+12);
                        lifeSet(ox+c[1],oy+c[0]); lifeSet(ox+12,oy+c[0]);
                        lifeSet(ox+c[0],oy+5);  lifeSet(ox+c[0],oy+7);
                        lifeSet(ox+5,oy+c[0]);  lifeSet(ox+7,oy+c[0]); }
  }
  lifeGen = 0;
}
static int lifePop() {
  int n = 0; for (int y=0;y<LIFE_H;++y) for (int x=0;x<LIFE_W;++x) n += lifeGrid[y][x]; return n;
}
static void lifeStep() {                        // toroidal wrap
  static uint8_t nxt[LIFE_H][LIFE_W];
  for (int y = 0; y < LIFE_H; ++y) for (int x = 0; x < LIFE_W; ++x) {
    int n = 0;
    for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
      if (!dx && !dy) continue;
      n += lifeGrid[(y+dy+LIFE_H)%LIFE_H][(x+dx+LIFE_W)%LIFE_W];
    }
    nxt[y][x] = (uint8_t)(lifeGrid[y][x] ? (n == 2 || n == 3) : (n == 3));
  }
  memcpy(lifeGrid, nxt, sizeof(lifeGrid));
  lifeGen++;
}

// ===========================================================================
//  GAME: Simon  (sequence memory)
// ===========================================================================
//  Tones must sit in the Buzzer8530SMD's ~2.0-3.5 kHz resonant band or they are
//  inaudible, so the four pads are close in pitch — which is why each pad ALSO
//  gets a distinct on-screen shape and highlight. The game is fully playable with
//  sound off.
static const int SIMON_TONE[4] = { 2200, 2500, 2800, 3200 };
static uint8_t simonSeq[32];
static int  simonLen = 0, simonPos = 0, simonBest = 0;
static bool simonOver = false, simonShowing = false;
static int  simonFlash = -1;                     // pad to highlight while playing back
static void simonReset() { simonLen = 0; simonPos = 0; simonOver = false; simonFlash = -1; }

// --- Battery / charging ---
//  The MCP73831 STAT pin (U5.1) is NOT wired to a GPIO on this board — it only
//  drives LED1 — and USB VBUS only feeds the 5V rail. So there is no direct
//  "charging" signal to read. Two ways to get one:
//   (A) RELIABLE: jumper MCP73831 STAT (U5 pin 1) -> a free GPIO (e.g. IO21),
//       then set CHARGE_STAT_PIN below. STAT is open-drain, LOW while charging.
//   (B) FALLBACK (default, no hardware): infer charging from a RISING battery
//       voltage. Shows the bolt while the cell is actually taking charge; clears
//       when full (flat) or on battery (falling). Approximate, but solder-free.
#define CHARGE_STAT_PIN -1        // set to e.g. 21 if you wire STAT -> that GPIO

static float gVbat = 0; static int gPct = 0;
static bool  gCharging = false;
static float gVbatPrev = 0;

static bool  gRadioUp = false;      // set by radioBegin/radioEnd
static bool  gBattStale = false;    // reading is old because the radio owns ADC2
// What the ID card currently has painted, so background sampling can't mask a change.
static int   gPctPainted = -1;
static bool  gChgPainted = false;

// A linear 3.30-4.20 V map badly misreads a LiPo, which spends most of its charge
// between 3.7 and 4.0 V — a nearly-full cell would show ~45%. Piecewise curve of
// the real discharge shape instead.
static int lipoPct(float v) {
  struct P { float v; int p; };
  static const P C[] = { {3.30f,0}, {3.60f,10}, {3.70f,25}, {3.80f,50},
                         {3.95f,75}, {4.10f,95}, {4.20f,100} };
  const int n = sizeof(C) / sizeof(C[0]);
  if (v <= C[0].v)     return 0;
  if (v >= C[n-1].v)   return 100;
  for (int i = 1; i < n; ++i)
    if (v < C[i].v) {
      float f = (v - C[i-1].v) / (C[i].v - C[i-1].v);
      return (int)(C[i-1].p + f * (C[i].p - C[i-1].p) + 0.5f);
    }
  return 100;
}
// ===========================================================================
//  MUSIC  (Tools > Music)
// ===========================================================================
//  Everything here is transposed ABOVE concert pitch, and that is not a stylistic
//  choice — it is the transducer.
//
//  U4 is a Buzzer8530SMD: a MAGNETIC buzzer, not a wideband speaker. It has a
//  sharp mechanical resonance at BUZZER_HZ (2730 Hz) — which is exactly why
//  uiBeep() and alarmTone() use that frequency and nothing else. Sensitivity
//  falls away steeply either side of it: a melody written where a piano would
//  play it, around middle C at 262 Hz, is more than three octaves below
//  resonance and comes out as a faint tick you have to hold the badge to your
//  ear to hear.
//
//  So each tune below is written so its range brackets 2730 Hz — roughly G6
//  (1568) to G7 (3136). That puts the loudest notes right on resonance and the
//  quietest an octave below it, which is the most a monophonic square wave on
//  this part is going to give. It sounds high because it has to.
//
//  Equal temperament, A4 = 440 Hz, rounded to the nearest hertz — ledcWriteTone
//  takes an integer and the divider quantises it further anyway.
#define N_C6  1047
#define N_D6  1175
#define N_E6  1319
#define N_G6  1568
#define N_GS6 1661
#define N_A6  1760
#define N_B6  1976
#define N_C7  2093
#define N_D7  2349
#define N_DS7 2489
#define N_E7  2637
#define N_F7  2794
#define N_FS7 2960
#define N_G7  3136
#define N_A7  3520
#define N_AS7 3729
#define N_C8  4186
#define N_REST   0

struct Note { uint16_t hz; uint16_t ms; };
struct Tune { const char* name; const Note* notes; uint8_t n; };

// An original fanfare, and the reason it is first: it is the one thing here
// that is ours. Rising C-major arpeggio, then a two-note accent that lands on
// G7 — the note nearest resonance, so the tune ends on its loudest sound.
static const Note T_ONETAP[] = {
  {N_G6, 90}, {N_C7, 90}, {N_E7, 90}, {N_G7, 260},
  {N_REST, 70}, {N_E7, 90}, {N_G7, 340},
};
// Beethoven, 1824. Public domain, as is everything else below — a badge that
// ships to other people is not the place for music somebody still owns.
static const Note T_JOY[] = {
  {N_E7,220},{N_E7,220},{N_F7,220},{N_G7,220},
  {N_G7,220},{N_F7,220},{N_E7,220},{N_D7,220},
  {N_C7,220},{N_C7,220},{N_D7,220},{N_E7,220},
  {N_E7,330},{N_D7,110},{N_D7,440},
};
// Beethoven, c. 1810 — the opening figure, twice, and nothing after it.
//
// The piece then falls to a low arpeggio (C, E, A below the theme). Written
// where it belongs that lands at 1047 Hz, an octave and a half under resonance,
// where this buzzer is most of the way to silent — the phrase would drop out
// mid-tune and read as a fault. Transposing just that phrase up would invert
// the contour, which is the half of it people recognise. So it stops at the
// figure that survives the transducer.
static const Note T_ELISE[] = {
  {N_E7,150},{N_DS7,150},{N_E7,150},{N_DS7,150},{N_E7,150},
  {N_B6,150},{N_D7,150},{N_C7,150},{N_A6,380},
  {N_REST,120},
  {N_E7,150},{N_DS7,150},{N_E7,150},{N_DS7,150},{N_E7,150},
  {N_B6,150},{N_D7,150},{N_C7,150},{N_A6,480},
};
// Petzold's Minuet in G, long misattributed to Bach. Public domain either way.
static const Note T_MINUET[] = {
  {N_D7,300},{N_G6,110},{N_A6,110},{N_B6,110},{N_C7,110},
  {N_D7,300},{N_G6,300},{N_G6,300},
  {N_E7,300},{N_C7,110},{N_D7,110},{N_E7,110},{N_FS7,110},
  {N_G7,300},{N_G6,300},{N_G6,300},
};
// English traditional, 16th century.
static const Note T_GREEN[] = {
  {N_A6,200},{N_C7,300},{N_D7,150},{N_E7,300},{N_F7,150},
  {N_E7,300},{N_D7,150},{N_B6,300},{N_G6,150},
  {N_A6,300},{N_B6,150},{N_C7,300},{N_A6,150},
  {N_A6,300},{N_GS6,150},{N_A6,450},
};
// The stadium call. Traditional, no known author.
static const Note T_CHARGE[] = {
  {N_G6,120},{N_C7,120},{N_E7,120},{N_G7,240},
  {N_REST,60},{N_E7,120},{N_G7,420},
};
// Korobeiniki — Russian folk song, words by Nekrasov, 1861. Widely known now as
// the Tetris theme; called by its own name here because the FOLK MELODY is what
// is public domain. "Tetris" is a trademark of The Tetris Company and naming it
// that would imply an association this badge does not have.
//
// Transcribed from robsoncouto/arduino-songs (his sketch, his transcription,
// used with the credit he asks for in that repo's README) and then converted:
// his format is note-plus-duration-divisor against a tempo, this one is
// explicit Hz and milliseconds. Shifted +2 octaves, which lands it at
// 1760-3520 Hz — the best-fitting tune here, straddling the 2730 Hz resonance
// almost evenly. Cut after the A section, on its own cadence, rather than
// stopping mid-phrase.
static const Note T_KOROB[] = {
  {N_E7,416},{N_B6,208},{N_C7,208},{N_D7,416},{N_C7,208},{N_B6,208},
  {N_A6,416},{N_A6,208},{N_C7,208},{N_E7,416},{N_D7,208},{N_C7,208},
  {N_B6,624},{N_C7,208},{N_D7,416},{N_E7,416},{N_C7,416},{N_A6,416},
  {N_A6,416},
};
// Beethoven's Fifth, 1808 — the four-note motif, written out by hand rather
// than lifted, because it is four notes twice and there is nothing to get wrong.
//
// It is also the best-fitting thing in this list by some margin: G-G-G-Eb then
// F-F-F-D spans 2349-3136 Hz, a fifth, sitting right across resonance. Nothing
// here drops away, which is the opposite of the problem every long melody has
// on this buzzer.
static const Note T_FIFTH[] = {
  {N_G7,140},{N_G7,140},{N_G7,140},{N_DS7,700},
  {N_REST,150},
  {N_F7,140},{N_F7,140},{N_F7,140},{N_D7,900},
};
// English traditional, 16th century or thereabouts. Same source and conversion
// as the two below; +2 octaves.
static const Note T_XMAS[] = {
  {N_C7,428},{N_F7,428},{N_F7,214},{N_G7,214},{N_F7,214},{N_E7,214},
  {N_D7,428},{N_D7,428},{N_D7,428},{N_G7,428},{N_G7,214},{N_A7,214},
  {N_G7,214},{N_F7,214},{N_E7,428},{N_C7,428},{N_C7,428},{N_A7,428},
  {N_A7,214},{N_AS7,214},{N_A7,214},{N_G7,214},{N_F7,428},{N_D7,428},
};
// "The Lick" — the seven-note jazz cliche every horn player has played ten
// thousand times. No author, no owner; it is a scale fragment that turns up in
// Bach and in bebop, and it is in here because somebody will find it and laugh.
static const Note T_LICK[] = {
  {N_D7,277},{N_E7,277},{N_F7,277},{N_G7,277},{N_E7,555},{N_C7,277},
  {N_D7,900},
};
// "Good Morning to All", Hill sisters, 1893 — the melody Happy Birthday is sung
// to. Warner/Chappell's claim over it was ruled invalid in 2015 and the case
// settled in 2016; it is public domain. Same source and conversion as above,
// shifted +3 octaves and taken at 0.8x, because fifteen seconds of square wave
// is a long time to stand there.
static const Note T_BIRTHDAY[] = {
  {N_C7,342},{N_C7,171},{N_D7,513},{N_C7,513},{N_F7,513},{N_E7,1028},
  {N_C7,342},{N_C7,171},{N_D7,513},{N_C7,513},{N_G7,513},{N_F7,1028},
  {N_C7,342},{N_C7,171},{N_C8,513},{N_A7,513},{N_F7,513},{N_E7,513},
  {N_D7,513},{N_AS7,342},{N_AS7,171},{N_A7,513},{N_F7,513},{N_G7,513},
  {N_F7,1028},
};

#define TUNE(nm, arr) { nm, arr, (uint8_t)(sizeof(arr) / sizeof((arr)[0])) }
static const Tune TUNES[] = {
  TUNE("Onetap",       T_ONETAP),
  TUNE("Ode to Joy",   T_JOY),
  TUNE("Fur Elise",    T_ELISE),      // ASCII only: the fonts stop at codepoint 126
  TUNE("Minuet in G",  T_MINUET),
  TUNE("Greensleeves", T_GREEN),
  TUNE("Charge!",      T_CHARGE),
  TUNE("Korobeiniki",  T_KOROB),
  TUNE("Fifth",        T_FIFTH),
  TUNE("The Lick",     T_LICK),
  TUNE("Merry Xmas",   T_XMAS),
  TUNE("Happy Bday",   T_BIRTHDAY),   // shortened: the list column is ~150 px
};
static const int TUNES_N = (int)(sizeof(TUNES) / sizeof(TUNES[0]));

// fwd: defined near loop(). tunePlay() needs it for the same reason the
// blocking game animations do — see there.
static void flushButtons();

// Blocking, like every other sound on this badge, and for the reason stated at
// toneBlocking(): the buzzer and the e-paper boost converter share a rail that
// browns out when both draw at once. A tune that played in the background would
// eventually overlap a refresh. Nothing repaints while this runs.
//
// Any button aborts, polled between notes the way lifeRun() polls between
// generations — six seconds of Greensleeves with no way to stop it is a feature
// nobody wants twice. flushButtons() afterwards so the press that stopped the
// music is not then read as a menu keypress.
//
// Not gated on gSndGame: reaching this took four deliberate presses and a
// screen that says RIGHT = play. A mute that silences the jukebox reads as a
// broken jukebox.
static void tunePlay(const Tune& t) {
  for (uint8_t i = 0; i < t.n; ++i) {
    const Note& n = t.notes[i];
    if (n.hz) toneBlocking(n.hz, n.ms);
    else      delay(n.ms);
    // A gap, or two notes at the same pitch run together into one long one and
    // the rhythm disappears.
    ledcWrite(BUZZER_LEDC_CH, 0);
    delay(18);
    for (int b = 0; b < BUTTON_COUNT; ++b)
      if (digitalRead(BUTTON_PINS[b]) == LOW) { i = t.n; break; }
  }
  ledcWrite(BUZZER_LEDC_CH, 0);
  flushButtons();
}

// ---- cell spec + charge-rate math (drives the advanced battery page) --------
#define BATT_CAPACITY_MAH 50.0f      // the installed cell
#define R9_KOHM           2.0f       // MCP73831 PROG resistor -> I_chg = 1000/R9 mA
#define DRAW_IDLE_MA      0.5f       // light sleep, panel hibernating
#define DRAW_DEEP_MA      0.01f      // deep sleep (~10 uA) — cell self-discharge dominates here
#define DRAW_AWAKE_MA     35.0f      // CPU 80 MHz, panel idle between refreshes

// Voltage history for the sparkline. uint16 millivolts keeps it to 128 bytes.
static const int VHIST_N = 64;
static uint16_t gVHist[VHIST_N];
static int      gVHistN = 0, gVHistHead = 0;
static uint16_t gVMin = 0xFFFF, gVMax = 0;
static void vhistPush(uint16_t mv) {
  gVHist[gVHistHead] = mv;
  gVHistHead = (gVHistHead + 1) % VHIST_N;
  if (gVHistN < VHIST_N) gVHistN++;
  if (mv < gVMin) gVMin = mv;
  if (mv > gVMax) gVMax = mv;
}

#define RTC_MAGIC_VALID 0x1BADB002
RTC_DATA_ATTR uint32_t rtc_magic = 0;
RTC_DATA_ATTR float    rtc_vbat_prev = 0;
RTC_DATA_ATTR bool     rtc_charging = false;
// What was actually PAINTED on the panel when we went to sleep, as distinct from
// what the cell was doing. The instant-wake check in setup() compares against
// these; it previously compared gPct (0..100) against rtc_vbat_prev (volts, so 3
// or 4 once truncated to int), which is never within tolerance for any charge
// above 7% — so the fast path it guards effectively never ran. Percent must be
// compared with percent.
RTC_DATA_ATTR int      rtc_pct_painted = -1;
RTC_DATA_ATTR bool     rtc_chg_painted = false;

static void battRead() {
  // IO18 is ADC2, which the WiFi peripheral takes over. It fails SILENTLY (returns
  // plausible garbage), so the only protection is not reading it while the radio is up.
  if (gRadioUp) { gBattStale = true; return; }
  uint32_t acc = 0;
  for (int i = 0; i < 8; ++i) acc += analogReadMilliVolts(PIN_VBAT_ADC);
  gVbat = (acc / 8) * 2.0f / 1000.0f;                  // R13/R14 = 100k/100k divider
  gPct  = lipoPct(gVbat);
  gBattStale = false;
  static uint32_t lastHist = 0;
  if (millis() - lastHist >= 30000 || lastHist == 0) {
    vhistPush((uint16_t)(gVbat * 1000.0f + 0.5f));
    lastHist = millis();
  }

  // Load from deep-sleep persistent memory on very first execution
  static bool rtcLoaded = false;
  if (!rtcLoaded && rtc_magic == RTC_MAGIC_VALID) {
    gVbatPrev = rtc_vbat_prev;
    gCharging = rtc_charging;
    rtcLoaded = true;
  }

#if CHARGE_STAT_PIN >= 0
  gCharging = (digitalRead(CHARGE_STAT_PIN) == LOW);   // open-drain: LOW = charging
#else
  if (gVbatPrev > 0) {                                 // need a prior sample to compare
    if      (gVbat > gVbatPrev + 0.05f) { gCharging = true; gVbatPrev = gVbat; }
    else if (gVbat < gVbatPrev - 0.05f) { gCharging = false; gVbatPrev = gVbat; }
    // flat (full / idle): keep previous state
  } else {
    gVbatPrev = gVbat;
  }

  // USB data present means USB power present, so this is a sound POSITIVE hint
  // and it stays.
  //
  // The reverse is not true, and asserting it caused a self-sustaining loop.
  // There used to be a rule here that losing (bool)Serial meant "unplugged from
  // a PC", clearing gCharging. But (bool)Serial reports whether a HOST has the
  // CDC port OPEN, not whether a cable is attached — closing a serial monitor
  // drops it with nothing unplugged. That made gCharging track the host's port
  // state, loop()'s charge-change repaint fired on every flip, each repaint
  // blocked ~1.74 s in a full refresh, the monitor saw no output and restarted
  // its stream, and restarting the stream flipped the port state again. Round
  // and round, a full-panel refresh every few seconds, on the rail this board
  // browns out on.
  //
  // Unplugging is detected honestly by the voltage falling, a few lines up.
  if ((bool)Serial) gCharging = true;
#endif

  // Persist current state so it survives deep sleep
  rtc_vbat_prev = gVbatPrev;
  rtc_charging = gCharging;
  rtc_magic = RTC_MAGIC_VALID;
}

// ===========================================================================
//  QR CODE  (contact / URL payloads)
// ===========================================================================
//  ricmoo/QRCode does NOT check that a payload fits the chosen version — its own
//  source carries an "@TODO: Return error if data is too big" — so pick the
//  version from the byte-mode capacity table ourselves instead of trusting a
//  return code. Capacities below are for ECC_LOW, byte mode.
//  Size budget: the page draws with no header, so 122 px is available. A version
//  is rendered as (size + 2*quiet) * scale px; version 4 (33 modules) + 2-module
//  quiet zone at 3 px/module = 111 px, which fits. Version 5 needs scale 2, whose
//  0.39 mm modules get marginal to scan — so keep payloads inside version 4.
static const uint16_t QR_CAP_L[] = { 0, 17, 32, 53, 78, 106, 134 };  // index = version
static const int      QR_VER_MAX = 6;
static uint8_t gQrBuf[224];          // >= qrcode_getBufferSize(6) = 211
static int     gQrSel = 0;

static uint8_t qrPickVersion(size_t len) {
  for (int v = 1; v <= QR_VER_MAX; ++v) if (len <= QR_CAP_L[v]) return (uint8_t)v;
  return 0;                          // too long to encode
}
struct QrPayload { const char* label; const char* data; };
// MECARD (not vCard) — far more compact, and every phone camera understands it.
// The contact payload is BUILT AT RUNTIME now that the name comes from a paired
// profile: it used to be a literal containing "Lawrence,Austin", and a longer
// name would silently push the payload past version 4's 78-byte cap straight
// into drawQr's "payload too long" branch.
static char gQrContact[96] = "";
static QrPayload QR_PAYLOADS[] = {
#ifdef BADGE_EDITION_GIFT
  { "Onetap Labs", gQrContact },
#else
  { "Contact", gQrContact },
#endif
  { "Website", "https://onetaplabs.com" },
};
static const int QR_N = sizeof(QR_PAYLOADS) / sizeof(QR_PAYLOADS[0]);

// "Austin Lawrence" -> "Lawrence,Austin" (MECARD wants family,given).
static void mecardName(char* out, size_t n) {
  const char* sp = strrchr(gCardName, ' ');
  if (!sp) { strlcpy(out, gCardName, n); return; }
  size_t famLen = strlen(sp + 1);
  if (famLen + 1 >= n) { strlcpy(out, gCardName, n); return; }
  strlcpy(out, sp + 1, n);                       // family
  strlcat(out, ",", n);
  size_t given = (size_t)(sp - gCardName);       // given (may be several words)
  size_t room  = n - strlen(out) - 1;
  strncat(out, gCardName, given < room ? given : room);
}

// Build the largest contact payload that still fits QR version 4, degrading
// field by field. Anything past QR_CAP_L[4] renders at scale 2, whose 0.39 mm
// modules are marginal to scan off e-paper — so dropping ORG/URL is strictly
// better than shipping a QR that no phone can read.
static void qrRebuildContact() {
#ifdef BADGE_EDITION_GIFT
  // On a team badge the contact QR is the wearer's own card, so someone can scan
  // it and keep their details. Handing the recipient a QR of himself would be a
  // strange gift; what he might actually want is a way to reach the people who
  // made it. Fixed string, so nothing needs rebuilding when the name is set.
  snprintf(gQrContact, sizeof(gQrContact),
           "MECARD:N:%s;URL:onetaplabs.com;;", CARD_ORG);
  return;
#else
  char nm[64];
  mecardName(nm, sizeof(nm));
  const uint16_t cap = QR_CAP_L[4];

  snprintf(gQrContact, sizeof(gQrContact),
           "MECARD:N:%s;ORG:%s;URL:onetaplabs.com;;", nm, CARD_ORG);
  if (strlen(gQrContact) <= cap) return;

  snprintf(gQrContact, sizeof(gQrContact), "MECARD:N:%s;URL:onetaplabs.com;;", nm);
  if (strlen(gQrContact) <= cap) return;

  snprintf(gQrContact, sizeof(gQrContact), "MECARD:N:%s;;", nm);
  if (strlen(gQrContact) <= cap) return;

  // A name alone that cannot fit v4 means something is badly wrong with the
  // profile; truncate rather than hand drawQr an unencodable payload.
  gQrContact[cap] = 0;
#endif
}

// ===========================================================================
//  ADVANCED HARDWARE MONITOR
// ===========================================================================
//  ESP.getFlashChipSize() only reports what the BOOTLOADER HEADER was built with,
//  so a mis-specified board definition looks self-consistent. Reading the flash
//  chip's JEDEC id gives the PHYSICAL size, which is the only way to settle this
//  module's identity from software (the BOM says N16R2, the build is configured
//  N4R8). Capacity byte is a power of two: 0x16=4MB, 0x17=8MB, 0x18=16MB.
static uint32_t flashPhysBytes() {
  static uint32_t cached = 0;
  if (cached) return cached;
  uint32_t id = 0;
  if (esp_flash_read_id(esp_flash_default_chip, &id) == ESP_OK) {
    uint8_t cap = (uint8_t)(id & 0xFF);
    if (cap >= 0x10 && cap <= 0x20) cached = 1UL << cap;
  }
  return cached;                                  // 0 = couldn't read
}
static const char* flashModeName() {
  switch (ESP.getFlashChipMode()) {
    case FM_QIO:  return "QIO";
    case FM_QOUT: return "QOUT";
    case FM_DIO:  return "DIO";
    case FM_DOUT: return "DOUT";
    case FM_FAST_READ: return "FASTRD";
    case FM_SLOW_READ: return "SLOWRD";
    default: return "?";
  }
}
static const char* fmtKB(char* b, size_t n, uint32_t bytes) {
  snprintf(b, n, "%u K", (unsigned)(bytes / 1024));
  return b;
}
static const char* fmtMB(char* b, size_t n, uint32_t bytes) {
  if (!bytes) return "--";
  if (bytes % (1024UL * 1024UL) == 0) snprintf(b, n, "%u MB", (unsigned)(bytes / (1024UL * 1024UL)));
  else                                snprintf(b, n, "%.1f MB", bytes / (1024.0 * 1024.0));
  return b;
}

enum HwRow { HW_CHIP, HW_CORES, HW_CLOCK, HW_APB,
             HW_HEAP, HW_HEAPFREE, HW_HEAPMIN, HW_HEAPBLK,
             HW_PSRAM, HW_PSRAMFREE,
             HW_FLASHCFG, HW_FLASHPHYS, HW_FLASHMODE, HW_FLASHSPD,
             HW_FW, HW_APPFREE, HW_BACK, HW_N };
static const char* const HW_LABELS[] = {
  "Chip", "Cores", "CPU clock", "APB clock",
  "Heap total", "Heap free", "Heap min", "Largest blk",
  "PSRAM", "PSRAM free",
  "Flash cfg", "Flash phys", "Flash mode", "Flash speed",
  "Firmware", "App free", "< Back",
};
static_assert(sizeof(HW_LABELS) / sizeof(HW_LABELS[0]) == HW_N, "HW_LABELS must match HwRow");

// ===========================================================================
//  QWIIC / I2C SCAN
// ===========================================================================
static uint8_t gI2cAddr[16];
static int     gI2cN = 0;
static void i2cScan() {
  gI2cN = 0;
  for (uint8_t a = 8; a < 120 && gI2cN < 16; ++a) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) gI2cAddr[gI2cN++] = a;
  }
}
// Best-guess identification for the parts most likely on a Qwiic bus.
static const char* i2cName(uint8_t a) {
  switch (a) {
    case 0x0C: case 0x0D: return "AK8963 mag";
    case 0x18: case 0x19: return "LIS3DH accel";
    case 0x1C: case 0x1E: return "LSM303 / MMA";
    case 0x20: case 0x21:
    case 0x22: case 0x23: return "PCF8574 GPIO";
    case 0x24: return "PN532 NFC";        // R2 Lab: 13.56 MHz reader on Qwiic
    case 0x27: return "PCF8574 / LCD";
    case 0x29: return "VL53L0X / TSL2591";
    case 0x38: return "AHT20 / touch";
    case 0x39: return "APDS9960";
    case 0x36: return "MAX17048 gauge";   // R2 Lab: I2C fuel gauge (radio-independent SoC)
    case 0x3C: case 0x3D: return "SSD1306 OLED";
    case 0x40: return "INA219 / SHT31";
    case 0x44: case 0x45: return "SHT3x";
    case 0x48: return "ADS1115 / TMP102";
    case 0x50: case 0x51: return "EEPROM";
    case 0x53: return "ADXL345";
    case 0x57: return "MAX3010x";
    case 0x5A: return "CCS811 / MPR121";
    case 0x60: return "MCP4725 / Si5351";
    case 0x68: case 0x69: return "MPU6050 / DS3231";
    case 0x6A: case 0x6B: return "LSM6DS IMU";
    case 0x76: case 0x77: return "BME280 / BMP3xx";
    default:   return "unknown";
  }
}

// NVS handle — declared here because both the radio (last-known epoch) and the
// settings editor persist through it.
static Preferences gPrefs;
static const char* NVS_NS = "onetapid";

// ===========================================================================
//  BADGE IDENTITY, PAIRING TOKEN, AND THE OFFLINE PIPELINE CACHE
// ===========================================================================
//  Everything here exists because of one hardware fact: deep sleep is the
//  default, and a deep-sleep wake is a COLD BOOT. RAM does not survive it. If
//  the task list lived only in RAM, every single wake would need Wi-Fi — and
//  Wi-Fi on this board is gated on external power. So the list is cached in
//  NVS, the screen works offline, and syncing is the exception rather than the
//  path.
//
//  ⚠ Preferences keys are capped at 15 characters. Silently truncating two keys
//  to the same prefix would make them alias.
static const char* K_TOKEN   = "dev_tok";
static const char* K_NAME    = "pf_name";
static const char* K_TITLE   = "pf_title";
static const char* K_BID     = "pf_id";
static const char* K_PIPE    = "pipe_v1";
static const char* K_SYNCAT  = "sync_at";
static const char* K_NEXTTRY = "sync_next";
// How the last firmware update went, in the exact form it goes on the wire
// ("ok|1.5.0" or "err|1.5.0|<reason>"). It lives in NVS because the badge
// cannot report a success at the time it happens — succeeding means rebooting,
// and the reboot ends the conversation. It is sent on the next sync, which for
// a success is being sent by the new image.
static const char* K_OTAREP  = "ota_rep";

// Must equal MAX_TASKS in the dashboard's lib/badge/wire.ts. Both sides cap, so
// a mismatch truncates rather than overruns — but they should not disagree.
static const int PIPE_MAX = 12;

struct PipeTask {
  char     id[9];        // first 8 hex of the task uuid — enough to correlate
  char     title[57];    // MAX_TITLE 56 + NUL
  char     project[25];  // MAX_PROJECT 24 + NUL
  uint16_t due;          // days since 2020-01-01; 0 = no due date
  uint8_t  status;       // 0 todo · 1 in_progress · 2 in_review · 3 done
  uint8_t  prio;         // 0 low · 1 medium · 2 high
};
// Must equal MAX_PROJECTS in the dashboard's lib/badge/wire.ts.
static const int PROJ_MAX = 8;

// A project and how much of YOUR work in it is done. This is what the pipeline
// screen leads with: at arm's length a progress bar per project carries further
// than the first five of twenty-seven task titles.
struct PipeProject {
  char     name[25];     // MAX_PROJECT 24 + NUL
  uint16_t done;
  uint16_t total;        // always >= done; the server clamps, and so do we
};
struct PipeCache {
  uint16_t magic;        // 0x0BAD — distinguishes "never written" from "zeroed"
  uint8_t  version;      // bump to invalidate the whole cache on a layout change
  uint8_t  n;            // tasks actually stored
  uint16_t total;        // tasks the server says exist (may exceed n)
  uint32_t syncedAt;     // UTC epoch of the sync that produced this
  uint8_t  np;           // projects actually stored
  PipeTask t[PIPE_MAX];
  PipeProject p[PROJ_MAX];
};
static const uint16_t PIPE_MAGIC   = 0x0BAD;
// v2 added the project array. The version check discards a v1 blob wholesale
// rather than trying to read the old layout — a stale cache costs one sync, a
// misread one would render garbage that looks like real data.
static const uint8_t  PIPE_VERSION = 2;
static_assert(sizeof(PipeCache) <= 1600, "pipe cache must sit comfortably in NVS");
// ListView::n is int8_t; 12 is safe but the cap must be asserted, not assumed.
static_assert(PIPE_MAX <= 127, "PIPE_MAX must fit ListView::n (int8_t)");
static_assert(PROJ_MAX <= 127, "PROJ_MAX must fit ListView::n (int8_t)");

static PipeCache gPipe = {};
static char      gDevToken[64] = "";
static int       gPipeSel = 0;
static int       gProjSel = 0;      // index into gPipe.p — the drilled-into project
// Declared here rather than beside the drawing code because the sync engine —
// which sits above it in this file — resets the selection after a fetch.
static ListView  gPipeView = { 0, 0, 0 };   // the project list
static ListView  gProjView = { 0, 0, 0 };   // one project's tasks
static char      gSyncMsg[40] = "";     // last sync outcome, shown on the screen

// ---- identity ---------------------------------------------------------------
static void qrRebuildContact();      // fwd: the contact QR embeds the name

static void identityLoad() {
#ifdef BADGE_EDITION_GIFT
  // The gift badge's identity is compiled in and nothing is allowed to replace
  // it — least of all NVS.
  //
  // This is not theoretical. The board this image gets flashed onto will almost
  // certainly have been a development badge first, and flashing does not erase
  // the NVS partition: the previous owner's name, title and ID are still sitting
  // in it. Without this the plaque would come up at first boot reading somebody
  // else's name, which is the single worst way this object could fail.
  return;
#else
  gPrefs.begin(NVS_NS, true);
  String n = gPrefs.getString(K_NAME, "");
  String t = gPrefs.getString(K_TITLE, "");
  String i = gPrefs.getString(K_BID, "");
  gPrefs.end();
  // Each field falls back independently: a profile with no title should still
  // get its name onto the card.
  if (n.length()) strlcpy(gCardName,  n.c_str(), sizeof(gCardName));
  if (t.length()) strlcpy(gCardTitle, t.c_str(), sizeof(gCardTitle));
  if (i.length()) strlcpy(gCardId,    i.c_str(), sizeof(gCardId));
#endif
}
static void identitySave(const char* n, const char* t, const char* i) {
  gPrefs.begin(NVS_NS, false);
  if (n && *n) { gPrefs.putString(K_NAME,  n); strlcpy(gCardName,  n, sizeof(gCardName)); }
  if (t && *t) { gPrefs.putString(K_TITLE, t); strlcpy(gCardTitle, t, sizeof(gCardTitle)); }
  if (i && *i) { gPrefs.putString(K_BID,   i); strlcpy(gCardId,    i, sizeof(gCardId)); }
  gPrefs.end();
  qrRebuildContact();               // the contact QR embeds the name
}

// ---- pairing token ----------------------------------------------------------
static void tokenLoad() {
  gPrefs.begin(NVS_NS, true);
  String s = gPrefs.getString(K_TOKEN, "");
  gPrefs.end();
  strlcpy(gDevToken, s.c_str(), sizeof(gDevToken));
}
static void tokenSave(const char* tok) {
  gPrefs.begin(NVS_NS, false);
  gPrefs.putString(K_TOKEN, tok);
  gPrefs.end();
  strlcpy(gDevToken, tok, sizeof(gDevToken));
}
static void tokenClear() {
  gPrefs.begin(NVS_NS, false);
  gPrefs.remove(K_TOKEN);
  gPrefs.end();
  gDevToken[0] = 0;
}
#ifdef BADGE_EDITION_GIFT
// Hard false, and this one line is what makes the gift build safe rather than
// merely tidy. Removing the Pair and Update rows from the menus takes away the
// ways IN to pairing, but it does not take away a token already sitting in NVS
// from when this board was a development badge — and both auto-sync triggers
// (boot-on-power, and the 10-minute charger poll) are gated on this function,
// not on a menu. Left alone, a re-flashed board would quietly pull a team
// member's profile and tasks over the gift the first time it saw a charger.
//
// Every network path that needs an account — sync, OTA, the pipeline — asks
// this question first, so answering it once here closes all of them at once.
static bool badgePaired() { return false; }
#else
static bool badgePaired() { return gDevToken[0] != 0; }
#endif

// ---- Game High Scores -------------------------------------------------------
static void scoresLoad() {
  gPrefs.begin(NVS_NS, true);
  g2048Best = gPrefs.getULong("hs_2048", 0);
  simonBest = gPrefs.getULong("hs_simon", 0);
  gPrefs.end();
}
static void scoreSave(const char* key, uint32_t score) {
  gPrefs.begin(NVS_NS, false);
  gPrefs.putULong(key, score);
  gPrefs.end();
}

// ---- pipeline cache ---------------------------------------------------------
// Cheap CRC32 (bitwise, no table — this runs a few times a day on ~1.2 KB, so
// the 1 KB lookup table would cost more flash than the cycles are worth).
static uint32_t crc32(const uint8_t* p, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) {
    c ^= p[i];
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1)));
  }
  return ~c;
}
static uint32_t gPipeCrc = 0;

static void pipeLoad() {
  gPrefs.begin(NVS_NS, true);
  size_t got = gPrefs.getBytes(K_PIPE, &gPipe, sizeof(gPipe));
  gPrefs.end();
  // Reject anything that isn't exactly our current layout. A short read, a
  // stale version or a wiped NVS all land here and leave an empty cache, which
  // the screen renders as "no tasks yet" rather than as garbage.
  if (got != sizeof(gPipe) || gPipe.magic != PIPE_MAGIC || gPipe.version != PIPE_VERSION) {
    memset(&gPipe, 0, sizeof(gPipe));
    gPipe.magic = PIPE_MAGIC;
    gPipe.version = PIPE_VERSION;
  }
  if (gPipe.n  > PIPE_MAX) gPipe.n  = PIPE_MAX;  // belt and braces before it indexes anything
  if (gPipe.np > PROJ_MAX) gPipe.np = PROJ_MAX;
  gPipeCrc = crc32((const uint8_t*)&gPipe, sizeof(gPipe));
}
static void pipeSave() {
  // NVS endurance insurance. Most syncs return the same list, and a flash write
  // per sync would be pure wear for no change.
  uint32_t c = crc32((const uint8_t*)&gPipe, sizeof(gPipe));
  if (c == gPipeCrc) return;
  gPrefs.begin(NVS_NS, false);
  gPrefs.putBytes(K_PIPE, &gPipe, sizeof(gPipe));
  gPrefs.putULong(K_SYNCAT, gPipe.syncedAt);
  gPrefs.end();
  gPipeCrc = c;
}

// ===========================================================================
//  RADIO  (WiFi on demand: NTP clock sync + OTA)
// ===========================================================================
//  ⚠ The biggest power risk on this board. ESP32-S3 TX peaks around 350 mA, and
//  this rail already browned out on e-paper refreshes alone. So: TX power is
//  turned down, modem sleep is on, we never refresh the panel while associating,
//  and the whole screen is gated on a healthy cell (or USB). Expect that on a
//  50 mAh cell WiFi may only work while charging — which is fine, since NTP and
//  OTA both happen at a desk.
static const float    RADIO_MIN_V  = 3.85f;
static const uint32_t RADIO_MAX_MS = 5UL * 60UL * 1000UL;   // hard session cap
// The setup portal gets a longer, IDLE-based window instead. A 5-minute total cap
// is fine for "connect, sync, disconnect", but it is actively hostile during first
// setup: someone reading instructions off the screen, unlocking their phone,
// scanning, hunting for their network and typing a long password can easily pass
// five minutes — and the hotspot vanishing mid-password is the worst possible
// moment to fail. Every portal request resets this, so it only fires once the user
// has genuinely stopped.
static const uint32_t PORTAL_IDLE_MS = 10UL * 60UL * 1000UL;
static const uint32_t PORTAL_MAX_MS  = 20UL * 60UL * 1000UL;   // absolute ceiling
static uint32_t gPortalStart = 0;
static uint32_t gRadioSince = 0;
static bool     gOtaArmed = false;
static int      gOtaPct = -1;
static char     gNetMsg[40] = "";

enum TimeQuality : uint8_t { TQ_NONE, TQ_STALE, TQ_SYNCED, TQ_SYNCING };
static TimeQuality gTimeQ = TQ_NONE;
static int16_t sTzMin = 0, sDst = 0, sH24 = 1;   // settings-backed

// ---- credentials ------------------------------------------------------------
//  Priority: NVS (set on-device via the setup portal) > secrets.h (developer
//  fallback) > none. The portal is the path a normal user takes; nobody should
//  have to edit a header and reflash to join a network.
static char gWifiSsid[33] = "";
static char gWifiPass[65] = "";

static void wifiCredsLoad() {
  gPrefs.begin(NVS_NS, true);
  String s = gPrefs.getString("wifi_ssid", "");
  String p = gPrefs.getString("wifi_pass", "");
  gPrefs.end();
  if (s.length()) {
    strlcpy(gWifiSsid, s.c_str(), sizeof(gWifiSsid));
    strlcpy(gWifiPass, p.c_str(), sizeof(gWifiPass));
  } else {                                   // compile-time fallback
    strlcpy(gWifiSsid, WIFI_SSID, sizeof(gWifiSsid));
    strlcpy(gWifiPass, WIFI_PASS, sizeof(gWifiPass));
  }
}
static void wifiCredsSave(const char* ssid, const char* pass) {
  gPrefs.begin(NVS_NS, false);
  gPrefs.putString("wifi_ssid", ssid);
  gPrefs.putString("wifi_pass", pass);
  gPrefs.end();
  strlcpy(gWifiSsid, ssid, sizeof(gWifiSsid));
  strlcpy(gWifiPass, pass, sizeof(gWifiPass));
}
static void wifiCredsClear() {
  gPrefs.begin(NVS_NS, false);
  gPrefs.remove("wifi_ssid");
  gPrefs.remove("wifi_pass");
  gPrefs.end();
  gWifiSsid[0] = 0; gWifiPass[0] = 0;
}

static bool radioConfigured() { return gWifiSsid[0] != 0; }
// The floor a charger is allowed to buy you past. Charging does NOT lift the
// gate on its own, and that correction is the whole point of this constant.
//
// The old rule was `gCharging || gVbat > RADIO_MIN_V` — charging bypassed the
// voltage check entirely, on the assumption that a charger means plenty of
// power. On this board that assumption is backwards. The MCP73831 is a charger,
// not a power path: there is no reservoir behind it, so the ~350 mA TX burst
// comes out of the cell regardless. On a current-limited 500 mA laptop port the
// charger is ALSO drawing its programmed current from the same supply, so a
// flat-and-charging cell is the worst case for bringing the radio up, not the
// best — and the old gate said yes at exactly that moment. The result was a
// reboot with no message, which is how a bad rail looks when the code that was
// supposed to refuse instead waved it through.
//
// 3.6 V is above the sag that browns out the 3.3 V regulator under a TX burst
// while still letting a charging badge connect within a minute or two of being
// plugged in. A cell that has been on a wall adapter for even a short while
// clears it; one that is genuinely empty does not, and the user gets
// "Battery too low - plug in USB" instead of a mystery reset.
static const float RADIO_MIN_CHG_V = 3.60f;
static bool radioAllowed() {
  if (gVbat > RADIO_MIN_V) return true;
  // ⚠ gCharging is INFERRED from a rising voltage, not read from the charger —
  // CHARGE_STAT_PIN is -1 on this revision. So it is a hint, never a licence:
  // it can only lower the bar to RADIO_MIN_CHG_V, never remove it.
  return gCharging && gVbat > RADIO_MIN_CHG_V;
}

static void webBegin(bool captive);   // fwd: defined with the portal, below
static void webEnd();

// withWeb=false is for the sync path. radioBegin normally mounts a WebServer,
// HTTPUpdateServer and mDNS, which together cost roughly 35 KB of heap — heap a
// TLS handshake needs, on a part with no PSRAM. It would also put a
// firmware-upload endpoint on the network for the duration of a sync, which
// nobody asked for.
// The AP's stated reason for refusing or dropping us. This is the single most
// useful WiFi diagnostic on this part: WL_status only ever says "disconnected",
// while the reason separates a wrong password from an AP that was never there.
static uint8_t gWifiReason = 0;

static const char* wlStatusName(int s) {
  switch (s) {
    case WL_IDLE_STATUS:     return "idle";
    case WL_NO_SSID_AVAIL:   return "no SSID available";
    case WL_SCAN_COMPLETED:  return "scan completed";
    case WL_CONNECTED:       return "connected";
    case WL_CONNECT_FAILED:  return "connect failed";
    case WL_CONNECTION_LOST: return "connection lost";
    case WL_DISCONNECTED:    return "disconnected";
    default:                 return "?";
  }
}
static const char* wifiReasonName(uint8_t r) {
  switch (r) {
    case WIFI_REASON_AUTH_EXPIRE:        return "auth expired";
    case WIFI_REASON_AUTH_LEAVE:         return "auth leave";
    case WIFI_REASON_ASSOC_EXPIRE:       return "assoc expired";
    case WIFI_REASON_NOT_AUTHED:         return "not authenticated";
    case WIFI_REASON_NOT_ASSOCED:        return "not associated";
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: return "WRONG PASSWORD (4-way handshake timeout)";
    case WIFI_REASON_HANDSHAKE_TIMEOUT:  return "WRONG PASSWORD (handshake timeout)";
    case WIFI_REASON_NO_AP_FOUND:        return "NO AP FOUND (wrong SSID, or 5GHz-only)";
    case WIFI_REASON_AUTH_FAIL:          return "AUTH FAILED (wrong password)";
    case WIFI_REASON_ASSOC_FAIL:         return "association failed";
    case WIFI_REASON_BEACON_TIMEOUT:     return "beacon timeout (out of range)";
    case WIFI_REASON_CONNECTION_FAIL:    return "connection failed";
    case 0:                              return "none recorded";
    default:                             return "see esp_wifi_types.h";
  }
}
static void wifiOnEvent(WiFiEvent_t ev, WiFiEventInfo_t info) {
  if (ev == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
    gWifiReason = info.wifi_sta_disconnected.reason;
}

// Runs only after a failed join, because it costs ~2 s of radio. Answers the
// one question the reason code cannot: is the network actually on the air and
// within reach of this antenna?
static void wifiDiagnose() {
  LOGT("[wifi]", "diagnosing - scanning...");
  int n = WiFi.scanNetworks(/*async=*/ false, /*show_hidden=*/ true);
  if (n <= 0) {
    LOGT("[wifi]", "  scan returned %d. No 2.4GHz networks at all is unusual -", n);
    LOGT("[wifi]", "  suspect the antenna or a radio left in a bad state.");
    return;
  }
  bool found = false;
  for (int i = 0; i < n; ++i) {
    if (WiFi.SSID(i) != gWifiSsid) continue;
    found = true;
    LOGT("[wifi]", "  target IS visible: rssi=%ddBm ch=%d enc=%d%s",
         (int)WiFi.RSSI(i), WiFi.channel(i), (int)WiFi.encryptionType(i),
         WiFi.RSSI(i) < -80 ? "  <-- very weak" : "");
    LOGT("[wifi]", "  so the SSID is right; a failure here is the password or the AP.");
  }
  if (!found) {
    LOGT("[wifi]", "  \"%s\" NOT among %d visible networks.", gWifiSsid, n);
    LOGT("[wifi]", "  This radio is 2.4GHz ONLY - a 5GHz-only SSID, or a band-steered");
    LOGT("[wifi]", "  router handing this band a different name, never appears here.");
    for (int i = 0; i < n && i < 12; ++i)
      LOGT("[wifi]", "    seen: %-24s %4ddBm ch%-2d enc=%d",
           WiFi.SSID(i).c_str(), (int)WiFi.RSSI(i), WiFi.channel(i),
           (int)WiFi.encryptionType(i));
    if (n > 12) LOGT("[wifi]", "    ... and %d more", n - 12);
  }
  WiFi.scanDelete();
}

static bool radioBegin(uint32_t timeoutMs = 15000, bool withWeb = true) {
  if (gRadioUp) return true;
  if (!radioConfigured()) {
    LOGT("[wifi]", "refused: no SSID stored (Tools > Wi-Fi Setup, or secrets.h)");
    snprintf(gNetMsg, sizeof(gNetMsg), "No secrets.h"); return false;
  }
  battRead();                              // last trustworthy reading before ADC2 goes away
  if (!radioAllowed()) {
    LOGT("[wifi]", "refused: vbat=%.2fV below %.2fV (charging=%s, floor while charging %.2fV)",
         gVbat, RADIO_MIN_V, gCharging ? "yes" : "no", RADIO_MIN_CHG_V);
    snprintf(gNetMsg, sizeof(gNetMsg), "Battery too low - plug in USB"); return false;
  }
  LOGT("[wifi]", "connecting ssid=\"%s\" (pass %u chars) timeout=%lums vbat=%.2fV heap=%u",
       gWifiSsid, (unsigned)strlen(gWifiPass), (unsigned long)timeoutMs,
       gVbat, (unsigned)ESP.getFreeHeap());

  gRadioUp = true; gBattStale = true;      // set BEFORE begin so battRead() backs off
  gWifiReason = 0;
  static bool handlerInstalled = false;
  if (!handlerInstalled) { WiFi.onEvent(wifiOnEvent); handlerInstalled = true; }
  WiFi.persistent(false);                  // don't wear flash rewriting the same creds
  WiFi.mode(WIFI_STA);
  // Explicitly full power: the portal drops TX power to spare the rail, and that
  // setting is global and sticky. Station mode is the opposite trade — telemetry
  // has recorded RSSI down to -96 dBm, so range here is worth the current.
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  // Modem sleep is a power win between beacons but it slows — and on a marginal
  // link sometimes defeats — the association itself. Associate awake, then sleep.
  WiFi.setSleep(false);
  WiFi.begin(gWifiSsid, gWifiPass);
  uint32_t t0 = millis();
  int st = WiFi.status(), lastSt = -1;
  while (st != WL_CONNECTED && millis() - t0 < timeoutMs) {
    if (st != lastSt) { LOGT("[wifi]", "  status=%d %s", st, wlStatusName(st)); lastSt = st; }
    delay(100);
    st = WiFi.status();
  }
  if (st != WL_CONNECTED) {
    LOGT("[wifi]", "FAILED after %lums: status=%d %s | AP reason=%u %s",
         (unsigned long)(millis() - t0), st, wlStatusName(st),
         gWifiReason, wifiReasonName(gWifiReason));
    wifiDiagnose();
    WiFi.disconnect(true); WiFi.mode(WIFI_OFF);
    gRadioUp = false; gBattStale = false; gVbatPrev = 0; battRead();
    // Put the reason on the glass too — "Connect failed" told the user nothing
    // they could act on, and the reason is the whole diagnosis.
    if (gWifiReason == WIFI_REASON_NO_AP_FOUND)
      snprintf(gNetMsg, sizeof(gNetMsg), "Network not found");
    else if (gWifiReason == WIFI_REASON_AUTH_FAIL ||
             gWifiReason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
             gWifiReason == WIFI_REASON_HANDSHAKE_TIMEOUT)
      snprintf(gNetMsg, sizeof(gNetMsg), "Wrong password");
    else
      snprintf(gNetMsg, sizeof(gNetMsg), "Connect failed (%u)", gWifiReason);
    return false;
  }
  // Associated. Now trade a little range back for battery: modem sleep between
  // beacons, and a lower TX peak on a rail that browns out under e-paper.
  WiFi.setSleep(true);
  WiFi.setTxPower(WIFI_POWER_11dBm);
  LOGT("[wifi]", "OK in %lums ip=%s rssi=%ddBm ch=%d heap=%u",
       (unsigned long)(millis() - t0), WiFi.localIP().toString().c_str(),
       (int)WiFi.RSSI(), WiFi.channel(), (unsigned)ESP.getFreeHeap());
  gRadioSince = millis();
  // For a user-facing session, bring the web server up with the link: /update is
  // the whole point of having WiFi for a normal user, and mDNS gives them a name
  // instead of an IP. A sync skips both — see the note on the signature.
  if (withWeb) {
    webBegin(/*captive=*/ false);
    MDNS.begin(OTA_HOST);
    MDNS.addService("http", "tcp", 80);
  }
  snprintf(gNetMsg, sizeof(gNetMsg), "%s", WiFi.localIP().toString().c_str());
  return true;
}
static void radioEnd() {
  if (gOtaArmed) { ArduinoOTA.end(); gOtaArmed = false; }
  webEnd();
  MDNS.end();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  gRadioUp = false;
  // Removing the radio load makes the rail rebound; without clearing the history
  // that rise would be misread as "charging".
  gVbatPrev = 0; gBattStale = false;
  battRead();
  snprintf(gNetMsg, sizeof(gNetMsg), "Radio off");
}
// NTP -> UTC in the ESP32's internal RTC. That survives light sleep but not a
// power cycle, so the epoch is also mirrored into NVS to degrade gracefully.
static bool ntpSync(uint32_t timeoutMs = 12000) {
  if (!gRadioUp) return false;
  configTime(0, 0, "pool.ntp.org", "time.google.com");   // store UTC, offset at display time
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs) {
    time_t now = time(nullptr);
    if (now > 1700000000) {                              // sanity: later than Nov 2023
      gTimeQ = TQ_SYNCED;
      gPrefs.begin(NVS_NS, false); gPrefs.putULong("epoch", (uint32_t)now); gPrefs.end();
      snprintf(gNetMsg, sizeof(gNetMsg), "Time synced");
      return true;
    }
    delay(200);
  }
  snprintf(gNetMsg, sizeof(gNetMsg), "NTP timeout");
  return false;
}
// Restore the last known epoch at boot. It's stale by however long the badge was
// off, so it is flagged TQ_STALE rather than presented as accurate.
static void timeRestore() {
  time_t now = time(nullptr);
  if (now > 1700000000) {
    // ESP-IDF RTC successfully preserved the clock across deep sleep.
    gTimeQ = TQ_STALE;
    return;
  }
  gPrefs.begin(NVS_NS, true);
  uint32_t e = gPrefs.getULong("epoch", 0);
  gPrefs.end();
  if (e > 1700000000) {
    struct timeval tv = { (time_t)e, 0 };
    settimeofday(&tv, nullptr);
    gTimeQ = TQ_STALE;
  }
}
static void localNow(struct tm& out) {
  time_t t = time(nullptr) + (time_t)sTzMin * 60 + (sDst ? 3600 : 0);
  gmtime_r(&t, &out);                                    // offset already applied
}

// ===========================================================================
//  DASHBOARD SYNC  (tasks in, telemetry out — one TLS round trip)
// ===========================================================================
//  One request carries both directions. That is not tidiness: every extra round
//  trip is another TLS handshake on a 50 mAh cell whose rail already browns out
//  on e-paper refreshes, so the protocol is shaped around minimising radio time.
//
//  The wire format is line-oriented ASCII rather than JSON — see lib/badge/wire.ts
//  on the server for the full rationale. Short version: a JSON parser
//  heap-allocates while mbedTLS is holding a 16 KB record buffer, and a
//  strtok-style walk over a static buffer has a provable ceiling.
#ifndef BADGE_API_ORIGIN
#define BADGE_API_ORIGIN "https://onetaplabs.com"
#endif

enum SyncResult : uint8_t { SY_OK, SY_NOTPAIRED, SY_NOWIFI, SY_LOWBAT, SY_NOTIME,
                            SY_TLS, SY_AUTH, SY_SERVER, SY_BADFMT };
static SyncResult gLastSync = SY_OK;
static bool       gSyncBusy = false;

// ---- live sync progress -----------------------------------------------------
// badgeSync() blocks for 5-10 s: WiFi association, a TLS handshake and a round
// trip. Without feedback the panel simply sits there, which on e-paper is
// indistinguishable from a crash — there is no spinner, no backlight flicker,
// nothing that says the thing is working. These carry what it is doing right now
// to drawSync().
static const uint8_t SYNC_STEPS = 3;
static uint8_t gSyncStepN = 0;              // 1..SYNC_STEPS, 0 = idle
static char    gSyncStepLbl[28] = "";
static char    gSyncStepDet[44] = "";
static bool    gSyncFailed = false;         // final step drew an error, not a result
// Static, not heap: allocating 2 KB while mbedTLS holds its record buffers is
// exactly the fragmentation to avoid on a part with no PSRAM.
static char       gSyncBuf[2048];
static const uint32_t SYNC_STALE_S   = 6UL * 3600UL;   // how old before auto-sync bothers
static const uint32_t SYNC_BACKOFF_S = 30UL * 60UL;    // after a failure

// Is the cached list old enough to be worth spending radio time on? Also honours
// a backoff written on failure, so a server outage doesn't cost a 15-second
// radio session on every single boot.
// ---- the pending firmware-update report -------------------------------------
// Written by the OTA path, read by the sync path. Kept up here, next to the
// other NVS accessors, because syncStale() below has to know about it.
static char gOtaReport[72] = "";      // "" = nothing to report

static void otaReportLoad() {
  gPrefs.begin(NVS_NS, true);
  String s = gPrefs.getString(K_OTAREP, "");
  gPrefs.end();
  strlcpy(gOtaReport, s.c_str(), sizeof(gOtaReport));
}
static void otaReportSave(const char* rep) {
  gPrefs.begin(NVS_NS, false);
  gPrefs.putString(K_OTAREP, rep);
  gPrefs.end();
  strlcpy(gOtaReport, rep, sizeof(gOtaReport));
}
static void otaReportClear() {
  gPrefs.begin(NVS_NS, false);
  if (gPrefs.isKey(K_OTAREP)) gPrefs.remove(K_OTAREP);
  gPrefs.end();
  gOtaReport[0] = 0;
}
static bool otaReportPending() { return gOtaReport[0] != 0; }

static bool syncStale() {
  if (gTimeQ == TQ_NONE) return true;                  // no clock: can't tell, so try
  time_t now = time(nullptr);
  gPrefs.begin(NVS_NS, true);
  uint32_t next = gPrefs.getULong(K_NEXTTRY, 0);
  gPrefs.end();
  // The backoff comes FIRST, ahead of the update-report check below. Putting
  // the report first would look reasonable and would be a battery bug: a server
  // outage means every sync fails, the report is never delivered, and a badge
  // that always has something to say would spend a 15-second radio session on
  // every single boot for as long as the outage lasted.
  if (next && (uint32_t)now < next) return false;      // still backing off
  // An update outcome is worth a radio session on its own. Without this a
  // success would sit unreported until the cache aged out six hours later, and
  // a FAILURE — the case somebody actually needs to see — longer still.
  if (otaReportPending()) return true;
  if (!gPipe.syncedAt) return true;
  return (uint32_t)now - gPipe.syncedAt > SYNC_STALE_S;
}
static void syncBackoff() {
  if (gTimeQ == TQ_NONE) return;
  gPrefs.begin(NVS_NS, false);
  gPrefs.putULong(K_NEXTTRY, (uint32_t)time(nullptr) + SYNC_BACKOFF_S);
  gPrefs.end();
}
static void syncBackoffClear() {
  gPrefs.begin(NVS_NS, false);
  // Clearing a backoff that was never set is the normal case — every successful
  // sync does it. remove() logs an ESP_ERR_NVS_NOT_FOUND at error level, which
  // put a scary red line in the serial capture right after "sync OK".
  if (gPrefs.isKey(K_NEXTTRY)) gPrefs.remove(K_NEXTTRY);
  gPrefs.end();
}

// TLS certificate validation needs a plausible wall clock, and this board has no
// RTC chip. A certificate is valid for ~90 days, so the epoch timeRestore() pulls
// out of NVS is easily good enough — only a completely unset clock forces an NTP
// round trip. The sync response's `S` line then sets the clock properly, so it
// gets better every time the badge syncs.
static bool tlsClockOk() {
  if (gTimeQ != TQ_NONE) return true;
  return ntpSync(10000);
}

// The single TLS call site.
static int httpPostText(const char* path, const char* body, char* out, size_t outN) {
  if (!gRadioUp) return -1;
  // Heap-allocated so the client object and the whole mbedTLS session are
  // released the moment the call ends. Two of these alive at once would not fit.
  WiFiClientSecure* tls = new WiFiClientSecure();
  if (!tls) return -2;
#ifdef BADGE_TLS_INSECURE
  tls->setInsecure();                       // bring-up only; see platformio.ini
#else
  tls->setCACert(ONETAP_ROOT_CA);
#endif
  tls->setHandshakeTimeout(12);

  HTTPClient http;
  http.setReuse(false);
  http.setTimeout(10000);
  char url[160];
  snprintf(url, sizeof(url), "%s%s", BADGE_API_ORIGIN, path);
  if (!http.begin(*tls, url)) { delete tls; return -3; }
  http.addHeader("Content-Type", "text/plain");
  http.addHeader("Accept", "text/plain");
  http.addHeader("Accept-Encoding", "identity");   // never negotiate gzip
  http.addHeader("Connection", "close");
  http.addHeader("User-Agent", "OnetapBadge/1 (" FW_VERSION ")");
  if (gDevToken[0]) {
    char a[96];
    snprintf(a, sizeof(a), "Bearer %s", gDevToken);
    http.addHeader("Authorization", a);
  }

  // Redirects are NOT followed — a 3xx from this API always means we are talking
  // to the wrong thing (an SSO wall, a stale host, a rewrite), and quietly
  // following it would turn that into an unparseable body instead of a clear
  // failure. Capture Location so the log can name what intercepted us.
  static const char* kCollect[] = { "Location" };
  http.collectHeaders(kCollect, 1);

  LOGT("[http]", "POST %s  (%u B up)", url, (unsigned)strlen(body));
  logBody("  >", body);

  uint32_t t0 = millis();
  int code = http.POST((uint8_t*)body, strlen(body));
  out[0] = 0;
  if (code > 0) {
    int len = http.getSize();
    if (len >= 0 && len < (int)outN) {
      // Content-Length known: read the raw stream, cheapest path.
      int got = http.getStreamPtr()->readBytes(out, len);
      out[got > 0 ? got : 0] = 0;
    } else if (len < 0) {
      // CHUNKED. Vercel does this — verified against the live dev server. Reading
      // the raw stream here would splice chunk-size framing bytes into the
      // payload and produce silent garbage, so let HTTPClient de-frame it.
      String s = http.getString();
      strlcpy(out, s.c_str(), outN);
    } else {
      LOGT("[http]", "  response %d B exceeds the %u B buffer - refusing to truncate",
           len, (unsigned)outN);
      code = -4;                            // larger than the buffer: refuse, don't truncate
    }
    LOGT("[http]", "  HTTP %d  %lums  clen=%d  read=%u  heap=%u",
         code, (unsigned long)(millis() - t0), len,
         (unsigned)strlen(out), (unsigned)ESP.getFreeHeap());
    if (code >= 300 && code < 400) {
      String loc = http.header("Location");
      LOGT("[http]", "  REDIRECTED to: %s", loc.length() ? loc.c_str() : "<no Location>");
      if (loc.indexOf("vercel.com/sso") >= 0 || loc.indexOf("/sso-api") >= 0) {
        LOGT("[http]", "  That is Vercel Deployment Protection. This origin is a");
        LOGT("[http]", "  PROTECTED PREVIEW - a badge can never satisfy an SSO login.");
        LOGT("[http]", "  Build against production, or turn Require Log In off.");
      } else {
        LOGT("[http]", "  Redirects are not followed: a 3xx here means the origin is");
        LOGT("[http]", "  not the API (wrong host, auth wall, or a rewrite).");
      }
    }
    if (code != -4) logBody("  <", out);
  } else {
    // A negative code never came from the server — it is DNS, TCP, or TLS. The
    // screen used to call all of these "Server error", which sent people looking
    // in exactly the wrong place.
    char err[128] = "";
    tls->lastError(err, sizeof(err));
    LOGT("[http]", "  TRANSPORT FAILED code=%d (%s) after %lums heap=%u",
         code, HTTPClient::errorToString(code).c_str(),
         (unsigned long)(millis() - t0), (unsigned)ESP.getFreeHeap());
    if (err[0]) LOGT("[http]", "  mbedtls: %s", err);
#ifdef BADGE_TLS_INSECURE
    LOGT("[http]", "  (built with BADGE_TLS_INSECURE - certificates are NOT checked,");
    LOGT("[http]", "   so this is DNS, routing or the host being unreachable.)");
#else
    LOGT("[http]", "  (certificates ARE pinned. If the insecure env works and this");
    LOGT("[http]", "   does not, the chain changed - see include/onetap_root_ca.h.)");
#endif
  }
  http.end();
  delete tls;
  return code;
}

// Adopt the server's clock. This is why the badge's time gets better with use
// rather than drifting — and it is also what keeps TLS validation working, since
// there is no RTC chip and a deep-sleep wake is a cold boot.
//
// The floor is a sanity check, not a policy: anything below it is a server that
// sent nonsense or a line we misparsed, and a wildly wrong clock breaks
// certificate validation far more thoroughly than a stale one does.
static void timeAdopt(uint32_t epoch) {
  if (epoch <= 1700000000UL) return;
  struct timeval tv = { (time_t)epoch, 0 };
  settimeofday(&tv, nullptr);
  gTimeQ = TQ_SYNCED;
  gPrefs.begin(NVS_NS, false);
  gPrefs.putULong("epoch", epoch);
  gPrefs.end();
}

// Parse a sync/confirm response into the cache. Validates the WHOLE body before
// touching gPipe, so a truncated response can never half-overwrite a good list.
static bool pipeParse(const char* body, bool tasksExpected) {
  if (strncmp(body, "V1\n", 3) != 0) return false;
  size_t len = strlen(body);
  // Must end with a "." line. Its absence is exactly how truncation shows up.
  bool terminated = (len >= 2 && body[len - 1] == '\n' && body[len - 2] == '.' &&
                     (len == 2 || body[len - 3] == '\n'));
  if (!terminated) return false;

  char name[40] = "", title[40] = "", bid[20] = "";
  uint32_t epoch = 0;
  int total = -1, sent = -1;

  PipeCache next = {};
  next.magic = PIPE_MAGIC;
  next.version = PIPE_VERSION;

  // strtok_r over a scratch copy — body is const and we need it intact on failure.
  static char scratch[sizeof(gSyncBuf)];
  strlcpy(scratch, body, sizeof(scratch));
  char* save = nullptr;
  for (char* line = strtok_r(scratch, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
    if (line[0] == '.' && line[1] == 0) break;
    if (line[0] == 'V') continue;
    char tag = line[0];
    if (line[1] != ' ') continue;
    char* v = line + 2;
    switch (tag) {
      case 'S': epoch = (uint32_t)strtoul(v, nullptr, 10); break;
      case 'U': strlcpy(name,  v, sizeof(name));  break;
      case 'R': strlcpy(title, v, sizeof(title)); break;
      case 'I': strlcpy(bid,   v, sizeof(bid));   break;
      case 'N': {
        char* sp = strchr(v, ' ');
        total = (int)strtol(v, nullptr, 10);
        sent  = sp ? (int)strtol(sp + 1, nullptr, 10) : 0;
        break;
      }
      case 'P': {
        if (next.np >= PROJ_MAX) break;                // server over-sent; cap, don't overrun
        PipeProject& pr = next.p[next.np];
        // Exactly three pipe-separated fields: done|total|name.
        char* f[3] = {nullptr};
        int nf = 0;
        f[nf++] = v;
        for (char* p = v; *p && nf < 3; ++p) if (*p == '|') { *p = 0; f[nf++] = p + 1; }
        if (nf != 3) break;                            // malformed row: skip it, keep the rest
        pr.done  = (uint16_t)strtoul(f[0], nullptr, 10);
        pr.total = (uint16_t)strtoul(f[1], nullptr, 10);
        // Both clamps matter downstream: the bar divides by total, and a done
        // above total would draw past the end of the track.
        if (pr.total == 0) break;                      // 0/0 has no progress to show
        if (pr.done > pr.total) pr.done = pr.total;
        strlcpy(pr.name, f[2], sizeof(pr.name));
        if (!pr.name[0]) break;                        // nameless project is unusable
        next.np++;
        break;
      }
      case 'T': {
        if (next.n >= PIPE_MAX) break;                 // server over-sent; cap, don't overrun
        PipeTask& t = next.t[next.n];
        // Exactly six pipe-separated fields: id|due|status|prio|project|title.
        char* f[6] = {nullptr};
        int nf = 0;
        f[nf++] = v;
        for (char* p = v; *p && nf < 6; ++p) if (*p == '|') { *p = 0; f[nf++] = p + 1; }
        if (nf != 6) break;                            // malformed row: skip it, keep the rest
        strlcpy(t.id, f[0], sizeof(t.id));
        t.due    = (f[1][0] == '-') ? 0 : (uint16_t)strtoul(f[1], nullptr, 10);
        t.status = (uint8_t)strtoul(f[2], nullptr, 10);
        t.prio   = (uint8_t)strtoul(f[3], nullptr, 10);
        strlcpy(t.project, f[4], sizeof(t.project));
        strlcpy(t.title,   f[5], sizeof(t.title));
        next.n++;
        break;
      }
      default: break;                                  // unknown tag: forward compatible
    }
  }

  timeAdopt(epoch);
  if (name[0] || title[0] || bid[0]) identitySave(name, title, bid);

  if (!tasksExpected) return true;                     // /pair/confirm carries identity only
  if (total < 0 || sent < 0) return false;             // a sync without an N line is malformed
  if (sent != next.n) return false;                    // claimed count != rows delivered

  next.total    = (uint16_t)total;
  next.syncedAt = epoch ? epoch : (uint32_t)time(nullptr);
  gPipe = next;
  gPipeSel = 0;
  gProjSel = 0;
  gPipeView.sel = gPipeView.top = 0;
  gProjView.sel = gProjView.top = 0;
  pipeSave();
  return true;
}

static void syncMsgFor(SyncResult r) {
  switch (r) {
    case SY_OK:        snprintf(gSyncMsg, sizeof(gSyncMsg), "Synced"); break;
    case SY_NOTPAIRED: snprintf(gSyncMsg, sizeof(gSyncMsg), "Not paired"); break;
    case SY_NOWIFI:    snprintf(gSyncMsg, sizeof(gSyncMsg), "No network"); break;
    case SY_LOWBAT:    snprintf(gSyncMsg, sizeof(gSyncMsg), "Low battery - plug in"); break;
    case SY_NOTIME:    snprintf(gSyncMsg, sizeof(gSyncMsg), "Clock not set"); break;
    case SY_TLS:       snprintf(gSyncMsg, sizeof(gSyncMsg), "No internet"); break;
    case SY_AUTH:      snprintf(gSyncMsg, sizeof(gSyncMsg), "Pairing revoked"); break;
    case SY_SERVER:    snprintf(gSyncMsg, sizeof(gSyncMsg), "Server error"); break;
    case SY_BADFMT:    snprintf(gSyncMsg, sizeof(gSyncMsg), "Bad response"); break;
  }
}

// Publish a progress step and commit it to glass.
//
// A whole-screen FAST partial (~0.5 s, no flashing) rather than renderUI()'s
// 1.7 s full refresh: three of those during one sync would cost more time than
// the sync itself, and each full refresh is a current spike on a rail that
// already browns out. FULL_EVERY is 4 and a sync spends 3, so the de-ghost
// never lands mid-sync either.
//
// Silently does nothing unless the sync screen is up, so the auto-sync paths
// (boot, charger) stay invisible exactly as before.
static void syncStep(uint8_t n, const char* label, const char* detail) {
  if (!label)  label  = "";
  if (!detail) detail = "";
  // Repainting an identical frame still costs ~0.5 s and a current spike, and
  // doSyncUi deliberately pre-seeds step 1 with what badgeSync is about to set
  // so the first frame is already correct. Without this that would redraw twice.
  if (n == gSyncStepN && !strcmp(label, gSyncStepLbl) && !strcmp(detail, gSyncStepDet))
    return;
  gSyncStepN = n;
  strlcpy(gSyncStepLbl, label,  sizeof(gSyncStepLbl));
  strlcpy(gSyncStepDet, detail, sizeof(gSyncStepDet));
  LOGT("[sync]", "  step %u/%u: %s%s%s", n, SYNC_STEPS, gSyncStepLbl,
       gSyncStepDet[0] ? " - " : "", gSyncStepDet);
  if (gState == ST_SYNC) renderGame();      // generic whole-screen fast partial
}

// BADGE_API_ORIGIN with the scheme stripped — "onetaplabs.com" reads as a place
// the badge is talking to; "https://onetaplabs.com" reads as a URL and eats the
// width the SSID needs.
static const char* apiHost() {
  const char* h = BADGE_API_ORIGIN;
  const char* p = strstr(h, "://");
  return p ? p + 3 : h;
}

// Ordering in here is load-bearing; the comments say which parts and why.
static SyncResult badgeSync() {
  LOGT("[sync]", "begin");
  if (!badgePaired())     { LOGT("[sync]", "  not paired - nothing to do"); return SY_NOTPAIRED; }
  if (!radioConfigured()) { LOGT("[sync]", "  no SSID stored");             return SY_NOWIFI; }

  // Last trustworthy battery reading: ADC2 dies SILENTLY the moment WiFi comes
  // up, so the telemetry has to be sampled before association, not after.
  battRead();
  if (!radioAllowed())    return SY_LOWBAT;

  char body[352];
  // `sv` is the machine-readable version; `fw` stays for display. `ota` is only
  // present when the last update left something to report — see otaReportSave.
  int n = snprintf(body, sizeof(body),
      "v=1\nfw=%s\nsv=%s\nbat=%d\nmv=%d\nchg=%d\nup=%lu\nrst=%s\nfree=%u\n",
      FW_VERSION, FW_SEMVER, gPct, (int)(gVbat * 1000.0f + 0.5f), gCharging ? 1 : 0,
      (unsigned long)(millis() / 1000), gResetReason, (unsigned)ESP.getFreeHeap());
  if (n > 0 && n < (int)sizeof(body) && otaReportPending()) {
    n += snprintf(body + n, sizeof(body) - (size_t)n, "ota=%s\n", gOtaReport);
  }

  // Painted BEFORE radioBegin blocks for up to 15 s, not after — the whole point
  // is to cover the wait, and a message that appears once the wait is over is
  // worse than none at all.
  syncStep(1, "Joining Wi-Fi", gWifiSsid);
  if (!radioBegin(15000, /*withWeb=*/ false)) return SY_NOWIFI;
  if (n > 0 && n < (int)sizeof(body)) {
    snprintf(body + n, sizeof(body) - (size_t)n, "rssi=%d\n", (int)WiFi.RSSI());
  }

  if (!tlsClockOk()) { radioEnd(); return SY_NOTIME; }

  syncStep(2, "Fetching tasks", apiHost());
  int code = httpPostText("/api/badge/sync", body, gSyncBuf, sizeof(gSyncBuf));
  // A stale NVS clock is the usual cause of a first-attempt TLS failure, and it
  // is cheap to rule out: force one NTP sync and retry exactly once.
  if (code < 0 && gTimeQ != TQ_SYNCED && ntpSync(10000)) {
    code = httpPostText("/api/badge/sync", body, gSyncBuf, sizeof(gSyncBuf));
  }
  radioEnd();                       // also resets gVbatPrev and re-reads the cell

  if (code == 401 || code == 403) {
    LOGT("[sync]", "  %d - pairing revoked server-side, clearing token", code);
    tokenClear(); return SY_AUTH;
  }
  if (code <= 0)   { LOGT("[sync]", "  transport failure %d", code);  return SY_TLS; }
  if (code != 200) { LOGT("[sync]", "  server returned %d", code);    return SY_SERVER; }
  if (!pipeParse(gSyncBuf, /*tasksExpected=*/ true)) {
    LOGT("[sync]", "  BAD FORMAT - cache left untouched (this is the safe path)");
    return SY_BADFMT;
  }
  // Only now, on a response the server actually parsed, is the update report
  // known to have landed. Clearing it any earlier would lose the one record of
  // a failed update the moment a sync half-succeeded.
  if (otaReportPending()) {
    LOGT("[sync]", "  update report delivered: %s", gOtaReport);
    otaReportClear();
  }
  LOGT("[sync]", "OK - %u of %u tasks cached", (unsigned)gPipe.n, (unsigned)gPipe.total);
  return SY_OK;
}

// ===========================================================================
//  FIRMWARE UPDATE OVER THE AIR  (Tools > Check for Update)
// ===========================================================================
//  Distinct from the two OTA paths that already exist here, and worth being
//  clear about which is which:
//
//    ArduinoOTA (espota)  — push, from a laptop on the same LAN, for development
//    /update (browser)    — push, from a phone, choose a .bin by hand
//    this                 — PULL, from the dashboard, initiated on the badge
//
//  Only this one works for a badge that is not on a developer's desk, which is
//  the whole point: the wearer presses four buttons and the badge fetches
//  whatever the dashboard says is current.
//
//  On safety, since "OTA" and "brick" live in the same sentence for most people:
//  the image is written to the INACTIVE app partition. The bootloader keeps
//  running the current one until esp_ota_set_boot_partition flips otadata, which
//  Update.end(true) does as its last act after the MD5 has already checked out.
//  So a brownout, a dropped connection or a corrupt download costs a wasted
//  radio session and nothing else — the badge reboots into exactly the firmware
//  it was already running.
//
//  What is NOT protected: an image that flashes and verifies cleanly but crashes
//  on boot. Arduino's bootloader does not enable rollback, so recovery from that
//  is a USB reflash. That is why publish-firmware.mjs insists the image
//  self-identify, and why you install a release on one badge before publishing
//  it to the fleet.
// ===========================================================================

enum FwPhase : uint8_t { FW_IDLE, FW_CHECKING, FW_UPTODATE, FW_AVAILABLE,
                         FW_INSTALLING, FW_DONE, FW_FAIL };
static FwPhase  gFwPhase = FW_IDLE;
static char     gFwMsg[48]   = "";      // why it failed / what it is doing
static char     gFwVer[16]   = "";      // offered version, "1.5.0"
static char     gFwLabel[34] = "";      // offered display string
static char     gFwMd5[33]   = "";
static char     gFwPath[72]  = "";
static uint32_t gFwBytes     = 0;
static const uint8_t FW_NOTE_MAX = 3;
static char     gFwNotes[FW_NOTE_MAX][44];
static uint8_t  gFwNoteN = 0;
static uint8_t  gFwPct = 0, gFwNextPct = 0;

// Writing an app partition is the heaviest sustained current the board ever
// draws, and it is followed immediately by a reboot. Higher than RADIO_MIN_V
// (3.85 V) would be defensible; lower would not. A charger satisfies it outright.
static const float FW_MIN_V = 3.85f;
// Percent between repaints. A partial refresh is ~0.5 s, so 25 buys four frames
// across a download that takes five to fifteen seconds — enough that the bar
// visibly moves, few enough that the screen is not what makes it slow.
static const uint8_t FW_PCT_STEP = 25;

static void fwFail(const char* msg) {
  gFwPhase = FW_FAIL;
  strlcpy(gFwMsg, msg, sizeof(gFwMsg));
  LOGT("[ota]", "FAILED: %s", msg);
}

// Parse the check response. Same skeleton as pipeParse, including the `.`
// terminator test — a truncated response here would otherwise hand the download
// a wrong length or a wrong hash.
static bool fwParseCheck(const char* body) {
  if (strncmp(body, "V1\n", 3) != 0) return false;
  size_t len = strlen(body);
  bool terminated = (len >= 2 && body[len - 1] == '\n' && body[len - 2] == '.' &&
                     (len == 2 || body[len - 3] == '\n'));
  if (!terminated) return false;

  char    ver[16] = "", label[34] = "", md5[33] = "", pathBuf[72] = "";
  uint32_t bytes = 0;
  uint32_t epoch = 0;
  bool     noUpdate = false;
  char     notes[FW_NOTE_MAX][44];
  uint8_t  noteN = 0;
  char     reason[40] = "";

  static char scratch[1024];
  strlcpy(scratch, body, sizeof(scratch));
  char* save = nullptr;
  for (char* line = strtok_r(scratch, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
    if (line[0] == '.' && line[1] == 0) break;
    if (line[0] == 'V') continue;
    if (line[0] == 'N' && line[1] == 0) { noUpdate = true; continue; }
    if (line[1] != ' ') continue;
    const char* v = line + 2;
    switch (line[0]) {
      case 'S': epoch = (uint32_t)strtoul(v, nullptr, 10); break;
      case 'U': strlcpy(ver,     v, sizeof(ver));     break;
      case 'B': strlcpy(label,   v, sizeof(label));   break;
      case 'Z': bytes = (uint32_t)strtoul(v, nullptr, 10); break;
      case 'M': strlcpy(md5,     v, sizeof(md5));     break;
      case 'P': strlcpy(pathBuf, v, sizeof(pathBuf)); break;
      case 'X': strlcpy(reason,  v, sizeof(reason));  break;
      case 'L': if (noteN < FW_NOTE_MAX) strlcpy(notes[noteN++], v, sizeof(notes[0])); break;
      default:  break;
    }
  }

  // Same free upgrade the sync path takes: the server's clock is better than
  // ours, and TLS needs a plausible one.
  timeAdopt(epoch);

  if (reason[0]) { fwFail(reason); return true; }
  if (noUpdate)  { gFwPhase = FW_UPTODATE; return true; }

  // Every field is required. A partial offer is not something to act on: the
  // md5 in particular is the only thing standing between a corrupt download and
  // a reboot into it.
  if (!ver[0] || !md5[0] || !pathBuf[0] || bytes == 0 || strlen(md5) != 32) {
    fwFail("Incomplete offer");
    return true;
  }

  strlcpy(gFwVer,   ver,     sizeof(gFwVer));
  strlcpy(gFwLabel, label[0] ? label : ver, sizeof(gFwLabel));
  strlcpy(gFwMd5,   md5,     sizeof(gFwMd5));
  strlcpy(gFwPath,  pathBuf, sizeof(gFwPath));
  gFwBytes = bytes;
  gFwNoteN = noteN;
  for (uint8_t i = 0; i < noteN; ++i) strlcpy(gFwNotes[i], notes[i], sizeof(gFwNotes[0]));
  gFwPhase = FW_AVAILABLE;
  LOGT("[ota]", "offered %s (%s) %u B md5=%s path=%s",
       gFwVer, gFwLabel, (unsigned)gFwBytes, gFwMd5, gFwPath);
  return true;
}

// Ask the dashboard what it has. Blocking, 5-15 s, same shape as badgeSync().
static void otaCheck() {
  LOGT("[ota]", "check: running %s", FW_SEMVER);
  if (!badgePaired())     { fwFail("Not paired - Tools > Pair Badge"); return; }
  if (!radioConfigured()) { fwFail("No network saved");                return; }

  battRead();                       // before the radio takes ADC2 away
  if (!radioAllowed())    { fwFail("Battery low - plug in");           return; }

  char body[224];
  snprintf(body, sizeof(body), "v=1\nfw=%s\nsv=%s\nbat=%d\nmv=%d\nchg=%d\nfree=%u\n",
           FW_VERSION, FW_SEMVER, gPct, (int)(gVbat * 1000.0f + 0.5f),
           gCharging ? 1 : 0, (unsigned)ESP.getFreeHeap());

  gFwPhase = FW_CHECKING;
  strlcpy(gFwMsg, "Joining Wi-Fi", sizeof(gFwMsg));
  if (gState == ST_FWUP) renderGame();

  if (!radioBegin(15000, /*withWeb=*/ false)) { fwFail(gNetMsg);  return; }
  if (!tlsClockOk())                          { radioEnd(); fwFail("Clock not set"); return; }

  strlcpy(gFwMsg, "Asking the dashboard", sizeof(gFwMsg));
  if (gState == ST_FWUP) renderGame();

  int code = httpPostText("/api/badge/ota/check", body, gSyncBuf, sizeof(gSyncBuf));
  radioEnd();

  if (code == 401 || code == 403) { tokenClear(); fwFail("Pairing revoked"); return; }
  if (code <= 0)      { fwFail("No internet");        return; }
  if (code != 200)    { char m[40]; snprintf(m, sizeof(m), "Server error %d", code); fwFail(m); return; }
  if (!fwParseCheck(gSyncBuf)) { fwFail("Bad response"); return; }
}

// Update.writeStream calls this between 4 KB blocks. Throttled hard: repainting
// per block would spend more time on the panel than on the download.
static void otaProgress(size_t done, size_t total) {
  if (!total) return;
  uint8_t pct = (uint8_t)((uint64_t)done * 100ULL / (uint64_t)total);
  if (pct < gFwNextPct && pct < 100) return;
  gFwNextPct = (uint8_t)(pct + FW_PCT_STEP);
  gFwPct = pct;
  LOGT("[ota]", "  %u%%  (%u of %u B)  heap=%u",
       pct, (unsigned)done, (unsigned)total, (unsigned)ESP.getFreeHeap());
  if (gState == ST_FWUP) renderGame();
}

// Download the offered image into the inactive partition and reboot into it.
// Returns only on failure — success ends in ESP.restart().
static void otaInstall() {
  if (gFwPhase != FW_AVAILABLE || !gFwBytes) return;

  battRead();
  // Not the same gate as radioAllowed(): this is minutes of radio plus a full
  // partition erase and write, and it ends in a reboot. Being strict here costs
  // a user one cable; being lax costs them a badge that reboots mid-write.
  if (!gCharging && gVbat < FW_MIN_V) {
    fwFail("Plug in USB to update"); return;
  }

  gFwPhase = FW_INSTALLING;
  gFwPct = 0;
  // Seeded to the first step, not to zero: the frame below already shows the bar
  // at 0%, and letting the first progress callback repaint the same thing would
  // spend half a second and a current spike saying nothing new.
  gFwNextPct = FW_PCT_STEP;
  strlcpy(gFwMsg, "Joining Wi-Fi", sizeof(gFwMsg));
  if (gState == ST_FWUP) renderUI();     // one clean base frame before the bar

  if (!radioBegin(20000, /*withWeb=*/ false)) { fwFail(gNetMsg); return; }
  if (!tlsClockOk()) { radioEnd(); fwFail("Clock not set"); return; }

  LOGT("[ota]", "installing %s: %u B from %s", gFwVer, (unsigned)gFwBytes, gFwPath);
  strlcpy(gFwMsg, "Downloading", sizeof(gFwMsg));
  if (gState == ST_FWUP) renderGame();

  WiFiClientSecure* tls = new WiFiClientSecure();
  if (!tls) { radioEnd(); fwFail("Out of memory"); return; }
#ifdef BADGE_TLS_INSECURE
  tls->setInsecure();
#else
  tls->setCACert(ONETAP_ROOT_CA);
#endif
  tls->setHandshakeTimeout(15);

  HTTPClient http;
  http.setReuse(false);
  // Generous: this is one read after another for the whole image, and a stall
  // on a marginal link should be ridden out rather than treated as an error.
  http.setTimeout(20000);
  // HTTP/1.0 on purpose. Chunked transfer-encoding is an HTTP/1.1 feature, and
  // the body here goes straight into Update.writeStream() with no de-framing in
  // between — chunk headers spliced into an app partition would flash cleanly,
  // fail the MD5, and waste the whole download. Asking for 1.0 makes the server
  // send a plain body. Update.begin() supplies the length, so nothing depends on
  // Content-Length being present.
  http.useHTTP10(true);

  char url[192];
  snprintf(url, sizeof(url), "%s%s", BADGE_API_ORIGIN, gFwPath);
  bool ok = false;
  char failMsg[48] = "";

  if (!http.begin(*tls, url)) {
    strlcpy(failMsg, "Bad update URL", sizeof(failMsg));
  } else {
    http.addHeader("Accept", "application/octet-stream");
    http.addHeader("Accept-Encoding", "identity");
    http.addHeader("Connection", "close");
    http.addHeader("User-Agent", "OnetapBadge/1 (" FW_VERSION ")");
    if (gDevToken[0]) {
      char a[96];
      snprintf(a, sizeof(a), "Bearer %s", gDevToken);
      http.addHeader("Authorization", a);
    }

    uint32_t t0 = millis();
    int code = http.GET();
    int len = http.getSize();
    LOGT("[ota]", "  HTTP %d  clen=%d  heap=%u", code, len, (unsigned)ESP.getFreeHeap());

    if (code == 401 || code == 403) {
      tokenClear();
      strlcpy(failMsg, "Pairing revoked", sizeof(failMsg));
    } else if (code != 200) {
      snprintf(failMsg, sizeof(failMsg), code > 0 ? "Server error %d" : "Download failed (%d)", code);
    } else if (len >= 0 && (uint32_t)len != gFwBytes) {
      // The offer said one size and the download is another. Something changed
      // underneath us between the two requests; refuse rather than flash a
      // partition sized from the wrong number.
      LOGT("[ota]", "  size mismatch: offered %u, serving %d", (unsigned)gFwBytes, len);
      strlcpy(failMsg, "Size changed - try again", sizeof(failMsg));
    } else if (!Update.begin(gFwBytes)) {
      // Almost always "not enough space": the image is bigger than the OTA slot.
      snprintf(failMsg, sizeof(failMsg), "%s", Update.errorString());
    } else {
      // The Update class hashes as it writes and refuses to finalise on a
      // mismatch, so this single line is the entire integrity check — and it
      // runs before anything touches the boot partition.
      Update.setMD5(gFwMd5);
      Update.onProgress(otaProgress);

      size_t written = Update.writeStream(http.getStream());
      if (written != gFwBytes) {
        LOGT("[ota]", "  short write: %u of %u B after %lums",
             (unsigned)written, (unsigned)gFwBytes, (unsigned long)(millis() - t0));
        snprintf(failMsg, sizeof(failMsg), "Download stopped at %u%%",
                 (unsigned)((uint64_t)written * 100ULL / gFwBytes));
        Update.abort();
      } else if (!Update.end(true)) {
        // end(true) is where the MD5 is checked and, only if it passes, where
        // otadata is pointed at the new partition.
        snprintf(failMsg, sizeof(failMsg), "%s", Update.errorString());
      } else {
        ok = true;
        LOGT("[ota]", "  wrote %u B in %lums, md5 verified",
             (unsigned)written, (unsigned long)(millis() - t0));
      }
    }
    http.end();
  }

  delete tls;
  radioEnd();

  if (!ok) {
    // Recorded so the dashboard learns about it. The badge is still running the
    // old image and perfectly usable, which is exactly why a failure here is
    // otherwise invisible to everyone but the person holding it.
    char rep[72];
    snprintf(rep, sizeof(rep), "err|%s|%s", gFwVer, failMsg);
    otaReportSave(rep);
    fwFail(failMsg);
    return;
  }

  char rep[72];
  snprintf(rep, sizeof(rep), "ok|%s", gFwVer);
  otaReportSave(rep);

  gFwPhase = FW_DONE;
  gFwPct = 100;
  if (gState == ST_FWUP) renderUI();
  LOGT("[ota]", "restarting into %s", gFwVer);
  Serial.flush();
  // Long enough to read the screen, and long enough that the panel has finished
  // its refresh — resetting mid-refresh leaves the display in a half-written
  // state that survives the reboot.
  delay(2500);
  ESP.restart();
}

// ===========================================================================
//  SETUP PORTAL  (SoftAP + captive portal + browser OTA)
// ===========================================================================
//  The whole point: a non-technical user should never touch secrets.h or a CLI.
//  Flow is — badge shows a QR, phone scans it and joins the badge's own hotspot,
//  the captive portal pops up by itself, they pick their network from a live scan
//  and type its password. Credentials land in NVS, so it never has to happen again.
//
//  The same web server also mounts /update (HTTPUpdateServer), which turns OTA into
//  "open a link, choose firmware.bin, press Upload" instead of an espota command.
static WebServer*        gWeb = nullptr;
static DNSServer*        gDns = nullptr;
static HTTPUpdateServer* gUpd = nullptr;
static bool gPortalUp   = false;      // SoftAP + captive portal running
static bool gWebUp      = false;      // web server running (portal OR station mode)

// Is the radio drawing power right now? Station mode and hosting the setup AP
// are equally hard on the rail, so both count. Consumed by fullRefreshNeeded()
// far above, which is why it is declared there and defined here.
static bool radioBusy() { return gRadioUp || gPortalUp; }
static char gApSsid[24] = "";
static char gApPass[16] = "";
static char gJoinQr[96] = "";         // WIFI: URI encoded into the on-screen QR
static char gPortalMsg[48] = "";
static int  gScanN = 0;

static const uint8_t DNS_PORT = 53;

// Page chrome kept deliberately tiny — it is served from a 240 MHz MCU to a phone
// browser, and every byte here is heap.
static const char PORTAL_CSS[] PROGMEM =
  "<style>body{font-family:-apple-system,system-ui,sans-serif;background:#111;color:#eee;"
  "margin:0;padding:24px;max-width:520px}h1{font-size:20px;margin:0 0 4px}"
  "p{color:#999;font-size:14px;margin:0 0 20px}label{display:block;font-size:13px;"
  "margin:16px 0 6px;color:#bbb}select,input{width:100%;padding:12px;font-size:16px;"
  "border-radius:8px;border:1px solid #333;background:#1c1c1c;color:#eee;box-sizing:border-box}"
  "button{width:100%;margin-top:20px;padding:14px;font-size:16px;font-weight:600;"
  "border:0;border-radius:8px;background:#fff;color:#111}"
  "a{color:#8ab4f8}.ok{color:#7ee787}.err{color:#ff7b72}</style>";

// Any page load means the user is still working through setup, so restart the idle
// timer. Without this the portal would close on a fixed clock mid-password.
static void portalTouch() { gRadioSince = millis(); }

static void portalHandleRoot() {
  portalTouch();
  String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>");
  h += F("<title>Onetap Labs Id setup</title>");
  h += FPSTR(PORTAL_CSS);
  h += F("<h1>Onetap Labs Id</h1><p>Choose your Wi-Fi network.</p>");
  if (gPortalMsg[0]) { h += F("<p class=ok>"); h += gPortalMsg; h += F("</p>"); }
  h += F("<form method=POST action=/save><label>Network</label><select name=s>");
  for (int i = 0; i < gScanN; ++i) {
    String ss = WiFi.SSID(i);
    if (!ss.length()) continue;
    h += F("<option value='"); h += ss; h += F("'>");
    h += ss;
    h += (WiFi.RSSI(i) > -60) ? F("  ****") : (WiFi.RSSI(i) > -75) ? F("  ***") : F("  **");
    h += F("</option>");
  }
  h += F("</select><label>Password</label>");
  h += F("<input name=p type=password autocomplete=off placeholder='network password'>");
  h += F("<button type=submit>Connect</button></form>");
  // The scan happens once when the portal starts; without this a network that was
  // simply missed on the first sweep would leave the user stuck.
  h += F("<p style='margin-top:20px'><a href=/scan>Rescan networks</a></p>");
  gWeb->send(200, "text/html", h);
}
static void portalHandleScan() {
  portalTouch();
  gScanN = WiFi.scanNetworks();
  gWeb->sendHeader("Location", "/", true);
  gWeb->send(302, "text/plain", "");
}

static void portalHandleSave() {
  portalTouch();
  String s = gWeb->arg("s"), p = gWeb->arg("p");
  if (!s.length()) { gWeb->sendHeader("Location", "/"); gWeb->send(302); return; }
  wifiCredsSave(s.c_str(), p.c_str());

  String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>");
  h += FPSTR(PORTAL_CSS);
  h += F("<h1>Saved</h1><p class=ok>Network '"); h += s;
  h += F("' stored on the badge.</p><p>You can close this page and reconnect your phone "
         "to your normal Wi-Fi. The badge will use these details from now on.</p>");
  gWeb->send(200, "text/html", h);
  snprintf(gPortalMsg, sizeof(gPortalMsg), "Saved: %s", s.c_str());
}

// Every OS probes a different URL to decide "is this hotspot really online?".
// Answering all of them with a redirect is what makes the portal pop up by itself
// instead of the user having to type an IP.
static void portalHandleNotFound() {
  portalTouch();          // a phone probing for captive detection is an active client
  gWeb->sendHeader("Location", String("http://") + WiFi.softAPIP().toString(), true);
  gWeb->send(302, "text/plain", "");
}

static void webBegin(bool captive) {
  if (gWebUp) return;
  gWeb = new WebServer(80);
  gUpd = new HTTPUpdateServer();
  gUpd->setup(gWeb, "/update");          // browser firmware upload, no CLI needed
  if (captive) {
    gWeb->on("/", portalHandleRoot);
    gWeb->on("/scan", portalHandleScan);
    gWeb->on("/save", HTTP_POST, portalHandleSave);
    gWeb->onNotFound(portalHandleNotFound);
  } else {
    gWeb->on("/", []() {
      String h = F("<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>");
      h += FPSTR(PORTAL_CSS);
      h += F("<h1>Onetap Labs Id</h1><p>");
      h += FW_VERSION;
      h += F("</p><p><a href=/update>Update firmware</a></p>");
      gWeb->send(200, "text/html", h);
    });
  }
  gWeb->begin();
  gWebUp = true;
}
static void webEnd() {
  if (!gWebUp) return;
  gWeb->stop();
  delete gWeb; gWeb = nullptr;
  delete gUpd; gUpd = nullptr;
  gWebUp = false;
}

// Everything the portal screen displays — network name, key, join QR — is derived
// from the MAC, so none of it needs the radio. Split out so the screen can be
// painted BEFORE the AP exists; see portalStartRadio() for why that matters.
static bool portalPrepare() {
  // Hosting an AP is as hard on the rail as joining one — same gate as radioBegin,
  // or setup would brown out on a low cell exactly when a new user first tries it.
  battRead();
  if (!radioAllowed()) {
    snprintf(gPortalMsg, sizeof(gPortalMsg), "Low battery - plug in USB");
    return false;
  }
  // AP password is derived from the MAC so every badge differs, and it is shown on
  // screen AND embedded in the QR — so scanning is genuinely one tap.
  uint64_t mac = ESP.getEfuseMac();
  snprintf(gApSsid, sizeof(gApSsid), "Labs-Id-%02X%02X",
           (uint8_t)(mac >> 8), (uint8_t)mac);
  snprintf(gApPass, sizeof(gApPass), "onetap%02X%02X",
           (uint8_t)(mac >> 24), (uint8_t)(mac >> 16));
  snprintf(gJoinQr, sizeof(gJoinQr), "WIFI:T:WPA;S:%s;P:%s;;", gApSsid, gApPass);
  gPortalMsg[0] = 0;
  return true;
}

// Bring the AP up. Must be called with the panel IDLE.
//
// The two biggest current draws on this board are the e-paper boost converter
// during a full refresh and the radio during transmit, and they used to overlap:
// keySetup painted, started the AP, then painted AGAIN to show the QR — a 1.78 s
// full refresh running on top of a live AP and a full-channel active scan. That
// is the brownout, confirmed on hardware (prev reset = BROWNOUT, state 12).
//
// AP transmit power is also dropped here. The phone scanning the QR is inches
// away, so 20 dBm buys nothing and costs the peak current that tips the rail
// over. radioBegin() restores full power for station mode, where the link is
// genuinely marginal (-96 dBm has been seen in telemetry) and range matters.
static void portalStartRadio() {
  WiFi.mode(WIFI_AP_STA);                 // STA half is needed to scan while hosting
  WiFi.setTxPower(WIFI_POWER_11dBm);      // ~half the TX current of the 20 dBm default
  WiFi.softAP(gApSsid, gApPass);
  delay(300);
  gScanN = WiFi.scanNetworks();
  gDns = new DNSServer();
  gDns->start(DNS_PORT, "*", WiFi.softAPIP());   // hijack all DNS -> captive portal
  webBegin(/*captive=*/ true);
  gRadioUp = true; gBattStale = true;     // radio is live: ADC2 is off-limits
  gRadioSince = millis();
  gPortalStart = millis();
}

static void portalEnd() {
  if (!gPortalUp) return;
  webEnd();
  if (gDns) { gDns->stop(); delete gDns; gDns = nullptr; }
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  gPortalUp = false;
  gRadioUp = false;
  gVbatPrev = 0; gBattStale = false;      // see radioEnd(): avoid a false "charging"
  battRead();
}

// ===========================================================================
//  STOPWATCH  /  TIMER
// ===========================================================================
//  Both hold SF_NO_SLEEP while running (light sleep would freeze the display and
//  make the reading meaningless) and SF_TICK_1S for a once-a-second repaint.
//  A 50 mAh cell only carries ~85 min of continuous awake time, so the stopwatch
//  auto-stops at SW_MAX_MS rather than quietly flattening the battery.
static const uint32_t SW_MAX_MS = 30UL * 60UL * 1000UL;    // 30 min
static bool     swRun = false;
static uint32_t swStart = 0, swAccum = 0, swLap = 0;
static uint32_t swElapsed() { return swAccum + (swRun ? millis() - swStart : 0); }
static void swToggle() {
  if (swRun) { swAccum += millis() - swStart; swRun = false; }
  else       { swStart = millis(); swRun = true; }
}
static void swReset() { swRun = false; swAccum = 0; swLap = 0; }

static const int16_t TIMER_PRESET_S = 300;                 // 5 min default
static bool     tmRun = false, tmFired = false;
static int32_t  tmRemainMs = TIMER_PRESET_S * 1000L;
static uint32_t tmLastTick = 0;
static void tmReset() { tmRun = false; tmFired = false; tmRemainMs = TIMER_PRESET_S * 1000L; }
static void tmAdjust(int32_t deltaS) {
  if (tmRun) return;
  int32_t s = tmRemainMs / 1000 + deltaS;
  if (s < 10) s = 10; if (s > 5999) s = 5999;              // 10 s .. 99:59
  tmRemainMs = s * 1000L;
  tmFired = false;
}
// mm:ss.t  (tenths only matter for the stopwatch)
static void fmtTime(char* b, size_t n, uint32_t ms, bool tenths) {
  uint32_t total = ms / 100;
  int t = total % 10, s = (total / 10) % 60, m = (int)(total / 600);
  if (tenths) snprintf(b, n, "%02d:%02d.%d", m, s, t);
  else        snprintf(b, n, "%02d:%02d", m, s);
}

// ===========================================================================
//  SETTINGS  (persisted to NVS)
// ===========================================================================
//  Values live as int16_t so one generic table can drive the editor and the NVS
//  round-trip; settingsApply() fans them out to the real globals. NVS keys are
//  capped at 15 chars by the API — keep them short.
enum SettingKind : uint8_t { SK_BOOL, SK_ENUM, SK_INT, SK_ACTION };
struct SettingDef {
  const char*        label;
  const char*        nvsKey;    // nullptr = not persisted
  SettingKind        kind;
  int16_t            lo, hi, step;
  const char* const* names;     // BOOL/ENUM value labels, indexed from lo
  int16_t*           value;
};

static const char* const OFF_ON[]    = { "Off", "On" };
static const char* const SLEEP_OPT[] = { "10 s", "20 s", "30 s", "60 s", "120 s" };
static const char* const SLPMODE_OPT[]= { "Off", "Light", "Deep" };
// Deep sleep can only be woken by an RTC-capable pad. Of our five buttons only
// HOME(1) and RIGHT(2) qualify — 41/42/45 are not RTC GPIOs. EN is a hardware
// reset and therefore always works regardless of this setting.
static const char* const WAKE_OPT[]  = { "EN only", "HOME or EN" };
static const char* const REFRESH_OPT[]= { "Partial", "Full" };
// Full-refresh waveform speed. Fastest uses the vendor's 90 C "Fast 2" sequence;
// both fast modes trade cold-temperature contrast for speed, so Normal is the
// fallback if the panel ever looks washed out.
static const char* const FULLSPD_OPT[]= { "Normal", "Fast", "Fastest" };
static const char* const LIFEGEN_OPT[]= { "10", "20", "40", "80" };
static const uint32_t    SLEEP_MS[]  = { 10000, 20000, 30000, 60000, 120000 };
static const int         LIFEGEN_N[] = { 10, 20, 40, 80 };           // Life autoplay length

static int16_t sSndUi = 0, sSndGame = 1, sSndAlarm = 1;
static int16_t sSleepIdx  = 2;     // -> SLEEP_MS  (30 s)
static int16_t sSleepMode = SLP_DEEP;
static int16_t sWakeSrc   = 0;     // 0 = EN only, 1 = HOME or EN
// 0 = partial (~0.46 s), 1 = full (~1.78 s). Defaults to PARTIAL: this is the
// most frequently executed refresh in the firmware — every UP/DOWN in every menu
// and list goes through it, and you must cross a menu to reach anything at all.
// Defaulting to full spent ~1.3 s of extra boost-converter current on every
// keypress, on a 50 mAh cell. FULL_EVERY still de-ghosts periodically, so the
// panel stays clean; set this to Full in Settings if the ghosting ever bothers.
static int16_t sMenuFull = 0;
// -> GxEPD2_213_OneTap::FullMode. Defaults to FASTEST (2).
//
// The fast modes write a FAKE temperature into register 0x1A (90 C for Fastest,
// 100 C for Fast) so the SSD1680 picks a shorter waveform — ~1.0 s against
// Normal's ~2.6 s. That is a real trade: they degrade in genuinely cold ambient,
// where FULL_NORMAL's true OTP waveform is the safe fallback.
//
// This briefly defaulted to NORMAL after a newly assembled board rendered every
// frame banded. That turned out to be a HARDWARE fault, not the waveform — the
// SSD1680's external booster (R8 2.2 ohm current sense, L1 47 uH) could not build
// VGH/VGL, so pixels only partially flipped. A different panel on the same board
// banded identically, which is what localised it. Replacing R8 and L1 fixed it.
//
// So Fastest is back, and it is the better default on two counts: it saves 1.6 s
// of boost-converter current per full refresh on a 50 mAh cell, AND it shortens
// the high-current window on a rail that browns out. Normal and Fast remain in
// Settings for cold environments or a panel lot that dislikes the lie.
static int16_t sFullSpeed = 2;
static int16_t sLifeGens = 1;      // -> LIFEGEN_N

static const SettingDef SETTINGS[] = {
  { "UI beeps",     "snd_ui",   SK_BOOL,   0,   1,  1, OFF_ON,      &sSndUi     },
  { "Game sound",   "snd_game", SK_BOOL,   0,   1,  1, OFF_ON,      &sSndGame   },
  { "Alarm sound",  "snd_alrm", SK_BOOL,   0,   1,  1, OFF_ON,      &sSndAlarm  },
  { "Sleep mode",   "slpmode",  SK_ENUM,   0,   2,  1, SLPMODE_OPT, &sSleepMode },
  { "Sleep after",  "sleepidx", SK_ENUM,   0,   4,  1, SLEEP_OPT,   &sSleepIdx  },
  { "Wake by",      "wakesrc",  SK_ENUM,   0,   1,  1, WAKE_OPT,    &sWakeSrc   },
  { "Menu refresh", "menuref",  SK_ENUM,   0,   1,  1, REFRESH_OPT, &sMenuFull  },
  { "Full refresh", "fullspd",  SK_ENUM,   0,   2,  1, FULLSPD_OPT, &sFullSpeed },
  { "Life run",     "lifegen",  SK_ENUM,   0,   3,  1, LIFEGEN_OPT, &sLifeGens  },
  { "Clock 24h",    "h24",      SK_BOOL,   0,   1,  1, OFF_ON,      &sH24       },
  { "UTC offset",   "tzmin",    SK_INT, -720, 840, 15, nullptr,     &sTzMin     },  // 15-min steps
  { "DST +1h",      "dst",      SK_BOOL,   0,   1,  1, OFF_ON,      &sDst       },
  { "< Back",       nullptr,    SK_ACTION, 0,   0,  1, nullptr,     nullptr     },
};
static const int SETTINGS_N = sizeof(SETTINGS) / sizeof(SETTINGS[0]);

static void settingsApply() {
  gSndUi = sSndUi; gSndGame = sSndGame; gSndAlarm = sSndAlarm;
  gMenuFullRefresh = (sMenuFull != 0);
  gSleepAfterMs = SLEEP_MS[constrain((int)sSleepIdx, 0, 4)];
  gSleepMode    = (uint8_t)constrain((int)sSleepMode, 0, 2);
  display.epd2.setFullMode(
      (GxEPD2_213_OneTap::FullMode)constrain((int)sFullSpeed, 0, 2));
}
static void settingsLoad() {
  gPrefs.begin(NVS_NS, /*readOnly=*/ true);
  for (int i = 0; i < SETTINGS_N; ++i)
    if (SETTINGS[i].nvsKey && SETTINGS[i].value)
      *SETTINGS[i].value = gPrefs.getShort(SETTINGS[i].nvsKey, *SETTINGS[i].value);
  gPrefs.end();
  settingsApply();
}
// Batched deliberately: a write per keypress would burn ~50 NVS writes per visit.
static void settingsSave() {
  gPrefs.begin(NVS_NS, /*readOnly=*/ false);
  for (int i = 0; i < SETTINGS_N; ++i)
    if (SETTINGS[i].nvsKey && SETTINGS[i].value)
      gPrefs.putShort(SETTINGS[i].nvsKey, *SETTINGS[i].value);
  gPrefs.end();
  settingsApply();
}

// ===========================================================================
//  DRAW per screen
// ===========================================================================
// small battery glyph: body + nub. Normal = level bar; charging = full body with
// a knockout lightning bolt (fg = ink colour, bg = background it sits on).
static void drawBattGlyph(int x, int y, int pct, bool charging, uint16_t fg, uint16_t bg) {
  int bw = 20, bh = 10;
  display.drawRect(x, y, bw, bh, fg);
  display.fillRect(x + bw, y + 3, 2, bh - 6, fg);          // + terminal nub
  if (charging) {
    display.fillRect(x + 2, y + 2, bw - 4, bh - 4, fg);    // solid body
    int c = x + 10;                                        // bolt knockout (zigzag)
    display.fillTriangle(c + 2, y + 2, c - 3, y + 6, c + 1, y + 5, bg);
    display.fillTriangle(c + 3, y + 5, c - 2, y + 8, c - 1, y + 5, bg);
  } else {
    int fw = (bw - 4) * constrain(pct, 0, 100) / 100;
    if (fw > 0) display.fillRect(x + 2, y + 2, fw, bh - 4, fg);
  }
}
// first letters of the first two words, uppercased (e.g. "Austin Lawrence" -> "AL")
static void cardInitials(char* out, size_t n) {
  int k = 0; bool atStart = true;
  for (const char* s = gCardName; *s && k < (int)n - 1; ++s) {
    if (*s == ' ') { atStart = true; continue; }
    if (atStart) { char c = *s; if (c >= 'a' && c <= 'z') c -= 32; out[k++] = c; atStart = false; if (k >= 2) break; }
  }
  out[k] = 0;
}
static void drawCenteredInBox(const char* s, const GFXfont* f, int bx, int by, int bw, int bh) {
  display.setFont(f);
  int16_t x1, y1; uint16_t w, h;
  display.getTextBounds(s, 0, 0, &x1, &y1, &w, &h);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor(bx + (bw - (int)w) / 2 - x1, by + (bh - (int)h) / 2 - y1);
  display.print(s);
}
// fwd: defined with the prose-drawing helpers below; the ID card needs it to
// wrap long job titles onto a second line.
static void drawWrapped(const char*, const GFXfont*, int, int, int, int, int);

#ifdef BADGE_EDITION_GIFT
// ---- the plaque ------------------------------------------------------------
// The gift's home screen, and the image the panel holds when the badge is
// asleep or flat — which is most of the time. It has to be the thing you would
// want to be looking at, so it is a presentation plaque, not an ID card.
//
// Layout is a fixed set of baselines rather than anything computed, because
// every string on it is a compile-time constant that has been measured against
// the real font tables (test/host/measure.py). Widths, centred on 250 px:
//
//     PRESENTED TO             F_BOLD8   127
//     Rev. Dr.                 F_BOLD8    63
//     Praveen Martis SJ        F_NAME12  227   <- 11 px of margin each side
//     Vice Chancellor          F_BODY    150
//     St Aloysius, Mangaluru   F_BOLD8   197
//
// The name at F_NAME12 is the tight one. It is also the point of the object, so
// it gets the largest face it can have, and the double rule is inset to 3/5 px
// to leave it that clearance.
static void drawGiftPlaque() {
  int W = display.width(), H = display.height();

  // Double frame. A gift is a framed thing; the team card's solid black header
  // bar reads as chrome, which is the opposite of what this wants.
  display.drawRect(3, 3, W - 6,  H - 6,  GxEPD_BLACK);
  display.drawRect(5, 5, W - 10, H - 10, GxEPD_BLACK);

  // Sizes step DOWN the whole way — 8pt eyebrow, 8pt honorific, 12pt name, rule,
  // 10pt title, 8pt institution — so the name is unambiguously the subject and
  // everything else defers to it. The first draft had the title in F_BODY
  // (Regular 9pt) over the institution in F_BOLD8 (Bold 8pt), which put the
  // heaviest ink on the LAST line and made the plaque read bottom-up.
  drawCentered("PRESENTED TO", F_BOLD8,  19);
  drawCentered(GIFT_HONORIFIC, F_BOLD8,  42);
  drawCentered(GIFT_NAME,      F_NAME12, 68);
  display.drawFastHLine(50, 76, W - 100, GxEPD_BLACK);
  // "Vice Chancellor" has no descenders, which is what lets the institution sit
  // 16 px under it without the two lines touching.
  drawCentered(GIFT_TITLE,     F_NAME10, 95);
  drawCentered(GIFT_ORG,       F_BOLD8, 111);

  // No battery meter here, unlike the team card, and that is the deliberate
  // difference: a plaque with a fuel gauge on it is a gadget. It appears only
  // once the charge is low enough to be worth acting on, in the top-right
  // corner inside the frame — clear of "PRESENTED TO", which ends at x=188.
  if (gPct <= 20 && !gCharging)
    drawBattGlyph(W - 34, 12, gPct, false, GxEPD_BLACK, GxEPD_WHITE);
}
#endif

static void drawIdCard() {
  int W = display.width(), H = display.height();

  // On this small e-paper surface, hierarchy wins over decoration: brand and
  // status first, identity second, credentials last.
  display.drawRoundRect(1, 1, W - 2, H - 2, 3, GxEPD_BLACK);

  // ---- Brand/status bar ----
  display.fillRoundRect(2, 2, W - 4, 20, 2, GxEPD_BLACK);
  textAt(CARD_ORG, F_HEAD, 10, 16, GxEPD_WHITE);

  // Apple-style micro battery capsule
  const int battW = 22, battH = 10;
  int battX = W - 10 - battW - 2;
  int battY = 5;
  display.drawRoundRect(battX, battY, battW, battH, 2, GxEPD_WHITE);
  display.fillRect(battX + battW, battY + 3, 2, 4, GxEPD_WHITE); // terminal nub

  if (gCharging) {
    display.fillRect(battX + 2, battY + 2, battW - 4, battH - 4, GxEPD_WHITE);
    // Lightning knockout centered in battery
    int cx = battX + battW / 2;
    display.fillTriangle(cx + 2, battY + 1, cx - 3, battY + 5, cx + 1, battY + 4, GxEPD_BLACK);
    display.fillTriangle(cx + 2, battY + 4, cx - 2, battY + battH - 1, cx - 1, battY + 5, GxEPD_BLACK);
  } else {
    int innerW = ((battW - 4) * constrain((int)gPct, 0, 100)) / 100;
    if (innerW > 0) display.fillRect(battX + 2, battY + 2, innerW, battH - 4, GxEPD_WHITE);
    char pb[8]; snprintf(pb, sizeof(pb), "%d%%", gPct);
    int pw = (int)textW(pb, F_BOLD8);
    textAt(pb, F_BOLD8, battX - pw - 6, 16, GxEPD_WHITE);
  }

  // ---- Full-height monogram / artwork tile ----
  // This is deliberately tall: it is the badge's custom-art area as well as
  // its monogram, so it must be useful for a drawing rather than just initials.
  int bx = 7, by = 28, bw = 60, bh = H - by - 6;
  display.fillRoundRect(bx, by, bw, bh, 6, GxEPD_BLACK);
  display.drawRoundRect(bx + 2, by + 2, bw - 4, bh - 4, 4, GxEPD_WHITE);

  char ini[4]; cardInitials(ini, sizeof(ini));
  const GFXfont* monoFont = fitMonogram(ini, bw - 8, bh - 8);
  display.setFont(monoFont);
  int16_t tx1, ty1; uint16_t tw, th;
  display.getTextBounds(ini, 0, 0, &tx1, &ty1, &tw, &th);
  display.setTextColor(GxEPD_WHITE);
  display.setCursor(bx + (bw - (int)tw) / 2 - tx1, by + (bh - (int)th) / 2 - ty1);
  display.print(ini);

  // ---- Identity column ----
  int x0 = bx + bw + 12;
  int idW = W - x0 - 8;

  // Name — largest fitting font
  const GFXfont* nameFont = fitName(gCardName, idW);
  textAtFit(gCardName, nameFont, x0, 52, idW, GxEPD_BLACK);

  // Title — comfortable leading and no overlap
  const bool twoLine = (int)textW(gCardTitle, F_BODY) > idW;
  drawWrapped(gCardTitle, F_BODY, x0, twoLine ? 66 : 72, idW, 13, 2);

  // Hairline section divider
  display.drawFastHLine(x0, 88, idW, GxEPD_BLACK);

  // Bottom metadata shelf: Badge ID on left, Year on right
  int idMax = idW;
  if (gTimeQ != TQ_NONE) {
    struct tm t; localNow(t);
    char yr[8]; snprintf(yr, sizeof(yr), "%d", 1900 + t.tm_year);
    int yw = (int)textW(yr, F_BOLD8);
    textAt(yr, F_BOLD8, x0 + idW - yw, 108, GxEPD_BLACK);
    idMax = idW - yw - 8;
    if (idMax < 16) idMax = 16;
  }
  textAtFit(gCardId, F_BODY, x0, 108, idMax);
}
static void drawBanner() {
  display.drawRoundRect(0, 0, display.width(), display.height(), 4, GxEPD_BLACK);
  drawCentered("Onetap", F_BANNER, 58);
  drawCentered("LABS",   F_BANNER, 100);
}
static void drawAuth() {
  int W = display.width(), H = display.height();
  display.drawRoundRect(0, 0, W, H, 4, GxEPD_BLACK);
  display.fillRoundRect(2, 2, W - 4, 20, 3, GxEPD_BLACK);
  display.fillCircle(9, 12, 2, GxEPD_WHITE);
  textAt(CARD_ORG, F_HEAD, 15, 16, GxEPD_WHITE);
#ifdef BADGE_EDITION_GIFT
  // The team badge's mark says INTERNAL AUTH because that is what it is for.
  // On the gift it would be both meaningless and faintly cold, so the same
  // screen says the true thing about this particular object instead.
  drawCentered("Onetap Labs",  F_NAME12, 52);
  drawCentered("MADE BY HAND", F_BODY,   84);
#else
  drawCentered("INTERNAL AUTH", F_NAME11, 62);
  drawCentered("VERIFIED ACCESS", F_BODY, 94);
#endif
}
// Track plus proportional thumb on the right edge. Shared by the list chrome and
// the project list: same scrollbar, different row counts, and the geometry was
// previously written out twice. Returns without drawing when everything fits,
// so callers don't repeat that test either.
static void drawScrollbar(int rows, int n, int top) {
  if (n <= rows) return;
  const int tx = display.width() - 7, ty = 26, th = 92;
  display.drawRect(tx, ty, 5, th, GxEPD_BLACK);
  int thumbH = th * rows / n; if (thumbH < 8) thumbH = 8;
  int thumbY = ty + (th - thumbH) * top / (n - rows);
  display.fillRect(tx + 1, thumbY + 1, 3, thumbH - 2, GxEPD_BLACK);
}

// Shared list chrome: header bar, up to LIST_ROWS rows, selection bar, scrollbar.
// The hint is RIGHT-ALIGNED off its measured width — the old code used a magic
// x = W-118 offset that was narrower than the string, which is why "=open" was
// running off the right edge of the panel.
static const int LIST_Y0 = 40, LIST_DY = 19;
// x where row labels start (clear of the ">" selection caret), and the minimum
// gap kept between a label and the value column so they read as two columns
// rather than one run-on string.
static const int LIST_LABEL_X = 20, LIST_GUTTER = 8;
// Row text comes from callbacks so the same chrome serves plain menus, the
// settings editor (which needs a right-aligned value column) and the I2C scan.
typedef const char* (*RowFn)(int index, char* buf, size_t n);

static void drawListCb(const char* title, const ListView& v, const char* hint,
                       RowFn label, RowFn value) {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt(title, F_HEAD, 8, 15, GxEPD_WHITE);
  if (hint) textAt(hint, F_BOLD8, W - 8 - (int)textW(hint, F_BOLD8), 15, GxEPD_WHITE);

  bool scroll = v.n > LIST_ROWS;
  int  rowRight = scroll ? W - 10 : W - 2;      // leave a lane for the scrollbar
  int  y = LIST_Y0;
  char lb[40], vb[24];
  for (int r = 0; r < LIST_ROWS; ++r) {
    int i = v.top + r;
    if (i >= v.n) break;
    bool sel = (i == v.sel);
    uint16_t ink = sel ? GxEPD_WHITE : GxEPD_BLACK;
    if (sel) {
      display.fillRect(2, y - 15, rowRight - 2, 20, GxEPD_BLACK);
      textAt(">", F_BODY, 6, y, GxEPD_WHITE);
    }
    // Value FIRST, so the label can be clipped against where it actually lands.
    // Callers used to pass their own label budget, which meant guessing the
    // value column's width — and a guess is wrong the moment a value is wider
    // than expected ("5d ago" and "120d ago" are not "~40 px"). The label then
    // ran straight under the value, because setTextWrap(false) stops wrapping
    // but nothing here clips.
    int labelMax = rowRight - 4 - LIST_LABEL_X;
    if (value) {
      vb[0] = 0;
      const char* vs = value(i, vb, sizeof(vb));
      if (vs && *vs) {
        int vw = (int)textW(vs, F_BOLD8);
        textAt(vs, F_BOLD8, rowRight - 4 - vw, y, ink);
        labelMax -= vw + LIST_GUTTER;
      }
    }
    lb[0] = 0;
    const char* ls = label(i, lb, sizeof(lb));
    if (labelMax < 16) labelMax = 16;          // degenerate, but never negative
    char clip[64];
    textAt(fitEllipsis(ls, F_BODY, labelMax, clip, sizeof(clip)),
           F_BODY, LIST_LABEL_X, y, ink);
    y += LIST_DY;
  }
  drawScrollbar(LIST_ROWS, v.n, v.top);
}
// Plain string-array list. gListItems is the bridge to the callback form; safe
// because drawing is single-threaded and synchronous.
static const char* const* gListItems = nullptr;
static const char* listItemLabel(int i, char*, size_t) { return gListItems[i]; }
static void drawList(const char* title, const char* const* items, const ListView& v, const char* hint) {
  gListItems = items;
  drawListCb(title, v, hint, listItemLabel, nullptr);
}

static const char* setLabel(int i, char*, size_t) { return SETTINGS[i].label; }
static const char* setValue(int i, char* b, size_t n) {
  const SettingDef& s = SETTINGS[i];
  if (s.kind == SK_ACTION || !s.value) return "";
  if (s.names) return s.names[constrain((int)*s.value, (int)s.lo, (int)s.hi) - s.lo];
  if (s.nvsKey && !strcmp(s.nvsKey, "tzmin")) {          // minutes -> +HH:MM
    int v = *s.value; char sg = v < 0 ? '-' : '+'; v = abs(v);
    snprintf(b, n, "%c%02d:%02d", sg, v / 60, v % 60);
    return b;
  }
  snprintf(b, n, "%d", (int)*s.value);
  return b;
}
static ListView gSettingsView = { 0, 0, (int8_t)SETTINGS_N };
static void drawSettings() { drawListCb("SETTINGS", gSettingsView, "< > change", setLabel, setValue); }

static void drawMenu() {
  const MenuDef& m = MENUS[gMenuId];
  drawList(m.title, m.items, gMenuView[gMenuId], "RIGHT=open");
}
static void drawMark(int cell, int x0, int y0, int cs) {
  int col = cell % 3, row = cell / 3;
  int cx = x0 + col * cs, cy = y0 + row * cs, pad = 6;
  if (ttt[cell] == 1) {              // X
    display.drawLine(cx + pad, cy + pad, cx + cs - pad, cy + cs - pad, GxEPD_BLACK);
    display.drawLine(cx + pad, cy + cs - pad, cx + cs - pad, cy + pad, GxEPD_BLACK);
    display.drawLine(cx + pad + 1, cy + pad, cx + cs - pad + 1, cy + cs - pad, GxEPD_BLACK);
    display.drawLine(cx + pad + 1, cy + cs - pad, cx + cs - pad + 1, cy + pad, GxEPD_BLACK);
  } else if (ttt[cell] == 2) {       // O
    display.drawCircle(cx + cs / 2, cy + cs / 2, cs / 2 - pad, GxEPD_BLACK);
    display.drawCircle(cx + cs / 2, cy + cs / 2, cs / 2 - pad - 1, GxEPD_BLACK);
  }
}
static void drawTTT() {
  int x0 = 6, y0 = 7, cs = 36;       // 3x3 board = 108 px
  for (int i = 1; i < 3; ++i) {
    display.drawFastVLine(x0 + i * cs, y0, cs * 3, GxEPD_BLACK);
    display.drawFastHLine(x0, y0 + i * cs, cs * 3, GxEPD_BLACK);
  }
  for (int c = 0; c < 9; ++c) drawMark(c, x0, y0, cs);
  if (!tttWinner) {                  // cursor box
    int col = tttCur % 3, row = tttCur / 3, cx = x0 + col * cs, cy = y0 + row * cs;
    display.drawRect(cx + 1, cy + 1, cs - 2, cs - 2, GxEPD_BLACK);
    display.drawRect(cx + 2, cy + 2, cs - 4, cs - 4, GxEPD_BLACK);
  }
  int px = x0 + cs * 3 + 8;          // side panel
  textAt("TIC-TAC-TOE", F_BOLD8, px, 20, GxEPD_BLACK);
  if (tttWinner == 0)      textAt("You: X", F_BODY, px, 46, GxEPD_BLACK);
  else if (tttWinner == 1) textAt("YOU WIN!", F_BODY, px, 46, GxEPD_BLACK);
  else if (tttWinner == 2) textAt("CPU wins", F_BODY, px, 46, GxEPD_BLACK);
  else                     textAt("Draw", F_BODY, px, 46, GxEPD_BLACK);
  if (tttWinner) textAt("RIGHT=new", F_BOLD8, px, 72, GxEPD_BLACK);
  else           textAt("arrows=move", F_BOLD8, px, 72, GxEPD_BLACK);
  textAt(tttWinner ? "HOME=menu" : "HOME=place", F_BOLD8, px, 92, GxEPD_BLACK);
  textAt("HOLD=exit", F_BOLD8, px, 112, GxEPD_BLACK);
}
static void drawPip(int cx, int cy, int r) { display.fillCircle(cx, cy, r, GxEPD_BLACK); }
static void drawDice() {
  int s = 96, x0 = 12, y0 = 13, r = 7;
  display.drawRoundRect(x0, y0, s, s, 12, GxEPD_BLACK);
  display.drawRoundRect(x0 + 1, y0 + 1, s - 2, s - 2, 11, GxEPD_BLACK);
  int a = x0 + s / 4, b = x0 + s / 2, c = x0 + 3 * s / 4;
  int d = y0 + s / 4, e = y0 + s / 2, f = y0 + 3 * s / 4;
  bool p[7] = {false,false,false,false,false,false,false};
  switch (gDie) {
    case 1: p[0]=1; break;
    case 2: p[1]=p[2]=1; break;
    case 3: p[0]=p[1]=p[2]=1; break;
    case 4: p[1]=p[2]=p[3]=p[4]=1; break;
    case 5: p[0]=p[1]=p[2]=p[3]=p[4]=1; break;
    case 6: p[1]=p[2]=p[3]=p[4]=p[5]=p[6]=1; break;
  }
  if (p[0]) drawPip(b, e, r);
  if (p[1]) drawPip(a, d, r);
  if (p[2]) drawPip(c, f, r);
  if (p[3]) drawPip(c, d, r);
  if (p[4]) drawPip(a, f, r);
  if (p[5]) drawPip(a, e, r);
  if (p[6]) drawPip(c, e, r);
  int px = x0 + s + 12;
  textAt("DICE", F_NAME12, px, 40, GxEPD_BLACK);
  char v[8]; snprintf(v, sizeof(v), "= %d", gDie);
  textAt(v, F_BODY, px, 68, GxEPD_BLACK);
  textAt("any=roll", F_BOLD8, px, 92, GxEPD_BLACK);
  textAt("HOME=menu", F_BOLD8, px, 112, GxEPD_BLACK);
}
static void drawHiLo() {
  int W = display.width();
  textAt("HIGHER / LOWER", F_BOLD8, 8, 16, GxEPD_BLACK);
  char n[8]; snprintf(n, sizeof(n), "%d", hiloCur);
  drawCentered(n, F_BANNER, 74);
  char sc[24]; snprintf(sc, sizeof(sc), "Score: %d", hiloScore);
  textAt(sc, F_BODY, 8, 100, GxEPD_BLACK);
  if (hiloOver) {
    textAt("GAME OVER  RIGHT=retry", F_BOLD8, 8, 116, GxEPD_BLACK);
  } else {
    textAt("UP=higher", F_BOLD8, W - 92, 100, GxEPD_BLACK);
    textAt("DOWN=lower", F_BOLD8, W - 92, 116, GxEPD_BLACK);
  }
}
// ---- system info: 2 pages (power / build) ----------------------------------
static int gSysPage = 0;
static const int SYS_PAGES = 2;
static void drawSysInfo() {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt(gSysPage == 0 ? "POWER" : "BUILD", F_HEAD, 8, 15, GxEPD_WHITE);
  textAt("< > page", F_BOLD8, W - 8 - (int)textW("< > page", F_BOLD8), 15, GxEPD_WHITE);
  char l[56];
  if (gSysPage == 0) {
    // Flag a stale reading explicitly: with WiFi up, ADC2 can't be trusted, so the
    // number on screen is the last good sample rather than a live one.
    snprintf(l, sizeof(l), "%.2f V   %d%%%s", gVbat, gPct,
             gBattStale ? "  (stale)" : gCharging ? "   CHARGING" : "");
    textAt(l, F_BODY, 8, 44, GxEPD_BLACK);
    int bx = 8, by = 52, bw = W - 40, bh = 16;          // battery bar
    display.drawRect(bx, by, bw, bh, GxEPD_BLACK);
    display.fillRect(bx + bw, by + 4, 4, bh - 8, GxEPD_BLACK);
    display.fillRect(bx + 2, by + 2, (bw - 4) * gPct / 100, bh - 4, GxEPD_BLACK);
    snprintf(l, sizeof(l), "CPU %u MHz   Uptime %lus",
             (unsigned)getCpuFrequencyMhz(), (unsigned long)(millis() / 1000));
    textAt(l, F_BOLD8, 8, 88, GxEPD_BLACK);
    snprintf(l, sizeof(l), "Sleep %s %lus   Reset %s",
             SLPMODE_OPT[constrain((int)gSleepMode, 0, 2)],
             (unsigned long)(gSleepAfterMs / 1000), gResetReason);
    textAt(l, F_BOLD8, 8, 106, GxEPD_BLACK);
  } else {
    textAt(FW_VERSION, F_BODY, 8, 44, GxEPD_BLACK);
    snprintf(l, sizeof(l), "Built %s", __DATE__);
    textAt(l, F_BOLD8, 8, 64, GxEPD_BLACK);
    snprintf(l, sizeof(l), "Heap %uK   Flash %uMB",
             (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(ESP.getFlashChipSize() / (1024 * 1024)));
    textAt(l, F_BOLD8, 8, 84, GxEPD_BLACK);
    uint64_t mac = ESP.getEfuseMac();
    snprintf(l, sizeof(l), "MAC %02X:%02X:%02X:%02X:%02X:%02X",
             (uint8_t)(mac), (uint8_t)(mac >> 8), (uint8_t)(mac >> 16),
             (uint8_t)(mac >> 24), (uint8_t)(mac >> 32), (uint8_t)(mac >> 40));
    textAt(l, F_BOLD8, 8, 104, GxEPD_BLACK);
  }
}

// ---- advanced hardware monitor (key/value scrolling list) ------------------
static const char* hwLabel(int i, char*, size_t) { return HW_LABELS[i]; }
static const char* hwValue(int i, char* b, size_t n) {
  switch (i) {
    case HW_CHIP:      snprintf(b, n, "%s r%d", ESP.getChipModel(), (int)ESP.getChipRevision()); break;
    case HW_CORES:     snprintf(b, n, "%d", (int)ESP.getChipCores()); break;
    case HW_CLOCK:     snprintf(b, n, "%u MHz", (unsigned)getCpuFrequencyMhz()); break;
    case HW_APB:       snprintf(b, n, "%u MHz", (unsigned)(getApbFrequency() / 1000000)); break;
    case HW_HEAP:      return fmtKB(b, n, ESP.getHeapSize());
    case HW_HEAPFREE:  return fmtKB(b, n, ESP.getFreeHeap());
    case HW_HEAPMIN:   return fmtKB(b, n, ESP.getMinFreeHeap());     // lifetime low-water mark
    case HW_HEAPBLK:   return fmtKB(b, n, ESP.getMaxAllocHeap());    // fragmentation indicator
    // Report PSRAM honestly: it is physically on the module but this build leaves it
    // disabled (platformio.ini memory_type=dio_qspi, BOARD_HAS_PSRAM commented out),
    // so the API would otherwise just say 0 and look like missing hardware.
    case HW_PSRAM:     if (!psramFound()) { snprintf(b, n, "off in build"); break; }
                       return fmtMB(b, n, ESP.getPsramSize());
    case HW_PSRAMFREE: if (!psramFound()) { snprintf(b, n, "--"); break; }
                       return fmtKB(b, n, ESP.getFreePsram());
    case HW_FLASHCFG:  return fmtMB(b, n, ESP.getFlashChipSize());
    case HW_FLASHPHYS: return fmtMB(b, n, flashPhysBytes());
    case HW_FLASHMODE: snprintf(b, n, "%s", flashModeName()); break;
    case HW_FLASHSPD:  snprintf(b, n, "%u MHz", (unsigned)(ESP.getFlashChipSpeed() / 1000000)); break;
    case HW_FW:        return fmtKB(b, n, ESP.getSketchSize());
    case HW_APPFREE:   return fmtKB(b, n, ESP.getFreeSketchSpace());
    default:           return "";
  }
  return b;
}
static ListView gHwView = { 0, 0, (int8_t)HW_N };
static void drawHwInfo() {
  // A configured-vs-physical flash mismatch means the board definition is wrong,
  // which silently breaks the partition table — worth flagging in the header so it
  // is visible without scrolling down to the flash rows.
  uint32_t phys = flashPhysBytes();
  bool mismatch = phys && phys != ESP.getFlashChipSize();
  drawListCb("CPU & MEMORY", gHwView, mismatch ? "! cfg != phys" : "RT=refresh",
             hwLabel, hwValue);
}

// ---- advanced battery page (graphical, with voltage sparkline) -------------
static void drawSpark(int x, int y, int w, int h) {
  display.drawRect(x, y, w, h, GxEPD_BLACK);
  if (gVHistN < 2) {
    textAt("collecting...", F_BOLD8, x + 6, y + h / 2 + 4, GxEPD_BLACK);
    return;
  }
  int lo = gVMin, hi = gVMax;
  if (hi - lo < 40) { int mid = (hi + lo) / 2; lo = mid - 20; hi = mid + 20; }  // don't zoom noise
  int px = -1, py = 0;
  for (int i = 0; i < gVHistN; ++i) {
    int idx = (gVHistHead - gVHistN + i + VHIST_N) % VHIST_N;
    int cx = x + 1 + (w - 2) * i / (gVHistN - 1);
    int cy = y + h - 2 - (h - 4) * (gVHist[idx] - lo) / (hi - lo);
    cy = constrain(cy, y + 1, y + h - 2);
    if (px >= 0) display.drawLine(px, py, cx, cy, GxEPD_BLACK);
    px = cx; py = cy;
  }
}
static void drawBattAdv() {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt("BATTERY", F_HEAD, 8, 15, GxEPD_WHITE);
  const char* st = gBattStale ? "STALE" : gCharging ? "CHARGING" : "DISCHARGING";
  textAt(st, F_BOLD8, W - 8 - (int)textW(st, F_BOLD8), 15, GxEPD_WHITE);

  char b[40];
  // --- left column: headline % / voltage / bar / mAh ---
  snprintf(b, sizeof(b), "%d%%", gPct);
  textAt(b, F_BANNER, 4, 56, GxEPD_BLACK);
  snprintf(b, sizeof(b), "%.3f V", gVbat);
  textAt(b, F_NAME12, 4, 78, GxEPD_BLACK);
  int bx = 4, by = 84, bw = 110, bh = 14;
  display.drawRect(bx, by, bw, bh, GxEPD_BLACK);
  display.fillRect(bx + bw, by + 4, 3, bh - 8, GxEPD_BLACK);
  display.fillRect(bx + 2, by + 2, (bw - 4) * constrain(gPct, 0, 100) / 100, bh - 4, GxEPD_BLACK);
  float mah = BATT_CAPACITY_MAH * gPct / 100.0f;
  snprintf(b, sizeof(b), "%.0f / %.0f mAh", mah, BATT_CAPACITY_MAH);
  textAt(b, F_BOLD8, 4, 116, GxEPD_BLACK);

  // --- right column: sparkline + derived numbers ---
  int sx = 122, sw = W - sx - 4;
  drawSpark(sx, 26, sw, 46);
  if (gVMax >= gVMin) {
    snprintf(b, sizeof(b), "%.2f - %.2f V", gVMin / 1000.0f, gVMax / 1000.0f);
    textAt(b, F_BOLD8, sx, 84, GxEPD_BLACK);
  }
  // Runtime estimates from the two draw regimes — the honest range, since we have
  // no current sense and the real figure depends entirely on how often it wakes.
  // Standby figure follows the ACTIVE sleep mode — deep sleep is ~50x lighter than
  // light sleep, so quoting one number for both would be misleading.
  float idleMa = (gSleepMode == SLP_DEEP)  ? DRAW_DEEP_MA
               : (gSleepMode == SLP_LIGHT) ? DRAW_IDLE_MA : DRAW_AWAKE_MA;
  float idleH  = mah / idleMa;
  float awakeM = mah / DRAW_AWAKE_MA * 60.0f;
  if (idleH >= 24.0f) snprintf(b, sizeof(b), "off %.0fd  on %.0fm", idleH / 24.0f, awakeM);
  else                snprintf(b, sizeof(b), "off %.0fh  on %.0fm", idleH, awakeM);
  textAt(b, F_BOLD8, sx, 98, GxEPD_BLACK);
  // Charge rate implied by R9 — surfaces the real hardware problem on the device.
  float ichg = 1000.0f / R9_KOHM, crate = ichg / BATT_CAPACITY_MAH;
  snprintf(b, sizeof(b), "chg %.0fmA = %.0fC%s", ichg, crate, crate > 1.5f ? " !" : "");
  textAt(b, F_BOLD8, sx, 112, GxEPD_BLACK);

  if (crate > 1.5f) {                               // make the warning impossible to miss
    display.drawRect(sx - 2, 102, sw + 4, 14, GxEPD_BLACK);
  }
}

// ---- QR rendering: no header, so the full 122 px height is available -------
// Draws the code at ox and returns the x where an info panel can start, or -1 if
// the payload is too long to encode at a scannable size.
static int drawQrAt(const char* data, int ox) {
  int H = display.height();
  uint8_t ver = qrPickVersion(strlen(data));
  if (!ver) return -1;
  QRCode qr;
  qrcode_initText(&qr, gQrBuf, ver, ECC_LOW, data);
  const int quiet = 2;                                  // 2 modules is enough for phones
  int total = qr.size + 2 * quiet;
  int scale = (H - 2) / total; if (scale < 1) scale = 1; if (scale > 4) scale = 4;
  int side  = total * scale;
  int oy = (H - side) / 2;
  for (uint8_t y = 0; y < qr.size; ++y)
    for (uint8_t x = 0; x < qr.size; ++x)
      if (qrcode_getModule(&qr, x, y))
        display.fillRect(ox + (x + quiet) * scale, oy + (y + quiet) * scale,
                         scale, scale, GxEPD_BLACK);
  return ox + side + 10;
}
static void drawQr() {
  const QrPayload& p = QR_PAYLOADS[gQrSel];
  int tx = drawQrAt(p.data, 4);
  if (tx < 0) { drawCentered("payload too long", F_BODY, 64); return; }
  textAt(p.label, F_NAME12, tx, 36, GxEPD_BLACK);
  textAt("Scan to",  F_BODY, tx, 62, GxEPD_BLACK);
  textAt("connect",  F_BODY, tx, 80, GxEPD_BLACK);
  char l[24]; snprintf(l, sizeof(l), "%d / %d", gQrSel + 1, QR_N);
  textAt(l, F_BOLD8, tx, 104, GxEPD_BLACK);
  textAt("< > next", F_BOLD8, tx, 118, GxEPD_BLACK);
}

// ---- WiFi setup portal screen ---------------------------------------------
static void drawSetup() {
  int W = display.width();
  if (!gPortalUp) {                                     // pre-flight explainer
    display.fillRect(0, 0, W, 22, GxEPD_BLACK);
    textAt("WI-FI SETUP", F_HEAD, 8, 15, GxEPD_WHITE);
    if (gPortalMsg[0]) {                                // e.g. the low-battery refusal
      textAtFit(gPortalMsg, F_BODY, 8, 46, W - 16);
      drawPrompt("HOME = back", "RIGHT = retry");
      return;
    }
    textAt("Puts the badge in setup", F_BODY, 8, 44, GxEPD_BLACK);
    textAt("mode. Scan the code with", F_BOLD8, 8, 66, GxEPD_BLACK);
    textAt("your phone, pick a network.", F_BOLD8, 8, 82, GxEPD_BLACK);
    drawPrompt("HOME = back", "RIGHT = start");
    return;
  }
  int tx = drawQrAt(gJoinQr, 4);                        // scan-to-join-hotspot
  if (tx < 0) tx = 100;
  textAt("1. Scan this", F_BOLD8, tx, 24, GxEPD_BLACK);
  textAtFit(gApSsid, F_NAME10, tx, 46, W - 8 - tx);
  char l[32]; snprintf(l, sizeof(l), "key %s", gApPass);
  textAt(l, F_BOLD8, tx, 62, GxEPD_BLACK);
  textAt("2. Pick your", F_BOLD8, tx, 84, GxEPD_BLACK);
  textAt("   network", F_BOLD8, tx, 98, GxEPD_BLACK);
  // Confirmation comes from the phone, so mirror it here too — otherwise the user
  // has no way to tell the badge actually stored anything.
  if (gPortalMsg[0]) textAtFit(gPortalMsg, F_BOLD8, tx, 118, W - 8 - tx);
  else               textAt("HOME = cancel", F_BOLD8, tx, 118, GxEPD_BLACK);
}

// ---- 2048 ------------------------------------------------------------------
static void draw2048() {
  const int cs = 28, bx = 4, by = 6;             // 4x4 board = 112 px
  for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) {
    int x = bx + c * cs, y = by + r * cs;
    display.drawRect(x, y, cs, cs, GxEPD_BLACK);
    uint16_t v = g2048[r*4+c];
    if (!v) continue;
    char t[8]; snprintf(t, sizeof(t), "%u", (unsigned)v);
    // Big tiles are inverted so a busy board still reads at a glance.
    if (v >= 128) {
      display.fillRect(x + 1, y + 1, cs - 2, cs - 2, GxEPD_BLACK);
      display.setFont(F_BOLD8); display.setTextColor(GxEPD_WHITE);
      int tw = textW(t, F_BOLD8);
      display.setCursor(x + (cs - tw) / 2, y + cs / 2 + 5); display.print(t);
    } else {
      const GFXfont* f = (v >= 16) ? F_BOLD8 : F_BODY;
      int tw = textW(t, f);
      textAt(t, f, x + (cs - tw) / 2, y + cs / 2 + 5, GxEPD_BLACK);
    }
  }
  int px = bx + 4 * cs + 10;
  textAt("2048", F_NAME12, px, 30, GxEPD_BLACK);
  char l[20];
  snprintf(l, sizeof(l), "%lu", (unsigned long)g2048Score); textAt(l, F_BODY, px, 56, GxEPD_BLACK);
  snprintf(l, sizeof(l), "best %lu", (unsigned long)g2048Best); textAt(l, F_BOLD8, px, 76, GxEPD_BLACK);
  if (g2048Over) { textAt("GAME OVER", F_BOLD8, px, 100, GxEPD_BLACK);
                   textAt("RIGHT=new", F_BOLD8, px, 116, GxEPD_BLACK); }
  else             textAt("arrows=slide", F_BOLD8, px, 116, GxEPD_BLACK);
}

// ---- Tic-Tac-Toe -----------------------------------------------------------
static void drawTicTacToe() {
  int x0 = 6, y0 = 7, cs = 36;       // 3x3 board = 108 px

  // Draw Grid lines
  for (int i = 1; i < 3; ++i) {
    display.drawFastVLine(x0 + i * cs, y0, cs * 3, GxEPD_BLACK);
    display.drawFastHLine(x0, y0 + i * cs, cs * 3, GxEPD_BLACK);
  }

  // Draw X's and O's
  int pad = 6;
  for (int i = 0; i < 9; i++) {
    int cx = x0 + (i%3)*cs, cy = y0 + (i/3)*cs;
    if (ttt2Board[i] == 1) { // X
      display.drawLine(cx + pad, cy + pad, cx + cs - pad, cy + cs - pad, GxEPD_BLACK);
      display.drawLine(cx + pad, cy + cs - pad, cx + cs - pad, cy + pad, GxEPD_BLACK);
      display.drawLine(cx + pad + 1, cy + pad, cx + cs - pad + 1, cy + cs - pad, GxEPD_BLACK);
      display.drawLine(cx + pad + 1, cy + cs - pad, cx + cs - pad + 1, cy + pad, GxEPD_BLACK);
    } else if (ttt2Board[i] == 2) { // O
      display.drawCircle(cx + cs / 2, cy + cs / 2, cs / 2 - pad, GxEPD_BLACK);
      display.drawCircle(cx + cs / 2, cy + cs / 2, cs / 2 - pad - 1, GxEPD_BLACK);
    }
  }

  // Draw Cursor
  if (ttt2Winner == 0) {
    int cx = x0 + (ttt2Cursor % 3) * cs, cy = y0 + (ttt2Cursor / 3) * cs;
    display.drawRect(cx + 1, cy + 1, cs - 2, cs - 2, GxEPD_BLACK);
    display.drawRect(cx + 2, cy + 2, cs - 4, cs - 4, GxEPD_BLACK);
  }

  // Status Text
  int px = x0 + cs * 3 + 8;
  textAt("TIC-TAC-TOE", F_BOLD8, px, 20, GxEPD_BLACK);
  if (ttt2Winner == 1)      textAt("X Wins!", F_BODY, px, 46, GxEPD_BLACK);
  else if (ttt2Winner == 2) textAt("O Wins!", F_BODY, px, 46, GxEPD_BLACK);
  else if (ttt2Winner == 3) textAt("Draw",    F_BODY, px, 46, GxEPD_BLACK);
  else if (ttt2Turn == 1)   textAt("Turn X",  F_BODY, px, 46, GxEPD_BLACK);
  else                     textAt("Turn O",  F_BODY, px, 46, GxEPD_BLACK);

  if (ttt2Winner) textAt("RIGHT=new", F_BOLD8, px, 72, GxEPD_BLACK);
  else           textAt("arrows=move", F_BOLD8, px, 72, GxEPD_BLACK);
  textAt(ttt2Winner ? "HOME=menu" : "HOME=place", F_BOLD8, px, 92, GxEPD_BLACK);
  textAt("HOLD=exit", F_BOLD8, px, 112, GxEPD_BLACK);
}

static void drawSnake() {
  const int cell = 8, ox = 2, oy = 16;           // play area 192 x 88
  display.drawRect(ox - 2, oy - 2, SNK_W * cell + 4, SNK_H * cell + 4, GxEPD_BLACK);
  for (int i = 0; i < snkLen; ++i) {
    int x = ox + snkX[i] * cell, y = oy + snkY[i] * cell;
    if (i == 0) display.fillRect(x, y, cell, cell, GxEPD_BLACK);            // head solid
    else        display.fillRect(x + 1, y + 1, cell - 2, cell - 2, GxEPD_BLACK);
  }
  display.fillCircle(ox + snkFx * cell + cell/2, oy + snkFy * cell + cell/2, cell/2 - 1, GxEPD_BLACK);
  int px = ox + SNK_W * cell + 8;
  textAt("SNAKE", F_BOLD8, px, 22, GxEPD_BLACK);
  char l[16];
  snprintf(l, sizeof(l), "%d", snkScore);      textAt(l, F_NAME12, px, 52, GxEPD_BLACK);
  snprintf(l, sizeof(l), "best %d", snkBest);  textAt(l, F_BOLD8, px, 72, GxEPD_BLACK);
  if (snkDead) { textAt("DEAD", F_BOLD8, px, 96, GxEPD_BLACK);
                 textAt("RT=new", F_BOLD8, px, 112, GxEPD_BLACK); }
  else           textAt("arrows", F_BOLD8, px, 112, GxEPD_BLACK);
}

// ---- Life ------------------------------------------------------------------
static void drawLife() {
  const int cell = 6, ox = 2, oy = 2;            // 240 x 108
  for (int y = 0; y < LIFE_H; ++y) for (int x = 0; x < LIFE_W; ++x)
    if (lifeGrid[y][x]) display.fillRect(ox + x*cell, oy + y*cell, cell - 1, cell - 1, GxEPD_BLACK);
  // status strip along the bottom, knocked out of a black bar so it stays legible
  int W = display.width(), H = display.height();
  display.fillRect(0, H - 14, W, 14, GxEPD_BLACK);
  char l[44];
  snprintf(l, sizeof(l), "G:%lu P:%d", (unsigned long)lifeGen, lifePop());
  textAt(l, F_BOLD8, 4, H - 4, GxEPD_WHITE);
  const char* h = "R:step D:run";
  textAt(h, F_BOLD8, W - 4 - (int)textW(h, F_BOLD8), H - 4, GxEPD_WHITE);
}

// ---- Simon -----------------------------------------------------------------
// ===========================================================================
//  SOKOBAN
// ===========================================================================
static int sokoLvl = 0;
static uint8_t sokoMap[64]; // dynamic layer only
static int sokoPx, sokoPy;
static const char* sokoLevels[] = {
  // L1: Push square to dot — simple intro, 3 moves
  // Walk right, push square right onto dot.
  "        "
  "        "
  " #####  "
  " #@$.#  "
  " #####  "
  "        "
  "        "
  "        ",
  // L2: Circle target — 2 moves
  // Walk down, push circle down onto ring target.
  "        "
  "        "
  " #####  "
  " #@O#   "
  " #.##   "
  " ###    "
  "        "
  "        ",
  // L3: Diamond target — 3 moves
  // Push diamond right, then down onto diamond target.
  "        "
  "  ##### "
  "  #@D.# "
  "  #   # "
  "  ##### "
  "        "
  "        "
  "        ",
  // L4: Two boxes
  // Push both squares left onto dots.
  "        "
  " ###### "
  " #..  # "
  " # $$@# "
  " ###### "
  "        "
  "        "
  "        ",
  // L5: All three shapes — solvable layout
  // Push each box one step LEFT onto its target.
  // Player can reach above/below each box via the open corridor.
  "        "
  " ###### "
  " #.od # "
  " #$OD # "
  " #   @# "
  " ###### "
  "        "
  "        "
};

static char sokoGetStatic(int x, int y) {
  char c = sokoLevels[sokoLvl % 5][y*8+x];
  if (c == '$' || c == 'O' || c == 'D' || c == '@') return ' ';
  return c;
}

static void sokoReset() {
  const char* l = sokoLevels[sokoLvl % 5];
  for (int i=0; i<64; i++) {
    char c = l[i];
    if (c == '$' || c == 'O' || c == 'D' || c == '@') {
      sokoMap[i] = c;
      if (c == '@') { sokoPx = i%8; sokoPy = i/8; }
    } else {
      sokoMap[i] = ' ';
    }
  }
}

static void drawSokoban() {
  int cx = display.width()/2 - 4*12, cy = display.height()/2 - 4*12;
  textAt("PICOBAN", F_BOLD8, 4, 14, GxEPD_BLACK);
  char l[24]; snprintf(l, sizeof(l), "LVL %d  HOME=rst", (sokoLvl%5)+1);
  textAt(l, F_BOLD8, 4, 28, GxEPD_BLACK);

  bool won = true;
  for (int y=0; y<8; y++) {
    for (int x=0; x<8; x++) {
      char s = sokoGetStatic(x, y);
      char d = sokoMap[y*8+x];
      int px = cx + x*12, py = cy + y*12;

      // Target checks
      if (s == '.') { if (d != '$') won = false; }
      else if (s == 'o') { if (d != 'O') won = false; }
      else if (s == 'd') { if (d != 'D') won = false; }

      // Draw static
      if (s == '#') display.fillRect(px, py, 12, 12, GxEPD_BLACK);
      else if (s == '.') display.drawRect(px+4, py+4, 4, 4, GxEPD_BLACK);
      else if (s == 'o') display.drawCircle(px+6, py+6, 3, GxEPD_BLACK);
      else if (s == 'd') {
        display.drawLine(px+6, py+2, px+10, py+6, GxEPD_BLACK);
        display.drawLine(px+10, py+6, px+6, py+10, GxEPD_BLACK);
        display.drawLine(px+6, py+10, px+2, py+6, GxEPD_BLACK);
        display.drawLine(px+2, py+6, px+6, py+2, GxEPD_BLACK);
      }

      // Draw dynamic
      if (d == '$') {
        display.fillRect(px+2, py+2, 8, 8, GxEPD_BLACK);
        if (s == '.') display.fillRect(px+4, py+4, 4, 4, GxEPD_WHITE);
      } else if (d == 'O') {
        display.fillCircle(px+6, py+6, 4, GxEPD_BLACK);
        if (s == 'o') display.fillCircle(px+6, py+6, 2, GxEPD_WHITE);
      } else if (d == 'D') {
        display.fillTriangle(px+6, py+2, px+2, py+6, px+10, py+6, GxEPD_BLACK);
        display.fillTriangle(px+2, py+6, px+6, py+10, px+10, py+6, GxEPD_BLACK);
        if (s == 'd') {
          display.fillTriangle(px+6, py+4, px+4, py+6, px+8, py+6, GxEPD_WHITE);
          display.fillTriangle(px+4, py+6, px+6, py+8, px+8, py+6, GxEPD_WHITE);
        }
      } else if (d == '@') {
        display.fillRect(px+5, py+2, 2, 8, GxEPD_BLACK);
        display.fillRect(px+2, py+5, 8, 2, GxEPD_BLACK);
      }
    }
  }
  if (won) textAt("SOLVED! RT=next", F_BOLD8, cx, display.height()-4, GxEPD_BLACK);
  else textAt("arrows=move", F_BOLD8, cx, display.height()-4, GxEPD_BLACK);
}

static void keySokoban(int idx, bool) {
  if (idx == B_HOME) { sokoReset(); renderGame(); return; }

  bool won = true;
  for (int i=0; i<64; i++) {
    char s = sokoGetStatic(i%8, i/8);
    char d = sokoMap[i];
    if (s == '.') { if (d != '$') won = false; }
    else if (s == 'o') { if (d != 'O') won = false; }
    else if (s == 'd') { if (d != 'D') won = false; }
  }

  if (won && idx == B_RIGHT) { sokoLvl++; sokoReset(); renderGame(); return; }
  if (won) return;

  int dx = 0, dy = 0;
  if (idx == B_UP) dy = -1;
  else if (idx == B_DOWN) dy = 1;
  else if (idx == B_LEFT) dx = -1;
  else if (idx == B_RIGHT) dx = 1;

  if (dx != 0 || dy != 0) {
    int nx = sokoPx + dx, ny = sokoPy + dy;
    if (nx>=0 && nx<8 && ny>=0 && ny<8) {
      char st = sokoGetStatic(nx, ny);
      char dyc = sokoMap[ny*8+nx];

      if (st != '#' && dyc == ' ') {
        sokoMap[sokoPy*8+sokoPx] = ' ';
        sokoPx = nx; sokoPy = ny;
        sokoMap[ny*8+nx] = '@';
      } else if (dyc == '$' || dyc == 'O' || dyc == 'D') {
        int nnx = nx + dx, nny = ny + dy;
        if (nnx>=0 && nnx<8 && nny>=0 && nny<8) {
          char nst = sokoGetStatic(nnx, nny);
          char ndy = sokoMap[nny*8+nnx];
          if (nst != '#' && ndy == ' ') {
            sokoMap[nny*8+nnx] = dyc;
            sokoMap[ny*8+nx] = '@';
            sokoMap[sokoPy*8+sokoPx] = ' ';
            sokoPx = nx; sokoPy = ny;
          }
        }
      }
    }
    renderGame();
  }
}

// ===========================================================================
//  PICROSS
// ===========================================================================
static uint8_t picrossGoal[5];
static uint8_t picrossGrid[5];
static int picX = 0, picY = 0;

static const uint8_t picrossPuzzles[][5] = {
  { 0b01010, 0b11111, 0b11111, 0b01110, 0b00100 }, // Heart
  { 0b10001, 0b01010, 0b00100, 0b01010, 0b10001 }, // X
  { 0b10101, 0b11111, 0b10101, 0b10001, 0b11111 }, // Invader
  { 0b00100, 0b00100, 0b11111, 0b00100, 0b00100 }, // Plus
  { 0b11111, 0b10001, 0b10101, 0b10001, 0b11111 }  // Box
};

static void picrossReset() {
  int p = random(0, 5);
  for (int i=0; i<5; i++) {
    picrossGoal[i] = picrossPuzzles[p][i];
    picrossGrid[i] = 0;
  }
  picX = 2; picY = 2;
}

static void drawPicross() {
  int cx = 80, cy = 40;
  textAt("PICROSS", F_BOLD8, 4, 14, GxEPD_BLACK);

  bool won = true;
  for (int i=0; i<5; i++) {
    if ((picrossGrid[i] & 31) != picrossGoal[i]) won = false;
  }

  for (int y=0; y<5; y++) {
    int run = 0, rx = cx - 12;
    for (int x=4; x>=0; x--) {
      if ((picrossGoal[y] & (1<<x))) run++;
      else if (run > 0) {
        char s[4]; snprintf(s, sizeof(s), "%d", run);
        textAt(s, F_BOLD8, rx, cy + y*14 + 10, GxEPD_BLACK);
        rx -= 10; run = 0;
      }
    }
    if (run > 0 || picrossGoal[y] == 0) {
      char s[4]; snprintf(s, sizeof(s), "%d", run);
      textAt(s, F_BOLD8, rx, cy + y*14 + 10, GxEPD_BLACK);
    }
  }

  for (int x=0; x<5; x++) {
    int run = 0, ry = cy - 4;
    for (int y=4; y>=0; y--) {
      if ((picrossGoal[y] & (1<<x))) run++;
      else if (run > 0) {
        char s[4]; snprintf(s, sizeof(s), "%d", run);
        textAt(s, F_BOLD8, cx + x*14 + 3, ry, GxEPD_BLACK);
        ry -= 10; run = 0;
      }
    }
    if (run > 0 || (picrossGoal[0]&(1<<x))==0 && (picrossGoal[1]&(1<<x))==0 && (picrossGoal[2]&(1<<x))==0 && (picrossGoal[3]&(1<<x))==0 && (picrossGoal[4]&(1<<x))==0) {
      char s[4]; snprintf(s, sizeof(s), "%d", run);
      textAt(s, F_BOLD8, cx + x*14 + 3, ry, GxEPD_BLACK);
    }
  }

  for (int y=0; y<5; y++) {
    for (int x=0; x<5; x++) {
      int px = cx + x*14, py = cy + y*14;
      display.drawRect(px, py, 14, 14, GxEPD_BLACK);
      if (picrossGrid[y] & (1<<x)) display.fillRect(px+2, py+2, 10, 10, GxEPD_BLACK);
      // marked X
      if (picrossGrid[y] & (1<<(x+5))) {
        display.drawLine(px+2, py+2, px+11, py+11, GxEPD_BLACK);
        display.drawLine(px+11, py+2, px+2, py+11, GxEPD_BLACK);
      }
    }
  }

  if (!won) {
    display.drawRect(cx + picX*14 - 1, cy + picY*14 - 1, 16, 16, GxEPD_BLACK);
    display.drawRect(cx + picX*14 - 2, cy + picY*14 - 2, 18, 18, GxEPD_BLACK);
  } else {
    textAt("WON! >", F_BOLD8, 4, display.height()-4, GxEPD_BLACK);
  }
}

static void keyPicross(int idx, bool) {

  bool won = true;
  for (int i=0; i<5; i++) if ((picrossGrid[i] & 31) != picrossGoal[i]) won = false;

  if (won && idx == B_RIGHT) { picrossReset(); renderGame(); return; }
  if (won) return;

  if (idx == B_UP) picY = (picY + 4) % 5;
  if (idx == B_DOWN) picY = (picY + 1) % 5;
  if (idx == B_LEFT) picX = (picX + 4) % 5;
  if (idx == B_RIGHT) picX = (picX + 1) % 5;

  if (idx == B_HOME) {
    if (picrossGrid[picY] & (1<<picX)) {
      // If filled, change to marked (X)
      picrossGrid[picY] &= ~(1<<picX);
      picrossGrid[picY] |= (1<<(picX+5));
    } else if (picrossGrid[picY] & (1<<(picX+5))) {
      // If marked, change to empty
      picrossGrid[picY] &= ~(1<<(picX+5));
    } else {
      // If empty, change to filled
      picrossGrid[picY] |= (1<<picX);
    }
  }

  renderGame();
}

// ===========================================================================
//  MICRO-DUNGEON
// ===========================================================================
static int dunPx, dunPy, dunHp, dunMaxHp, dunFloor, dunDmg;
static uint8_t dunMap[128]; // 16x8
static int dunEnemies[4][3]; // x, y, hp

static void dunGen() {
  for (int i=0; i<128; i++) dunMap[i] = '#';
  // Room 1 (Left)
  int r1w = random(4, 6), r1h = random(4, 6);
  int r1x = random(1, 7-r1w), r1y = random(1, 8-r1h);
  for(int y=0; y<r1h; y++) for(int x=0; x<r1w; x++) dunMap[(r1y+y)*16+(r1x+x)] = '.';

  // Room 2 (Right)
  int r2w = random(4, 6), r2h = random(4, 6);
  int r2x = random(9, 15-r2w), r2y = random(1, 8-r2h);
  for(int y=0; y<r2h; y++) for(int x=0; x<r2w; x++) dunMap[(r2y+y)*16+(r2x+x)] = '.';

  // Corridor
  int cy = random(max(r1y, r2y), min(r1y+r1h, r2y+r2h));
  if (cy < 1 || cy > 6) cy = 3; // fallback if no overlap
  for(int x=r1x+r1w-1; x<=r2x; x++) dunMap[cy*16+x] = '.';

  // Place player in Room 1
  dunPx = r1x+1; dunPy = r1y+1;

  // Place stairs in Room 2
  dunMap[(r2y+r2h-1)*16+(r2x+r2w-1)] = '>';

  // Place enemies
  for (int i=0; i<4; i++) {
    // Bounded, like the item placement below and like snkFood() — an unbounded
    // do/while that cannot find a tile does not fail, it hangs, and on this part
    // a hang is a watchdog reset with no message. The room geometry currently
    // guarantees room 2 is always far enough from the player to qualify, so this
    // exits on the first or second try in practice; the cap is there so that a
    // future level layout cannot turn a bad roll into a reboot.
    int ex = 0, ey = 0, tries = 0;
    bool placed = false;
    while (tries++ < 200) {
      ex = random(1, 15); ey = random(1, 7);
      if (dunMap[ey*16+ex] == '.' && !(abs(ex-dunPx) < 3 && abs(ey-dunPy) < 3)) { placed = true; break; }
    }
    // hp 0 reads as "no enemy" everywhere downstream, so an unplaceable slot is
    // simply an empty one rather than an enemy sitting inside a wall.
    dunEnemies[i][0] = ex; dunEnemies[i][1] = ey;
    dunEnemies[i][2] = placed ? 1 + dunFloor : 0;
  }

  // Place one item randomly in room 1 or room 2 floor tile
  int px2, py2;
  int attempts = 0;
  do {
    px2 = random(1, 15); py2 = random(1, 7);
    attempts++;
  } while ((dunMap[py2*16+px2] != '.' || (px2==dunPx && py2==dunPy)) && attempts < 100);

  if (attempts < 100) {
    int r = random(100);
    if (r < 10) dunMap[py2*16+px2] = '*'; // 10% Nuke
    else if (r < 30) dunMap[py2*16+px2] = '!'; // 20% Sword
    else dunMap[py2*16+px2] = '+'; // 70% Potion
  }
}

static void dungeonReset() {
  dunHp = dunMaxHp = 10;
  dunFloor = 1;
  dunDmg = 1;
  dunGen();
}

static void drawDungeon() {
  int cx = 20, cy = 20;
  textAt("DUNGEON", F_BOLD8, 4, 12, GxEPD_BLACK);
  char st[32]; snprintf(st, sizeof(st), "FLR %d  HP %d/%d", dunFloor, dunHp, dunMaxHp);
  textAt(st, F_BOLD8, display.width()-4-textW(st, F_BOLD8), 12, GxEPD_BLACK);

  if (dunHp <= 0) {
    // Two lines, not one. "GAME OVER! RIGHT=Restart" measures 236 px at F_BOLD8
    // and was drawn at cx=20, so it ended at 256 on a 250 px panel and lost its
    // last characters — the same class of clipping the rest of the UI was
    // audited for. Split, and phrased like the other games' prompts.
    textAt("GAME OVER", F_BOLD8, cx, cy + 40, GxEPD_BLACK);
    textAt("RIGHT = restart", F_BOLD8, cx, cy + 58, GxEPD_BLACK);
    return;
  }

  for (int y=0; y<8; y++) {
    for (int x=0; x<16; x++) {
      int px = cx + x*12, py = cy + y*12;
      char c = dunMap[y*16+x];
      if (c == '#') display.fillRect(px, py, 11, 11, GxEPD_BLACK);
      else if (c == '>') {
        display.drawLine(px, py, px+10, py+5, GxEPD_BLACK);
        display.drawLine(px, py+10, px+10, py+5, GxEPD_BLACK);
      }
      else if (c == '+') { // potion
        display.drawLine(px+5, py+2, px+5, py+8, GxEPD_BLACK);
        display.drawLine(px+2, py+5, px+8, py+5, GxEPD_BLACK);
      }
      else if (c == '!') { // sword
        display.drawLine(px+5, py+2, px+5, py+7, GxEPD_BLACK);
        display.drawLine(px+3, py+7, px+7, py+7, GxEPD_BLACK);
        display.drawLine(px+5, py+7, px+5, py+9, GxEPD_BLACK);
      }
      else if (c == '*') { // nuke
        display.fillCircle(px+5, py+5, 3, GxEPD_BLACK);
        display.drawLine(px+5, py+0, px+5, py+2, GxEPD_BLACK);
      }
    }
  }

  for (int i=0; i<4; i++) {
    if (dunEnemies[i][2] > 0) {
      int px = cx + dunEnemies[i][0]*12, py = cy + dunEnemies[i][1]*12;
      textAt("E", F_BOLD8, px+2, py+10, GxEPD_BLACK);
    }
  }

  textAt("@", F_BOLD8, cx + dunPx*12 + 1, cy + dunPy*12 + 10, GxEPD_BLACK);
}

static void keyDungeon(int idx, bool) {

  if (dunHp <= 0) {
    if (idx == B_RIGHT) { dungeonReset(); renderGame(); }
    return;
  }

  int dx = 0, dy = 0;
  if (idx == B_UP) dy = -1;
  else if (idx == B_DOWN) dy = 1;
  else if (idx == B_LEFT) dx = -1;
  else if (idx == B_RIGHT) dx = 1;

  if (dx != 0 || dy != 0) {
    int nx = dunPx + dx, ny = dunPy + dy;

    // Check enemies
    int hitEnemy = -1;
    for (int i=0; i<4; i++) {
      if (dunEnemies[i][2] > 0 && dunEnemies[i][0] == nx && dunEnemies[i][1] == ny) hitEnemy = i;
    }

    if (hitEnemy >= 0) {
      dunEnemies[hitEnemy][2] -= dunDmg;
      if (dunEnemies[hitEnemy][2] > 0) dunHp--;
      uiBeep(); // attack feedback
    } else {
      char nc = dunMap[ny*16+nx];
      if (nc == '.' || nc == '>' || nc == '+' || nc == '!' || nc == '*') {
        dunPx = nx; dunPy = ny;
        if (nc == '+') {
          dunHp = min(dunHp + 5, dunMaxHp);
          uiBeep();
        }
        else if (nc == '!') {
          dunDmg++;
          uiBeep();
        }
        else if (nc == '*') {
          for (int i=0; i<4; i++) dunEnemies[i][2] = 0;
          uiBeep();
        }

        if (nc == '+' || nc == '!' || nc == '*') {
          dunMap[ny*16+nx] = '.'; // consume
        }

        if (nc == '>') {
          dunFloor++;
          if (dunHp < dunMaxHp) dunHp += 2;
          if (dunHp > dunMaxHp) dunHp = dunMaxHp;
          dunGen();
        }
      }
    }

    // Enemies move towards player if close
    for (int i=0; i<4; i++) {
      if (dunEnemies[i][2] > 0) {
        int ex = dunEnemies[i][0], ey = dunEnemies[i][1];
        int edx = 0, edy = 0;

        if (abs(ex - dunPx) <= 4 && abs(ey - dunPy) <= 4) {
          // chase
          if (ex < dunPx) edx = 1; else if (ex > dunPx) edx = -1;
          if (ey < dunPy) edy = 1; else if (ey > dunPy) edy = -1;
        } else {
          // wander
          edx = random(0, 3) - 1; edy = random(0, 3) - 1;
        }

        int nex = ex + edx, ney = ey + edy;
        // Bounds check before map access to prevent OOB read
        if (nex >= 0 && nex < 16 && ney >= 0 && ney < 8 &&
            dunMap[ney*16+nex] == '.' && (nex != dunPx || ney != dunPy)) {
          bool occupied = false;
          for(int j=0; j<4; j++) if(j!=i && dunEnemies[j][2]>0 && dunEnemies[j][0]==nex && dunEnemies[j][1]==ney) occupied=true;
          if (!occupied) {
            dunEnemies[i][0] = nex; dunEnemies[i][1] = ney;
          }
        }
      }
    }

    renderGame();
  }
}

static void drawSimon() {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt("SIMON", F_HEAD, 8, 15, GxEPD_WHITE);
  char hb[20]; snprintf(hb, sizeof(hb), "best %d", simonBest);
  textAt(hb, F_BOLD8, W - 8 - (int)textW(hb, F_BOLD8), 15, GxEPD_WHITE);

  // four pads, each with its own SHAPE so the game works with sound off
  const int pw = 52, ph = 46, gap = 8;
  int total = 4 * pw + 3 * gap, x0 = (W - total) / 2, y0 = 30;
  const char* lbl[4] = { "UP", "LT", "RT", "DN" };
  for (int i = 0; i < 4; ++i) {
    int x = x0 + i * (pw + gap);
    bool on = (simonFlash == i);
    if (on) display.fillRect(x, y0, pw, ph, GxEPD_BLACK);
    else    display.drawRect(x, y0, pw, ph, GxEPD_BLACK);
    uint16_t ink = on ? GxEPD_WHITE : GxEPD_BLACK;
    int cx = x + pw / 2, cy = y0 + ph / 2 - 4;
    switch (i) {                                  // distinct glyph per pad
      case 0: display.fillTriangle(cx, cy - 9, cx - 9, cy + 6, cx + 9, cy + 6, ink); break;
      case 1: display.fillTriangle(cx - 9, cy, cx + 6, cy - 9, cx + 6, cy + 9, ink); break;
      case 2: display.fillTriangle(cx + 9, cy, cx - 6, cy - 9, cx - 6, cy + 9, ink); break;
      case 3: display.fillTriangle(cx, cy + 9, cx - 9, cy - 6, cx + 9, cy - 6, ink); break;
    }
    int lw = textW(lbl[i], F_BOLD8);
    textAt(lbl[i], F_BOLD8, x + (pw - lw) / 2, y0 + ph - 4, ink);
  }
  char l[40];
  if (simonOver)        snprintf(l, sizeof(l), "WRONG - round %d.  any=retry", simonLen);
  else if (simonLen == 0) snprintf(l, sizeof(l), "any pad = start");
  else if (simonShowing)  snprintf(l, sizeof(l), "watch...  round %d", simonLen);
  else                    snprintf(l, sizeof(l), "repeat it  %d/%d", simonPos, simonLen);
  textAt(l, F_BOLD8, 8, 116, GxEPD_BLACK);
}

// ---- clock -----------------------------------------------------------------
static void drawClock() {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt("CLOCK", F_HEAD, 8, 15, GxEPD_WHITE);
  const char* q = (gTimeQ == TQ_SYNCING) ? "SYNCING..." : (gTimeQ == TQ_SYNCED) ? "SYNCED" : (gTimeQ == TQ_STALE) ? "APPROX" : "NOT SET";
  textAt(q, F_BOLD8, W - 8 - (int)textW(q, F_BOLD8), 15, GxEPD_WHITE);

  if (gTimeQ == TQ_NONE) {
    drawCentered("--:--", F_BANNER, 76);
    textAt(radioConfigured() ? "UP = sync over WiFi" : "Add include/secrets.h to sync",
           F_BOLD8, 8, 112, GxEPD_BLACK);
    return;
  }
  struct tm t; localNow(t);
  char b[16];
  int hh = t.tm_hour;
  if (!sH24) { hh = hh % 12; if (!hh) hh = 12; }
  snprintf(b, sizeof(b), "%02d:%02d", hh, t.tm_min);
  drawCentered(b, F_BANNER, 74);
  char d[40];
  static const char* MON[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
  static const char* DOW[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
  snprintf(d, sizeof(d), "%s %d %s %d%s", DOW[t.tm_wday % 7], t.tm_mday,
           MON[t.tm_mon % 12], 1900 + t.tm_year, sH24 ? "" : (t.tm_hour < 12 ? " am" : " pm"));
  drawCentered(d, F_BODY, 96);
  // An APPROX clock is only as good as the last sync — say so rather than implying precision.
  textAt(gTimeQ == TQ_STALE ? "stale - UP=resync" : "UP=resync", F_BOLD8, 8, 116, GxEPD_BLACK);
}

// ---- network / OTA ---------------------------------------------------------
static void drawNet() {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt("WIFI / OTA", F_HEAD, 8, 15, GxEPD_WHITE);
  const char* st = gRadioUp ? "ONLINE" : "OFF";
  textAt(st, F_BOLD8, W - 8 - (int)textW(st, F_BOLD8), 15, GxEPD_WHITE);

  if (!radioConfigured()) {
    textAt("No network saved yet.", F_BODY, 8, 46, GxEPD_BLACK);
    textAt("DOWN = set up Wi-Fi", F_BOLD8, 8, 74, GxEPD_BLACK);
    textAt("A minute, on your phone.", F_BOLD8, 8, 92, GxEPD_BLACK);
    return;
  }
  char l[48];
  // Connected: the most useful thing on this screen is a scannable link straight
  // to the firmware-update page, so nobody has to type an IP or run a CLI.
  if (gRadioUp && gOtaPct < 0) {
    char url[48];
    snprintf(url, sizeof(url), "http://%s/update", WiFi.localIP().toString().c_str());
    int tx = drawQrAt(url, 4);
    if (tx > 0) {
      textAt("Scan to", F_BOLD8, tx, 24, GxEPD_BLACK);
      textAt("update", F_NAME10, tx, 44, GxEPD_BLACK);
      textAt(WiFi.localIP().toString().c_str(), F_BOLD8, tx, 64, GxEPD_BLACK);
      uint32_t left = (RADIO_MAX_MS - (millis() - gRadioSince)) / 1000;
      snprintf(l, sizeof(l), "off in %lus", (unsigned long)left);
      textAt(l, F_BOLD8, tx, 82, GxEPD_BLACK);
      textAt("UP=time sync", F_BOLD8, tx, 100, GxEPD_BLACK);
      textAt("RT=disconnect", F_BOLD8, tx, 118, GxEPD_BLACK);
      return;
    }
  }
  if (gOtaPct >= 0) {                                  // OTA in progress
    snprintf(l, sizeof(l), "UPDATING  %d%%", gOtaPct);
    drawCentered(l, F_NAME12, 60);
    int bw = W - 40, bx = 20, by = 74;
    display.drawRect(bx, by, bw, 14, GxEPD_BLACK);
    display.fillRect(bx + 2, by + 2, (bw - 4) * gOtaPct / 100, 10, GxEPD_BLACK);
    textAt("do not unplug", F_BOLD8, 8, 112, GxEPD_BLACK);
    return;
  }
  snprintf(l, sizeof(l), "SSID  %s", gWifiSsid[0] ? gWifiSsid : "(none)");       textAt(l, F_BOLD8, 8, 40, GxEPD_BLACK);
  snprintf(l, sizeof(l), "%s", gNetMsg[0] ? gNetMsg : "idle");
  textAt(l, F_BODY, 8, 60, GxEPD_BLACK);
  if (!radioAllowed() && !gRadioUp) {
    textAt("Battery low - plug in USB", F_BOLD8, 8, 78, GxEPD_BLACK);
  } else if (gRadioUp) {
    uint32_t left = (RADIO_MAX_MS - (millis() - gRadioSince)) / 1000;
    snprintf(l, sizeof(l), "auto-off in %lus%s", (unsigned long)left, gOtaArmed ? "   OTA ARMED" : "");
    textAt(l, F_BOLD8, 8, 78, GxEPD_BLACK);
  }
  textAt(gRadioUp ? "RT=disconnect UP=sync DN=OTA" : "RIGHT=connect",
         F_BOLD8, 8, 114, GxEPD_BLACK);
}

// ---- stopwatch / timer -----------------------------------------------------
static void drawStopwatch() {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt("STOPWATCH", F_HEAD, 8, 15, GxEPD_WHITE);
  const char* st = swRun ? "RUNNING" : (swElapsed() ? "PAUSED" : "READY");
  textAt(st, F_BOLD8, W - 8 - (int)textW(st, F_BOLD8), 15, GxEPD_WHITE);
  char b[16]; fmtTime(b, sizeof(b), swElapsed(), true);
  drawCentered(b, F_BANNER, 76);
  if (swLap) { char l[28]; fmtTime(b, sizeof(b), swLap, true);
               snprintf(l, sizeof(l), "Lap  %s", b);
               textAt(l, F_BOLD8, 8, 98, GxEPD_BLACK); }
  textAt(swRun ? "RIGHT=stop  LEFT=lap" : "RIGHT=start  DOWN=reset",
         F_BOLD8, 8, 116, GxEPD_BLACK);
}
static void drawTimer() {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt("TIMER", F_HEAD, 8, 15, GxEPD_WHITE);
  const char* st = tmFired ? "DONE" : (tmRun ? "RUNNING" : "SET");
  textAt(st, F_BOLD8, W - 8 - (int)textW(st, F_BOLD8), 15, GxEPD_WHITE);
  char b[16]; fmtTime(b, sizeof(b), tmRemainMs > 0 ? (uint32_t)tmRemainMs : 0, false);
  drawCentered(b, F_BANNER, 78);
  if (tmFired)      textAt("TIME UP!  RIGHT=again", F_BOLD8, 8, 112, GxEPD_BLACK);
  else if (tmRun)   textAt("RIGHT=pause  LEFT=reset", F_BOLD8, 8, 112, GxEPD_BLACK);
  else              textAt("UP/DN set   RIGHT=start", F_BOLD8, 8, 112, GxEPD_BLACK);
}

// ---- Qwiic scan results (reuses the list chrome) ---------------------------
static const char* i2cRowLabel(int i, char* b, size_t n) {
  snprintf(b, n, "0x%02X  %s", gI2cAddr[i], i2cName(gI2cAddr[i]));
  return b;
}
// ---- Music -----------------------------------------------------------------
// Plain scrolling list of TUNES[]. The note count doubles as the value column,
// which is the only honest thing this screen knows about a tune before it plays
// — a length in seconds would need the durations summed, and they are already
// summed by the ear.
static ListView gMusicView = { 0, 0, (int8_t)TUNES_N };
static const char* musicRowLabel(int i, char*, size_t) { return TUNES[i].name; }
static const char* musicRowValue(int i, char* b, size_t n) {
  snprintf(b, n, "%u", (unsigned)TUNES[i].n);
  return b;
}
static void drawMusic() {
  drawListCb("MUSIC", gMusicView, "RIGHT = play", musicRowLabel, musicRowValue);
}

static ListView gI2cView = { 0, 0, 0 };
static void drawI2c() {
  gI2cView.n = (int8_t)gI2cN;
  drawListCb("QWIIC SCAN", gI2cView, "RIGHT=rescan", i2cRowLabel, nullptr);
  if (gI2cN == 0) {
    textAt("No I2C devices found", F_BODY, 20, 56, GxEPD_BLACK);
    textAt("Check IO8/IO9 + 3V3 on", F_BOLD8, 20, 80, GxEPD_BLACK);
    textAt("the Qwiic connector.", F_BOLD8, 20, 96, GxEPD_BLACK);
  }
}

// ===========================================================================
//  PIPELINE  (tasks pulled from the Onetap Labs dashboard)
// ===========================================================================
//  Everything on these screens reads from the NVS cache, never from the
//  network. A sync is an explicit, separate act — see badgeSync().

// Days since 2020-01-01, matching toDayNumber() on the server. Returns 0 when
// the clock was never set, which callers read as "can't compute a relative
// date" and fall back to absolute ones.
static const uint32_t DAY_EPOCH = 1577836800UL;   // 2020-01-01T00:00:00Z
static uint16_t todayDay() {
  if (gTimeQ == TQ_NONE) return 0;
  time_t now = time(nullptr);
  if (now < (time_t)DAY_EPOCH) return 0;
  return (uint16_t)(((uint32_t)now - DAY_EPOCH) / 86400UL);
}

// The value column: short enough for ~40 px, and honest about a stale clock.
static const char* dueLabel(uint16_t due, char* b, size_t n) {
  if (due == 0) return "--";
  uint16_t today = todayDay();
  if (today == 0) {                    // no clock: absolute date beats a wrong "in 3d"
    time_t t = (time_t)DAY_EPOCH + (time_t)due * 86400;
    struct tm tmv; gmtime_r(&t, &tmv);
    snprintf(b, n, "%d/%d", tmv.tm_mon + 1, tmv.tm_mday);
    return b;
  }
  int d = (int)due - (int)today;
  if (d <  0) { snprintf(b, n, "%dd ago", -d); return b; }
  if (d == 0) return "Today";
  if (d == 1) return "Tmrw";
  if (d <= 30) { snprintf(b, n, "%dd", d); return b; }
  time_t t = (time_t)DAY_EPOCH + (time_t)due * 86400;
  struct tm tmv; gmtime_r(&t, &tmv);
  snprintf(b, n, "%d/%d", tmv.tm_mon + 1, tmv.tm_mday);
  return b;
}

// drawListCb does NOT clip: setTextWrap(false) stops wrapping, but a long label
// runs straight underneath the right-aligned value column. So measure and cut.
static const char* fitEllipsis(const char* s, const GFXfont* f, int maxW,
                               char* b, size_t n) {
  if ((int)textW(s, f) <= maxW) return s;
  strlcpy(b, s, n);
  int len = (int)strlen(b);
  // Overwrite the last character with the truncation marker and keep shrinking.
  // '~' rather than '...' because three dots cost three glyph widths on a panel
  // where the whole label budget is ~25 characters.
  while (len > 1) {
    len--;
    b[len]     = '~';                    // len < strlen(b) <= n-1, so len+1 <= n-1
    b[len + 1] = 0;
    if ((int)textW(b, f) <= maxW) break;
  }
  return b;
}

// Age of the cache, for the header hint. Blank when the clock can't tell us.
static const char* syncAgeShort(char* b, size_t n) {
  if (!gPipe.syncedAt || gTimeQ == TQ_NONE) { b[0] = 0; return b; }
  time_t now = time(nullptr);
  if (now <= (time_t)gPipe.syncedAt) { snprintf(b, n, "now"); return b; }
  uint32_t s = (uint32_t)(now - (time_t)gPipe.syncedAt);
  if (s < 3600)   snprintf(b, n, "%lum", (unsigned long)(s / 60));
  else if (s < 86400) snprintf(b, n, "%luh", (unsigned long)(s / 3600));
  else            snprintf(b, n, "%lud", (unsigned long)(s / 86400));
  return b;
}

// The tasks belonging to the drilled-into project, as indices into gPipe.t.
// Rebuilt on entry to ST_PROJECT rather than stored, because it is derived data
// and a stale copy would point at the wrong rows after a sync.
static uint8_t gProjTasks[PIPE_MAX];
static int     gProjTaskN = 0;

static void projTasksBuild() {
  gProjTaskN = 0;
  if (gProjSel < 0 || gProjSel >= (int)gPipe.np) return;
  const char* want = gPipe.p[gProjSel].name;
  for (int i = 0; i < (int)gPipe.n && gProjTaskN < PIPE_MAX; ++i) {
    if (strncmp(gPipe.t[i].project, want, sizeof(gPipe.t[i].project)) == 0)
      gProjTasks[gProjTaskN++] = (uint8_t)i;
  }
  gProjView.n = (int8_t)gProjTaskN;
  gProjView.sel = gProjView.top = 0;
}

// Shared empty/unpaired explainer. An empty list with no words reads as a bug,
// so both screens say what to do instead of showing nothing.
static bool drawPipeEmpty(const char* title) {
  int W = display.width();
  if (badgePaired() && gPipe.np) return false;

  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt(title, F_HEAD, 8, 15, GxEPD_WHITE);
  if (!badgePaired()) {
    textAt("Badge not paired.", F_BODY, 8, 48, GxEPD_BLACK);
    textAt("Menu > Tools > Pair Badge", F_BOLD8, 8, 74, GxEPD_BLACK);
    textAt("Links this badge to your", F_BOLD8, 8, 92, GxEPD_BLACK);
    textAt("dashboard account.", F_BOLD8, 8, 110, GxEPD_BLACK);
  } else if (gPipe.n) {
    // Tasks but no projects: either the server's project query failed, or this
    // badge is talking to a deployment that predates the P line. Saying
    // "nothing assigned" here would be a flat lie, and the cached tasks are
    // still real — so name the actual problem.
    textAt("No project data.", F_BODY, 8, 52, GxEPD_BLACK);
    textAt("Tasks are cached, but the", F_BOLD8, 8, 78, GxEPD_BLACK);
    textAt("server sent no projects.", F_BOLD8, 8, 96, GxEPD_BLACK);
  } else if (gPipe.syncedAt) {
    textAt("Nothing assigned.", F_BODY, 8, 52, GxEPD_BLACK);
    textAt("You're clear.", F_BOLD8, 8, 78, GxEPD_BLACK);
  } else {
    textAt("Not synced yet.", F_BODY, 8, 52, GxEPD_BLACK);
    textAt("Hold LEFT to sync.", F_BOLD8, 8, 78, GxEPD_BLACK);
    textAt("Needs USB power.", F_BOLD8, 8, 96, GxEPD_BLACK);
  }
  if (gSyncMsg[0]) textAtFit(gSyncMsg, F_BOLD8, 8, 118, W - 16);
  return true;
}

// Four rows, not five: each carries a name AND a progress bar, so it needs the
// height. PROJ_DY must stay in step with PROJ_ROWS — 26 + 4*23 = 118, which is
// the last baseline that clears the 122 px panel.
static const int PROJ_ROWS = 4, PROJ_Y0 = 26, PROJ_DY = 23;

// A project row: name, "done/total", and a bar underneath.
//
// The bar is the point of this screen. A count alone ("3/10") makes you do
// arithmetic; a bar is read at a glance from across a desk, which is the only
// distance a badge is ever read from.
static void drawProjectRow(const PipeProject& p, int top, bool sel) {
  int W = display.width();
  // Selection is a solid left edge rather than an inverted row. Inverting would
  // have to invert the progress bar too, and a white-on-black bar at 6 px reads
  // as noise on e-paper.
  if (sel) display.fillRect(2, top, 4, PROJ_DY - 5, GxEPD_BLACK);

  char cnt[16];
  snprintf(cnt, sizeof(cnt), "%u/%u", (unsigned)p.done, (unsigned)p.total);
  int cw = (int)textW(cnt, F_BOLD8);
  int base = top + 10;                       // text baseline within the row
  textAt(cnt, F_BOLD8, W - 8 - cw, base, GxEPD_BLACK);

  // Clip the name against where the count actually landed, not a guessed budget.
  char clip[40];
  int nameMax = (W - 8 - cw - 6) - 12;
  if (nameMax < 16) nameMax = 16;
  textAt(fitEllipsis(p.name, F_BOLD8, nameMax, clip, sizeof(clip)),
         F_BOLD8, 12, base, GxEPD_BLACK);

  // Track, then fill. Integer maths, rounded down, with two deliberate
  // exceptions: any progress at all shows at least one pixel, and only a
  // genuinely complete project fills the track. Otherwise 1/40 looks identical
  // to 0/40, and 39/40 looks identical to done.
  int bx = 12, bw = W - 20 - bx, by = top + 14, bh = 6;
  display.drawRect(bx, by, bw, bh, GxEPD_BLACK);
  if (p.total) {
    int fill = (int)((uint32_t)(bw - 2) * p.done / p.total);
    if (fill <= 0 && p.done > 0)      fill = 1;
    if (fill >= bw - 2 && p.done < p.total) fill = bw - 3;
    if (fill > 0) display.fillRect(bx + 1, by + 1, fill, bh - 2, GxEPD_BLACK);
  }
}

static void drawPipeline() {
  int W = display.width();
  if (drawPipeEmpty("PIPELINE")) return;

  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt("PIPELINE", F_HEAD, 8, 15, GxEPD_WHITE);

  // Header hint: open task count and cache age. This is where it has to go —
  // the four rows reach y=118 and there is no footer left to put it in.
  char hint[20], age[8];
  syncAgeShort(age, sizeof(age));
  snprintf(hint, sizeof(hint), "%u open %s", (unsigned)gPipe.total, age);
  textAt(hint, F_BOLD8, W - 8 - (int)textW(hint, F_BOLD8), 15, GxEPD_WHITE);

  gPipeView.n = (int8_t)gPipe.np;
  if (gPipeView.sel >= gPipeView.n) gPipeView.sel = (int8_t)(gPipeView.n - 1);
  if (gPipeView.sel < 0) gPipeView.sel = 0;

  for (int r = 0; r < PROJ_ROWS; ++r) {
    int i = gPipeView.top + r;
    if (i >= (int)gPipe.np) break;
    drawProjectRow(gPipe.p[i], PROJ_Y0 + r * PROJ_DY, i == gPipeView.sel);
  }

  drawScrollbar(PROJ_ROWS, gPipe.np, gPipeView.top);
}

// One project's open tasks. Title-only rows — the project is already named in
// the header, so repeating it on every row would spend the width twice.
static const char* projRowLabel(int i, char*, size_t) {
  return gPipe.t[gProjTasks[i]].title;
}
static const char* projRowValue(int i, char* b, size_t n) {
  return dueLabel(gPipe.t[gProjTasks[i]].due, b, n);
}

static void drawProject() {
  int W = display.width();
  // gProjSel is set from a bounds-checked selection, but this screen can also be
  // reached by a repaint after the cache changed underneath it. Falling back to
  // the project list beats indexing past gPipe.np.
  if (gProjSel < 0 || gProjSel >= (int)gPipe.np) { drawPipeline(); return; }
  const PipeProject& p = gPipe.p[gProjSel];

  // The project name IS the title here, so it gets the header — clipped against
  // the hint's measured width rather than a guess.
  char hint[16];
  snprintf(hint, sizeof(hint), "%u/%u", (unsigned)p.done, (unsigned)p.total);
  int hw = (int)textW(hint, F_BOLD8);

  if (gProjTaskN == 0) {
    display.fillRect(0, 0, W, 22, GxEPD_BLACK);
    char clip[40];
    textAt(fitEllipsis(p.name, F_HEAD, W - 24 - hw, clip, sizeof(clip)),
           F_HEAD, 8, 15, GxEPD_WHITE);
    textAt(hint, F_BOLD8, W - 8 - hw, 15, GxEPD_WHITE);
    // Reachable when every open task in this project belongs to a page of the
    // list the server truncated — the counts are whole-project, the task rows
    // are the top twelve overall.
    textAt("No open tasks cached.", F_BODY, 8, 56, GxEPD_BLACK);
    textAt("Hold LEFT to sync.", F_BOLD8, 8, 82, GxEPD_BLACK);
    return;
  }

  // Use the RETURN value, not the scratch buffer: fitEllipsis leaves `clip`
  // untouched and hands back the original pointer when the string already fits.
  char clip[40];
  drawListCb(fitEllipsis(p.name, F_HEAD, W - 24 - hw, clip, sizeof(clip)),
             gProjView, hint, projRowLabel, projRowValue);
}

// Word-wrapped block, for the one screen with room for prose.
static void drawWrapped(const char* s, const GFXfont* f, int x, int y,
                        int maxW, int lineH, int maxLines) {
  char line[64]; int li = 0, lines = 0;
  const char* p = s;
  while (*p && lines < maxLines) {
    const char* sp = strchr(p, ' ');
    int wlen = sp ? (int)(sp - p) : (int)strlen(p);
    if (wlen > (int)sizeof(line) - 2) wlen = (int)sizeof(line) - 2;
    char cand[64];
    snprintf(cand, sizeof(cand), "%.*s%s%.*s", li, line, li ? " " : "", wlen, p);
    if ((int)textW(cand, f) > maxW && li) {           // commit and start a new line
      // textAtFit, not textAt: a single word wider than the column has no space
      // to break at, so it would otherwise be drawn straight past the edge —
      // nothing in GFX clips. This is the whole bug class on a 250 px panel.
      textAtFit(line, f, x, y + lines * lineH, maxW);
      lines++; li = 0;
      snprintf(line, sizeof(line), "%.*s", wlen, p);
      li = (int)strlen(line);
    } else {
      strlcpy(line, cand, sizeof(line));
      li = (int)strlen(line);
    }
    p += wlen;
    while (*p == ' ') p++;
  }
  if (li && lines < maxLines) textAtFit(line, f, x, y + lines * lineH, maxW);
}

// ---- sync progress screen ---------------------------------------------------
// Shown only for a sync the user asked for. It exists because e-paper gives no
// other signal that work is happening: no backlight, no spinner, and the last
// frame stays perfectly readable while the radio blocks for ten seconds. Without
// this, pressing LEFT looks exactly like pressing a dead button.
static void drawSync() {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt("SYNC", F_HEAD, 8, 15, GxEPD_WHITE);
  if (gSyncStepN) {
    char c[8];
    snprintf(c, sizeof(c), "%u/%u", gSyncStepN, SYNC_STEPS);
    textAt(c, F_BOLD8, W - 8 - (int)textW(c, F_BOLD8), 15, GxEPD_WHITE);
  }

  char b[64];
  textAt(fitEllipsis(gSyncStepLbl, F_NAME10, W - 16, b, sizeof(b)),
         F_NAME10, 8, 50, GxEPD_BLACK);
  if (gSyncStepDet[0])
    textAt(fitEllipsis(gSyncStepDet, F_BOLD8, W - 16, b, sizeof(b)),
           F_BOLD8, 8, 70, GxEPD_BLACK);

  // Segmented bar rather than a spinner: a partial refresh is ~0.5 s, so any
  // animation would be a slideshow. Discrete filled blocks read correctly at
  // that rate and also survive being frozen on a failure.
  const int gap = 4, segW = (W - 16 - gap * (SYNC_STEPS - 1)) / SYNC_STEPS;
  for (int i = 0; i < SYNC_STEPS; ++i) {
    int x = 8 + i * (segW + gap);
    display.drawRect(x, 84, segW, 9, GxEPD_BLACK);
    if (i < gSyncStepN) display.fillRect(x + 2, 86, segW - 4, 5, GxEPD_BLACK);
  }

  // The last frame stays on the glass for the moment before the list returns, so
  // it has to say how it ended rather than still claiming to be working.
  if (gSyncStepN >= SYNC_STEPS)
    textAt(gSyncFailed ? "Showing the cached list" : "Up to date",
           F_BOLD8, 8, 112, GxEPD_BLACK);
  else
    textAt("Working...", F_BOLD8, 8, 112, GxEPD_BLACK);
}
// Sync blocks the loop, so no key can arrive while this screen is up. Present
// only because SCREENS[] requires a handler for every state.
static void keySync(int, bool) {}

// ---- firmware update screen -------------------------------------------------
// One screen, six phases. The prompt line at y=112 is the only thing that tells
// the wearer what a button does, so every phase sets it — including the ones
// where the answer is "nothing, wait".
static void drawFwUp() {
  int W = display.width();
  char b[64];

  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt("UPDATE", F_HEAD, 8, 15, GxEPD_WHITE);
  // Right side of the header carries the number that matters for the phase:
  // the percentage while downloading, the running version the rest of the time.
  if (gFwPhase == FW_INSTALLING) snprintf(b, sizeof(b), "%u%%", gFwPct);
  else                           snprintf(b, sizeof(b), "v%s", FW_SEMVER);
  textAt(b, F_BOLD8, W - 8 - (int)textW(b, F_BOLD8), 15, GxEPD_WHITE);

  switch (gFwPhase) {
    case FW_IDLE:
      textAt("Check the dashboard for", F_BODY, 8, 46, GxEPD_BLACK);
      textAt("newer firmware.", F_BODY, 8, 66, GxEPD_BLACK);
      // An unpaired badge has no token to check with, so it gets the reason
      // instead of an action it cannot take.
      if (!badgePaired()) textAt("Tools > Pair Badge first.", F_BOLD8, 8, 90, GxEPD_BLACK);
      drawPrompt("HOME = back", badgePaired() ? "RIGHT = check" : nullptr);
      break;

    case FW_CHECKING:
      textAt("Checking...", F_NAME10, 8, 52, GxEPD_BLACK);
      textAt(fitEllipsis(gFwMsg, F_BOLD8, W - 16, b, sizeof(b)), F_BOLD8, 8, 74, GxEPD_BLACK);
      textAt("Please wait", F_BOLD8, 8, 112, GxEPD_BLACK);
      break;

    case FW_UPTODATE:
      textAt("Up to date", F_NAME11, 8, 54, GxEPD_BLACK);
      snprintf(b, sizeof(b), "Running %s", FW_VERSION);
      textAt(b, F_BOLD8, 8, 76, GxEPD_BLACK);
      drawPrompt("HOME = back", "RIGHT = check again");
      break;

    case FW_AVAILABLE: {
      // Composed into its own buffer: fitEllipsis copies source into scratch, so
      // passing the same array as both would have it read what it is writing.
      char head[64];
      snprintf(head, sizeof(head), "%s available", gFwLabel);
      textAt(fitEllipsis(head, F_NAME10, W - 16, b, sizeof(b)), F_NAME10, 8, 44, GxEPD_BLACK);
      // Notes where they fit, size where they don't — either way the wearer gets
      // one concrete fact before committing to a minute of radio.
      int y = 62;
      for (uint8_t i = 0; i < gFwNoteN && y <= 94; ++i, y += 15)
        textAt(fitEllipsis(gFwNotes[i], F_BOLD8, W - 22, b, sizeof(b)), F_BOLD8, 14, y, GxEPD_BLACK);
      if (!gFwNoteN) {
        snprintf(b, sizeof(b), "%u KB download", (unsigned)(gFwBytes / 1024));
        textAt(b, F_BOLD8, 8, 66, GxEPD_BLACK);
      }
      drawPrompt("HOME = later", "RIGHT = install");
      break;
    }

    case FW_INSTALLING: {
      textAt(fitEllipsis(gFwMsg, F_NAME10, W - 16, b, sizeof(b)), F_NAME10, 8, 46, GxEPD_BLACK);
      snprintf(b, sizeof(b), "%s  -  %u of %u KB", gFwVer,
               (unsigned)((uint64_t)gFwBytes * gFwPct / 100 / 1024),
               (unsigned)(gFwBytes / 1024));
      textAt(b, F_BOLD8, 8, 66, GxEPD_BLACK);

      const int barX = 8, barW = W - 16;
      display.drawRect(barX, 78, barW, 12, GxEPD_BLACK);
      int fill = (barW - 4) * gFwPct / 100;
      if (fill > 0) display.fillRect(barX + 2, 80, fill, 8, GxEPD_BLACK);

      // The one instruction that matters. Pulling the cable here does not brick
      // the badge — the old image is still the one it boots — but it does throw
      // the download away, and saying so is cheaper than explaining afterwards.
      textAt("Keep it plugged in", F_BOLD8, 8, 112, GxEPD_BLACK);
      break;
    }

    case FW_DONE:
      textAt("Installed", F_NAME11, 8, 54, GxEPD_BLACK);
      snprintf(b, sizeof(b), "Restarting into %s", gFwVer);
      textAt(b, F_BOLD8, 8, 76, GxEPD_BLACK);
      textAt("Do not unplug", F_BOLD8, 8, 112, GxEPD_BLACK);
      break;

    case FW_FAIL:
      textAt("Update failed", F_NAME10, 8, 46, GxEPD_BLACK);
      textAt(fitEllipsis(gFwMsg, F_BOLD8, W - 16, b, sizeof(b)), F_BOLD8, 8, 68, GxEPD_BLACK);
      // Worth saying outright: nothing was lost. The badge is running exactly
      // the firmware it was running before, because the boot partition is only
      // switched after the image has already verified.
      textAt("Still on the old version.", F_BOLD8, 8, 88, GxEPD_BLACK);
      drawPrompt("HOME = back", "RIGHT = retry");
      break;
  }
}

static const char* const ST_NAMES[]   = { "To do", "In progress", "In review", "Done" };
static const char* const PRIO_NAMES[] = { "Low", "Medium", "High" };

static void drawTask() {
  // gPipeSel indexes the FILTERED list built for this project, not gPipe.t.
  if (gPipeSel < 0 || gPipeSel >= gProjTaskN) { drawProject(); return; }
  const PipeTask& t = gPipe.t[gProjTasks[gPipeSel]];
  int W = display.width();

  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  char hd[24]; snprintf(hd, sizeof(hd), "%d of %d", gPipeSel + 1, gProjTaskN);
  textAt("TASK", F_HEAD, 8, 15, GxEPD_WHITE);
  textAt(hd, F_BOLD8, W - 8 - (int)textW(hd, F_BOLD8), 15, GxEPD_WHITE);

  drawWrapped(t.title, F_BODY, 8, 40, W - 16, 16, 3);

  display.drawFastHLine(8, 92, W - 16, GxEPD_BLACK);

  // Two strings share this baseline: project on the left, status on the right.
  // They used to be drawn independently, so a 24-character project name and a
  // wide status ("Fri 31  In Review  High") overlapped in the middle. Measure
  // the right one first, then clip the left against what is actually left over.
  char meta[64], db[16];
  snprintf(meta, sizeof(meta), "%s  %s  %s",
           dueLabel(t.due, db, sizeof(db)),
           ST_NAMES[t.status < 4 ? t.status : 0],
           PRIO_NAMES[t.prio < 3 ? t.prio : 1]);
  int mw = (int)textW(meta, F_BOLD8);
  textAt(meta, F_BOLD8, W - 8 - mw, 106, GxEPD_BLACK);

  char clip[40];
  int projMax = (W - 8 - mw - 8) - 8;
  if (projMax < 16) projMax = 16;
  textAt(fitEllipsis(t.project[0] ? t.project : "(no project)",
                     F_BOLD8, projMax, clip, sizeof(clip)),
         F_BOLD8, 8, 106, GxEPD_BLACK);
}

// ---- pairing (RFC 8628 device authorization grant) --------------------------
//  The badge has five buttons and no keyboard, so it cannot be handed a
//  password. Instead it shows a code plus a QR, and a phone that is already
//  signed in to the dashboard claims it.
enum PairPhase : uint8_t { PP_IDLE, PP_STARTING, PP_WAITING, PP_CLAIMED, PP_DONE, PP_FAIL };
static PairPhase gPairPhase = PP_IDLE;
static char gPairCode[16]  = "";
static char gPairUrl[80]   = "";
static char gPairWho[40]   = "";
static char gPairMsg[40]   = "";
static char gPairDevCode[64] = "";
static int  gPairInterval  = 5;

// The badge's own identity on the wire. Not a credential — it authenticates
// nothing; it only lets the claim page ask "is this the badge in your hand?".
static void badgeSerial(char* out, size_t n) {
  uint64_t mac = ESP.getEfuseMac();
  snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X",
           (uint8_t)(mac >> 40), (uint8_t)(mac >> 32), (uint8_t)(mac >> 24),
           (uint8_t)(mac >> 16), (uint8_t)(mac >> 8),  (uint8_t)mac);
}

static void drawPair() {
  int W = display.width();

  if (gPairPhase == PP_IDLE || gPairPhase == PP_FAIL) {
    display.fillRect(0, 0, W, 22, GxEPD_BLACK);
    textAt("PAIR BADGE", F_HEAD, 8, 15, GxEPD_WHITE);
    if (badgePaired() && gPairPhase == PP_IDLE) {
      textAt("Already paired to", F_BODY, 8, 44, GxEPD_BLACK);
      textAtFit(gCardName, F_NAME10, 8, 66, W - 16);
      drawPrompt("HOME = back", "RIGHT = pair again");
      return;
    }
    if (gPairMsg[0]) textAtFit(gPairMsg, F_BODY, 8, 44, W - 16);
    else             textAt("Links this badge to you.", F_BODY, 8, 44, GxEPD_BLACK);
    textAt("Scan the code with your", F_BOLD8, 8, 68, GxEPD_BLACK);
    textAt("phone, then tap Pair.", F_BOLD8, 8, 84, GxEPD_BLACK);
    drawPrompt("HOME = back", "RIGHT = start");
    return;
  }

  if (gPairPhase == PP_STARTING) {
    drawCentered("Connecting...", F_NAME11, 66);
    return;
  }

  if (gPairPhase == PP_CLAIMED) {
    // The second step, and the reason it exists: the code above is displayed on
    // a screen readable across a room, so a claim alone must not release the
    // token. Confirming here proves whoever accepted it is holding the badge.
    display.fillRect(0, 0, W, 22, GxEPD_BLACK);
    textAt("CONFIRM", F_HEAD, 8, 15, GxEPD_WHITE);
    textAt("Pair with", F_BODY, 8, 46, GxEPD_BLACK);
    textAtFit(gPairWho, F_NAME11, 8, 74, W - 16);
    drawPrompt("HOME = no", "RIGHT = yes");
    return;
  }

  if (gPairPhase == PP_DONE) {
    display.fillRect(0, 0, W, 22, GxEPD_BLACK);
    textAt("PAIRED", F_HEAD, 8, 15, GxEPD_WHITE);
    textAtFit(gCardName,  F_NAME11, 8, 52, W - 16);
    textAtFit(gCardTitle, F_BODY,   8, 76, W - 16);
    drawPrompt("HOME = done", nullptr);
    return;
  }

  // PP_WAITING: QR on the left, code and instructions on the right.
  int tx = drawQrAt(gPairUrl, 4);
  if (tx < 0) {
    // Payload too long to render at a scannable size — fall back to the code in
    // large type with the URL spelled out, rather than an unreadable QR.
    tx = 8;
    textAt("Go to", F_BOLD8, 8, 24, GxEPD_BLACK);
    textAtFit(gPairUrl, F_BOLD8, 8, 40, W - 16);
    textAt(gPairCode, F_BANNER, 8, 84, GxEPD_BLACK);
    drawPrompt("HOME = cancel", nullptr, 116);
    return;
  }
  textAt("1. Scan", F_BOLD8, tx, 24, GxEPD_BLACK);
  textAt("2. Tap Pair", F_BOLD8, tx, 40, GxEPD_BLACK);
  textAt(gPairCode, F_NAME10, tx, 68, GxEPD_BLACK);
  if (gPairMsg[0]) textAtFit(gPairMsg, F_BOLD8, tx, 92, W - 8 - tx);
  textAt("HOME = cancel", F_BOLD8, tx, 116, GxEPD_BLACK);
}

#ifdef BADGE_EDITION_GIFT
// ---- the story deck --------------------------------------------------------
// LEFT from the plaque, RIGHT to step through, HOME to come back. Five cards:
// why, who we are, who built it, what it is, and where to find us.
//
// Prose cards get five lines of F_BOLD8 on a 234 px column. That is roughly
// 125 characters, and the copy below is written to it — test/host/measure.py
// checks the literal one-liners, and the wrapped blocks were run through the
// same font tables before being committed. Overrunning five lines does not
// wrap onto a sixth: drawWrapped stops at maxLines and the tail is simply gone.
static const int GIFT_BODY_Y = 38, GIFT_BODY_DY = 15, GIFT_BODY_LINES = 5;
// Rows on the team and spec cards, and the hairline that separates the content
// from the prompt bar. Without that rule the fifth line of prose sits 13 px
// above "HOME = back" and the prompt reads as a sixth line of the sentence.
static const int GIFT_ROW_Y = 44, GIFT_ROW_DY = 18, GIFT_RULE_Y = 105;

// Five rows is what fits between the header band and the prompt. Adding a sixth
// name would silently drop it off the bottom, so the build stops here instead.
static_assert(GIFT_TEAM_N <= 5, "GIFT_TEAM: only five rows fit - add a second card");

static void giftHeader(const char* title) {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt(title, F_HEAD, 8, 15, GxEPD_WHITE);
  char n[12]; snprintf(n, sizeof(n), "%d / %d", gGiftCard + 1, GC_N);
  textAt(n, F_BOLD8, W - 8 - (int)textW(n, F_BOLD8), 15, GxEPD_WHITE);
}
static void giftBody(const char* s) {
  drawWrapped(s, F_BOLD8, 8, GIFT_BODY_Y, display.width() - 16,
              GIFT_BODY_DY, GIFT_BODY_LINES);
}
// Label left, value right, on one baseline. Used by both the team card and the
// spec card, which are the same shape: a short thing and a shorter thing.
//
// The fonts are a parameter because the two cards emphasise opposite columns.
// On the spec card the value is the answer ("ESP32-S3") and the label is just
// the question, so the value is bold. On the team card the NAME is the point,
// so it takes the bold face — which is also what makes it fit: "Austin
// Lawrence" is 160 px at F_BODY against a 155 px column and would have been
// ellipsised to "Austin Lawrenc...", and is 144 px at F_BOLD8.
static void giftRow(const char* label, const char* value, int y,
                    const GFXfont* lf = F_BODY, const GFXfont* vf = F_BOLD8) {
  int W = display.width();
  int vw = value ? (int)textW(value, vf) : 0;
  if (value) textAt(value, vf, W - 8 - vw, y, GxEPD_BLACK);
  int labelMax = W - 16 - (vw ? vw + 8 : 0);
  textAtFit(label, lf, 8, y, labelMax);
}

static void drawGift() {
  switch (gGiftCard) {
    case GC_WHY:
      giftHeader("WITH GRATITUDE");
      // Exactly five lines at F_BOLD8 on a 234 px column, with the last one
      // ending at 159 px. There is no sixth line: drawWrapped stops at maxLines
      // and drops the rest silently, so this copy has about three words of
      // headroom and not a sentence more. test/host/measure.py checks it.
      giftBody("To the Vice Chancellor of " GIFT_ORG_FULL
               " - with gratitude from all of us at Onetap Labs.");
      break;

    case GC_LABS:
      giftHeader("ONETAP LABS");
      giftBody("We build the whole thing ourselves: our own circuit boards, the "
               "firmware that runs on them, and the software behind it.");
      break;

    case GC_TEAM: {
      giftHeader("THE TEAM");
      // Both columns in F_BOLD8. The role was F_BODY, which is a 9pt face and so
      // WIDER than the 8pt bold — "Founder" at 81 px left "Austin Lawrence" a
      // 9 px gap and the two columns ran together. At F_BOLD8 the role is 71 px
      // and the gap is 19 px, which is the difference between a table and a
      // sentence.
      for (int i = 0; i < GIFT_TEAM_N; ++i)
        giftRow(GIFT_TEAM[i].name, GIFT_TEAM[i].role,
                GIFT_ROW_Y + i * GIFT_ROW_DY, F_BOLD8, F_BOLD8);
      break;
    }

    case GC_BADGE:
      giftHeader("THIS BADGE");
      giftRow("Brain",  "ESP32-S3",       GIFT_ROW_Y);
      giftRow("Screen", "2.13in e-paper", GIFT_ROW_Y + GIFT_ROW_DY);
      giftRow("Power",  "USB-C, LiPo",    GIFT_ROW_Y + GIFT_ROW_DY * 2);
      giftRow("Input",  "Five buttons",   GIFT_ROW_Y + GIFT_ROW_DY * 3);
      break;

    case GC_CONNECT: {
      // No header band: drawQrAt wants the full 122 px of height to render the
      // code at a scale a phone camera can actually resolve.
      //
      // "https://onetaplabs.com" is 22 bytes, so qrPickVersion returns 2 (cap
      // 32): 25 modules plus a 2-module quiet zone is 29, scaled x4 = 116 px,
      // and drawQrAt hands back tx = 4 + 116 + 10 = 130. That leaves a 112 px
      // column, which is why the URL is set over two lines rather than one —
      // "onetaplabs.com" is 137 px at F_BOLD8 and would run off the edge.
      int tx = drawQrAt("https://onetaplabs.com", 4);
      if (tx < 0) { drawCentered("onetaplabs.com", F_NAME11, 64); break; }
      textAt("Everything",  F_BOLD8, tx, 44, GxEPD_BLACK);
      textAt("we build",    F_BOLD8, tx, 62, GxEPD_BLACK);
      textAt("lives here.", F_BOLD8, tx, 80, GxEPD_BLACK);
      // The domain is deliberately NOT spelled out beside the code. It does not
      // fit on one line — "onetaplabs.com" is 137 px against a 112 px column —
      // and split over two it reads as two unrelated words rather than a URL.
      // The QR carries it; Tools > QR Code has it again as a Website payload.
      //
      // This card's way out sits in its own column too. The usual full-width
      // prompt bar would lie across the bottom of the code and its quiet zone,
      // which is enough to stop some scanners resolving it. 111 px at tx=130
      // ends at 241, inside the panel.
      textAt("HOME = back", F_BOLD8, tx, 112, GxEPD_BLACK);
      break;
    }
  }
  // RIGHT wraps from the last card back to the first (see keyGift), so "next"
  // is true on every card including this one — there is no last-card variant to
  // write. The QR card is the exception only because it draws its own hint.
  if (gGiftCard != GC_CONNECT) {
    display.drawFastHLine(8, GIFT_RULE_Y, display.width() - 16, GxEPD_BLACK);
    drawPrompt("HOME = back", "RIGHT = next", 118);
  }
}
#endif

// Home. One screen, deliberately: see NUM_PAGES.
#ifdef BADGE_EDITION_GIFT
static void drawPages() { drawGiftPlaque(); }
#else
static void drawPages() { drawIdCard(); }
#endif

// ===========================================================================
//  Navigation
// ===========================================================================
static void gotoState(State s) { gState = s; renderUI(); }   // state entry is always full
static void gotoPage(int p) {
  gPage = ((p % NUM_PAGES) + NUM_PAGES) % NUM_PAGES;
  if (gPage == 0) battRead();
  gotoState(ST_PAGES);
}
static void openMenu(MenuId id) { gMenuId = id; gotoState(ST_MENU); }
// Moving the selection: full is crisp but ~1.7 s; partial repaints only the rows
// band (~0.4 s). Toggleable so this can be judged on the hardware.
//
// One function, two row geometries — the menus use the shared list chrome, the
// project list has its own taller rows. Keeping the full-vs-partial decision in
// a single place stops the policy drifting between them; it governs a 1.78 s
// boost-converter refresh on the two screens people scroll most.
static void renderRowsMove(int16_t y, int16_t h) {
  if (gMenuFullRefresh) renderUI();
  else renderRegion(0, y, display.width(), h);
}
static void renderMenuMove() { renderRowsMove(LIST_Y0 - 16, LIST_ROWS * LIST_DY + 4); }
static void renderProjMove() { renderRowsMove(PROJ_Y0 - 6, PROJ_ROWS * PROJ_DY + 6); }
// Scroll `v` so that its current selection is inside the visible window.
// listMove does this as it moves; the task pager sets .sel directly and would
// otherwise leave the selection scrolled off the list it returns to.
static void listReveal(ListView& v, int rows = LIST_ROWS) {
  if (v.sel < v.top)             v.top = v.sel;
  if (v.sel >= v.top + rows)     v.top = (int8_t)(v.sel - rows + 1);
  if (v.top < 0)                 v.top = 0;
}
static void launchSelected() {
  int sel = gMenuView[gMenuId].sel;
  switch (gMenuId) {
    case MENU_ROOT:
#if defined(BADGE_EDITION_GIFT)
      if      (sel == 0) { gGiftCard = 0; gotoState(ST_GIFT); }
      else if (sel == 1) openMenu(MENU_GAMES);
      else if (sel == 2) openMenu(MENU_TOOLS);
      else if (sel == 3) gotoState(ST_SETTINGS);
      else               gotoPage(0);
#elif defined(BADGE_EDITION_LAB)
      switch (sel) {
        case ROOT_PIPELINE: gPipeView.sel = gPipeView.top = 0; gotoState(ST_PIPELINE); break;
        case ROOT_GAMES:    openMenu(MENU_GAMES); break;
        case ROOT_TOOLS:    openMenu(MENU_TOOLS); break;
        // Gated: the first Lab entry each boot lands on the authorized-use screen;
        // once acknowledged (gLabAck) it opens straight to the tool chooser.
        case ROOT_LAB:      if (!gLabAck) gotoState(ST_SEC_LEGAL); else openMenu(MENU_SEC); break;
        case ROOT_SETTINGS: gotoState(ST_SETTINGS); break;
        default:            gotoPage(0); break;
      }
#else
      if      (sel == 0) { gPipeView.sel = gPipeView.top = 0; gotoState(ST_PIPELINE); }
      else if (sel == 1) openMenu(MENU_GAMES);
      else if (sel == 2) openMenu(MENU_TOOLS);
      else if (sel == 3) gotoState(ST_SETTINGS);
      else               gotoPage(0);
#endif
      break;
    case MENU_GAMES:
      switch (sel) {
        case GM_2048:    g2048Reset();              gotoState(ST_2048);    break;
        case GM_SNAKE:   snkReset();                gotoState(ST_SNAKE);   break;
        case GM_TTT:     openMenu(MENU_TTT);                               break;
        case GM_LIFE:    lifeSeedPattern(lifeSeed); gotoState(ST_LIFE);    break;
        case GM_SIMON:   simonReset();              gotoState(ST_SIMON);   break;
        case GM_DICE:    gDie = (int)random(1, 7);  gotoState(ST_DICE);    break;
        case GM_HILO:    hiloReset();               gotoState(ST_HILO);    break;
        case GM_SOKOBAN: sokoReset();               gotoState(ST_SOKOBAN); break;
        case GM_PICROSS: picrossReset();            gotoState(ST_PICROSS); break;
        case GM_DUNGEON: dungeonReset();            gotoState(ST_DUNGEON); break;
        default:         openMenu(MENU_ROOT);                              break;
      }
      break;
    case MENU_TTT:
      if      (sel == 0) { tttReset();               gotoState(ST_TTT); }
      else if (sel == 1) { ttt2Reset();              gotoState(ST_TTT2); }
      else               openMenu(MENUS[MENU_TTT].parent);
      break;
    // Tools is a chooser now: five categories, each opening its own short list.
    case MENU_TOOLS:
      switch (sel) {
        case TL_CARD:    openMenu(MENU_CARD); break;
        case TL_TIME:    openMenu(MENU_TIME); break;
        // Music has no submenu of its own — it is a single screen, and a
        // category holding one item is an extra press that buys nothing.
        case TL_MUSIC:   gMusicView.sel = gMusicView.top = 0; gotoState(ST_MUSIC); break;
        case TL_NETWORK: openMenu(MENU_NET); break;
        case TL_SYSTEM:  openMenu(MENU_SYS); break;
        default:         openMenu(MENUS[MENU_TOOLS].parent); break;
      }
      break;

    case MENU_CARD:
      switch (sel) {
        case CR_BANNER: gotoState(ST_BANNER); break;
        case CR_AUTH:   gotoState(ST_AUTH);   break;
        case CR_QR:     gotoState(ST_QR);     break;
        default:        openMenu(MENUS[MENU_CARD].parent); break;
      }
      break;

    case MENU_TIME:
      switch (sel) {
        case TR_CLOCK:     gotoState(ST_CLOCK); break;
        case TR_STOPWATCH: swReset(); gotoState(ST_STOPWATCH); break;
        case TR_TIMER:     tmReset(); gotoState(ST_TIMER);     break;
        default:           openMenu(MENUS[MENU_TIME].parent); break;
      }
      break;

    case MENU_NET:
      switch (sel) {
        case NR_SETUP: gotoState(ST_SETUP); break;
        case NR_OTA:   gNetMsg[0] = 0; gotoState(ST_NET); break;
#ifndef BADGE_EDITION_GIFT
        case NR_PAIR:  gPairPhase = PP_IDLE; gPairMsg[0] = 0; gotoState(ST_PAIR); break;
        case NR_FWUP:  gFwPhase = FW_IDLE; gFwMsg[0] = 0; gotoState(ST_FWUP); break;
#endif
        default:       openMenu(MENUS[MENU_NET].parent); break;
      }
      break;

    case MENU_SYS:
      switch (sel) {
        case SR_SYSINFO: battRead(); gSysPage = 0; gotoState(ST_SYSINFO); break;
        case SR_HWINFO:  gHwView.sel = gHwView.top = 0; gotoState(ST_HWINFO); break;
        case SR_BATTADV: battRead(); gotoState(ST_BATTADV); break;
        case SR_I2C:     i2cScan(); gI2cView.sel = gI2cView.top = 0; gotoState(ST_I2C); break;
        default:         openMenu(MENUS[MENU_SYS].parent); break;
      }
      break;

#ifdef BADGE_EDITION_LAB
    case MENU_SEC:
      // Each row opens a single placeholder screen for now; later phases split the
      // richer subsystems (WiFi, NFC) into their own submenus following this same
      // pattern. gLabAck is already true here — the legal gate is passed before the
      // menu is ever reachable.
      switch (sel) {
        case SC_WIFI:   openMenu(MENU_SEC_WIFI);  break;   // Scan / Monitor submenu
        case SC_BLE:    enterSecBle();            break;
        case SC_SUBGHZ: gotoState(ST_SEC_SUBGHZ); break;
        case SC_USB:    enterSecUsb();            break;
        case SC_NFC:    enterSecNfc();            break;
        default:        openMenu(MENUS[MENU_SEC].parent); break;
      }
      break;
    case MENU_SEC_WIFI:
      switch (sel) {
        case SW_SCAN: enterSecWifi();  break;   // Phase 2 passive AP sweep
        case SW_MON:  enterSecSniff(); break;   // Phase 5 promiscuous monitor
        default:      openMenu(MENUS[MENU_SEC_WIFI].parent); break;
      }
      break;
#endif

    default: break;
  }
}

// ===========================================================================
//  Per-screen key handlers   (idx: B_HOME/B_LEFT/B_RIGHT/B_UP/B_DOWN)
// ===========================================================================
// Home. Only two keys do anything, and that is the design: a badge you glance at
// should not have four screens hiding behind an arrow you pressed by accident.
//   LEFT  -> pipeline      (long LEFT syncs, handled globally in onButton)
//   DOWN  -> menu
//   RIGHT -> nothing. RIGHT means "select", and there is nothing here to select.
//   UP    -> nothing.
//   HOME  -> already home; a repaint is the honest response to "take me home".
static void keyPages(int idx, bool) {
  if      (idx == B_HOME)  gotoPage(0);
#ifdef BADGE_EDITION_GIFT
  // Same button, same meaning — "the one thing behind this screen". On the gift
  // that is the story rather than the work.
  else if (idx == B_LEFT)  { gGiftCard = GC_WHY; gotoState(ST_GIFT); }
#else
  else if (idx == B_LEFT)  { gPipeView.sel = gPipeView.top = 0; gotoState(ST_PIPELINE); }
#endif
  else if (idx == B_DOWN)  openMenu();
}
#ifdef BADGE_EDITION_GIFT
// RIGHT steps forward and wraps, LEFT steps back — the same pair that moves
// through the QR payloads, so it is the one navigation idiom on the badge that
// is already learned. HOME leaves, as it does everywhere.
static void keyGift(int idx, bool) {
  if      (idx == B_HOME)  gotoPage(0);
  else if (idx == B_RIGHT) { gGiftCard = (gGiftCard + 1) % GC_N;          renderUI(); }
  else if (idx == B_LEFT)  { gGiftCard = (gGiftCard + GC_N - 1) % GC_N;   renderUI(); }
}
#endif
// Badge Front / Auth Mark: no controls of their own, so every key steps back to
// where you came from. Reached only from Tools.
static void keyCardFace(int idx, bool) {
  if (idx == B_HOME || idx == B_LEFT || idx == B_RIGHT) openMenu(MENU_CARD);
}
static void keyMenu(int idx, bool) {
  ListView& v = gMenuView[gMenuId];
  if      (idx == B_UP)    { listMove(v, -1); renderMenuMove(); }
  else if (idx == B_DOWN)  { listMove(v, +1); renderMenuMove(); }
  else if (idx == B_RIGHT) launchSelected();
  // LEFT/HOME step back up one level; from the root that means out to the card.
  else if (idx == B_LEFT || idx == B_HOME) {
    if (gMenuId == MENU_ROOT) gotoPage(0);
    else                      openMenu(MENU_ROOT);
  }
}
static void keySettings(int idx, bool) {
  const SettingDef& s = SETTINGS[gSettingsView.sel];
  if (idx == B_UP)        { listMove(gSettingsView, -1); renderMenuMove(); return; }
  if (idx == B_DOWN)      { listMove(gSettingsView, +1); renderMenuMove(); return; }
  if (idx == B_HOME || (idx == B_LEFT && s.kind == SK_ACTION)) {
    settingsSave(); openMenu(MENU_ROOT); return;            // commit once, on exit
  }
  if (idx == B_RIGHT && s.kind == SK_ACTION) { settingsSave(); openMenu(MENU_ROOT); return; }
  if (!s.value) return;
  int delta = (idx == B_RIGHT) ? +1 : (idx == B_LEFT) ? -1 : 0;
  if (!delta) return;
  if (s.kind == SK_INT) {                // numeric: step and CLAMP (wrapping a tz is nonsense)
    int nv = *s.value + delta * s.step;
    *s.value = (int16_t)constrain(nv, (int)s.lo, (int)s.hi);
  } else {                               // bool/enum: wrap
    int span = s.hi - s.lo + 1;
    *s.value = (int16_t)(s.lo + (((*s.value - s.lo) + delta) % span + span) % span);
  }
  settingsApply();                       // live preview (sound/sleep/refresh) before saving
  renderMenuMove();
}
static void keyTTT(int idx, bool) {
  if (tttWinner) {
    if (idx == B_HOME) { openMenu(MENU_GAMES); }
    else { tttReset(); renderGame(); }
    return;
  }
  if (idx == B_HOME) { tttPlace(); renderGame(); }
  else if (idx == B_LEFT)  { tttCur = (tttCur % 3 == 0) ? tttCur + 2 : tttCur - 1; renderGame(); }
  else if (idx == B_RIGHT) { tttCur = (tttCur % 3 == 2) ? tttCur - 2 : tttCur + 1; renderGame(); }
  else if (idx == B_UP)    { tttCur = (tttCur - 3 + 9) % 9; renderGame(); }
  else if (idx == B_DOWN)  { tttCur = (tttCur + 3) % 9; renderGame(); }
}
static void keyDice(int idx, bool) {
  if (idx == B_HOME) openMenu();
  else { gDie = (int)random(1, 7); renderGame(); gameTone(2730, 40); }
}
static void keyHiLo(int idx, bool) {
  if      (idx == B_HOME)  openMenu();
  else if (idx == B_UP)    { hiloGuess(true);  renderGame(); }
  else if (idx == B_DOWN)  { hiloGuess(false); renderGame(); }
  else if (idx == B_RIGHT || idx == B_LEFT) { if (hiloOver) { hiloReset(); renderGame(); } }
}
static void keyQr(int idx, bool) {
  if      (idx == B_HOME)  openMenu(MENU_CARD);
  else if (idx == B_RIGHT) { gQrSel = (gQrSel + 1) % QR_N;         renderUI(); }
  else if (idx == B_LEFT)  { gQrSel = (gQrSel + QR_N - 1) % QR_N;  renderUI(); }
}
static void keyI2c(int idx, bool) {
  if      (idx == B_HOME)  openMenu(MENU_SYS);
  else if (idx == B_RIGHT) { i2cScan(); gI2cView.sel = gI2cView.top = 0; renderUI(); }
  else if (idx == B_UP)    { if (gI2cN) { listMove(gI2cView, -1); renderMenuMove(); } }
  else if (idx == B_DOWN)  { if (gI2cN) { listMove(gI2cView, +1); renderMenuMove(); } }
}
// RIGHT plays the highlighted tune. No repaint around it: the panel already
// shows this list, tunePlay() blocks, and refreshing mid-tune would put the
// boost converter and the buzzer on the rail together — the one combination
// toneBlocking() exists to avoid.
static void keyMusic(int idx, bool) {
  if      (idx == B_HOME)  openMenu(MENU_TOOLS);
  else if (idx == B_RIGHT) tunePlay(TUNES[constrain((int)gMusicView.sel, 0, TUNES_N - 1)]);
  else if (idx == B_UP)    { listMove(gMusicView, -1); renderMenuMove(); }
  else if (idx == B_DOWN)  { listMove(gMusicView, +1); renderMenuMove(); }
}
static void keyHwInfo(int idx, bool) {
  if      (idx == B_HOME)  openMenu(MENU_SYS);
  else if (idx == B_UP)    { listMove(gHwView, -1); renderMenuMove(); }
  else if (idx == B_DOWN)  { listMove(gHwView, +1); renderMenuMove(); }
  else if (idx == B_RIGHT) {
    if (gHwView.sel == HW_BACK) openMenu(MENU_SYS);
    else                        renderUI();          // re-sample the live counters
  } else if (idx == B_LEFT) openMenu(MENU_SYS);
}
static void keyBattAdv(int idx, bool) {
  if (idx == B_HOME) openMenu(MENU_SYS);
  else               { battRead(); renderUI(); }      // any other key = refresh
}
static void keySysInfo(int idx, bool) {
  if      (idx == B_HOME)  openMenu(MENU_SYS);
  else if (idx == B_RIGHT) { gSysPage = (gSysPage + 1) % SYS_PAGES; renderUI(); }
  else if (idx == B_LEFT)  { gSysPage = (gSysPage + SYS_PAGES - 1) % SYS_PAGES; renderUI(); }
  else                     { battRead(); renderUI(); }              // UP/DOWN = refresh
}

static void flushButtons();     // fwd: defined near loop(), used by the blocking animations

static void key2048(int idx, bool) {
  if (idx == B_HOME) { openMenu(MENU_GAMES); return; }
  if (g2048Over) { if (idx == B_RIGHT) { g2048Reset(); renderGame(); } return; }
  int dir = (idx == B_LEFT) ? 0 : (idx == B_RIGHT) ? 1 : (idx == B_UP) ? 2 : 3;
  uint32_t before = g2048Score;
  if (!g2048Do(dir)) return;                       // illegal: leave the screen alone
  renderGame();
  if (g2048Score != before) gameTone(2800, 35);    // tone AFTER the refresh, never during
  if (g2048Over) alarmTone(1);
}
static void keyTicTacToe(int idx, bool) {
  if (ttt2Winner != 0) {
    if (idx == B_HOME) { openMenu(MENU_GAMES); return; }
    else { ttt2Reset(); renderGame(); return; }
  }

  if (idx == B_UP)    ttt2Cursor = (ttt2Cursor - 3 + 9) % 9;
  if (idx == B_DOWN)  ttt2Cursor = (ttt2Cursor + 3) % 9;
  if (idx == B_LEFT)  ttt2Cursor = (ttt2Cursor % 3 == 0) ? ttt2Cursor + 2 : ttt2Cursor - 1;
  if (idx == B_RIGHT) ttt2Cursor = (ttt2Cursor % 3 == 2) ? ttt2Cursor - 2 : ttt2Cursor + 1;

  if (idx == B_HOME) {
    if (ttt2Board[ttt2Cursor] == 0) {
      ttt2Board[ttt2Cursor] = ttt2Turn;
      if (checkTicTacToeWin(ttt2Turn)) ttt2Winner = ttt2Turn;
      else {
        bool full = true;
        for (int i=0; i<9; i++) if (ttt2Board[i] == 0) full = false;
        if (full) ttt2Winner = 3;
      }
      if (ttt2Winner == 0) ttt2Turn = (ttt2Turn == 1) ? 2 : 1;
    }
  }
  renderGame();
}
static void keySnake(int idx, bool) {
  if (idx == B_HOME) { openMenu(MENU_GAMES); return; }
  if (snkDead) { if (idx == B_RIGHT) { snkReset(); renderGame(); } return; }
  int d = (idx == B_RIGHT) ? 0 : (idx == B_DOWN) ? 1 : (idx == B_LEFT) ? 2 : 3;
  snkTurn(d);
  renderGame();
}
// Blocking autoplay — must poll for its own abort key, since loop() isn't running.
static void lifeRun(int gens) {
  for (int i = 0; i < gens; ++i) {
    lifeStep();
    renderGame();
    bool abort = false;
    for (int b = 0; b < BUTTON_COUNT; ++b) if (digitalRead(BUTTON_PINS[b]) == LOW) abort = true;
    if (abort) break;
  }
  flushButtons();
}
static void keyLife(int idx, bool) {
  if      (idx == B_HOME)  openMenu(MENU_GAMES);
  else if (idx == B_RIGHT) { lifeStep(); renderGame(); }
  else if (idx == B_UP)    { lifeSeed = (lifeSeed + 1) % 3; lifeSeedPattern(lifeSeed); renderGame(); }
  else if (idx == B_LEFT)  { lifeClear(); renderGame(); }
  else if (idx == B_DOWN)  lifeRun(LIFEGEN_N[constrain((int)sLifeGens, 0, 3)]);
}
// Plays the sequence back. Only re-renders an "off" frame when the next pad repeats
// the current one — otherwise the next pad's frame clears the old highlight anyway,
// which halves the refreshes on a slow panel.
static void simonPlayback() {
  simonShowing = true;
  for (int i = 0; i < simonLen; ++i) {
    simonFlash = simonSeq[i];
    renderGame();
    gameTone(SIMON_TONE[simonSeq[i]], 180);
    if (i + 1 < simonLen && simonSeq[i + 1] == simonSeq[i]) {
      simonFlash = -1; renderGame(); delay(90);
    }
    bool abort = false;                            // any press skips the rest
    for (int b = 0; b < BUTTON_COUNT; ++b) if (digitalRead(BUTTON_PINS[b]) == LOW) abort = true;
    if (abort) break;
  }
  simonFlash = -1; simonShowing = false; simonPos = 0;
  renderGame();
  flushButtons();                                  // drop presses made during playback
}
static void simonNextRound() {
  if (simonLen < (int)sizeof(simonSeq)) simonSeq[simonLen++] = (uint8_t)random(0, 4);
  simonPlayback();
}
static void simonInput(int pad) {
  if (simonOver)        { simonReset(); simonNextRound(); return; }
  if (simonLen == 0)    { simonNextRound(); return; }
  if (simonShowing)     return;
  gameTone(SIMON_TONE[pad], 110);
  if (simonSeq[simonPos] != pad) {                 // wrong pad
    simonOver = true; renderGame(); alarmTone(1); return;
  }
  if (++simonPos >= simonLen) {                    // round cleared
    if (simonLen > simonBest) { simonBest = simonLen; scoreSave("hs_simon", simonBest); }
    delay(250);
    simonNextRound();
  } else renderGame();
}
static void keySimon(int idx, bool) {
  if (idx == B_HOME) { openMenu(MENU_GAMES); return; }
  int pad = (idx == B_UP) ? 0 : (idx == B_LEFT) ? 1 : (idx == B_RIGHT) ? 2 : 3;
  simonInput(pad);
}

// OTA is deliberately user-initiated and time-boxed, never a background service:
// a light-sleeping badge is unreachable on the network anyway, so a "always
// listening" OTA would just be a battery leak that never works.
static void otaArm() {
  if (!gRadioUp || gOtaArmed) return;
  ArduinoOTA.setHostname(OTA_HOST);
  if (strlen(OTA_PASS)) ArduinoOTA.setPassword(OTA_PASS);
  // renderGame(), not renderUI(): every one of these fires with the radio up and
  // an upload in flight, which is exactly when a 1.78 s full refresh cannot be
  // afforded. The whole-screen partial costs ~0.46 s, and fullRefreshNeeded()
  // holds the periodic de-ghost back until the transfer is over.
  ArduinoOTA.onStart([]() { gOtaPct = 0; renderGame(); });
  ArduinoOTA.onProgress([](unsigned int c, unsigned int t) {
    int p = t ? (int)((uint64_t)c * 100 / t) : 0;
    if (p != gOtaPct && p % 10 == 0) { gOtaPct = p; renderGame(); }   // repaint per 10%
    else gOtaPct = p;
  });
  ArduinoOTA.onEnd([]() { gOtaPct = 100; renderGame(); });
  ArduinoOTA.onError([](ota_error_t) { gOtaPct = -1; snprintf(gNetMsg, sizeof(gNetMsg), "OTA failed"); renderGame(); });
  ArduinoOTA.begin();
  gOtaArmed = true;
  snprintf(gNetMsg, sizeof(gNetMsg), "%s : %s", OTA_HOST, WiFi.localIP().toString().c_str());
}
static void keyClock(int idx, bool) {
  if      (idx == B_HOME)  openMenu(MENU_TIME);
  else if (idx == B_LEFT)  { sH24 = !sH24; settingsSave(); renderUI(); }
  else if (idx == B_UP || idx == B_RIGHT) {          // sync: radio up, sync, radio down
    TimeQuality oldQ = gTimeQ;
    gTimeQ = TQ_SYNCING;
    renderUI();                                     // paint BEFORE associating, never during
    if (radioBegin()) {
      if (!ntpSync()) gTimeQ = oldQ;
      radioEnd();
    } else {
      gTimeQ = oldQ;
    }
    renderUI();
  }
}
static void keySetup(int idx, bool) {
  if (idx == B_HOME) { portalEnd(); openMenu(MENU_NET); return; }
  if (!gPortalUp && idx == B_RIGHT) {
    // Order matters, and it used to be wrong. This was:
    //     renderUI(); portalBegin(); renderUI();
    // The first refresh repainted the identical pre-flight screen — gPortalUp
    // was still false, so drawSetup drew exactly what was already on the glass —
    // burning 1.78 s of boost-converter current for no visual change, right
    // before the radio came up. The second then ran a full refresh ON TOP of a
    // live AP and a full-channel scan. That overlap browned the board out.
    //
    // Now: decide, paint the finished portal screen with the radio still off,
    // and only then transmit. One refresh instead of two, and no overlap at all.
    if (!portalPrepare()) { renderUI(); return; }   // low battery: show why
    gPortalUp = true;                               // so drawSetup paints the QR view
    renderUI();                                     // panel is idle when this runs
    portalStartRadio();                             // ...and idle when this does
  }
}
static void keyNet(int idx, bool) {
  if (gOtaPct >= 0) return;                         // ignore keys mid-update
  if (idx == B_HOME) { if (gRadioUp) radioEnd(); openMenu(MENU_NET); return; }
  if (!radioConfigured()) {                         // only useful action here
    if (idx == B_DOWN) gotoState(ST_SETUP);
    return;
  }
  if (idx == B_DOWN && !gRadioUp) { gotoState(ST_SETUP); return; }   // re-run setup
  if (idx == B_RIGHT) {
    if (gRadioUp) { radioEnd(); renderUI(); }
    else { snprintf(gNetMsg, sizeof(gNetMsg), "Connecting..."); renderUI();
           radioBegin(); renderUI(); }
  // Both of these repaint with the radio still associated, so they take the
  // partial. The RIGHT branch above keeps renderUI(): it either just dropped the
  // radio, or is about to bring it up and wants a clean base first.
  } else if (idx == B_UP)   { if (gRadioUp) { ntpSync(); renderGame(); } }
  else if   (idx == B_LEFT) { if (gRadioUp) { otaArm();  renderGame(); } }  // CLI/espota path
}

// ---- pipeline ---------------------------------------------------------------
// Does the screen we're on actually display anything a sync would change?
static bool syncScreenVisible() {
  return gState == ST_PIPELINE || gState == ST_TASK ||
         (gState == ST_PAGES && gPage == 3);
}

// interactive=true when a button asked for this, so the user gets a "Syncing..."
// acknowledgement. The auto-sync paths pass false: a boot-time sync would
// otherwise spend 1.7 s and a refresh cycle repainting the ID card with an
// invisible status message, on a rail that browns out on refreshes.
//
// Paint first, associate second — same discipline as keyClock. Never refresh the
// panel while the radio is coming up; they share that rail.
static void doSyncUi(bool interactive = true) {
  if (gSyncBusy) return;
  gSyncBusy = true;

  // An interactive sync takes over the screen; an automatic one (boot, charger)
  // must not, because it can fire while the badge sits face-up on a desk showing
  // the ID card, and hijacking that to report background work nobody asked for
  // would be worse than staying silent.
  const State prevState = gState;
  const bool  takeOver  = interactive;
  if (takeOver) {
    gSyncStepN = 0; gSyncFailed = false;
    gSyncStepLbl[0] = gSyncStepDet[0] = 0;
    // Seeded with exactly what badgeSync's first syncStep will set, so the one
    // full refresh below already shows the real first step. badgeSync's call
    // then dedups to a no-op instead of costing a second frame.
    syncStep(1, "Joining Wi-Fi", gWifiSsid);
    gState = ST_SYNC;
    renderUI();                    // one full refresh to establish a clean base
  }

  // Snapshot what's on the card, so an identity change can force a repaint even
  // from a screen that doesn't show sync status.
  char wasName[sizeof(gCardName)], wasTitle[sizeof(gCardTitle)], wasId[sizeof(gCardId)];
  strlcpy(wasName,  gCardName,  sizeof(wasName));
  strlcpy(wasTitle, gCardTitle, sizeof(wasTitle));
  strlcpy(wasId,    gCardId,    sizeof(wasId));

  gLastSync = badgeSync();
  syncMsgFor(gLastSync);
  if (gLastSync == SY_OK) syncBackoffClear(); else syncBackoff();
  gSyncBusy = false;
  gLastActivity = millis();     // a 10 s sync must not count as idle time

  bool identityChanged = strcmp(wasName, gCardName) || strcmp(wasTitle, gCardTitle) ||
                         strcmp(wasId, gCardId);

  // Where to hand the screen back to.
  //
  // Normally that is wherever we came from — but a successful sync replaces the
  // entire cache and resets gProjSel to 0, which leaves ST_PROJECT and ST_TASK
  // describing a filtered list built from the PREVIOUS sync's rows. Redrawing
  // them would show the old project's task titles under the new project's name.
  // Step back out to the project list instead: it is the level that is still
  // meaningful after the data underneath changed.
  State back = prevState;
  if (gLastSync == SY_OK && (prevState == ST_PROJECT || prevState == ST_TASK))
    back = ST_PIPELINE;

  if (takeOver) {
    // Final frame: say what happened, hold it long enough to read, then hand the
    // screen back. gSyncMsg already carries the outcome in the same words the
    // Pipeline header uses, so the two never disagree.
    gSyncFailed = (gLastSync != SY_OK);
    if (gLastSync == SY_OK) {
      char det[44];
      snprintf(det, sizeof(det), "%u of %u tasks", (unsigned)gPipe.n, (unsigned)gPipe.total);
      syncStep(SYNC_STEPS, "Synced", det);
    } else {
      syncStep(SYNC_STEPS, "Sync failed", gSyncMsg);
    }
    // A failure is worth reading twice; a success only needs acknowledging.
    delay(gSyncFailed ? 2600 : 1200);
    gState = back;
    renderUI();
    gLastActivity = millis();   // the hold above is not idle time either
    return;
  }

  // Background sync: gState was never taken over, so it still equals prevState.
  if (gState != back) { gState = back; renderUI(); return; }
  if (syncScreenVisible() || (identityChanged && gState == ST_PAGES && gPage == 0)) {
    renderUI();
  }
}

// Level 1 of the drill-down: projects. HOME steps back to the home card, which
// is one level up whichever way you got here. Sync is long-LEFT and is handled
// globally in onButton(), so nothing here binds it — a short press that fired a
// 15-second radio session was the old behaviour and it was too easy to trigger.
static void keyPipeline(int idx, bool) {
  if      (idx == B_HOME)  gotoPage(0);
  else if (idx == B_UP)    { if (gPipe.np) { listMove(gPipeView, -1, PROJ_ROWS); renderProjMove(); } }
  else if (idx == B_DOWN)  { if (gPipe.np) { listMove(gPipeView, +1, PROJ_ROWS); renderProjMove(); } }
  else if (idx == B_RIGHT) {
    if (gPipe.np) { gProjSel = gPipeView.sel; projTasksBuild(); gotoState(ST_PROJECT); }
  }
}

// Level 2: one project's tasks.
static void keyProject(int idx, bool) {
  if      (idx == B_HOME || idx == B_LEFT) gotoState(ST_PIPELINE);
  else if (idx == B_UP)    { if (gProjTaskN) { listMove(gProjView, -1); renderMenuMove(); } }
  else if (idx == B_DOWN)  { if (gProjTaskN) { listMove(gProjView, +1); renderMenuMove(); } }
  else if (idx == B_RIGHT) { if (gProjTaskN) { gPipeSel = gProjView.sel; gotoState(ST_TASK); } }
}

// Level 3: one task. gPipeSel indexes gProjTasks, not gPipe.t — drawTask maps
// through, so the detail screen follows the filtered list you were reading.
static void keyTask(int idx, bool) {
  if      (idx == B_HOME || idx == B_LEFT) gotoState(ST_PROJECT);
  // UP/DOWN page through the project's tasks without going back to the list,
  // which is the natural thing to do once you are reading them.
  // renderGame(), matching every other whole-screen navigation in the firmware.
  // Paging through a project's tasks is the same shape as the sync and game
  // screens, and it was the only one paying for a full refresh per keypress.
  else if (idx == B_UP)   { if (gPipeSel > 0)              { gPipeSel--; gProjView.sel = (int8_t)gPipeSel; listReveal(gProjView); renderGame(); } }
  else if (idx == B_DOWN) { if (gPipeSel + 1 < gProjTaskN) { gPipeSel++; gProjView.sel = (int8_t)gPipeSel; listReveal(gProjView); renderGame(); } }
}

// ---- pairing ----------------------------------------------------------------
static void flushButtons();   // fwd: defined near loop()

// Blocking poll with an abort scan, modelled on simonPlayback()/lifeRun():
// loop() is not running while this executes, so it has to read the buttons
// itself. Repaints only on a phase change — repainting per poll would burn
// 1.7 s of e-paper every few seconds for no new information.
static bool pairAbortPressed() {
  for (int i = 0; i < BUTTON_COUNT; ++i) {
    if (digitalRead(BUTTON_PINS[i]) == LOW) return true;
  }
  return false;
}

static void pairStart() {
  gPairPhase = PP_STARTING;
  gPairMsg[0] = 0;
  renderUI();

  battRead();
  if (!radioConfigured()) {
    snprintf(gPairMsg, sizeof(gPairMsg), "No network saved");
    gPairPhase = PP_FAIL; renderUI(); return;
  }
  if (!radioAllowed()) {
    snprintf(gPairMsg, sizeof(gPairMsg), "Low battery - plug in");
    gPairPhase = PP_FAIL; renderUI(); return;
  }
  if (!radioBegin(15000, /*withWeb=*/ false)) {
    snprintf(gPairMsg, sizeof(gPairMsg), "Can't reach network");
    gPairPhase = PP_FAIL; renderUI(); return;
  }
  if (!tlsClockOk()) {
    radioEnd();
    snprintf(gPairMsg, sizeof(gPairMsg), "Clock not set");
    gPairPhase = PP_FAIL; renderUI(); return;
  }

  char serial[24]; badgeSerial(serial, sizeof(serial));
  char body[160];
  snprintf(body, sizeof(body), "v=1\nserial=%s\nmodel=onetap-badge-r1\nfw=%s\n",
           serial, FW_VERSION);

  LOGT("[pair]", "start: serial=%s origin=%s", serial, BADGE_API_ORIGIN);
  int code = httpPostText("/api/badge/pair/start", body, gSyncBuf, sizeof(gSyncBuf));
  if (code != 200) {
    radioEnd();
    // A negative code is transport, not the server. Reporting "Server error" for
    // a TLS or DNS failure is worse than useless — it points at the one part of
    // the system that never saw the request.
    if (code == 429)     snprintf(gPairMsg, sizeof(gPairMsg), "Too many tries - wait");
    else if (code < 0)   snprintf(gPairMsg, sizeof(gPairMsg), "Can't reach server (%d)", code);
    // A 3xx is not the server failing, it is the wrong server answering — most
    // often a protected preview deployment bouncing us to an SSO login.
    else if (code >= 300 && code < 400)
                         snprintf(gPairMsg, sizeof(gPairMsg), "Wrong host - redirected (%d)", code);
    else                 snprintf(gPairMsg, sizeof(gPairMsg), "Server error %d", code);
    LOGT("[pair]", "start FAILED: %s", gPairMsg);
    gPairPhase = PP_FAIL; renderUI(); return;
  }

  gPairCode[0] = gPairUrl[0] = gPairDevCode[0] = 0;
  char* save = nullptr;
  for (char* line = strtok_r(gSyncBuf, "\n", &save); line; line = strtok_r(nullptr, "\n", &save)) {
    if (line[1] != ' ') continue;
    switch (line[0]) {
      case 'C': strlcpy(gPairCode,    line + 2, sizeof(gPairCode));    break;
      case 'D': strlcpy(gPairDevCode, line + 2, sizeof(gPairDevCode)); break;
      case 'L': strlcpy(gPairUrl,     line + 2, sizeof(gPairUrl));     break;
      case 'P': gPairInterval = (int)strtol(line + 2, nullptr, 10);    break;
      default:  break;
    }
  }
  if (!gPairCode[0] || !gPairDevCode[0]) {
    radioEnd();
    LOGT("[pair]", "start: 200 but no C/D lines - not our protocol. Is the origin");
    LOGT("[pair]", "  serving an HTML error or a login redirect instead of text?");
    snprintf(gPairMsg, sizeof(gPairMsg), "Bad response");
    gPairPhase = PP_FAIL; renderUI(); return;
  }
  if (gPairInterval < 3) gPairInterval = 3;
  LOGT("[pair]", "code=%s poll=%ds url=%s (%u chars)",
       gPairCode, gPairInterval, gPairUrl, (unsigned)strlen(gPairUrl));
  if (strlen(gPairUrl) > 78)
    LOGT("[pair]", "  NOTE: >78 chars, so the QR drops to v5 @ scale 2 (0.39mm"
                   " modules). Type the code instead of scanning.");

  gPairPhase = PP_WAITING;
  renderUI();                      // the radio stays up for the poll loop below
}

// Returns when the phase changes or the user aborts. The radio is already up.
static void pairPollLoop() {
  char body[96];
  snprintf(body, sizeof(body), "v=1\ndevice_code=%s\n", gPairDevCode);
  uint32_t deadline = millis() + 10UL * 60UL * 1000UL;   // matches the server TTL

  while (gPairPhase == PP_WAITING && millis() < deadline) {
    // Sleep in short slices so an abort press is noticed promptly rather than
    // one poll interval later.
    for (int i = 0; i < gPairInterval * 10; ++i) {
      if (pairAbortPressed()) {
        radioEnd(); flushButtons();
        gPairPhase = PP_IDLE; gPairMsg[0] = 0;
        return;
      }
      delay(100);
    }
    int code = httpPostText("/api/badge/pair/poll", body, gSyncBuf, sizeof(gSyncBuf));
    if (code == 410) {                       // expired / unknown / already spent
      radioEnd();
      LOGT("[pair]", "poll: 410 - code expired or already spent");
      snprintf(gPairMsg, sizeof(gPairMsg), "Code expired - try again");
      gPairPhase = PP_FAIL;
      return;
    }
    if (code != 200) {                       // transient: keep waiting
      LOGT("[pair]", "poll: code=%d, ignoring and retrying in %ds", code, gPairInterval);
      continue;
    }
    if (strstr(gSyncBuf, "\nA ")) {
      const char* a = strstr(gSyncBuf, "\nA ") + 3;
      const char* nl = strchr(a, '\n');
      size_t len = nl ? (size_t)(nl - a) : strlen(a);
      if (len >= sizeof(gPairWho)) len = sizeof(gPairWho) - 1;
      memcpy(gPairWho, a, len); gPairWho[len] = 0;
      LOGT("[pair]", "CLAIMED by \"%s\" - waiting for RIGHT on the badge", gPairWho);
      gPairPhase = PP_CLAIMED;
      return;                                // radio stays up for the confirm
    }
    LOGT("[pair]", "poll: still pending");
  }
  if (gPairPhase == PP_WAITING) {            // timed out
    radioEnd();
    LOGT("[pair]", "timed out after 10 min with no claim");
    snprintf(gPairMsg, sizeof(gPairMsg), "Timed out - try again");
    gPairPhase = PP_FAIL;
  }
}

static void pairConfirm() {
  // The radio may have been torn down under us. pairPollLoop can sit in
  // PP_CLAIMED for a while waiting for someone to press RIGHT, and once we're
  // back in loop() serviceRadio() enforces the 5-minute station cap — which is
  // the correct behaviour for a forgotten radio and exactly wrong here.
  if (!gRadioUp) {
    LOGT("[pair]", "confirm: radio was dropped while waiting - reconnecting");
    battRead();
    if (!radioAllowed() || !radioBegin(15000, /*withWeb=*/ false)) {
      snprintf(gPairMsg, sizeof(gPairMsg), "Lost connection - retry");
      gPairPhase = PP_FAIL; renderUI(); return;
    }
  }
  char body[96];
  snprintf(body, sizeof(body), "v=1\ndevice_code=%s\n", gPairDevCode);
  int code = httpPostText("/api/badge/pair/confirm", body, gSyncBuf, sizeof(gSyncBuf));
  if (code != 200) {
    radioEnd();
    if (code < 0)         snprintf(gPairMsg, sizeof(gPairMsg), "Can't reach server (%d)", code);
    else if (code == 410) snprintf(gPairMsg, sizeof(gPairMsg), "Code already used");
    else                  snprintf(gPairMsg, sizeof(gPairMsg), "Pairing failed %d", code);
    LOGT("[pair]", "confirm FAILED: %s", gPairMsg);
    gPairPhase = PP_FAIL; renderUI(); return;
  }
  // Pull the token out before pipeParse touches the buffer.
  char tok[64] = "";
  const char* k = strstr(gSyncBuf, "\nK ");
  if (k) {
    k += 3;
    const char* nl = strchr(k, '\n');
    size_t len = nl ? (size_t)(nl - k) : strlen(k);
    if (len >= sizeof(tok)) len = sizeof(tok) - 1;
    memcpy(tok, k, len); tok[len] = 0;
  }
  if (!tok[0]) {
    radioEnd();
    snprintf(gPairMsg, sizeof(gPairMsg), "No token returned");
    gPairPhase = PP_FAIL; renderUI(); return;
  }
  tokenSave(tok);
  pipeParse(gSyncBuf, /*tasksExpected=*/ false);   // identity lines only
  radioEnd();
  gPairPhase = PP_DONE;
  renderUI();

  // Fetch the task list straight away, so the Pipeline page is populated the
  // first time it is opened rather than empty until some later sync.
  gLastSync = badgeSync();
  syncMsgFor(gLastSync);
  if (gLastSync == SY_OK) syncBackoffClear();
}

static void keyPair(int idx, bool) {
  switch (gPairPhase) {
    case PP_IDLE:
    case PP_FAIL:
      if (idx == B_RIGHT) { pairStart(); if (gPairPhase == PP_WAITING) { pairPollLoop(); renderUI(); } }
      else if (idx == B_HOME) { gPairPhase = PP_IDLE; openMenu(MENU_NET); }
      break;
    case PP_CLAIMED:
      if (idx == B_RIGHT) pairConfirm();
      else if (idx == B_HOME) { radioEnd(); gPairPhase = PP_IDLE; renderUI(); }
      break;
    case PP_DONE:
      if (idx == B_HOME) { gPairPhase = PP_IDLE; gotoPage(0); }
      break;
    default:
      if (idx == B_HOME) { if (gRadioUp) radioEnd(); gPairPhase = PP_IDLE; renderUI(); }
      break;
  }
}

static void keyFwUp(int idx, bool) {
  switch (gFwPhase) {
    case FW_IDLE:
    case FW_UPTODATE:
    case FW_FAIL:
      if      (idx == B_RIGHT) { otaCheck(); renderUI(); gLastActivity = millis(); }
      else if (idx == B_HOME)  { gFwPhase = FW_IDLE; openMenu(MENU_NET); }
      break;
    case FW_AVAILABLE:
      // otaInstall() does not return on success — it reboots. On failure it has
      // already set FW_FAIL and a reason.
      if      (idx == B_RIGHT) { otaInstall(); renderUI(); gLastActivity = millis(); }
      else if (idx == B_HOME)  { gFwPhase = FW_IDLE; openMenu(MENU_NET); }
      break;
    default:
      // FW_CHECKING / FW_INSTALLING / FW_DONE all block the loop, so no key can
      // reach here while they are on screen.
      break;
  }
}

static void keyStopwatch(int idx, bool) {
  if      (idx == B_HOME)  { swRun = false; openMenu(MENU_TIME); }   // exit auto-stops
  else if (idx == B_RIGHT) { swToggle();    renderGame(); }
  else if (idx == B_LEFT)  { if (swRun) { swLap = swElapsed(); renderGame(); } }
  else if (idx == B_DOWN)  { if (!swRun) { swReset(); renderGame(); } }
}
static void keyTimer(int idx, bool) {
  if (idx == B_HOME) { tmRun = false; openMenu(MENU_TIME); return; }
  if (tmFired) {                                   // acknowledge and re-arm
    if (idx == B_RIGHT || idx == B_LEFT) { tmReset(); renderGame(); }
    return;
  }
  if      (idx == B_RIGHT) { tmRun = !tmRun; tmLastTick = millis(); renderGame(); }
  else if (idx == B_LEFT)  { tmReset(); renderGame(); }
  else if (idx == B_UP)    { tmAdjust(tmRemainMs >= 60000 ? +60 : +10); renderGame(); }
  else if (idx == B_DOWN)  { tmAdjust(tmRemainMs >  60000 ? -60 : -10); renderGame(); }
}

#ifdef BADGE_EDITION_LAB
// ===========================================================================
//  Lab edition — security multi-tool  (Phase 1: scaffolding)
// ===========================================================================
// The menu, the states, and the authorized-use gate are wired end to end here;
// each tool screen is a labelled placeholder for now. Real RX/TX lands subsystem
// by subsystem in later phases, each hanging its engine off src/lab/*.cpp behind
// this same BADGE_EDITION_LAB guard, and following the exact add-a-tool pattern
// (State -> SCREENS[] row -> ITEMS_/row enum -> launchSelected case).

// The black title bar every Lab tool wears, matching drawSysInfo()'s chrome.
static void secHeader(const char* title) {
  int W = display.width();
  display.fillRect(0, 0, W, 22, GxEPD_BLACK);
  textAt(title, F_HEAD, 8, 15, GxEPD_WHITE);
  textAt("LAB", F_BOLD8, W - 8 - (int)textW("LAB", F_BOLD8), 15, GxEPD_WHITE);
}
// A placeholder tool screen: header + the tool's scope + a "not yet" line.
static void secStub(const char* title, const char* scope) {
  secHeader(title);
  drawCentered(scope, F_BODY, 66);
  drawCentered("not yet implemented", F_BOLD8, 90);
}
// Sub-GHz stays a real stub on this board: the CC1101 it needs sits on a dedicated
// SPI chip-select that R2 routes and N4R8 does not — there is no bus here to probe,
// so anything past this screen would be untestable fiction until the board exists.
static void drawSecSubghz() {
  secHeader("SUB-GHZ");
  drawCentered("Needs R2 hardware", F_BOLD8, 52);
  drawCentered("CC1101 433 MHz", F_BODY, 74);
  drawCentered("not on this board", F_BOLD8, 96);
}
static void keySecStub(int idx, bool) {
  if (idx == B_HOME || idx == B_LEFT) openMenu(MENU_SEC);
}

// ---- WiFi scanner (Phase 2) ------------------------------------------------
// The first Lab tool with real teeth, and deliberately the gentlest: a passive
// 2.4 GHz sweep that associates with nothing. It reuses radioBegin()'s battery
// gate and the gRadioUp bookkeeping (so battRead() backs off ADC2 and the loop
// won't sleep mid-scan), but NOT its connect path — there are no creds and no
// WebServer here, only WiFi.scanNetworks(). Capture-then-review: the sweep blocks
// with "Scanning..." on the glass, then the radio goes back down BEFORE the result
// list is painted, so a panel refresh never overlaps radio draw on the 50 mAh rail.
struct WScanAp { char ssid[24]; int8_t rssi; uint8_t ch; uint8_t enc; };
static WScanAp  gWscan[32];
static int      gWscanN = 0;         // -1 = never scanned this visit
static bool     gWscanBusy = false;  // true only while the blocking sweep runs
static ListView gWscanView = { 0, 0, 0 };

static const char* wEnc(uint8_t e) {
  switch (e) {
    case WIFI_AUTH_OPEN:            return "OPEN";
    case WIFI_AUTH_WEP:             return "WEP";
    case WIFI_AUTH_WPA_PSK:         return "WPA";
    case WIFI_AUTH_WPA2_PSK:        return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:    return "WPA2";
    case WIFI_AUTH_WPA3_PSK:        return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:   return "WPA3";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "ENT";
    default:                        return "?";
  }
}
// Runs the sweep, copies the results into our own store (so the radio can go down
// before we ever paint them), strongest first. Returns the count, or a negative:
// -1 battery too low, -2 radio/scan error.
static int wscanRun() {
  battRead();                                  // last good read before ADC2 goes away
  if (!radioAllowed()) return -1;
  gRadioUp = true; gBattStale = true;          // set BEFORE the radio so battRead() backs off
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_POWER_11dBm);           // an RX sweep needs no TX headroom
  int n = WiFi.scanNetworks(/*async=*/ false, /*show_hidden=*/ true);
  int kept = 0;
  for (int i = 0; i < n && kept < (int)(sizeof(gWscan) / sizeof(gWscan[0])); ++i) {
    WScanAp& a = gWscan[kept++];
    snprintf(a.ssid, sizeof(a.ssid), "%s", WiFi.SSID(i).c_str());   // "" = hidden
    a.rssi = (int8_t)WiFi.RSSI(i);
    a.ch   = (uint8_t)WiFi.channel(i);
    a.enc  = (uint8_t)WiFi.encryptionType(i);
  }
  WiFi.scanDelete();
  WiFi.mode(WIFI_OFF);
  // Mirror radioEnd()'s rebound handling: clearing gVbatPrev stops the rail's
  // recovery from being misread as "charging".
  gRadioUp = false; gVbatPrev = 0; gBattStale = false;
  battRead();
  // Strongest first — a scanner people read top-down should lead with the AP that
  // matters. n is tiny (<=32), so an insertion pass is cheaper than pulling in a
  // sort header.
  for (int i = 1; i < kept; ++i) {
    WScanAp t = gWscan[i]; int j = i - 1;
    while (j >= 0 && gWscan[j].rssi < t.rssi) { gWscan[j + 1] = gWscan[j]; --j; }
    gWscan[j + 1] = t;
  }
  return (n < 0) ? -2 : kept;
}

static const char* wifiRowLabel(int i, char* b, size_t n) {
  snprintf(b, n, "%s", gWscan[i].ssid[0] ? gWscan[i].ssid : "(hidden)");
  return b;
}
static const char* wifiRowValue(int i, char* b, size_t n) {
  snprintf(b, n, "%d c%d %s", (int)gWscan[i].rssi, (int)gWscan[i].ch, wEnc(gWscan[i].enc));
  return b;
}
static void drawSecWifi() {
  if (gWscanBusy) {                            // painted before the blocking sweep
    secHeader("WIFI");
    drawCentered("Scanning 2.4 GHz...", F_BODY, 66);
    return;
  }
  if (gWscanN < 0) {                           // not scanned yet this visit
    secHeader("WIFI");
    drawCentered("Passive AP sweep", F_BOLD8, 52);
    drawCentered("RIGHT = scan", F_BODY, 84);
    return;
  }
  if (gWscanN == 0) {                          // scanned, nothing heard
    secHeader("WIFI");
    drawCentered("No networks found", F_BODY, 60);
    drawCentered("RIGHT = rescan", F_BOLD8, 88);
    return;
  }
  char hint[16];
  snprintf(hint, sizeof(hint), "%d found", gWscanN);
  drawListCb("WIFI", gWscanView, hint, wifiRowLabel, wifiRowValue);
}
static void keySecWifi(int idx, bool) {
  if (idx == B_HOME || idx == B_LEFT) { openMenu(MENU_SEC_WIFI); return; }
  if (idx == B_RIGHT) {                        // scan / rescan
    gWscanBusy = true; renderGame();           // show "Scanning..." while the radio is still off
    int r = wscanRun();                        // blocks ~2-4 s; radio down again on return
    gWscanBusy = false;
    gWscanN = (r < 0) ? 0 : r;                 // both error paths land on the empty screen
    gWscanView = { 0, 0, (int8_t)gWscanN };
    renderUI();                                // crisp full refresh for the result list
    return;
  }
  if (gWscanN > 0 && (idx == B_UP || idx == B_DOWN)) {
    listMove(gWscanView, idx == B_DOWN ? +1 : -1);
    renderMenuMove();
  }
}
static void enterSecWifi() { gWscanN = -1; gWscanView = { 0, 0, 0 }; gotoState(ST_SEC_WIFI); }

// ---- WiFi promiscuous monitor (Phase 5) ------------------------------------
// One step past the passive scanner: the radio runs in promiscuous mode and every
// 802.11 frame in the air lands in wmonRxCb. Same rail discipline as the scanner —
// a blocking, timed capture window with the panel frozen on "Sniffing...", then the
// radio comes DOWN before the counters paint, so a refresh never overlaps radio draw
// on the 50 mAh cell. RX-only (never associates, TX power held low), and the frame
// classifier is a PURE function so it drops into the host UBSan harness verbatim.
struct WmonStat {
  uint32_t beacon, probe, deauth, data, eapol;
  uint8_t  bssids[32][6];   // unique AP BSSIDs heard (beacons + probe responses)
  int      nbssid;
};
static WmonStat gWmon = {};

// The classifier, kept free of any esp_wifi type so the harness can exercise its
// bounds handling on hostile/truncated frames. `p`/`len` are the raw 802.11 MPDU.
enum { WM_NONE = 0, WM_BEACON, WM_PROBE, WM_DEAUTH, WM_DATA };
struct WmonClass { uint8_t kind; uint8_t eapol; const uint8_t* bssid; };
static WmonClass wmonClassify(const uint8_t* p, int len) {
  WmonClass c = { WM_NONE, 0, nullptr };
  if (len < 24) return c;                        // shorter than the smallest header
  uint8_t type = (p[0] >> 2) & 0x3;
  uint8_t sub  = (p[0] >> 4) & 0xF;
  bool toDS = p[1] & 0x01, fromDS = p[1] & 0x02;
  if (type == 0) {                               // management
    switch (sub) {
      case 8:  c.kind = WM_BEACON; c.bssid = p + 16; break;   // addr3 = AP BSSID
      case 5:  c.kind = WM_PROBE;  c.bssid = p + 16; break;   // probe RESPONSE (from AP)
      case 4:  c.kind = WM_PROBE;                    break;   // probe REQUEST (addr3 broadcast)
      case 10:
      case 12: c.kind = WM_DEAUTH;                   break;   // disassoc / deauth
      default: break;
    }
    return c;
  }
  if (type == 2) {                               // data
    c.kind = WM_DATA;
    int hdr = 24;
    if (toDS && fromDS) hdr += 6;                // 4-address frame carries addr4
    if (sub & 0x08)     hdr += 2;                // QoS data has the 2-byte QoS ctl
    // LLC/SNAP ethertype sits 6 bytes into the SNAP header; 0x888E == EAPOL, i.e.
    // a WPA handshake frame — the thing a handshake capture is actually after.
    if (len >= hdr + 8 && p[hdr + 6] == 0x88 && p[hdr + 7] == 0x8E) c.eapol = 1;
    return c;
  }
  return c;                                      // control frames etc. → ignored
}

// --- wmon device engine (esp_wifi) ---
static void wmonAddBssid(const uint8_t* b) {
  if (!b) return;
  for (int i = 0; i < gWmon.nbssid; ++i)
    if (!memcmp(gWmon.bssids[i], b, 6)) return;
  if (gWmon.nbssid < (int)(sizeof(gWmon.bssids) / 6))
    memcpy(gWmon.bssids[gWmon.nbssid++], b, 6);
}
// Runs in the WiFi task. Kept to a classify + a few increments; the unique-BSSID
// table is touched only here, and the main task reads gWmon only after promiscuous
// is turned back off (a happens-before barrier), so no locking is needed.
static void wmonRxCb(void* buf, wifi_promiscuous_pkt_type_t type) {
  (void)type;
  const wifi_promiscuous_pkt_t* pkt = (const wifi_promiscuous_pkt_t*)buf;
  WmonClass c = wmonClassify(pkt->payload, pkt->rx_ctrl.sig_len);
  switch (c.kind) {
    case WM_BEACON: gWmon.beacon++; break;
    case WM_PROBE:  gWmon.probe++;  break;
    case WM_DEAUTH: gWmon.deauth++; break;
    case WM_DATA:   gWmon.data++;   break;
    default: break;
  }
  if (c.eapol) gWmon.eapol++;
  if (c.bssid) wmonAddBssid(c.bssid);
}

static const uint32_t SNIFF_MS = 8000;    // one blocking capture window
static const uint32_t SNIFF_DWELL_MS = 300;
static int      gSniffN = -1;             // -1 = not run this visit; else total frames
static bool     gSniffBusy = false;
static bool     gSniffLowBat = false;

// Blocks for SNIFF_MS, hopping channels 1..13. Returns total frames, or -1 if the
// battery gate refuses. Mirrors wscanRun()'s radio bring-up/tear-down exactly.
static int wmonRun() {
  battRead();
  if (!radioAllowed()) return -1;
  memset(&gWmon, 0, sizeof(gWmon));
  gRadioUp = true; gBattStale = true;            // set BEFORE the radio, like radioBegin
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);                           // starts the driver; we never associate
  WiFi.setTxPower(WIFI_POWER_11dBm);             // RX-only, so hold TX headroom low
  esp_wifi_set_promiscuous(true);
  wifi_promiscuous_filter_t filt;
  filt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
  esp_wifi_set_promiscuous_filter(&filt);        // skip control frames — less cb load
  esp_wifi_set_promiscuous_rx_cb(&wmonRxCb);
  uint32_t start = millis(), lastHop = start;
  int ch = 1;
  esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  while (millis() - start < SNIFF_MS) {
    if (millis() - lastHop >= SNIFF_DWELL_MS) {
      if (++ch > 13) ch = 1;
      esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
      lastHop = millis();
    }
    delay(10);
  }
  esp_wifi_set_promiscuous_rx_cb(nullptr);
  esp_wifi_set_promiscuous(false);
  WiFi.mode(WIFI_OFF);
  gRadioUp = false; gVbatPrev = 0; gBattStale = false;
  battRead();
  return (int)(gWmon.beacon + gWmon.probe + gWmon.deauth + gWmon.data);
}

static void drawSecSniff() {
  secHeader("MONITOR");
  if (gSniffBusy)  { drawCentered("Sniffing 2.4 GHz...", F_BODY, 66); return; }
  if (gSniffLowBat){ drawCentered("Battery low", F_BODY, 56);
                     drawCentered("plug in USB", F_BOLD8, 80); return; }
  if (gSniffN < 0) { drawCentered("Promiscuous sweep", F_BOLD8, 52);
                     drawCentered("RIGHT = 8s capture", F_BODY, 84); return; }
  char l[24];
  snprintf(l, sizeof l, "APs %d",   gWmon.nbssid);          textAt(l, F_BOLD8, 8,   44);
  snprintf(l, sizeof l, "Bcn %u",   (unsigned)gWmon.beacon); textAt(l, F_BOLD8, 132, 44);
  snprintf(l, sizeof l, "Prb %u",   (unsigned)gWmon.probe);  textAt(l, F_BOLD8, 8,   64);
  snprintf(l, sizeof l, "Data %u",  (unsigned)gWmon.data);   textAt(l, F_BOLD8, 132, 64);
  snprintf(l, sizeof l, "Deauth %u",(unsigned)gWmon.deauth); textAt(l, F_BOLD8, 8,   84);
  snprintf(l, sizeof l, "EAPOL %u", (unsigned)gWmon.eapol);  textAt(l, F_BOLD8, 132, 84);
  drawCentered("RIGHT = again", F_BODY, 106);
}
static void keySecSniff(int idx, bool) {
  if (idx == B_HOME || idx == B_LEFT) { openMenu(MENU_SEC_WIFI); return; }
  if (idx == B_RIGHT) {
    gSniffBusy = true; gSniffLowBat = false; renderGame();   // freeze panel, radio still off
    int r = wmonRun();                                       // blocks ~8 s; radio down on return
    gSniffBusy = false;
    gSniffLowBat = (r < 0);
    gSniffN = (r < 0) ? 0 : r;
    renderUI();                                              // crisp full refresh for the counts
  }
}
static void enterSecSniff() { gSniffN = -1; gSniffLowBat = false; gWmon = WmonStat{}; gotoState(ST_SEC_SNIFF); }

// ---- BLE scanner + AirTag/tracker detect (Phase 7) -------------------------
// Observer role via NimBLE: a timed passive-then-active scan, capture-then-review
// like the WiFi tools (radio DOWN before the list paints). Uses the same 2.4 GHz
// radio, so it shares radioAllowed()/gRadioUp and is mutually exclusive with the
// WiFi monitor. The interesting bit is tracker detection: Apple's Find My network
// beacons an "offline finding" advert (company 0x004C, type 0x12) — an AirTag (or
// any Find My tag) separated from its owner. Flagging those is the legitimate,
// defensive use — "is something tracking me?" — not spoofing anything.
enum { BF_APPLE = 1, BF_FINDMY = 2 };
struct BleDev { char name[18]; char mac[18]; int8_t rssi; uint8_t flags; };
static BleDev  gBle[24];
static int     gBleN = -1;        // -1 = not scanned this visit
static bool    gBleBusy = false;
static bool    gBleLowBat = false;
static ListView gBleView = { 0, 0, 0 };

// Pure classifier over a BLE manufacturer-data blob (the bytes after the 0xFF AD
// type): first two bytes are the company id little-endian. Kept free of NimBLE so
// the harness can fuzz its bounds. Returns a BF_* bitmask.
static uint8_t bleClassifyMfg(const uint8_t* md, int len) {
  if (!md || len < 2) return 0;
  uint16_t company = (uint16_t)md[0] | ((uint16_t)md[1] << 8);
  if (company != 0x004C) return 0;               // not Apple
  uint8_t f = BF_APPLE;
  // Apple continuity messages: md[2] = type, md[3] = length. 0x12 == offline
  // finding (Find My / AirTag). Guard the read.
  if (len >= 4 && md[2] == 0x12) f |= BF_FINDMY;
  return f;
}

static void bleAdd(const char* name, const char* mac, int8_t rssi, uint8_t flags) {
  for (int i = 0; i < gBleN && i < (int)(sizeof(gBle)/sizeof(gBle[0])); ++i)
    if (!strcmp(gBle[i].mac, mac)) {             // dedup by MAC, keep the strongest
      if (rssi > gBle[i].rssi) gBle[i].rssi = rssi;
      gBle[i].flags |= flags;
      return;
    }
  if (gBleN >= (int)(sizeof(gBle)/sizeof(gBle[0]))) return;
  BleDev& d = gBle[gBleN++];
  snprintf(d.name, sizeof(d.name), "%s", (name && name[0]) ? name : "(no name)");
  snprintf(d.mac,  sizeof(d.mac),  "%s", mac);
  d.rssi = rssi; d.flags = flags;
}

static const uint32_t BLE_SCAN_S = 6;
// Blocks ~6 s while NimBLE scans, copies results into gBle (so the radio drops
// before the list paints), strongest first. Returns count, or -1 low battery.
static int bscanRun() {
  battRead();
  if (!radioAllowed()) return -1;
  gBleN = 0;
  gRadioUp = true; gBattStale = true;
  NimBLEDevice::init("");
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setActiveScan(true);                     // ask for scan responses (names)
  scan->setInterval(100);
  scan->setWindow(90);
  NimBLEScanResults res = scan->start(BLE_SCAN_S, false);
  for (int i = 0; i < res.getCount(); ++i) {
    NimBLEAdvertisedDevice d = res.getDevice(i);
    uint8_t flags = 0;
    if (d.haveManufacturerData()) {
      std::string md = d.getManufacturerData();
      flags = bleClassifyMfg((const uint8_t*)md.data(), (int)md.size());
    }
    const char* nm = d.haveName() ? d.getName().c_str() : "";
    bleAdd(nm, d.getAddress().toString().c_str(), (int8_t)d.getRSSI(), flags);
  }
  scan->clearResults();
  NimBLEDevice::deinit(true);                     // frees the controller — RAM back
  gRadioUp = false; gVbatPrev = 0; gBattStale = false;
  battRead();
  for (int i = 1; i < gBleN; ++i) {              // strongest first
    BleDev t = gBle[i]; int j = i - 1;
    while (j >= 0 && gBle[j].rssi < t.rssi) { gBle[j + 1] = gBle[j]; --j; }
    gBle[j + 1] = t;
  }
  return gBleN;
}

static const char* bleRowLabel(int i, char* b, size_t n) {
  // A tracker gets a leading "!" so it stands out in the list at a glance.
  snprintf(b, n, "%s%s", (gBle[i].flags & BF_FINDMY) ? "! " : "", gBle[i].name);
  return b;
}
static const char* bleRowValue(int i, char* b, size_t n) {
  const char* tag = (gBle[i].flags & BF_FINDMY) ? "FindMy"
                  : (gBle[i].flags & BF_APPLE)  ? "Apple" : "";
  snprintf(b, n, "%d %s", (int)gBle[i].rssi, tag);
  return b;
}
static void drawSecBle() {
  if (gBleBusy)   { secHeader("BLUETOOTH"); drawCentered("Scanning BLE...", F_BODY, 66); return; }
  if (gBleLowBat) { secHeader("BLUETOOTH"); drawCentered("Battery low", F_BODY, 56);
                    drawCentered("plug in USB", F_BOLD8, 80); return; }
  if (gBleN < 0)  { secHeader("BLUETOOTH"); drawCentered("Scan + tracker check", F_BOLD8, 52);
                    drawCentered("RIGHT = 6s scan", F_BODY, 84); return; }
  if (gBleN == 0) { secHeader("BLUETOOTH"); drawCentered("No devices found", F_BODY, 60);
                    drawCentered("RIGHT = rescan", F_BOLD8, 88); return; }
  char hint[16];
  snprintf(hint, sizeof hint, "%d dev", gBleN);
  drawListCb("BLUETOOTH", gBleView, hint, bleRowLabel, bleRowValue);
}
static void keySecBle(int idx, bool) {
  if (idx == B_HOME || idx == B_LEFT) { openMenu(MENU_SEC); return; }
  if (idx == B_RIGHT) {
    gBleBusy = true; gBleLowBat = false; renderGame();
    int r = bscanRun();
    gBleBusy = false;
    gBleLowBat = (r < 0);
    gBleN = (r < 0) ? 0 : r;
    gBleView = { 0, 0, (int8_t)gBleN };
    renderUI();
    return;
  }
  if (gBleN > 0 && (idx == B_UP || idx == B_DOWN)) {
    listMove(gBleView, idx == B_DOWN ? +1 : -1);
    renderMenuMove();
  }
}
static void enterSecBle() { gBleN = -1; gBleLowBat = false; gBleView = { 0, 0, 0 }; gotoState(ST_SEC_BLE); }

// ---- NFC / RFID — PN532 presence (Phase 6) ---------------------------------
// The PN532 rides the existing Qwiic I2C bus (GPIO8/9) at 0x24, the same bus
// i2cScan() already walks — so unlike sub-GHz, this tool is REAL on the current
// board: plug a PN532 breakout into the Qwiic port and it is detected. Read/write/
// emulate need the Adafruit_PN532 driver and land when a reader is actually present
// (R2 populates one); until then this honestly reports whether one is attached,
// which is the only thing that can be verified without the chip.
enum { NF_IDLE, NF_PRESENT, NF_ABSENT };
static int gNfcState = NF_IDLE;
static bool nfcProbe() {                         // true if a PN532 answers on Qwiic
  Wire.beginTransmission(0x24);
  return Wire.endTransmission() == 0;
}
static void drawSecNfc() {
  secHeader("NFC / RFID");
  if (gNfcState == NF_IDLE) {
    drawCentered("13.56 MHz reader", F_BOLD8, 52);
    drawCentered("RIGHT = detect", F_BODY, 84);
    return;
  }
  if (gNfcState == NF_PRESENT) {
    drawCentered("PN532 detected", F_BODY, 52);
    drawCentered("on Qwiic 0x24", F_BOLD8, 72);
    drawCentered("read/write: R2", F_BOLD8, 96);
    return;
  }
  drawCentered("No reader on Qwiic", F_BODY, 52);
  drawCentered("plug in a PN532", F_BOLD8, 74);
  drawCentered("RIGHT = retry", F_BODY, 98);
}
static void keySecNfc(int idx, bool) {
  if (idx == B_HOME || idx == B_LEFT) { openMenu(MENU_SEC); return; }
  if (idx == B_RIGHT) { gNfcState = nfcProbe() ? NF_PRESENT : NF_ABSENT; renderUI(); }
}
static void enterSecNfc() { gNfcState = NF_IDLE; gotoState(ST_SEC_NFC); }

// ---- BadUSB / DuckyScript subset (Phase 3) ---------------------------------
// The badge enumerates as a COMPOSITE CDC+HID device (see setup()), so it can act
// as a USB keyboard while its serial console stays alive. duckyParse() is a PURE
// function — no Keyboard, no USB — so it drops straight into the host UBSan harness
// (test/host/mkharness.py); execution (duckyRun*) is separate and device-only.
enum { DK_GUI = 1, DK_CTRL = 2, DK_ALT = 4, DK_SHIFT = 8 };
// Named non-printable keys, encoded above ASCII so `key` can hold either an ASCII
// char (a letter in a combo, e.g. GUI r) or one of these.
enum { DKEY_NONE = 0, DKEY_ENTER = 200, DKEY_TAB, DKEY_ESC, DKEY_DEL, DKEY_SPACE,
       DKEY_UP, DKEY_DOWN, DKEY_LEFT, DKEY_RIGHT };
struct DuckyAct {
  enum Kind { D_NONE, D_STRING, D_DELAY, D_DEFAULTDELAY, D_KEYS } kind;
  char     str[80];   // D_STRING payload
  uint16_t num;       // D_DELAY / D_DEFAULTDELAY, ms
  uint8_t  mods;      // D_KEYS: DK_* bitfield
  uint8_t  key;       // D_KEYS: one ASCII char or DKEY_* named key
};
static uint8_t duckyMod(const char* w) {
  if (!strcmp(w, "GUI") || !strcmp(w, "WINDOWS") || !strcmp(w, "WIN")) return DK_GUI;
  if (!strcmp(w, "CTRL") || !strcmp(w, "CONTROL")) return DK_CTRL;
  if (!strcmp(w, "ALT")) return DK_ALT;
  if (!strcmp(w, "SHIFT")) return DK_SHIFT;
  return 0;
}
static uint8_t duckyNamed(const char* w) {
  if (!strcmp(w, "ENTER") || !strcmp(w, "RETURN")) return DKEY_ENTER;
  if (!strcmp(w, "TAB")) return DKEY_TAB;
  if (!strcmp(w, "ESC") || !strcmp(w, "ESCAPE")) return DKEY_ESC;
  if (!strcmp(w, "DELETE") || !strcmp(w, "DEL")) return DKEY_DEL;
  if (!strcmp(w, "SPACE")) return DKEY_SPACE;
  if (!strcmp(w, "UP")) return DKEY_UP;
  if (!strcmp(w, "DOWN")) return DKEY_DOWN;
  if (!strcmp(w, "LEFT")) return DKEY_LEFT;
  if (!strcmp(w, "RIGHT")) return DKEY_RIGHT;
  return DKEY_NONE;
}
// Parse one DuckyScript line into an action. Pure and allocation-free.
static DuckyAct duckyParse(const char* line) {
  DuckyAct a; a.kind = DuckyAct::D_NONE; a.str[0] = 0; a.num = 0; a.mods = 0; a.key = DKEY_NONE;
  while (*line == ' ' || *line == '\t') line++;              // trim leading ws
  if (!*line) return a;
  if (!strncmp(line, "REM", 3)) return a;                    // comment -> no-op
  if (!strncmp(line, "STRING ", 7)) {
    a.kind = DuckyAct::D_STRING;
    snprintf(a.str, sizeof(a.str), "%s", line + 7);
    return a;
  }
  if (!strncmp(line, "DELAY ", 6))         { a.kind = DuckyAct::D_DELAY;        a.num = (uint16_t)atoi(line + 6);  return a; }
  if (!strncmp(line, "DEFAULTDELAY ", 13)) { a.kind = DuckyAct::D_DEFAULTDELAY; a.num = (uint16_t)atoi(line + 13); return a; }
  if (!strncmp(line, "DEFAULT_DELAY ", 14)){ a.kind = DuckyAct::D_DEFAULTDELAY; a.num = (uint16_t)atoi(line + 14); return a; }
  // Otherwise a key / modifier-combo line: tokenize and fold into mods + one key.
  a.kind = DuckyAct::D_KEYS;
  char buf[80]; snprintf(buf, sizeof(buf), "%s", line);
  char* save = nullptr;
  for (char* w = strtok_r(buf, " \t", &save); w; w = strtok_r(nullptr, " \t", &save)) {
    uint8_t m = duckyMod(w);   if (m)  { a.mods |= m; continue; }
    uint8_t n = duckyNamed(w); if (n)  { a.key = n;   continue; }
    if (w[0] && !w[1]) a.key = (uint8_t)w[0];              // single char, e.g. GUI r
  }
  return a;
}
// --- device-only execution ---
static uint8_t duckyHidKey(uint8_t k) {
  switch (k) {
    case DKEY_ENTER: return KEY_RETURN;
    case DKEY_TAB:   return KEY_TAB;
    case DKEY_ESC:   return KEY_ESC;
    case DKEY_DEL:   return KEY_DELETE;
    case DKEY_SPACE: return ' ';
    case DKEY_UP:    return KEY_UP_ARROW;
    case DKEY_DOWN:  return KEY_DOWN_ARROW;
    case DKEY_LEFT:  return KEY_LEFT_ARROW;
    case DKEY_RIGHT: return KEY_RIGHT_ARROW;
    default:         return k;                             // ASCII passes through
  }
}
static void duckyRunKeys(const DuckyAct& a) {
  if (a.mods & DK_GUI)   gKbd.press(KEY_LEFT_GUI);
  if (a.mods & DK_CTRL)  gKbd.press(KEY_LEFT_CTRL);
  if (a.mods & DK_ALT)   gKbd.press(KEY_LEFT_ALT);
  if (a.mods & DK_SHIFT) gKbd.press(KEY_LEFT_SHIFT);
  uint8_t k = duckyHidKey(a.key);
  if (k) gKbd.press(k);
  delay(25);
  gKbd.releaseAll();
}
static void duckyRunScript(const char* script) {
  uint16_t defDelay = 0;
  const char* p = script;
  char line[96];
  while (*p) {
    int i = 0;
    while (*p && *p != '\n' && i < (int)sizeof(line) - 1) line[i++] = *p++;
    line[i] = 0;
    if (*p == '\n') p++;
    if (i && line[i - 1] == '\r') line[--i] = 0;
    DuckyAct a = duckyParse(line);
    switch (a.kind) {
      case DuckyAct::D_STRING:       gKbd.print(a.str);  break;
      case DuckyAct::D_DELAY:        delay(a.num);        break;
      case DuckyAct::D_DEFAULTDELAY: defDelay = a.num;    break;
      case DuckyAct::D_KEYS:         duckyRunKeys(a);     break;
      default: break;
    }
    if (a.kind != DuckyAct::D_NONE && defDelay) delay(defDelay);
  }
}
// A deliberately harmless demo: it only TYPES text into whatever window has focus —
// no GUI/Run, no shell, nothing system-level. Enough to prove HID works. Later
// phases load real scripts from LittleFS (/ducky/*.txt); this is embedded so the
// tool works before any filesystem exists.
static const char DUCKY_DEMO[] =
  "REM Onetap Labs Id - BadUSB demo (authorized testing only)\n"
  "DEFAULTDELAY 30\n"
  "STRING Onetap Labs Id badge - BadUSB HID demo.\n"
  "ENTER\n"
  "STRING Authorized testing only.\n"
  "ENTER\n";

// ---- On-flash storage (Phase 4) --------------------------------------------
// LittleFS on the partitions_lab.csv "littlefs" region. Mounted once at boot; the
// first mount of a fresh region formats it (formatOnFail=true) and we seed the demo
// DuckyScript so /ducky/demo.txt exists before anyone drops files over USB. gLabFsUp
// gates every reader — if the mount ever fails, the BadUSB tool falls back to the
// embedded DUCKY_DEMO and nothing else touches the FS.
static bool   gLabFsUp    = false;
static size_t gLabFsUsed  = 0;
static size_t gLabFsTotal = 0;
static void labFsBegin() {
  if (!LittleFS.begin(/*formatOnFail=*/ true, "/littlefs", 10, "littlefs")) {
    LOGT("[lab]", "LittleFS mount FAILED — BadUSB uses embedded demo");
    gLabFsUp = false;
    return;
  }
  gLabFsUp    = true;
  gLabFsTotal = LittleFS.totalBytes();
  if (!LittleFS.exists("/ducky")) LittleFS.mkdir("/ducky");
  if (!LittleFS.exists("/ducky/demo.txt")) {
    File f = LittleFS.open("/ducky/demo.txt", "w");
    if (f) { f.print(DUCKY_DEMO); f.close(); }     // seed once; user files sit beside it
  }
  gLabFsUsed = LittleFS.usedBytes();
  LOGT("[lab]", "LittleFS up: %u/%u KB used, /ducky/demo.txt %s",
       (unsigned)(gLabFsUsed / 1024), (unsigned)(gLabFsTotal / 1024),
       LittleFS.exists("/ducky/demo.txt") ? "ready" : "MISSING");
}
// Reads a DuckyScript file into a bounded buffer and runs it. Returns false if the
// FS is down or the file is absent/empty, so the caller can fall back to embedded.
// 2 KB cap: generous for a demo, and keeps this off the stack (static buffer).
static bool duckyRunFile(const char* path) {
  if (!gLabFsUp) return false;
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  static char buf[2048];
  size_t n = f.readBytes(buf, sizeof(buf) - 1);
  f.close();
  if (!n) return false;
  buf[n] = 0;
  duckyRunScript(buf);
  return true;
}

enum { UP_READY, UP_RUNNING, UP_DONE };
static int gUsbPhase = UP_READY;
static void drawSecUsb() {
  secHeader("BADUSB");
  if (gUsbPhase == UP_RUNNING) { drawCentered("Typing...", F_BODY, 66); return; }
  if (gUsbPhase == UP_DONE) {
    drawCentered("Sent demo script", F_BODY, 60);
    drawCentered("RIGHT = run again", F_BOLD8, 88);
    return;
  }
  drawCentered("Types into the", F_BOLD8, 44);
  drawCentered("focused window", F_BOLD8, 60);
  drawCentered(gLabFsUp ? "/ducky/demo.txt" : "embedded demo", F_BOLD8, 82);
  drawCentered("RIGHT = run", F_BODY, 102);
}
static void keySecUsb(int idx, bool) {
  if (idx == B_HOME || idx == B_LEFT) { openMenu(MENU_SEC); return; }
  if (idx == B_RIGHT) {
    gUsbPhase = UP_RUNNING; renderGame();      // paint "Typing..." first
    // FS first, embedded fallback — instantaneous, CPU-only, no radio.
    if (!duckyRunFile("/ducky/demo.txt")) duckyRunScript(DUCKY_DEMO);
    gUsbPhase = UP_DONE; renderUI();
  }
}
static void enterSecUsb() { gUsbPhase = UP_READY; gotoState(ST_SEC_USB); }

// Authorized-use gate: stands in front of every Lab tool on the first entry of
// each boot. RIGHT accepts (sets gLabAck) and proceeds; HOME/LEFT backs out.
static void drawSecLegal() {
  secHeader("AUTHORIZED USE");
  drawCentered("Use only on systems you", F_BOLD8, 46);
  drawCentered("own or may test.", F_BOLD8, 64);
  drawCentered("RIGHT agree   HOME no", F_BOLD8, 100);
}
static void keySecLegal(int idx, bool) {
  if      (idx == B_RIGHT) { gLabAck = true; openMenu(MENU_SEC); }
  else if (idx == B_HOME || idx == B_LEFT) openMenu(MENU_ROOT);
}
#endif

static const Screen SCREENS[] = {
  /* ST_PAGES    */ { drawPages,    keyPages,    0 },
  /* ST_MENU     */ { drawMenu,     keyMenu,     0 },
  /* ST_SETTINGS */ { drawSettings, keySettings, 0 },
  /* ST_QR       */ { drawQr,       keyQr,       0 },
  /* ST_I2C      */ { drawI2c,      keyI2c,      0 },
  /* ST_SYSINFO  */ { drawSysInfo,  keySysInfo,  0 },
  /* ST_HWINFO   */ { drawHwInfo,   keyHwInfo,   0 },
  /* ST_BATTADV  */ { drawBattAdv,  keyBattAdv,  0 },
  /* ST_STOPWATCH*/ { drawStopwatch,keyStopwatch,SF_TICK_1S },
  /* ST_TIMER    */ { drawTimer,    keyTimer,    SF_TICK_1S },
  /* ST_CLOCK    */ { drawClock,    keyClock,    SF_TICK_1S },
  /* ST_NET      */ { drawNet,      keyNet,      SF_NO_SLEEP },
  /* ST_SETUP    */ { drawSetup,    keySetup,    SF_NO_SLEEP },
  /* ST_BANNER   */ { drawBanner,   keyCardFace, 0 },
  /* ST_AUTH     */ { drawAuth,     keyCardFace, 0 },
  /* ST_PIPELINE */ { drawPipeline, keyPipeline, 0 },
  /* ST_PROJECT  */ { drawProject,  keyProject,  0 },
  /* ST_TASK     */ { drawTask,     keyTask,     0 },
  // SF_NO_SLEEP only on the pairing screen: it waits on a phone, so no button is
  // pressed for minutes at a time and gLastActivity never moves. The sync path
  // is synchronous and already covered by sleepInhibited()'s radio check.
  /* ST_PAIR     */ { drawPair,     keyPair,     SF_NO_SLEEP },
  // No SF_NO_SLEEP: the sync it reports is synchronous, so the loop cannot reach
  // the sleep check while this is on screen anyway.
  /* ST_SYNC     */ { drawSync,     keySync,     0 },
  // SF_NO_SLEEP because FW_AVAILABLE waits on a human decision — reading three
  // release notes takes longer than the idle timeout, and parking to deep sleep
  // mid-decision would drop the offer on the floor.
  /* ST_FWUP     */ { drawFwUp,     keyFwUp,     SF_NO_SLEEP },
  /* ST_TTT      */ { drawTTT,      keyTTT,      SF_GAME },
  /* ST_DICE     */ { drawDice,     keyDice,     SF_GAME },
  /* ST_HILO     */ { drawHiLo,     keyHiLo,     SF_GAME },
  /* ST_2048     */ { draw2048,     key2048,     SF_GAME },
  /* ST_SNAKE    */ { drawSnake,    keySnake,    SF_GAME },
  /* ST_TTT2     */ { drawTicTacToe, keyTicTacToe, SF_GAME },
  /* ST_LIFE     */ { drawLife,     keyLife,     SF_GAME },
  /* ST_SIMON    */ { drawSimon,    keySimon,    SF_GAME },
  /* ST_SOKOBAN  */ { drawSokoban,  keySokoban,  SF_GAME },
  /* ST_PICROSS  */ { drawPicross,  keyPicross,  SF_GAME },
  /* ST_DUNGEON  */ { drawDungeon,  keyDungeon,  SF_GAME },
  /* ST_MUSIC    */ { drawMusic,    keyMusic,    0 },
#ifdef BADGE_EDITION_GIFT
  /* ST_GIFT     */ { drawGift,     keyGift,     0 },
#endif
#ifdef BADGE_EDITION_LAB
  /* ST_SEC_WIFI   */ { drawSecWifi,   keySecWifi,  SF_NO_SLEEP },
  /* ST_SEC_BLE    */ { drawSecBle,    keySecBle,   SF_NO_SLEEP },
  /* ST_SEC_SUBGHZ */ { drawSecSubghz, keySecStub,  0 },
  /* ST_SEC_USB    */ { drawSecUsb,    keySecUsb,   0 },
  /* ST_SEC_NFC    */ { drawSecNfc,    keySecNfc,   0 },
  /* ST_SEC_LEGAL  */ { drawSecLegal,  keySecLegal, 0 },
  /* ST_SEC_SNIFF  */ { drawSecSniff,  keySecSniff, SF_NO_SLEEP },
#endif
};
static_assert(sizeof(SCREENS) / sizeof(SCREENS[0]) == ST_COUNT, "SCREENS must cover every State");

static void drawCurrent() { SCREENS[gState].draw(); }

// Cleanup the long-press escape must do, since it skips the per-screen HOME
// handlers that would normally do it. Leaving the radio on would quietly drain the
// cell; leaving a timer "running" would be a lie, because once we're off its screen
// nothing repaints it and light sleep would freeze the countdown entirely.
static void leaveState() {
  if (gPortalUp)     portalEnd();
  else if (gRadioUp) radioEnd();
  swRun = false;
  tmRun = false;
  gPairPhase = PP_IDLE;      // abandoning a half-finished pairing must not strand it
  // Same reason: a long-press HOME out of the update screen must not leave a
  // stale offer sitting there to be installed on the next visit, by which time
  // the dashboard may have published something else.
  gFwPhase = FW_IDLE;
}
// Where a long-LEFT sync is allowed to fire.
//
// Not everywhere, for two different reasons. In a game LEFT is a move, and
// spending fifteen seconds of radio because someone leaned on it mid-Snake is
// indefensible. On the radio screens (setup portal, Wi-Fi/OTA, pairing, the
// update flow) a second radio session would fight the one already running —
// badgeSync() calls radioBegin()/radioEnd() and would tear theirs down.
static bool syncAllowedHere() {
#ifdef BADGE_EDITION_GIFT
  // Nothing to sync: this badge is not paired to an account and never will be,
  // so long-LEFT would spin up the radio, talk to the API, and come back with
  // "not paired". Better that the gesture does nothing at all than that it
  // spends ten seconds explaining a concept the recipient has no use for.
  return false;
#else
  // SF_NO_SLEEP already marks exactly the screens that own the radio — the setup
  // portal, Wi-Fi/OTA, pairing and the update flow — because holding a radio is
  // precisely why they must not sleep. Reading the flag instead of re-listing
  // those states means a screen added later is handled the moment it is tagged,
  // rather than needing two lists kept in agreement by memory. SF_GAME screens
  // are excluded because LEFT is a move there.
  if (SCREENS[gState].flags & (SF_GAME | SF_NO_SLEEP)) return false;
  // ST_SYNC carries no flag of its own (its sync is synchronous, so loop() never
  // reaches the sleep check while it is up) but must still refuse re-entry.
  return gState != ST_SYNC;
#endif
}

// The two global gestures. Both are long presses, because both are things you
// mean to do and neither should be one stray press away.
//
//   long HOME  — out of anywhere, all the way to the home card.
//   long LEFT  — sync: time, identity, projects, tasks.
//
// Short presses belong to the screen. The one rule every screen keeps is that
// HOME goes back exactly one level, so HOME repeated walks you out the way you
// came in and long HOME is the shortcut for doing that until it stops.
static void onButton(int idx, bool longPress) {
  uiBeep();
  if (longPress && idx == B_HOME) {
    leaveState();
    if (SCREENS[gState].flags & SF_GAME) openMenu(MENU_GAMES);
    else gotoPage(0);
    return;
  }
  if (longPress && idx == B_LEFT && syncAllowedHere()) { doSyncUi(); return; }
  SCREENS[gState].key(idx, longPress);
}

// ===========================================================================
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n[OneTap Labs Id] boot");
#ifdef BADGE_EDITION_LAB
  // Register the HID interface and (re)enumerate as a composite CDC+HID device.
  // CDC_ON_BOOT already brought USB up as CDC-only; adding the keyboard here and
  // calling USB.begin() again re-enumerates WITH the HID interface, without ever
  // tearing CDC down — so the flash/console path survives. Descriptors are fixed
  // at enumeration, so this must happen once, here, not at first use.
  gKbd.begin();
  USB.begin();
  LOGT("[lab]", "composite CDC+HID up (BadUSB armed)");
  labFsBegin();     // mount LittleFS, seed /ducky/demo.txt (Phase 4 storage)
#endif
  const char* rr[] = {"UNKNOWN","POWERON","EXT","SW","PANIC","INT_WDT","TASK_WDT","WDT","DEEPSLEEP","BROWNOUT","SDIO"};
  int r = (int)esp_reset_reason();
  gResetReason = (r >= 0 && r <= 10) ? rr[r] : "?";
  if (r != 1 && r != 8) gStayAwake = true; // 1=POWERON, 8=DEEPSLEEP

  setCpuFrequencyMhz(CPU_MHZ);          // reduce baseline current for rail headroom
#if DISABLE_BROWNOUT
  WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);   // override BOD (test only)
#endif
  randomSeed(esp_random());

  buzzerInit();
  for (int i = 0; i < BUTTON_COUNT; ++i) pinMode(BUTTON_PINS[i], INPUT_PULLUP);
#if CHARGE_STAT_PIN >= 0
  pinMode(CHARGE_STAT_PIN, INPUT_PULLUP);   // MCP73831 STAT is open-drain
#endif
  analogReadResolution(12);
  Wire.begin(QWIIC_SDA, QWIIC_SCL);

  SPI.begin(EPD_SCLK, /*MISO=*/ -1, EPD_MOSI, EPD_CS);
  display.init(115200, /*initial=*/ true, /*reset_ms=*/ 10, /*pulldown_rst=*/ false);
  gPanelReady = true;
  display.setTextWrap(false);

  WiFi.mode(WIFI_OFF);   // radios off until a screen explicitly asks for them
  settingsLoad();        // NVS -> sound / sleep / refresh / start page / timezone
  wifiCredsLoad();       // NVS (set via the setup portal) else secrets.h fallback
  timeRestore();         // last known epoch -> internal RTC, flagged APPROX
  identityLoad();        // paired profile -> card name/title/ID, else the defaults
  tokenLoad();           // pairing token, if this badge has been paired
  pipeLoad();            // the offline task cache — deep-sleep wake is a cold boot
  otaReportLoad();       // how the last update went; makes syncStale() fire below
  scoresLoad();          // NVS -> 2048 / Snake / Simon high scores
  qrRebuildContact();    // contact QR embeds the (now runtime) name

  // Boot banner. Everything here has caused a confusing failure at least once:
  // which origin the badge talks to, whether certificates are actually being
  // checked, whether a token survived, and how good the clock is (TLS needs a
  // plausible one). Printed before any network path can run.
  {
    char sn[24]; badgeSerial(sn, sizeof(sn));
    LOGT("[boot]", "%s  serial=%s  reset=%s", FW_VERSION, sn, gResetReason);
    LOGT("[boot]", "api=%s", BADGE_API_ORIGIN);
#ifdef BADGE_TLS_INSECURE
    LOGT("[boot]", "TLS: *** INSECURE - certificates NOT verified. Bring-up only. ***");
#else
    LOGT("[boot]", "TLS: pinned roots (ISRG X1 + X2)");
#endif
    LOGT("[boot]", "wifi=%s  paired=%s  clock=%s",
         gWifiSsid[0] ? gWifiSsid : "<none>",
         badgePaired() ? "yes" : "no",
         gTimeQ == TQ_SYNCED ? "synced" : gTimeQ == TQ_STALE ? "stale (from NVS)" : "NOT SET");
    LOGT("[boot]", "identity=\"%s\" / \"%s\" / %s   cache=%u/%u tasks",
         gCardName, gCardTitle, gCardId, (unsigned)gPipe.n, (unsigned)gPipe.total);
    LOGT("[boot]", "heap=%u  vbat pending first read", (unsigned)ESP.getFreeHeap());
  }

  // Menu row counts come from MENUS[] rather than being written out a second time.
  for (int i = 0; i < MENU_COUNT; ++i) gMenuView[i].n = MENUS[i].n;
  gState = ST_PAGES; gPage = 0;
  battRead();            // get real vbat before any decision

  // ---- Instant-wake optimisation ----
  // Deep sleep parks the display showing the ID card. When we wake (cold boot
  // from the EN button), the panel already holds the correct image. If nothing
  // that affects the card has changed — battery % and charge state are stable,
  // and identity/time are read from NVS just above — we can skip the 1.7 s
  // full refresh entirely and just mark the panel as ready with its existing
  // image. The user sees their name the instant the badge boots instead of
  // watching a white flash.
  //
  // We DO re-render if:
  //   • First boot (not from deep sleep)
  //   • Battery reading has drifted visibly from what was last painted
  //   • Charging state changed (would show/hide the bolt)
  //
  // deepSleepNow() stashes what it actually left on the glass in rtc_pct_painted
  // / rtc_chg_painted, so this compares like with like.
  bool fromDeepSleep = (r == 8); // esp_reset_reason DEEPSLEEP == 8
  bool rtcValid      = (rtc_magic == RTC_MAGIC_VALID) && rtc_pct_painted >= 0;
  bool battDiffers   = !rtcValid || abs(gPct - rtc_pct_painted) > 3 ||
                       gCharging != rtc_chg_painted;

  if (fromDeepSleep && rtcValid && !battDiffers) {
    // Fast path: the panel is bistable, so it is still physically showing the
    // card deepSleepNow() left there. Adopt that image instead of repainting it.
    //
    // gNeedFull = false is safe despite display.init() having just run: the
    // driver keeps its own _initial_refresh flag and promotes the first refresh
    // after init to a full one regardless (GxEPD2_213_OneTap.cpp — "initial
    // update needs be full update"). So this cannot produce a partial update
    // against a stale base; it only avoids painting when nothing needs painting.
    gPanelReady   = true;
    gNeedFull     = false;
    gPartialSince = 0;
    // Track what is ON THE GLASS, not what we just measured — otherwise the
    // header is recorded as showing a percentage it does not show, and loop()'s
    // drift check would not repaint until it had drifted a second time.
    gPctPainted   = rtc_pct_painted;
    gChgPainted   = rtc_chg_painted;
    LOGT("[boot]", "instant wake: panel image reused (%d%%), skipping full refresh",
         rtc_pct_painted);
  } else {
    renderUI();          // first boot or something changed — full refresh
    gPctPainted = gPct; gChgPainted = gCharging;
  }
  gLastActivity = millis();

  // Auto-sync on boot, on external power only.
  //
  // gCharging is now trustworthy here because the RTC persistence logic restores it
  // perfectly on deep-sleep wake. We also check the voltage directly as a backup.
  const bool onPower = gCharging || (gVbat >= 4.05f) || (bool)Serial;
  if (badgePaired() && onPower && radioConfigured() && syncStale()) doSyncUi(false);

  // Printed AFTER render so USB has re-enumerated and the monitor can see it:
  Serial.printf("[OneTap Labs Id] ready  (prev reset = %s)\n", gResetReason);
}

// Light-sleep until any (active-LOW) button is pressed. Retains all RAM/state;
// the e-paper holds its image with no power. Returns after a button pulls low.
static void lightSleepUntilButton() {
  if (gPanelReady) panelSleep();                 // don't leave the SSD1680 powered
  for (int i = 0; i < BUTTON_COUNT; ++i)
    gpio_wakeup_enable((gpio_num_t)BUTTON_PINS[i], GPIO_INTR_LOW_LEVEL);
  esp_sleep_enable_gpio_wakeup();

  // A periodic wake is the only way an unplug gets noticed while asleep, since
  // nothing else is running to sample the cell. Armed only when we believe we
  // are on external power.
  //
  // 10 s rather than 2 s: this drives a charge indicator, not a decision, and at
  // 2 s the wake-and-sample cost gives back most of what light sleep is for —
  // which matters precisely when gCharging is wrong in the optimistic direction,
  // i.e. when we are actually on the cell.
  const bool timed = gCharging;
  if (timed) esp_sleep_enable_timer_wakeup(10ULL * 1000000ULL);

  esp_light_sleep_start();                        // <-- sleeps here (~sub-mA)

  // Disable using the flag we armed with, not gCharging — battRead() below is
  // allowed to change gCharging, and the source to tear down is the one we set up.
  if (timed) esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);

  const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  const bool wasCharging = gCharging;

  // Re-sample and let battRead()'s own inference decide.
  //
  // The previous version forced `gCharging = false` on every button wake, to
  // clear the charge icon promptly after an unplug the voltage decay was too
  // slow to reveal. But gCharging is not just an icon — it is half of
  // radioAllowed(). A fabricated false meant a badge genuinely sitting on a
  // charger at 3.7 V was refused the radio until a 50 mV rise was observed,
  // which with the widened hysteresis is a long wait. A charge icon that is
  // stale for one sample is cosmetic; lying to the power gate is not.
  battRead();

  // A timer wake is not user activity. Resetting the idle clock on one would
  // keep the badge awake indefinitely on a charger — it would wake, reset the
  // clock, and never reach the sleep check again. Only a real button press
  // counts, or the single moment the charge state flips, so the header gets one
  // repaint and then goes back to sleep.
  if (cause != ESP_SLEEP_WAKEUP_TIMER || gCharging != wasCharging)
    gLastActivity = millis();
}

// DEEP sleep: ~10 uA, but RAM does not survive — waking is a cold boot. Never
// returns.
//
// The ordering here matters more than it looks:
//  1. Park on the default page and FULL-refresh it. Deep sleep wipes state, so the
//     badge always boots back to this page — rendering it now means the image the
//     e-paper holds (for free, indefinitely) is exactly what comes back. It also
//     leaves a clean, ghost-free ID card on a badge that is about to be worn.
//  2. Hibernate the panel. This is the step that actually matters for battery: an
//     un-hibernated SSD1680 plus its boost rails draw orders of magnitude more than
//     the sleeping MCU and would make the whole exercise pointless.
//  3. Silence the buzzer and drop the radio, so nothing is left driven.
static void deepSleepNow() {
  leaveState();                                   // radio off, stop stopwatch/timer
  const int target = 0;                            // home is the ID card, always
  battRead();
  // Skip the repaint if the panel already holds exactly this image — the common
  // "boot, don't touch it, sleep" path would otherwise redraw the same card twice.
  bool parked = (gState == ST_PAGES && gPage == target &&
                 gPct == gPctPainted && gCharging == gChgPainted);
  gState = ST_PAGES;
  gPage  = target;
  if (!parked) {
    renderUI();                                   // the image left on the panel
    gPctPainted = gPct; gChgPainted = gCharging;
  }

  // Hand the next boot what is actually on the glass. e-paper is bistable, so
  // this image survives the sleep; setup() uses these to decide whether it can
  // skip its opening full refresh entirely.
  rtc_pct_painted = gPctPainted;
  rtc_chg_painted = gChgPainted;
  rtc_magic       = RTC_MAGIC_VALID;

  if (gPanelReady) { display.hibernate(); gPanelReady = false; }
  ledcWrite(BUZZER_LEDC_CH, 0);
  WiFi.mode(WIFI_OFF);

  // Wake sources are sticky across sleeps — clear the light-sleep ones explicitly
  // or a stale timer/GPIO source can wake the badge over and over.
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);

  // EN is a hardware reset and always wakes the board. HOME is additionally
  // usable because GPIO1 is RTC-capable (ext0 needs an RTC pad — 41/42/45 are not),
  // and it costs no extra sleep current. Its pull-up must be held by the RTC
  // domain, since the normal IO pull-ups are powered down in deep sleep.
  if (sWakeSrc == 1) {
    rtc_gpio_pullup_en((gpio_num_t)BTN_HOME);
    rtc_gpio_pulldown_dis((gpio_num_t)BTN_HOME);
    esp_sleep_enable_ext0_wakeup((gpio_num_t)BTN_HOME, 0);   // 0 = wake on LOW
  }

  Serial.printf("[Labs Id] deep sleep (wake: %s)\n", sWakeSrc == 1 ? "HOME or EN" : "EN");
  Serial.flush();
  esp_deep_sleep_start();                         // <-- does not return
}

// Fires on RELEASE, so hold duration can be measured for long-press. Handles one
// button per pass; returns true if something was acted on.
static const uint32_t LONGPRESS_MS = 600;
static bool pollButtons() {
  for (int i = 0; i < BUTTON_COUNT; ++i) {
    if (digitalRead(BUTTON_PINS[i]) != LOW) continue;
    uint32_t t0 = millis();
    while (digitalRead(BUTTON_PINS[i]) == LOW) {
      if (millis() - t0 > 5000) break;                // safety: never hang on a stuck button
      delay(10);
    }
    bool longPress = (millis() - t0) >= LONGPRESS_MS;
    delay(30);                                        // release debounce
    gLastActivity = millis();
    onButton(i, longPress);
    gLastActivity = millis();                         // renders take seconds; re-stamp after
    return true;
  }
  return false;
}

// Waits for all buttons to be released, then drains bounce. Needed after any
// blocking animation (Simon playback, Life autoplay) that ran while the user was
// still pressing keys.
static void flushButtons() {
  for (;;) {
    bool any = false;
    for (int i = 0; i < BUTTON_COUNT; ++i) if (digitalRead(BUTTON_PINS[i]) == LOW) any = true;
    if (!any) break;
    delay(10);
  }
  delay(50);
}

// Sleep must be blocked by LIVE state, not just by which screen is open: a running
// stopwatch or timer would otherwise freeze mid-count (millis() keeps advancing
// through light sleep, but nothing repaints, so the reading goes stale and the
// alarm never fires).
static bool sleepInhibited() {
  if (gStayAwake)                              return true;
  if (SCREENS[gState].flags & SF_NO_SLEEP)     return true;
  // Belt-and-braces on the radio: gLastActivity only moves on a BUTTON press, but
  // during Wi-Fi setup all the interaction is happening on the user's phone, so the
  // badge looks idle and would otherwise deep-sleep 30 s in — killing the hotspot
  // mid-setup. The SF_NO_SLEEP flag on ST_SETUP/ST_NET already covers this; these
  // two lines make it true of any state that leaves a radio running.
  if (gPortalUp || gRadioUp)                   return true;
  if (gOtaPct >= 0)                            return true;   // never sleep mid-update
  if (gState == ST_STOPWATCH && swRun)         return true;
  if (gState == ST_TIMER     && tmRun)         return true;
  return false;
}

// Once-a-second repaint for the screens that show live time, plus the timer's own
// countdown and alarm. Uses renderGame (partial) so a tick costs ~0.5 s and no
// flash; the FULL_EVERY de-ghost still fires periodically.
// Keeps a WiFi session honest: hands cycles to OTA while armed, and enforces the
// hard session cap so a forgotten radio can't flatten the cell.
static void serviceRadio() {
  if (!gRadioUp) return;
  if (gDns) gDns->processNextRequest();              // captive-portal DNS hijack
  if (gWeb) gWeb->handleClient();                    // portal pages + /update uploads
  if (gOtaArmed) ArduinoOTA.handle();
  if (gOtaPct >= 0) return;                          // never cut an update off mid-flight

  // Mirror a save made from the phone onto the badge, so the user gets confirmation
  // on the device rather than only in the browser.
  static bool msgShown = false;
  // renderGame(): the AP is still up here (portalEnd() has not run), so this is
  // the same panel-vs-radio overlap the setup flow was fixed for, just reached
  // from the phone rather than a button press.
  if (gPortalUp && gPortalMsg[0] && !msgShown) { msgShown = true; if (gState == ST_SETUP) renderGame(); }
  if (!gPortalUp) msgShown = false;

  if (gPortalUp) {
    // Idle-based, so a slow first-time setup is never cut off mid-password — plus an
    // absolute ceiling, because a phone left joined to the hotspot keeps sending
    // captive-detect probes and would otherwise hold the AP (and the battery) open.
    bool idle = (millis() - gRadioSince  > PORTAL_IDLE_MS);
    bool over = (millis() - gPortalStart > PORTAL_MAX_MS);
    if (idle || over) { portalEnd(); if (gState == ST_SETUP) renderUI(); }
  } else if (millis() - gRadioSince > RADIO_MAX_MS) {  // station-mode session cap
    radioEnd();
    if (gState == ST_NET) renderUI();
  }
}

static void serviceTicks() {
  if (!(SCREENS[gState].flags & SF_TICK_1S)) return;
  static uint32_t last = 0;
  if (gState == ST_CLOCK) {                          // repaint only on a minute boundary
    if (gTimeQ == TQ_NONE) return;
    static int lastMin = -1;
    struct tm t; localNow(t);
    if (t.tm_min != lastMin) { lastMin = t.tm_min; renderGame(); }
    return;
  }
  if (gState == ST_TIMER && tmRun) {                 // advance the countdown
    uint32_t now = millis();
    if (tmLastTick == 0) tmLastTick = now;
    tmRemainMs -= (int32_t)(now - tmLastTick);
    tmLastTick = now;
    if (tmRemainMs <= 0) {                           // fire
      tmRemainMs = 0; tmRun = false; tmFired = true;
      renderGame();                                  // paint BEFORE the tone: they share a
      alarmTone();                                   // marginal rail, never overlap them
      last = millis();
      return;
    }
  }
  if (gState == ST_STOPWATCH && swRun && swElapsed() >= SW_MAX_MS) {
    swRun = false; swAccum = SW_MAX_MS;               // hard cap: protect the 50 mAh cell
    renderGame(); alarmTone(2); last = millis(); return;
  }
  bool live = (gState == ST_STOPWATCH && swRun) || (gState == ST_TIMER && tmRun);
  if (live && millis() - last >= 1000) { last = millis(); renderGame(); }
}

void loop() {
  static uint32_t hb = 0;
  if ((bool)Serial && millis() - hb >= 1000) {          // heartbeat: proves reboot vs USB flap
    hb = millis();
    Serial.printf("uptime=%lus  state=%d  prevReset=%s\n",
                  (unsigned long)(millis() / 1000), (int)gState, gResetReason);
  }
  bool acted = pollButtons();
  serviceRadio();
  serviceTicks();

  // Sample the cell every 2 s regardless of screen. This keeps gPct current and
  // detects charger plug/unplug instantly without breaking vhist or repainting.
  static uint32_t sampleTick = 0;
  uint32_t sampleInterval = 2000;
  if (millis() - sampleTick >= sampleInterval) { sampleTick = millis(); battRead(); }

  // Periodic auto-sync while on a charger. The setup() trigger alone is not
  // enough: a USB-tethered badge never deep-sleeps and therefore never re-boots,
  // so it would sit there going stale indefinitely. Here gCharging IS
  // trustworthy, because the 30 s sampling above has been running long enough to
  // have a previous reading to compare against.
  static uint32_t syncTick = 0;
  if (badgePaired() && !gRadioUp && !gSyncBusy && millis() - syncTick >= 600000) {
    syncTick = millis();
    if (gCharging && radioConfigured() && syncStale()) doSyncUi(false);
  }

  // Repaint the ID card at most every 2 min, and only if what's actually painted
  // has drifted — tracked separately from gPct now that sampling is continuous.
  // A charge-state change repaints promptly rather than waiting out the two
  // minutes — plugging in should show the bolt. But it gets its own floor.
  //
  // It had none, and that is half of why a flapping gCharging could pin the
  // panel in a refresh loop: every flip repainted, and a repaint here is not
  // cheap. renderRegion() promotes itself to a FULL refresh once FULL_EVERY
  // partials have gone by, so the steady state of a fast flip is a 1.74 s
  // full-panel refresh every few seconds, indefinitely. The trigger is fixed in
  // battRead(), but nothing else should be able to do this either — no input
  // deserves unlimited repaints of an e-paper panel.
  //
  // Not repainting yet does not lose the change: gChgPainted is only updated
  // when the repaint actually happens, so it stays pending and lands as soon as
  // the floor allows.
  static const uint32_t CHG_REPAINT_MIN_MS = 15000;
  static uint32_t cardTick = 0, chgPaintTick = 0;
  if (gState == ST_PAGES && gPage == 0) {
    bool timeToTick    = (millis() - cardTick >= 120000);
    bool chargeChanged = (gCharging != gChgPainted) &&
                         (millis() - chgPaintTick >= CHG_REPAINT_MIN_MS);

    if (timeToTick || chargeChanged) {
      if (timeToTick) cardTick = millis();

      if (gPct != gPctPainted || chargeChanged) {
        if (chargeChanged) chgPaintTick = millis();
        gPctPainted = gPct; gChgPainted = gCharging;
        renderRegion(0, 0, display.width(), 22);
      }
    }
  }

  // If we are in dev mode but the USB cable is unplugged, exit dev mode so we can sleep
  if (gStayAwake && !(bool)Serial) gStayAwake = false;

  // Per Good Display: don't leave the panel out of sleep mode indefinitely. Once
  // nothing has been rendered for a while there's no partial-refresh base worth
  // preserving, so hibernate the controller properly (next render goes full).
  if (gPanelReady && millis() - gLastRender > PANEL_HIBERNATE_MS) panelSleep();

  // Sleep only when idle and the screen allows it
  if (!acted && gSleepMode != SLP_OFF && !sleepInhibited() &&
      (millis() - gLastActivity > gSleepAfterMs)) {
    if (gSleepMode == SLP_LIGHT || gCharging) lightSleepUntilButton();
    else                                      deepSleepNow();
  }
  delay(5);
}
