#!/usr/bin/env python3
"""Measure every literal textAt() string in src/main.cpp against the real font.

The panel is 250 px wide. Nothing on this device clips: Adafruit_GFX with
setTextWrap(false) happily draws past the right edge and the glyphs are simply
lost, which is why text was "cut half way". A string that does not fit is a bug
you can only see by holding the badge — unless you measure it here.

Widths come from the actual GFX font tables in include/fonts/, parsed out of the
glyph arrays, so this is the same arithmetic Adafruit_GFX does at runtime
(advance-width sum, per Adafruit_GFX::charBounds).

Usage:  python3 test/host/measure.py
Exit 1 if any literal would run off the panel.
"""

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FONT_DIR = os.path.join(ROOT, "include", "fonts")
MAIN = os.path.join(ROOT, "src", "main.cpp")

PANEL_W = 250

# The #define aliases in main.cpp, mapped to the GFXfont symbol they resolve to.
ALIASES = {
    "F_BANNER": "Aftika_Bold20pt7b",
    "F_NAME12": "Aftika_Bold12pt7b",
    "F_NAME11": "Aftika_Bold11pt7b",
    "F_NAME10": "Aftika_Bold10pt7b",
    "F_BOLD8": "Aftika_Bold8pt7b",
    "F_HEAD": "Aftika_SemiBold9pt7b",
    "F_BODY": "Aftika_Regular9pt7b",
}


def load_font(symbol):
    """Return {codepoint: xAdvance} plus the font's `first` codepoint.

    A GFX font header is a glyph table of
        { bitmapOffset, width, height, xAdvance, xOffset, yOffset }
    followed by a GFXfont struct whose 3rd/4th members are first/last.
    """
    path = None
    for name in os.listdir(FONT_DIR):
        if name.startswith(symbol) or name[:-2] == symbol:
            path = os.path.join(FONT_DIR, name)
            break
    if path is None:
        # Fall back to a filename scan on the symbol stem.
        for name in os.listdir(FONT_DIR):
            if symbol in open(os.path.join(FONT_DIR, name), encoding="utf8", errors="ignore").read(4000):
                path = os.path.join(FONT_DIR, name)
                break
    if path is None:
        raise SystemExit(f"no font header found for {symbol} in {FONT_DIR}")

    src = open(path, encoding="utf8", errors="ignore").read()

    m = re.search(
        r"GFXglyph\s+" + re.escape(symbol) + r"Glyphs\[\]\s*(?:PROGMEM\s*)?=\s*\{(.*?)\};",
        src,
        re.S,
    )
    if not m:
        raise SystemExit(f"could not find glyph table in {path}")
    body = m.group(1)
    # Strip comments so the numbers below are only the struct initialisers.
    body = re.sub(r"//[^\n]*", "", body)
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)

    rows = re.findall(r"\{([^{}]*)\}", body)
    advances = []
    for row in rows:
        nums = [int(x, 0) for x in re.findall(r"-?\d+", row)]
        if len(nums) < 4:
            continue
        advances.append(nums[3])  # xAdvance

    m = re.search(
        r"GFXfont\s+" + re.escape(symbol) + r"\s*(?:PROGMEM\s*)?=\s*\{(.*?)\};", src, re.S
    )
    if not m:
        raise SystemExit(f"could not find GFXfont struct in {path}")
    # (bitmap*, glyph*, first, last, yAdvance). The two pointer members are
    # casts — "(uint8_t *)" contains an 8 — so scanning for the FIRST numerics
    # picks up the cast, not `first`. The last three numerics are the three
    # scalar members, which is what we actually want.
    fnums = re.findall(r"0x[0-9A-Fa-f]+|\d+", m.group(1))
    first, last, _yadv = (int(x, 0) for x in fnums[-3:])
    if last - first + 1 != len(advances):
        raise SystemExit(
            f"{symbol}: struct says {last - first + 1} glyphs, table has {len(advances)}"
        )
    return {first + i: a for i, a in enumerate(advances)}, first


FONTS = {alias: load_font(sym) for alias, sym in ALIASES.items()}


def width(s, alias):
    """Adafruit_GFX advance-width sum at size 1."""
    table, first = FONTS[alias]
    total = 0
    for ch in s:
        cp = ord(ch)
        if cp == ord("\n") or cp == ord("\r"):
            continue
        adv = table.get(cp)
        if adv is None:
            # Outside the font's range: GFX draws nothing and advances nothing.
            continue
        total += adv
    return total


def main():
    src = open(MAIN, encoding="utf8").read()

    # textAt("literal", F_FONT, x, ...) — only literals, since runtime strings
    # are handled by the fitting helper instead.
    pat = re.compile(
        r'textAt\(\s*"((?:[^"\\]|\\.)*)"\s*,\s*(F_[A-Z0-9_]+)\s*,\s*(-?\d+)\s*,', re.S
    )

    failures = []
    checked = 0
    for m in pat.finditer(src):
        raw, font, x = m.group(1), m.group(2), int(m.group(3))
        text = raw.encode().decode("unicode_escape")
        w = width(text, font)
        checked += 1
        right = x + w
        if right > PANEL_W:
            line = src[: m.start()].count("\n") + 1
            failures.append((line, text, font, x, w, right))

    print(f"measured {checked} literal textAt() strings against {PANEL_W} px")
    if failures:
        print(f"\n{len(failures)} OVERFLOW:")
        for line, text, font, x, w, right in failures:
            print(
                f"  main.cpp:{line}  x={x} w={w} -> {right}px "
                f"(+{right - PANEL_W})  {font}  {text!r}"
            )
        return 1
    print("all literal strings fit.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
