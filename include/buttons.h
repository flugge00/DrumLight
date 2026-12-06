#pragma once
#include <Arduino.h>
#include "config.h"

// Physical control board: a maintained on/off power switch, one momentary
// "test all" button, and up to MAX_PRESET_BUTTONS momentary buttons that
// each instantly recall a template or a saved preset. See config.h for pin
// assignments and the compile-time default mapping.
//
// The preset-button -> target mapping starts from PRESET_BUTTON_DEFAULTS in
// config.h, but is then persisted to NVS once reassigned from the web UI's
// Buttons panel, so a firmware reflash doesn't undo a live reassignment.

// Called when the global test button is pressed, so main.cpp can fire every
// configured drum through the normal trigger path.
typedef void (*TestAllCallback)(unsigned long now);

// Configures pins and loads the button->target mapping from NVS (falling
// back to PRESET_BUTTON_DEFAULTS). Call once from setup(), after
// presetsInit().
void buttonsInit(TestAllCallback onTestAll);

// Polls the power switch, test button, and preset buttons (all debounced).
// A preset button press applies its mapped target directly (via presets.h)
// and syncs every connected browser. Non-blocking. Call every loop()
// iteration.
void buttonsUpdate(unsigned long now);

// The physical power switch's debounced state (always true if
// POWER_SWITCH_PIN is NO_PIN). Ignored while the app override is on — use
// lightsOutputEnabled() to decide whether LEDs should actually light.
bool physicalSwitchOn();

// True while the web UI stands in for the control box: its override is on,
// or no physical switch is wired at all. Gates the app's lights toggle and
// its virtual buttons (buttonsPress()/buttonsPressTestAll()).
bool appHasControl();

// Final LED on/off decision: the physical switch, unless appHasControl(),
// in which case the app's lights toggle decides instead. Flipping the
// physical switch while overridden hands control back to it.
bool lightsOutputEnabled();

// The web UI's virtual button box: same effect as pressing physical preset
// button `index` (applies its mapped target and re-syncs every browser).
// Returns false if index is out of range or the button is unassigned.
// Callers are responsible for the appHasControl() check.
bool buttonsPress(uint8_t index);

// Same effect as pressing the physical "test all" button.
void buttonsPressTestAll();

// One preset button's current mapping, for the web UI's Buttons panel.
struct ButtonInfo {
  uint8_t index;
  bool wired;
  ButtonTargetKind kind;
  uint8_t id;
};

// Fills `out` (capacity maxOut, should be >= MAX_PRESET_BUTTONS) with every
// preset button's current mapping. Returns how many were written.
int buttonsGetMapping(ButtonInfo* out, uint8_t maxOut);

// Reassigns preset button `index` to load template/preset `id`, and
// persists it to NVS. Returns false if index is out of range.
bool buttonsSetMapping(uint8_t index, ButtonTargetKind kind, uint8_t id);
