# Labs Id — Onetap Labs badge firmware

Firmware for the **Onetap Labs Id badge**: an ESP32-S3 + 2.13" e-paper employee
badge that pairs to the [Onetap Labs dashboard](https://onetaplabs.com), pulls
its wearer's task list, and updates itself over the air. Full public
documentation — hardware, wire protocol, OTA — lives at
**[onetaplabs.com/developers/docs/id-badge](https://onetaplabs.com/developers/docs/id-badge)**.
This README covers building and flashing it.

MIT licensed. See [LICENSE](LICENSE).

## What it is

Five buttons, one e-paper panel, no keyboard. On the card face it's just a
badge; press into the menu and it's a small ID card that also plays 2048,
Snake, Tic-Tac-Toe, Game of Life, Simon, and a couple of dice games — and, more
to the point, shows the pipeline of work assigned to whoever's wearing it,
kept current by a nightly-relevant Wi-Fi sync rather than a factory image.

- **ESP32-S3-WROOM-1U-N4R8** (4 MB flash, 8 MB octal PSRAM — PSRAM currently
  disabled, see `platformio.ini`)
- **GDEY0213B74** 2.13" e-paper, 250×122, 4-wire SPI
- 5 tactile buttons: HOME · LEFT · RIGHT · UP · DOWN
- Qwiic (I²C) expansion connector
- USB-C, MCP73831 LiPo charger, AP2112K 3.3 V LDO

Full BOM and schematic notes: the
[hardware doc](https://onetaplabs.com/developers/docs/id-badge/hardware).

## Buttons

One model, everywhere:

| Button | Short press | Long press |
|---|---|---|
| **HOME** | back one level | jump straight to the home card |
| **LEFT** | open Pipeline (from home) | sync — time, identity, projects, tasks |
| **RIGHT** | select | — |
| **UP / DOWN** | scroll a list; DOWN opens the menu from home | — |

## Build

```bash
pip install platformio    # or: brew install platformio
git clone https://github.com/Austin-beep-beep/onetap-id-card
cd onetap-id-card
pio run -e esp32s3_n4r8 -t upload
pio device monitor
```

Three build environments, in `platformio.ini`:

| Env | What it's for |
|---|---|
| `esp32s3_n4r8` | Default. Build and flash this for day-to-day development. |
| `esp32s3_n4r8_insecure` | TLS bring-up only — skips certificate validation so a TLS failure can be told apart from a protocol failure. **Never ship a badge flashed with this.** |
| `esp32s3_n4r8_release` | What gets published for OTA. Identical to the default env except `include/secrets.h` is excluded, so the published image never carries a Wi-Fi password. |

### Wi-Fi credentials (optional)

Most people don't need this — the normal path is on the badge itself:
`Menu → Tools → Wi-Fi Setup → RIGHT`, which puts up a hotspot, shows a QR to
join it, and lets you pick a network from a phone. Credentials land in NVS and
survive reflashing.

`include/secrets.h` (gitignored, never committed) is a developer shortcut so a
freshly-flashed badge can come up already on a known network:

```bash
cp include/secrets.example.h include/secrets.h
# edit include/secrets.h
```

`main.cpp` guards the include with `__has_include`, so the firmware builds
fine without it — the WiFi/OTA screen just reports "not configured."

### Host-side tests

The wire parser is the one piece of this firmware that can fail *silently* — a
bad parse doesn't crash, it puts wrong text on a panel with no debugger
attached. It's covered by tests that run on your machine, not the device:

```bash
python3 test/host/mkharness.py /tmp/harness.cpp
c++ -std=c++17 -O1 -g -fsanitize=undefined -fno-sanitize-recover=all \
    -o /tmp/harness /tmp/harness.cpp
/tmp/harness

python3 test/host/measure.py   # every on-screen string still fits the 250px panel
```

`mkharness.py` extracts the real parser functions verbatim out of `main.cpp` at
generation time, so the tests can't drift out of sync with the firmware. See
[test/host/README.md](test/host/README.md) for what's covered.

## Repo layout

```
src/main.cpp              everything — state machine, drawing, sync, OTA
include/pins.h             GPIO map
include/secrets.example.h  Wi-Fi credential template (copy to secrets.h)
include/onetap_root_ca.h   pinned TLS roots for onetaplabs.com
lib/OneTapEPD/             GxEPD2 panel driver, adapted for the GDEY0213B74
test/host/                 host-side parser tests + the text-fit checker
```

## Over-the-air updates

Pull-only, by design — the badge deep-sleeps and brings its radio up only on
external power, so there's no socket to push to. From the badge:
`Menu → Tools → Check for Update → RIGHT`, on USB power. Full writeup,
including the wire format and the release process on the dashboard side:
[onetaplabs.com/developers/docs/id-badge/updates](https://onetaplabs.com/developers/docs/id-badge/updates).

## Contributing

Issues and PRs welcome. If you're changing the wire parser (`pipeParse`,
`fitEllipsis`, `dueLabel`) or anything `test/host/mkharness.py` extracts by
source markers, run the host tests before opening a PR — a marker that stops
matching fails loudly rather than silently testing nothing.
