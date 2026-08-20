#!/usr/bin/env python3
"""Build a host-compilable harness around the REAL pipeParse/dueLabel/fitEllipsis
from src/main.cpp, so the parser is tested as written rather than as re-typed."""
import re, sys, pathlib

SRC = pathlib.Path(__file__).resolve().parents[2] / "src" / "main.cpp"
OUT = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "/tmp/harness.cpp")
s = SRC.read_text()

def grab(start_marker, end_marker):
    """Lift a region of main.cpp verbatim. Fails loudly rather than silently
    testing nothing if the source is reshaped — which is the whole point."""
    try:
        i = s.index(start_marker)
        j = s.index(end_marker, i)
    except ValueError:
        sys.exit(f"mkharness: marker not found in {SRC}:\n  start: {start_marker[:70]!r}\n"
                 f"  end:   {end_marker[:70]!r}\n"
                 f"The firmware was refactored; update these markers.")
    return s[i:j]

# The exact declarations and function bodies under test, lifted verbatim.
structs   = grab("static const int PIPE_MAX = 12;", "static PipeCache gPipe = {};")
# pipeParse delegates the clock adoption to timeAdopt, and the OTA check parser
# calls the same one — so it is extracted rather than stubbed, keeping the
# "adopt the server epoch" behaviour under test in both callers.
timeadopt = grab("static void timeAdopt(uint32_t epoch) {",
                 "// Parse a sync/confirm response into the cache.")
parsefn   = grab("static bool pipeParse(const char* body, bool tasksExpected) {",
                 "static void syncMsgFor(SyncResult r)")
duefn     = grab("static const char* dueLabel(uint16_t due, char* b, size_t n) {",
                 "// drawListCb does NOT clip")
ellipsis  = grab("static const char* fitEllipsis(const char* s, const GFXfont* f, int maxW,",
                 "// Age of the cache, for the header hint.")
# The BadUSB DuckyScript parser. Pure (no Keyboard/USB), so it lifts cleanly and
# UBSan exercises its buffer/tokenise handling on untrusted script text. Lives in
# the BADGE_EDITION_LAB block; the markers span the enums+struct+parse fn but stop
# before the device-only executor that touches the HID stack.
ducky     = grab("enum { DK_GUI = 1, DK_CTRL = 2, DK_ALT = 4, DK_SHIFT = 8 };",
                 "// --- device-only execution ---")
# The Phase-5 WiFi-monitor frame classifier. Pure (no esp_wifi types), so UBSan can
# throw truncated/hostile 802.11 frames at its header-length maths and EAPOL bounds
# check. Markers stop before the esp_wifi device engine that follows it.
wmon      = grab("enum { WM_NONE = 0, WM_BEACON, WM_PROBE, WM_DEAUTH, WM_DATA };",
                 "// --- wmon device engine (esp_wifi) ---")
# The Phase-7 BLE manufacturer-data classifier (Apple Find My / AirTag detection).
# Pure (no NimBLE), so the harness fuzzes its company-id + type bounds. The region
# spans the BF_* enum, the BleDev decls, and the classifier, stopping before bleAdd.
ble       = grab("enum { BF_APPLE = 1, BF_FINDMY = 2 };",
                 "static void bleAdd(")

