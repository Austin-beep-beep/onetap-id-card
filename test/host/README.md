# Host-side parser tests

The badge's wire parser is the one piece of this firmware that can fail
*silently*: a bad parse doesn't crash, it just puts wrong text on an e-paper
panel that has no debugger attached and may be sitting in someone's pocket. So
it gets tested on the host, where a failure is a line of output instead of a
field report.

```bash
python3 test/host/mkharness.py /tmp/harness.cpp
c++ -std=c++17 -O1 -g -fsanitize=undefined -fno-sanitize-recover=all \
    -o /tmp/harness /tmp/harness.cpp
/tmp/harness
```

`mkharness.py` **extracts the function bodies verbatim from `src/main.cpp`** at
generation time — `pipeParse`, `dueLabel`, `fitEllipsis`, and the `PipeCache`
structs — and wraps them in stubs for the Arduino/NVS bits. It tests the code as
written, not a re-typed copy, so it cannot drift out of sync with the firmware.
If you rename or reshape those functions, `mkharness.py`'s `grab()` markers need
updating and it will fail loudly rather than test nothing.

## What it covers

- A **real captured server response** (drop one at `/tmp/sync.txt`; get it with
  the `curl` in the plan's Phase 1) — field extraction, counts, clock adoption.
- **Truncation never clobbers a good cache.** This is the important one. A
  response cut off mid-flight must be rejected on the missing `.` terminator and
  leave the previous task list intact, because a half-written cache survives deep
  sleep and would be shown as fact for days.
- Malformed rows, declared-count mismatches, a server over-sending past
  `PIPE_MAX`, empty lists, identity-only bodies from `/pair/confirm`.
- **Forward compatibility** — unknown line tags must be ignored, not fatal, so a
  newer server can add fields without bricking older badges in the field.
- Oversized fields clamping into the fixed buffers.
- `fitEllipsis` never exceeding the label width budget, which is what stops a
  long task title from running underneath the right-aligned due-date column.

- **Project progress (`P` lines)** — parsing, `done > total` clamping, a zero
  total (which would divide by zero when drawing the bar), nameless rows, and
  over-sending past `PROJ_MAX`.
- **Interop with the real server.** One fixture is the literal byte output of
  the dashboard's `encodeSync()`, captured with node. The two ends of this
  protocol live in different repos and different languages; that fixture is the
  only thing that fails when they drift apart.

## measure.py — text that runs off the panel

```bash
python3 test/host/measure.py
```

Separate tool, different failure mode. Nothing on this device clips: Adafruit
GFX with `setTextWrap(false)` draws straight past the right edge and the rest of
the glyphs are simply lost. `measure.py` parses the real `GFXglyph` advance
widths out of `include/fonts/` and checks every literal `textAt()` string in
`main.cpp` against the 250 px panel, exiting non-zero on any that would overflow.

It found 12 on its first run, including `"RIGHT = check again  HOME = back"` at
295 px — the gaps in those prompts had been tuned by counting spaces. Runtime
strings (profile names, project titles, server messages) can't be checked
statically and go through `textAtFit()` instead.

UBSan, not ASan: AddressSanitizer's runtime hangs during shadow-memory init on
current macOS (`InitializeShadowMemory` → `dyld_shared_cache_iterate`), which is
an ASan/OS problem and nothing to do with this code.
