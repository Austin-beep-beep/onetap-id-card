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
    "F_MICRO5": "Micro5x7",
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


# The gift deck's prose column: 250 px panel less an 8 px margin each side, and
# the number of lines drawGift() asks drawWrapped() for. Kept in step with
# GIFT_BODY_LINES / the maxW argument in src/main.cpp.
PANEL_H = 122
GIFT_BODY_W = 234
GIFT_BODY_LINES = 5

# Sokoban levels are an 8x8 grid flattened into one string; sokoReset() walks
# exactly this many cells.
SOKO_CELLS = 64

# The buzzer is a magnetic transducer resonant at BUZZER_HZ, and it is close to
# deaf far from that. Tunes are written to bracket it; these bounds are roughly
# an octave and a half either side, which is as far as a note can stray before
# it stops being heard as part of the melody.
BUZZER_RESONANCE_HZ = 2730
NOTE_MIN_HZ = 900
NOTE_MAX_HZ = 4200


def join_literals(expr, defines):
    """C adjacent-string-literal concatenation: `"a" MACRO "b"` -> 'a...b'.

    Returns None if any piece is something this cannot resolve, so an
    unrecognised expression is skipped rather than silently measured as "".
    """
    out = []
    for tok in re.finditer(r'"((?:[^"\\]|\\.)*)"|([A-Za-z_][A-Za-z0-9_]*)', expr):
        lit, sym = tok.group(1), tok.group(2)
        if lit is not None:
            out.append(lit.encode().decode("unicode_escape"))
        elif sym in defines:
            out.append(defines[sym])
        else:
            return None
    return "".join(out) if out else None


def wrap(s, alias, maxW, maxLines):
    """Port of drawWrapped() in src/main.cpp — same greedy break, same give-up.

    Returns (lines_drawn, dropped). `dropped` is the bug: text the panel will
    never show because drawWrapped ran out of lines.
    """
    out, line, p = [], "", 0
    while p < len(s) and len(out) < maxLines:
        sp = s.find(" ", p)
        wlen = (sp - p) if sp != -1 else len(s) - p
        word = s[p : p + wlen]
        cand = (line + " " + word) if line else word
        if width(cand, alias) > maxW and line:
            out.append(line)
            line = word
        else:
            line = cand
        p += wlen
        while p < len(s) and s[p] == " ":
            p += 1
    dropped = p < len(s)
    if line and len(out) < maxLines:
        out.append(line)
    elif line:
        dropped = True
    return out, dropped


def split_functions(src):
    """Yield (name, body, start_offset) for each file-scope function definition.

    Crude but sufficient: a definition starts at a line beginning in column 0 that
    ends in `{`, and runs to the next line that is exactly `}`.
    """
    lines = src.split("\n")
    starts = []
    for i, ln in enumerate(lines):
        m = re.match(r"^(?:static\s+)?[A-Za-z_][\w:<>*&\s]*?\b(\w+)\s*\([^;]*\)\s*\{\s*$", ln)
        if m:
            starts.append((i, m.group(1)))
    for i, name in starts:
        for j in range(i + 1, len(lines)):
            if lines[j] == "}":
                off = sum(len(l) + 1 for l in lines[:i])
                yield name, "\n".join(lines[i:j]), off
                break