harness = r'''
// AUTO-GENERATED host harness. Bodies below are extracted verbatim from
// src/main.cpp by mkharness.py — editing this file achieves nothing.
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <cassert>
#include <ctime>
#include <string>

// ---- minimal Arduino/ESP stand-ins ------------------------------------------
typedef void GFXfont;
static GFXfont* F_BODY = nullptr;
// Proportional-ish width model: enough to exercise the ellipsis loop's control
// flow (that is what we are testing, not the exact glyph metrics).
static unsigned textW(const char* s, const GFXfont*) { return (unsigned)(strlen(s) * 7); }

enum TimeQuality : uint8_t { TQ_NONE, TQ_STALE, TQ_SYNCED };
static TimeQuality gTimeQ = TQ_SYNCED;

struct FakePrefs {
  void begin(const char*, bool) {}
  void end() {}
  void putULong(const char*, uint32_t) {}
  uint32_t getULong(const char*, uint32_t d) { return d; }
} gPrefs;
static const char* NVS_NS = "onetapid";

static char gCardName[40] = "Austin Lawrence";
static char gCardTitle[40] = "Founder & CEO";
static char gCardId[20] = "ID-0001";
static char gIdentitySeen[3][64];
static void identitySave(const char* n, const char* t, const char* i) {
  snprintf(gIdentitySeen[0], 64, "%s", n ? n : "");
  snprintf(gIdentitySeen[1], 64, "%s", t ? t : "");
  snprintf(gIdentitySeen[2], 64, "%s", i ? i : "");
}
static int gPipeSaveCalls = 0;
static void pipeSave() { gPipeSaveCalls++; }
static time_t gFakeNow = 1785000000;
static uint32_t gClockSetTo = 0;

// ---- the code under test ----------------------------------------------------
struct ListView { int8_t sel, top, n; };
__STRUCTS__
static PipeCache gPipe = {};
static int gPipeSel = 0;
static int gProjSel = 0;
static ListView gPipeView = { 0, 0, 0 };
static ListView gProjView = { 0, 0, 0 };

static const uint32_t DAY_EPOCH = 1577836800UL;
static uint16_t todayDay() {
  if (gTimeQ == TQ_NONE) return 0;
  time_t now = gFakeNow;
  if (now < (time_t)DAY_EPOCH) return 0;
  return (uint16_t)(((uint32_t)now - DAY_EPOCH) / 86400UL);
}
__DUEFN__
__ELLIPSIS__
__DUCKY__
__WMON__
__BLE__

static char gSyncBuf[2048];
#define time(x) (gFakeNow)
#define settimeofday(tv, tz) (gClockSetTo = (uint32_t)(tv)->tv_sec, 0)
__TIMEADOPT__
__PARSEFN__
#undef time
#undef settimeofday

// ---- tests ------------------------------------------------------------------
static int fails = 0;
static void ck(bool cond, const char* what) {
  printf("  %-58s %s\n", what, cond ? "PASS" : "*** FAIL ***");
  if (!cond) fails++;
}
static void reset() {
  memset(&gPipe, 0, sizeof(gPipe));
  gPipe.magic = 0x0BAD; gPipe.version = 1;
  gPipeSaveCalls = 0; gClockSetTo = 0;
  memset(gIdentitySeen, 0, sizeof(gIdentitySeen));
}

int main() {
  printf("\n== 1. real captured sync response ==\n");
  reset();
  {
    FILE* f = fopen("/tmp/sync.txt", "rb");
    if (!f) { printf("  (skipped: /tmp/sync.txt missing)\n"); }
    else {
      static char buf[4096];
      size_t n = fread(buf, 1, sizeof(buf) - 1, f); buf[n] = 0; fclose(f);
      bool ok = pipeParse(buf, true);
      ck(ok, "parses a real server response");
      ck(gPipe.n == 12, "12 tasks stored");
      ck(gPipe.total == 19, "total 19 recorded");
      ck(strcmp(gIdentitySeen[0], "Austin Lawrence") == 0, "name extracted");
      ck(strcmp(gIdentitySeen[2], "ID-0001") == 0, "badge id extracted");
      ck(gClockSetTo > 1700000000u, "server clock adopted");
      ck(gPipeSaveCalls == 1, "cache written once");
      ck(strstr(gPipe.t[0].project, "Onetap Labs SOP") != nullptr, "project field");
      ck(gPipe.t[0].due == 2343, "first due day parsed");
      ck(gPipe.t[3].due == 0, "'-' due becomes 0");
      printf("  row0: [%s] [%s] due=%u st=%u pr=%u\n",
             gPipe.t[0].project, gPipe.t[0].title,
             gPipe.t[0].due, gPipe.t[0].status, gPipe.t[0].prio);
    }
  }

  printf("\n== 2. truncation must NOT clobber a good cache ==\n");
  reset();
  {
    const char* good = "V1\nS 1785000000\nU A B\nR T\nI ID-1\nN 1 1\n"
                       "T aabbccdd|2400|1|2|Proj|Do the thing\n.\n";
    ck(pipeParse(good, true), "good body accepted");
    ck(gPipe.n == 1, "one task cached");
    char saveTitle[57]; strcpy(saveTitle, gPipe.t[0].title);

    const char* cut = "V1\nS 1785000000\nU A B\nR T\nI ID-1\nN 3 3\n"
                      "T aabbccdd|2400|1|2|Proj|Do the thi";   // no terminator
    ck(!pipeParse(cut, true), "truncated body REJECTED (no '.' line)");
    ck(gPipe.n == 1 && strcmp(gPipe.t[0].title, saveTitle) == 0,
       "cache untouched after truncation");
  }

  printf("\n== 3. malformed input ==\n");
  reset();
  ck(!pipeParse("garbage\n.\n", true), "missing V1 rejected");
  ck(!pipeParse("V1\nN 1 1\n", true), "missing terminator rejected");
  reset();
  ck(!pipeParse("V1\nN 5 5\nT a|2400|1|2|P|T\n.\n", true),
     "claimed count != rows delivered rejected");
  // A malformed row INSIDE the declared count must sink the whole body: the
  // server said 2 and only 1 survived, so we cannot know what was lost.
  reset();
  ck(!pipeParse("V1\nN 2 2\nT a|2400|1|2|P|T\nT bad-row-no-pipes\n.\n", true),
     "malformed row inside declared count -> whole body rejected");
  // A stray junk line BEYOND the declared count is tolerated, deliberately: the
  // count still matches the rows delivered, and ignoring unrecognised content is
  // the same forward-compatibility rule unknown tags get (test 7).
  reset();
  ck(pipeParse("V1\nN 1 1\nT a|2400|1|2|P|T\nT bad-row-no-pipes\n.\n", true),
     "junk row beyond declared count tolerated");
  ck(gPipe.n == 1, "only the valid row is cached");

  printf("\n== 4. server over-sends more than PIPE_MAX ==\n");
  reset();
  {
    std::string b = "V1\nN 20 20\n";
    for (int i = 0; i < 20; ++i) b += "T aabbccdd|2400|1|2|Proj|Task\n";
    b += ".\n";
    // sent(20) != n(capped at 12) -> rejected rather than silently truncated.
    ck(!pipeParse(b.c_str(), true), "over-send rejected, no overrun");
    ck(gPipe.n <= 12, "n never exceeds PIPE_MAX");
  }

  printf("\n== 5. empty list ==\n");
  reset();
  ck(pipeParse("V1\nS 1785000000\nN 0 0\n.\n", true), "empty list accepted");
  ck(gPipe.n == 0 && gPipe.total == 0, "zero tasks, zero total");

  printf("\n== 6. identity-only body (pair/confirm) ==\n");
  reset();
  ck(pipeParse("V1\nK otb_x\nU New Person\nR Intern\nI ID-9\n.\n", false),
     "identity-only body accepted with tasksExpected=false");
  ck(strcmp(gIdentitySeen[0], "New Person") == 0, "identity applied");
  ck(gPipeSaveCalls == 0, "task cache NOT written");

  printf("\n== 7a. interop: bytes captured from the real encodeSync() ==\n");
  // Not hand-written. This is the literal output of the dashboard's
  // lib/badge/wire.ts encodeSync(), captured with node. The two sides of this
  // protocol live in different repositories and different languages, so the
  // only thing that can catch them drifting apart is a byte-for-byte fixture.
  // If encodeSync changes shape, this fails — which is the intended alarm.
  reset();
  ck(pipeParse("V1\nS 1753632000\nU Austin Lawrence\nR Founder & CEO\n"
               "I ID-0001\nN 27 1\n"
               "P 3|10|Onetap Web\nP 0|4|Labs Id - badge\n"
               "T 1a2b3c4d|2039|1|2|Onetap Web|Ship the badge sync endpoint\n.\n", true),
     "real server body parses");
  ck(gPipe.total == 27 && gPipe.n == 1, "counts match the N line");
  ck(gPipe.np == 2, "both projects landed");
  ck(gPipe.p[0].done == 3 && gPipe.p[0].total == 10, "progress survives the round trip");
  ck(strcmp(gIdentitySeen[0], "Austin Lawrence") == 0, "identity survives the round trip");
  ck(strcmp(gPipe.t[0].project, "Onetap Web") == 0,
     "task project matches a project name, so the drill-down filter finds it");

  printf("\n== 7. forward compatibility ==\n");
  reset();
  ck(pipeParse("V1\nS 1785000000\nQ future field\nN 1 1\n"
               "T aabbccdd|2400|1|2|P|T\nZ another\n.\n", true),
     "unknown tags ignored, not fatal");

  printf("\n== 7b. project progress (P lines) ==\n");
  reset();
  ck(pipeParse("V1\nS 1785000000\n"
               "P 3|10|Onetap Web\n"
               "P 0|4|Labs Id\n"
               "N 2 1\nT aabbccdd|2400|1|2|Onetap Web|Ship it\n.\n", true),
     "P lines accepted");
  ck(gPipe.np == 2, "two projects stored");
  ck(strcmp(gPipe.p[0].name, "Onetap Web") == 0 && gPipe.p[0].done == 3 &&
     gPipe.p[0].total == 10, "first project parsed");
  ck(gPipe.p[1].done == 0 && gPipe.p[1].total == 4, "second project parsed");

  // Each of these would divide by zero, draw past the end of the progress
  // track, or index a nameless row on the device.
  reset();
  ck(pipeParse("V1\nP 9|5|Over\nP 1|0|ZeroTotal\nP 2|3\nP 1|2|\nP 1|2|Good\n"
               "N 0 0\n.\n", true), "malformed P lines survive the parse");
  ck(gPipe.np == 2, "only the sane rows are kept");
  ck(gPipe.p[0].done == 5 && gPipe.p[0].total == 5, "done clamped to total");
  ck(strcmp(gPipe.p[1].name, "Good") == 0, "the row after the bad ones still lands");

  reset();
  {
    std::string b = "V1\n";
    for (int i = 0; i < 20; ++i) b += "P 1|2|Proj\n";   // PROJ_MAX is 8
    b += "N 0 0\n.\n";
    ck(pipeParse(b.c_str(), true), "over-sent project list accepted");
    ck(gPipe.np == PROJ_MAX, "project array capped at PROJ_MAX, not overrun");
  }

  reset();
  {
    std::string longProj(90, 'Y');
    std::string b = "V1\nP 1|2|" + longProj + "\nN 0 0\n.\n";
    ck(pipeParse(b.c_str(), true), "oversized project name accepted");
    ck(strlen(gPipe.p[0].name) == 24, "project name clamped to 24");
  }

  printf("\n== 8. field truncation into fixed buffers ==\n");
  reset();
  {
    std::string longTitle(200, 'X');
    std::string longProj(90, 'Y');
    std::string b = "V1\nN 1 1\nT aabbccdd|2400|1|2|" + longProj + "|" + longTitle + "\n.\n";
    ck(pipeParse(b.c_str(), true), "oversized fields accepted");
    ck(strlen(gPipe.t[0].title) == 56, "title clamped to 56");
    ck(strlen(gPipe.t[0].project) == 24, "project clamped to 24");
  }

  printf("\n== 9. dueLabel ==\n");
  {
    char b[24];
    uint16_t today = todayDay();
    gTimeQ = TQ_SYNCED;
    ck(strcmp(dueLabel(0, b, sizeof(b)), "--") == 0, "no due date -> '--'");
    ck(strcmp(dueLabel(today, b, sizeof(b)), "Today") == 0, "today");
    ck(strcmp(dueLabel((uint16_t)(today + 1), b, sizeof(b)), "Tmrw") == 0, "tomorrow");
    ck(strcmp(dueLabel((uint16_t)(today + 3), b, sizeof(b)), "3d") == 0, "in 3 days");
    ck(strstr(dueLabel((uint16_t)(today - 2), b, sizeof(b)), "ago") != nullptr, "overdue");
    gTimeQ = TQ_NONE;
    ck(strchr(dueLabel((uint16_t)(today + 3), b, sizeof(b)), '/') != nullptr,
       "no clock -> absolute date, never a wrong relative one");
    gTimeQ = TQ_SYNCED;
  }

  printf("\n== 10. fitEllipsis never exceeds the width budget ==\n");
  {
    char b[64];
    const char* longs[] = {
      "Multi-Sensor Attendance - Whole-system power budget sign-off",
      "Short",
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
    };
    bool allFit = true;
    for (const char* s : longs) {
      const char* r = fitEllipsis(s, F_BODY, 178, b, sizeof(b));
      if ((int)textW(r, F_BODY) > 178) { allFit = false; printf("  OVER: %s\n", r); }
    }
    ck(allFit, "every result fits the 178 px label budget");
    ck(strcmp(fitEllipsis("Short", F_BODY, 178, b, sizeof(b)), "Short") == 0,
       "short strings pass through untouched");
  }

  printf("\n== 11. DuckyScript parser (BadUSB) ==\n");
  {
    DuckyAct a;
    a = duckyParse("REM this is a comment");
    ck(a.kind == DuckyAct::D_NONE, "REM -> no-op");
    a = duckyParse("");
    ck(a.kind == DuckyAct::D_NONE, "empty line -> no-op");
    a = duckyParse("STRING hello world");
    ck(a.kind == DuckyAct::D_STRING && strcmp(a.str, "hello world") == 0, "STRING payload");
    a = duckyParse("   STRING trimmed");
    ck(a.kind == DuckyAct::D_STRING && strcmp(a.str, "trimmed") == 0, "leading whitespace trimmed");
    a = duckyParse("DELAY 500");
    ck(a.kind == DuckyAct::D_DELAY && a.num == 500, "DELAY ms parsed");
    a = duckyParse("DEFAULTDELAY 30");
    ck(a.kind == DuckyAct::D_DEFAULTDELAY && a.num == 30, "DEFAULTDELAY ms parsed");
    a = duckyParse("ENTER");
    ck(a.kind == DuckyAct::D_KEYS && a.key == DKEY_ENTER && a.mods == 0, "ENTER -> named key");
    a = duckyParse("GUI r");
    ck(a.kind == DuckyAct::D_KEYS && (a.mods & DK_GUI) && a.key == 'r', "GUI r -> mod + char");
    a = duckyParse("CTRL ALT DELETE");
    ck(a.kind == DuckyAct::D_KEYS && (a.mods & DK_CTRL) && (a.mods & DK_ALT) &&
       a.key == DKEY_DEL, "CTRL ALT DELETE combo");
    a = duckyParse("WINDOWS");
    ck(a.kind == DuckyAct::D_KEYS && (a.mods & DK_GUI) && a.key == 0, "lone GUI modifier, no key");
    // Injection guard: a STRING body that looks like a command must stay literal,
    // never re-dispatched — otherwise "STRING DELAY 5" would silently not type.
    a = duckyParse("STRING DELAY 5");
    ck(a.kind == DuckyAct::D_STRING && strcmp(a.str, "DELAY 5") == 0, "STRING body not re-parsed");
    // Oversized STRING must clamp into the fixed buffer, not overrun (UBSan watches).
    {
      std::string big = "STRING " + std::string(300, 'Z');
      a = duckyParse(big.c_str());
      ck(a.kind == DuckyAct::D_STRING && strlen(a.str) < sizeof(a.str), "oversized STRING clamped");
    }
  }

  printf("\n== 12. WiFi promiscuous frame classifier (monitor) ==\n");
  {
    uint8_t f[64];
    auto reset = [&](uint8_t b0, uint8_t b1){ memset(f, 0, sizeof f); f[0]=b0; f[1]=b1; };
    WmonClass c;

    reset(0x80, 0x00);                               // mgmt / beacon (subtype 8)
    c = wmonClassify(f, 24);
    ck(c.kind == WM_BEACON && c.bssid == f + 16, "beacon -> BSSID at addr3");

    reset(0x40, 0x00);                               // mgmt / probe request (subtype 4)
    c = wmonClassify(f, 24);
    ck(c.kind == WM_PROBE && c.bssid == nullptr, "probe req -> no AP BSSID");

    reset(0x50, 0x00);                               // mgmt / probe response (subtype 5)
    c = wmonClassify(f, 24);
    ck(c.kind == WM_PROBE && c.bssid == f + 16, "probe resp -> BSSID at addr3");

    reset(0xC0, 0x00);                               // mgmt / deauth (subtype 12)
    c = wmonClassify(f, 24);
    ck(c.kind == WM_DEAUTH, "deauth classified");
    reset(0xA0, 0x00);                               // mgmt / disassoc (subtype 10)
    c = wmonClassify(f, 24);
    ck(c.kind == WM_DEAUTH, "disassoc folded into deauth");

    reset(0x08, 0x00);                               // data, no QoS, 3-address
    f[30] = 0x00; f[31] = 0x00;                      // ethertype != EAPOL
    c = wmonClassify(f, 32);
    ck(c.kind == WM_DATA && c.eapol == 0, "data frame, non-EAPOL");

    reset(0x08, 0x00);                               // data, hdr=24, ethertype at 30..31
    f[30] = 0x88; f[31] = 0x8E;                      // 0x888E = EAPOL
    c = wmonClassify(f, 32);
    ck(c.kind == WM_DATA && c.eapol == 1, "EAPOL handshake detected");

    reset(0x88, 0x00);                               // QoS data (subtype 8): hdr += 2 -> 26
    f[32] = 0x88; f[33] = 0x8E;                      // ethertype now at 32..33
    c = wmonClassify(f, 34);
    ck(c.kind == WM_DATA && c.eapol == 1, "QoS offset: EAPOL at hdr+2");

    reset(0x08, 0x03);                               // toDS+fromDS: 4-address, hdr += 6 -> 30
    f[36] = 0x88; f[37] = 0x8E;                      // ethertype at 36..37
    c = wmonClassify(f, 38);
    ck(c.kind == WM_DATA && c.eapol == 1, "4-address offset: EAPOL at hdr+6");

    reset(0x08, 0x00);                               // data too short to hold an ethertype
    c = wmonClassify(f, 24);                          // hdr+8 == 32 > 24: must not read past
    ck(c.kind == WM_DATA && c.eapol == 0, "short data frame: no OOB read");

    reset(0x80, 0x00);                               // any type, runt frame
    c = wmonClassify(f, 10);
    ck(c.kind == WM_NONE, "runt (<24 bytes) -> ignored");
  }

  printf("\n== 13. BLE manufacturer-data classifier (AirTag / Find My) ==\n");
  {
    // Apple company id 0x004C, little-endian, then type byte.
    uint8_t findmy[] = { 0x4C, 0x00, 0x12, 0x19, 0x00 };
    ck(bleClassifyMfg(findmy, sizeof findmy) == (BF_APPLE | BF_FINDMY),
       "Apple offline-finding (0x12) -> tracker");
    uint8_t apple[]  = { 0x4C, 0x00, 0x10, 0x05 };       // nearby, not Find My
    ck(bleClassifyMfg(apple, sizeof apple) == BF_APPLE, "Apple non-0x12 -> Apple only");
    uint8_t samsung[] = { 0x75, 0x00, 0x12, 0x19 };      // company 0x0075, not Apple
    ck(bleClassifyMfg(samsung, sizeof samsung) == 0, "non-Apple company -> unflagged");
    uint8_t appleShort[] = { 0x4C, 0x00 };               // company only, no type byte
    ck(bleClassifyMfg(appleShort, sizeof appleShort) == BF_APPLE, "Apple, no type byte -> Apple only");
    uint8_t typeCut[] = { 0x4C, 0x00, 0x12 };            // 0x12 present but len<4: must not over-read
    ck(bleClassifyMfg(typeCut, sizeof typeCut) == BF_APPLE, "0x12 without length byte -> no OOB, Apple only");
    uint8_t runt[] = { 0x4C };
    ck(bleClassifyMfg(runt, 1) == 0, "1-byte blob -> unflagged");
    ck(bleClassifyMfg(nullptr, 8) == 0, "null blob -> unflagged");
  }

  printf("\n%s (%d failure%s)\n", fails ? "FAILURES" : "ALL PASS", fails,
         fails == 1 ? "" : "s");
  return fails ? 1 : 0;
}
'''

harness = (harness.replace("__STRUCTS__", structs)
                  .replace("__TIMEADOPT__", timeadopt)
                  .replace("__PARSEFN__", parsefn)
                  .replace("__DUEFN__", duefn)
                  .replace("__ELLIPSIS__", ellipsis)
                  .replace("__DUCKY__", ducky)
                  .replace("__WMON__", wmon)
                  .replace("__BLE__", ble))
OUT.write_text(harness)
print(f"wrote {OUT} ({len(harness)} bytes)")
