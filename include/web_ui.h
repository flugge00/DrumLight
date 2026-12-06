#pragma once
#include <Arduino.h>
#include "config.h"

// Called when the web UI's "Test hit" button fires for drum i, so main.cpp
// can run it through the same trigger path as a real mic/button hit.
typedef void (*TestHitCallback)(uint8_t drumIndex);

// Called when the web UI's "Auto threshold" button fires for drum i, so
// main.cpp can start a calibration listen window.
typedef void (*AutoThresholdCallback)(uint8_t drumIndex);

// Mounts LittleFS, brings up the Wi-Fi AP + captive portal + mDNS, and
// starts the web server and WebSocket. Call once from setup(), after
// settingsInit().
void webUiInit(TestHitCallback onTestHit, AutoThresholdCallback onAutoThreshold);

// Broadcasts telemetry (on its own throttled interval) and pumps the
// captive-portal DNS responder. Call every loop() iteration.
void webUiLoop(unsigned long now);

// Feeds drum i's envelope into the telemetry stream as a peak-hold: each
// broadcast sends the max value seen since the previous one, so short spikes
// that trigger a hit between telemetry ticks still show on the graph. Call
// from the detection loop every iteration, on the same task as webUiLoop().
void webUiSetEnvelope(uint8_t i, int envelope);

// Flags that drum i just fired, so connected clients can show a hit marker.
// Call from triggerHit() for both real and test hits.
void webUiNotifyHit(uint8_t i);

// Feeds drum i's auto-threshold calibration progress into the telemetry
// stream, so the UI can show a live countdown + hit count while listening.
// Call every loop iteration a drum is calibrating (see main.cpp's
// updateCalibration()).
void webUiSetCalibProgress(uint8_t i, uint16_t remainingMs, uint8_t hitsDetected);

// Announces that drum i's calibration listen window has just started/ended.
void webUiNotifyCalibStart(uint8_t i, uint16_t durationMs);
void webUiNotifyCalibDone(uint8_t i, bool success, int threshold, uint8_t hitsDetected);

// Re-syncs every connected browser with the full current state (drums,
// presets, button mapping, etc). Call after anything changes state outside
// of a browser's own request — e.g. a physical preset button being pressed.
void webUiNotifyStateChanged();

// Pushes just the lights on/off state (physical switch, override, app
// toggle) to every connected browser. Call after the physical power switch
// changes — cheaper than a full re-sync and doesn't reset the scope graphs.
void webUiNotifyPowerChanged();