def const_locals(body):
    """Integer locals with a single, statically-evaluable assignment.

    Only `int a = <expr>` forms, where <expr> is arithmetic over literals,
    already-resolved locals, and display.width()/height(). Any name that is
    assigned or mutated more than once is dropped — a variable that moves is not
    something a static check may reason about.
    """
    env = {"__W": PANEL_W, "__H": PANEL_H}
    # Comments first, and not as a tidiness measure: a comment explaining
    # "drawn at cx=20" reads to the scanner below as a second assignment to cx,
    # which silently disqualifies the variable and turns the whole check off for
    # that string. Prose must not be parsed as code.
    text = re.sub(r"//[^\n]*", "", body)
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = text.replace("display.width()", "__W").replace("display.height()", "__H")

    counts = {}
    for m in re.finditer(r"\b(\w+)\s*(?:\+\+|--|[-+*/]?=(?!=))", text):
        counts[m.group(1)] = counts.get(m.group(1), 0) + 1

    for m in re.finditer(r"\bint\s+([^;{}()]+);", text):
        for decl in m.group(1).split(","):
            if "=" not in decl:
                continue
            name, _, expr = decl.partition("=")
            name, expr = name.strip(), expr.strip()
            if not re.fullmatch(r"\w+", name) or counts.get(name, 0) != 1:
                continue
            if not re.fullmatch(r"[\w\s+\-*/()]+", expr):
                continue
            try:
                env[name] = int(
                    eval(  # noqa: S307 - arithmetic over a whitelisted charset only
                        compile(expr, "<expr>", "eval"), {"__builtins__": {}}, dict(env)
                    )
                )
            except Exception:
                continue
    return env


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

    # textAt("literal", F_FONT, <local>, ...) — the same check, but where x is a
    # named local rather than a number. This was a blind spot covering 42 call
    # sites, almost all of them the game side panels, and it is where
    # "GAME OVER! RIGHT=Restart" hid: 236 px drawn at cx=20, ending 6 px past the
    # panel. Locals are resolved only when they are assigned exactly once from
    # plain arithmetic, so anything that moves at runtime is skipped rather than
    # guessed at.
    xpat = re.compile(
        r'textAt\(\s*"((?:[^"\\]|\\.)*)"\s*,\s*(F_[A-Z0-9_]+)\s*,\s*([A-Za-z_]\w*)\s*,', re.S
    )
    for fname, body, off in split_functions(src):
        env = const_locals(body)
        for m in xpat.finditer(body):
            raw, font, var = m.group(1), m.group(2), m.group(3)
            if var not in env:
                continue
            text = raw.encode().decode("unicode_escape")
            x = env[var]
            w = width(text, font)
            checked += 1
            if x + w > PANEL_W:
                line = src[: off + m.start()].count("\n") + 1
                failures.append((line, text, font, f"{var}={x}", w, x + w))

    # drawCentered("literal", F_FONT, baseline) — centred text cannot run off the
    # RIGHT edge without also running off the left, so the test is that the whole
    # string is narrower than the panel. It needs checking separately because the
    # gift plaque is built almost entirely out of this call, and its widest line
    # (the name, at F_NAME12) clears the frame by 6 px.
    cpat = re.compile(
        r'drawCentered\(\s*(?:"((?:[^"\\]|\\.)*)"|([A-Z_][A-Z0-9_]*))\s*,\s*(F_[A-Z0-9_]+)\s*,',
        re.S,
    )
    # #define NAME "value" — so drawCentered(GIFT_NAME, ...) is measured as the
    # string it actually expands to rather than skipped.
    defines = dict(
        re.findall(r'^\s*#define\s+([A-Z_][A-Z0-9_]*)\s+"((?:[^"\\]|\\.)*)"\s*$', src, re.M)
    )
    for m in cpat.finditer(src):
        raw, sym, font = m.group(1), m.group(2), m.group(3)
        if raw is None:
            if sym not in defines:
                continue  # not a literal we can resolve; runtime strings clip elsewhere
            raw = defines[sym]
        text = raw.encode().decode("unicode_escape")
        w = width(text, font)
        checked += 1
        if w > PANEL_W:
            line = src[: m.start()].count("\n") + 1
            failures.append((line, text, font, "centred", w, w))

    # giftBody("..." MACRO "...") — word-wrapped prose, which fails in a way the
    # checks above cannot see. drawWrapped() stops at maxLines and returns; the
    # words past the last line are not truncated with an ellipsis, they are just
    # never drawn. A paragraph three words too long renders as a sentence that
    # stops mid-thought and looks deliberate. So re-run the wrap here.
    for m in re.finditer(r"giftBody\(\s*((?:[^();]|\([^()]*\))*?)\s*\)\s*;", src, re.S):
        text = join_literals(m.group(1), defines)
        if text is None:
            continue
        lines, dropped = wrap(text, "F_BOLD8", GIFT_BODY_W, GIFT_BODY_LINES)
        checked += 1
        if dropped:
            line = src[: m.start()].count("\n") + 1
            shown = " ".join(lines)
            failures.append(
                (line, f"...{text[len(shown):][:40]!r} NEVER DRAWN", "F_BOLD8",
                 f"{len(lines)}ln", 0, 0)
            )

    # GIFT_TEAM[] — the roster on the gift badge's team card. This is checked
    # because it is the one table someone is expected to edit by hand before
    # flashing, and it is drawn by giftRow(): name in F_BOLD8 from x=8, role
    # right-aligned in F_BODY, 8 px between them. A name wider than what is left
    # is ellipsised, so a real person's name silently becomes "Christopher D...".
    m = re.search(r"GIFT_TEAM\[\]\s*=\s*\{(.*?)\};", src, re.S)
    if m:
        for row in re.finditer(
            r'\{\s*"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*\}', m.group(1)
        ):
            name, role = (g.encode().decode("unicode_escape") for g in row.groups())
            avail = PANEL_W - 16 - width(role, "F_BODY") - 8
            nw = width(name, "F_BOLD8")
            checked += 1
            if nw > avail:
                line = src[: m.start()].count("\n") + 1
                failures.append(
                    (line, f"{name!r} beside {role!r}", "F_BOLD8", "roster", nw, nw - avail + PANEL_W)
                )

    # sokoLevels[] — each level is an 8x8 grid written as eight adjacent string
    # literals that the compiler concatenates into one 64-char run. Nothing
    # checks that each literal is 8 characters, and a row one space short does
    # not fail to compile, does not crash, and does not necessarily even look
    # wrong: the deficit is absorbed by whatever follows, silently sliding every
    # later row one cell left. L3 shipped 63 characters. sokoReset() then reads
    # l[63], which lands on the string's NUL terminator.
    m = re.search(r"sokoLevels\[\]\s*=\s*\{(.*?)\n\};", src, re.S)
    if m:
        body = re.sub(r"//[^\n]*", "", m.group(1))
        for n, part in enumerate(p for p in body.split(",") if p.strip()):
            grid = "".join(
                lit.encode().decode("unicode_escape")
                for lit in re.findall(r'"((?:[^"\\]|\\.)*)"', part)
            )
            checked += 1
            players = grid.count("@")
            boxes = sum(grid.count(c) for c in "$OD")
            targets = sum(grid.count(c) for c in ".od")
            why = []
            if len(grid) != SOKO_CELLS:
                why.append(f"{len(grid)} chars, want {SOKO_CELLS}")
            if players != 1:
                why.append(f"{players} players, want 1")
            if boxes != targets:
                why.append(f"{boxes} boxes vs {targets} targets")
            if why:
                line = src[: m.start()].count("\n") + 1
                failures.append(
                    (line, f"sokoLevels[{n}]: " + "; ".join(why), "-", "level", 0, 0)
                )

    # Tune tables. A mistyped frequency does not fail to compile and does not
    # crash — it plays a note nobody can hear, or a screech, and only on the
    # hardware. Same failure class as the Sokoban levels: data that looks right
    # in the source and is wrong in the field.
    notes = {
        name: int(hz)
        for name, hz in re.findall(r"#define\s+(N_[A-Z0-9]+)\s+(\d+)", src)
    }
    for m in re.finditer(r"static const Note (T_\w+)\[\]\s*=\s*\{(.*?)\n\};", src, re.S):
        tune, body = m.group(1), re.sub(r"//[^\n]*", "", m.group(2))
        pitches = re.findall(r"\{\s*(N_\w+)\s*,\s*(\d+)\s*\}", body)
        checked += 1
        if not pitches:
            failures.append((src[: m.start()].count("\n") + 1, f"{tune}: no notes parsed", "-", "tune", 0, 0))
            continue
        for sym, _ms in pitches:
            hz = notes.get(sym)
            if hz is None:
                why = f"{tune}: {sym} is not in the note table"
            elif hz and not (NOTE_MIN_HZ <= hz <= NOTE_MAX_HZ):
                why = (f"{tune}: {sym} is {hz} Hz, outside {NOTE_MIN_HZ}-{NOTE_MAX_HZ} "
                       f"(buzzer resonates at {BUZZER_RESONANCE_HZ})")
            else:
                continue
            failures.append((src[: m.start()].count("\n") + 1, why, "-", "tune", 0, 0))

    print(f"measured {checked} literal textAt()/drawCentered()/giftBody()/GIFT_TEAM/sokoLevels/tune items against {PANEL_W} px")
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
