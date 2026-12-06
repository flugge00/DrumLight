#pragma once
#include <FastLED.h>
#include "config.h"

// Runtime-tunable per-drum settings (color/threshold/refractoryMs/flashMs).
// Seeded from DRUMS[]'s default* fields on first boot, then loaded from /
// persisted to NVS (flash) as the user tunes them from the web UI. Reading
// and writing these from outside the main loop task (e.g. the async web
// server's callback) must go through the settingsMux critical section below.
struct DrumSettings {
  CRGB color;
  int threshold;           // mic envelope threshold
  int piezoThreshold;      // piezo envelope threshold (separate scale from the mic's)
  InputSource inputSource; // which sensor currently triggers this drum
  uint16_t refractoryMs;
  uint16_t flashMs;
  AnimMode animMode;
  uint16_t animSpeedMs;
  uint16_t animLength;
};

extern DrumSettings settings[NUM_DRUMS];

// The threshold the drum's active input compares against. Caller must hold
// settingsMux (or be the only writer).
inline int& activeThreshold(DrumSettings& s) {
  return s.inputSource == INPUT_PIEZO ? s.piezoThreshold : s.threshold;
}
extern uint8_t masterBrightness;
// The web UI's lights on/off toggle. Only takes effect while powerOverride
// is set (or no physical switch is wired) — otherwise the physical
// POWER_SWITCH_PIN alone decides. See buttons.h's lightsOutputEnabled().
extern bool lightsEnabled;
// When true, the web UI's lightsEnabled drives LED output and the physical
// power switch is ignored — for running without the control box. Defaults
// to false; flipping the physical switch clears it again.
extern bool powerOverride;
extern portMUX_TYPE settingsMux;

// Loads settings[], masterBrightness, lightsEnabled, and powerOverride from
// NVS, falling back to config.h defaults for anything not yet saved. Call
// once from setup().
void settingsInit();

// Persists drum i's current in-RAM settings[i] to NVS.
void settingsSaveDrum(uint8_t i);

// Persists the current in-RAM masterBrightness to NVS.
void settingsSaveBrightness();

// Sets lightsEnabled and persists it to NVS immediately (no separate
// commit step, since it's a discrete toggle rather than a dragged slider).
void settingsSetLightsEnabled(bool on);

// Sets powerOverride and persists it to NVS immediately, so a rig running
// without the control box comes back up under app control after a reboot.
void settingsSetPowerOverride(bool on);
