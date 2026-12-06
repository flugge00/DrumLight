# DrumLight

Strike a drum, its LED strip flashes. ESP32 + MAX4466 mic(s) for hit detection,
WS2812B addressable LED strip(s) for the flash, and a phone-friendly web control
panel hosted by the ESP32 itself (its own WiFi network — no router or app needed).
Built to start with one drum and scale to a few more on the same ESP32.

See [requirements.md](requirements.md) for the full design (architecture, wiring/power
plan, BOM, and why the drum count tops out at 4 on one board).

![DrumLight web control panel — demo mode showing four drums, animation modes, presets, and button mapping](docs/screenshots/web-ui-dashboard.png)
*The web control panel in its built-in offline demo mode (opens automatically when there's no device to connect to) — the real thing looks the same, driven by live data.*

## Features

- Per-drum mic-based hit detection (envelope follower + threshold + refractory period).
- 11 LED animation modes per drum — flash, chase (single/double/persist), rainbow,
  color-cycle, ember, sparkle, ripple, strobe — see [include/config.h](include/config.h)
  for what each one does.
- Web control panel served by the ESP32 (connect to its WiFi AP, no internet/app
  required): live per-drum tuning of color/threshold/timing/animation, a real-time
  envelope graph for threshold tuning, master brightness, and a "test hit" button per
  drum.
- Presets: 5 built-in look templates plus up to 8 user-saved presets, each capturing
  every drum's color + animation in one snapshot.
- Optional physical control board: a maintained power switch, a "test all drums"
  button, and up to 5 momentary buttons that instantly recall a template/preset —
  reassignable live from the web UI, no reflash needed.
- All tunable settings (per-drum color/threshold/refractory/flash/animation, master
  brightness, lights on/off, preset-button mapping, saved presets) persist to flash
  (NVS), so they survive a power cycle.

## Build & flash

1. Install the [PlatformIO extension](https://platformio.org/install/ide?install=vscode) for VS Code.
2. Open this folder in VS Code — PlatformIO will detect `platformio.ini` automatically.
3. Connect the ESP32 over USB.
4. PlatformIO toolbar: Build (checkmark), then Upload (arrow) to flash the firmware.
5. **Upload the web UI too:** PlatformIO sidebar → Project Tasks → `esp32dev` →
   Platform → **Upload Filesystem Image**. This flashes [data/index.html](data/index.html)
   to the ESP32's LittleFS filesystem — without this step the device boots and detects
   hits fine, but the control panel won't load. Re-run it whenever `data/index.html`
   changes.
6. Open the Serial Monitor at 115200 baud for debug output (it also prints the AP's
   IP on boot).

## Using it

1. On a phone/laptop, connect to the WiFi network `DrumLight` (password `drumlight` —
   see [Configuration](#configuration) to change this).
2. Open `http://192.168.4.1` (or `http://drumlight.local`) in a browser — most phones
   will auto-prompt this as a captive portal login page.
3. Tune each drum's color, strike sensitivity, flash timing, and animation live; use
   "Test hit" to preview without striking the drum. Changes apply immediately and are
   saved to flash when you commit them from the UI.
4. Save the current look as a preset, or load one of the built-in templates, from the
   Presets panel.

## Wiring

![DrumLight wiring diagram — ESP32, swappable mic/piezo sensor input, level shifter, WS2812B strip, and the optional control board's buttons](docs/diagrams/wiring-diagram.png)

Reference wiring for one drum (swappable mic/piezo input) plus the optional physical control board, matching the
pins in `config.h`. Full parts list, power-supply sizing, and wiring-gauge guidance:
[requirements.md §7–8](requirements.md#7-hardware--bill-of-materials).

## Configuration

Compile-time setup lives in [include/config.h](include/config.h): number of drums,
pins, LED counts, animation defaults, the control-board button/switch pins, WiFi AP
name/password, and the LED power budget.

Add a second drum by bumping `NUM_DRUMS` (up to 4) and adding a row to `DRUMS[]` — no
other code changes needed. Per-drum color/threshold/refractory/flash/animation values
in `DRUMS[]` are only **first-boot defaults**; once the device has booted once, those
are tunable live from the web UI and persisted to NVS, so editing them in `config.h`
afterwards has no effect until NVS is wiped.

Start with the default `threshold` and watch the web UI's live envelope graph (or the
Serial Monitor) while tapping the drum; raise it if it triggers on ambient noise, lower
it if real hits are missed. The MAX4466's onboard gain trimpot is the other sensitivity
knob — start at roughly midway.

### Piezo sensor (swappable with the mic)

Each drum has **one** sensor input (Drum 1: `GPIO32`) on a 3-pin connector. You can plug
either the mic or a piezo disc into it, so you can swap between them without rewiring.
After swapping, set that drum's **Input** toggle (Mic | Piezo) in the web UI to match.
The firmware then uses the right detector for that sensor and that sensor's own
threshold, so swapping back needs no retuning. A piezo feels the drum's vibration
directly, so loud music and the other drums don't bleed in the way they can with a mic.

The toggle must match what's plugged in. A mic rests at mid-scale, so Piezo mode with a
mic plugged in fires constantly, and Mic mode with a piezo barely triggers.

The board side needs no extra parts: GPIO32, 3V3 and GND go straight to the connector.
The mic plugs in directly. A bare piezo can produce tens of volts on a hard hit, and the
ESP32 pin takes 3.3V max, so the piezo carries its own cutoff circuit in its plug or cable
(or on a small piece of perfboard right behind the plug):

```
  ESP32 side        3-pin connector        Piezo side (built into the piezo's plug/cable)
                       ┌─────┐
  GPIO32 ──────────────┤ SIG ├────┬──────────────/\/\/──────┬──────────── Piezo red (+)
                       │     │    │              10 kΩ      │
                       │     │  D1 1N4007 (band → 3V3)      │
  3V3 ─────────────────┤ 3V3 ├────┘                       1 MΩ
                       │     │    ┌── SIG                   │
                       │     │  D2 1N4007 (band → SIG)      │
  GND ─────────────────┤ GND ├────┴─────────────────────────┴──────────── Piezo black (−)
                       └─────┘

  Mic (MAX4466), plugs in directly:  OUT → SIG,  VCC → 3V3,  GND → GND
```

D1 sits between the SIG and 3V3 pins, and D2 between GND and SIG, both on the plug side
of the 10 kΩ. D1 needs 3V3, so the piezo plug uses all 3 pins.

- **1 MΩ** across the piezo: drains it back to 0V between hits. A lower value (e.g.
  470 kΩ) is less sensitive.
- **10 kΩ in series**: limits the current into the diodes and the pin (22 kΩ also fine).
- **D1 + D2** (any small diode, e.g. 1N4007 / 1N4148): clip spikes. D1 clips anything
  above about 3.9V into 3V3, and D2 clips anything below about −0.6V to GND. The band
  (stripe) marks the cathode, and both bands point "up", toward the higher voltage.
  Schottky diodes (BAT85 / 1N5817) clip tighter. A single 3.3V Zener from SIG to GND
  (stripe toward SIG) can replace both, and then the piezo plug only needs SIG and GND.
- **Connector**: a keyed 3-pin connector (JST-XH, a GX12 aviation plug, or a 3-pin
  Dupont header). Swap sensors with the power off, or add ~100 Ω in the board's 3V3 line
  to the connector so a brief short while plugging can't reset the ESP32. Avoid 3.5 mm
  audio jacks, because their contacts short against each other while the plug slides in.

Mount the piezo disc brass side down against the shell or the inside of the hoop, taped
or hot-glued, and away from the LED strip's power wires. Use short leads, twisted or
shielded if they run more than ~30 cm. Drums 2–4 repeat the same connector on
`GPIO33/34/35` (the `inputPin` column of `DRUMS[]` in [include/config.h](include/config.h)).

### Fake-triggering a hit for testing

No wiring needed — every drum has a "Test hit" button in the web UI, which fires the
exact same flash animation a real mic hit would.

For a physical option, wire a momentary push button between `GLOBAL_TEST_BUTTON_PIN`
(set in `config.h`, default `GPIO25`) and `GND` — the ESP32's internal pull-up handles
the rest, no resistor needed. Pressing it fires every configured drum at once, through
the same trigger path as a real hit. Set `GLOBAL_TEST_BUTTON_PIN` to `NO_PIN` to leave
it unwired.
