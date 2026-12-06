#include <Arduino.h>
#include <FastLED.h>
#include <math.h>
#include "config.h"
#include "settings.h"
#include "presets.h"
#include "web_ui.h"
#include "buttons.h"

// Per-drum runtime state (envelope follower + flash animation).
struct DrumState {
  InputSource activeSource = INPUT_MIC;  // input the detector state below was built from
  float dcOffset = 2048.0f;  // mic only: starts near mid-scale of a 12-bit ADC
  float envelope = 0.0f;
  unsigned long lastHitMs = 0;
  unsigned long flashStartMs = 0;
  bool flashing = false;
  unsigned long prevAnimStart = (unsigned long)-1;  // last flashStartMs a chase render saw, to detect a fresh trigger

  // Auto-threshold calibration (see startAutoThreshold()/updateCalibration()
  // below). Idle unless calibrating is true.
  bool calibrating = false;
  unsigned long calibEndMs = 0;
  float calibBaseline = 0.0f;   // slow-tracking noise floor over the listen window
  float calibPeakVal = 0.0f;    // in-progress candidate hit peak, 0 when not inside one
  unsigned long calibLastPeakMs = 0;
  float calibPeaks[AUTO_THRESHOLD_MAX_HITS];
  uint8_t calibPeakCount = 0;
};

static DrumState states[NUM_DRUMS];

// One LED buffer per possible drum slot. FastLED needs the data pin as a
// compile-time template parameter, so slots (and their addLeds<> calls
// below) are fixed at 4 even if NUM_DRUMS is smaller.
static CRGB ledSlot0[MAX_LEDS_PER_STRIP];
static CRGB ledSlot1[MAX_LEDS_PER_STRIP];
static CRGB ledSlot2[MAX_LEDS_PER_STRIP];
static CRGB ledSlot3[MAX_LEDS_PER_STRIP];
static CRGB* const ledSlots[4] = {
  ledSlot0, ledSlot1, ledSlot2, ledSlot3
};

// Starts drum i's flash animation. Shared by real hits (mic threshold), the
// physical test button, and the web UI's "Test hit" button, so none of them
// are distinguishable downstream.
static void triggerHit(uint8_t i, unsigned long now) {
  DrumState& st = states[i];
  st.flashing = true;
  st.flashStartMs = now;
  st.lastHitMs = now;
  webUiNotifyHit(i);
}

// Bridges the web UI's "Test hit" button (which only knows a drum index)
// to triggerHit (which wants a timestamp too).
static void handleWebTestHit(uint8_t i) {
  triggerHit(i, millis());
}

// Fires every configured drum at once, for the physical "test all" button.
static void handleTestAll(unsigned long now) {
  for (uint8_t i = 0; i < NUM_DRUMS; i++) triggerHit(i, now);
}

// Rebuilds drum i's detector state for input src: called at boot and
// whenever the web UI switches the drum between mic and piezo. Seeds the
// mic's DC bias from a real reading (so the follower doesn't spend seconds
// converging from mid-scale and fire false hits meanwhile), blanks hits for
// one refractory period, and abandons any calibration in progress, since its
// peaks were measured on the other input's scale.
static void resetDetection(uint8_t i, InputSource src, unsigned long now) {
  DrumState& st = states[i];
  st.activeSource = src;
  st.envelope = 0.0f;
  st.lastHitMs = now;
  if (src == INPUT_MIC) st.dcOffset = (float)analogRead(DRUMS[i].inputPin);
  if (st.calibrating) {
    st.calibrating = false;
    webUiNotifyCalibDone(i, false, 0, 0);
  }
}

// Starts a fresh AUTO_THRESHOLD_LISTEN_MS calibration window for drum i.
// Resets the peak tracker; updateCalibration() drives it to completion.
static void startAutoThreshold(uint8_t i, unsigned long now) {
  DrumState& st = states[i];
  st.calibrating = true;
  st.calibEndMs = now + AUTO_THRESHOLD_LISTEN_MS;
  st.calibBaseline = st.envelope;
  st.calibPeakVal = 0.0f;
  st.calibLastPeakMs = 0;
  st.calibPeakCount = 0;
  webUiNotifyCalibStart(i, AUTO_THRESHOLD_LISTEN_MS);
}

// Bridges the web UI's "Auto threshold" button (which only knows a drum
// index) to startAutoThreshold (which wants a timestamp too).
static void handleWebAutoThreshold(uint8_t i) {
  if (i < NUM_DRUMS) startAutoThreshold(i, millis());
}

void setup() {
  Serial.begin(115200);

  analogReadResolution(12);       // 0-4095
  analogSetAttenuation(ADC_11db); // ~0-3.3V input range

  settingsInit();
  presetsInit();

#if NUM_DRUMS > 0
  FastLED.addLeds<WS2812B, LED_PIN_0, GRB>(ledSlots[0], DRUMS[0].ledCount);
#endif
#if NUM_DRUMS > 1
  FastLED.addLeds<WS2812B, LED_PIN_1, GRB>(ledSlots[1], DRUMS[1].ledCount);
#endif
#if NUM_DRUMS > 2
  FastLED.addLeds<WS2812B, LED_PIN_2, GRB>(ledSlots[2], DRUMS[2].ledCount);
#endif
#if NUM_DRUMS > 3
  FastLED.addLeds<WS2812B, LED_PIN_3, GRB>(ledSlots[3], DRUMS[3].ledCount);
#endif

  FastLED.setMaxPowerInVoltsAndMilliamps(LED_SUPPLY_VOLTS, LED_SUPPLY_MILLIAMPS);
  FastLED.setBrightness(masterBrightness);
  FastLED.clear(true);

  for (uint8_t i = 0; i < NUM_DRUMS; i++) {
    pinMode(DRUMS[i].inputPin, INPUT);
    InputSource src;
    portENTER_CRITICAL(&settingsMux);
    src = settings[i].inputSource;
    portEXIT_CRITICAL(&settingsMux);
    resetDetection(i, src, millis());
  }

  webUiInit(handleWebTestHit, handleWebAutoThreshold);
  buttonsInit(handleTestAll);
}

// Reads one drum's input pin as whichever sensor its web-UI "Input" toggle
// says is plugged in (mic or piezo), updates its envelope, and triggers a hit if the envelope crosses
// that input's threshold and the refractory period has elapsed.
// Non-blocking.
static void updateDetection(uint8_t i, unsigned long now) {
  const DrumConfig& cfg = DRUMS[i];
  DrumState& st = states[i];

  InputSource src;
  int threshold;
  uint16_t refractoryMs;
  portENTER_CRITICAL(&settingsMux);
  src = settings[i].inputSource;
  threshold = activeThreshold(settings[i]);
  refractoryMs = settings[i].refractoryMs;
  portEXIT_CRITICAL(&settingsMux);

  if (src != st.activeSource) resetDetection(i, src, now);

  if (src == INPUT_PIEZO) {
    // Piezo rests at 0V: no bias to remove. Take the peak of a few quick
    // reads so a spike only a few ms long isn't missed, then peak-hold it
    // (instant attack, exponential release).
    int peak = 0;
    for (uint8_t k = 0; k < PIEZO_SAMPLES_PER_LOOP; k++) {
      int raw = analogRead(cfg.inputPin);
      if (raw > peak) peak = raw;
    }
    if (peak > st.envelope) st.envelope = (float)peak;
    else st.envelope += PIEZO_RELEASE_ALPHA * (peak - st.envelope);
  } else {
    int raw = analogRead(cfg.inputPin);

    // Slowly track the mic's resting DC bias, then rectify + smooth to get a
    // "loudness" envelope we can compare against a fixed threshold.
    st.dcOffset += DC_TRACK_ALPHA * (raw - st.dcOffset);
    float rectified = fabsf(raw - st.dcOffset);
    st.envelope += ENVELOPE_ALPHA * (rectified - st.envelope);
  }

  webUiSetEnvelope(i, (int)st.envelope);

  if (st.envelope > threshold && (now - st.lastHitMs) > refractoryMs) {
    triggerHit(i, now);
  }
}

// Advances drum i's auto-threshold listen window, if one is running (see
// startAutoThreshold()). Watches the envelope updateDetection() just
// computed for hit-shaped peaks above a slow-adapting noise floor — this
// runs independently of whatever threshold is currently configured, since
// the point is to replace it. On timeout, sets the threshold from the
// softest hit seen (so every hit played during calibration would trigger)
// and persists it. Non-blocking.
static void updateCalibration(uint8_t i, unsigned long now) {
  DrumState& st = states[i];
  if (!st.calibrating) return;

  // Track the resting noise floor, but don't let an in-progress hit drag it
  // upward — only adapt while the envelope is near the current floor.
  if (st.envelope < st.calibBaseline * 1.5f + 5.0f) {
    st.calibBaseline += 0.01f * (st.envelope - st.calibBaseline);
  }
  float onLevel = st.calibBaseline * 2.5f + 15.0f;
  float offLevel = st.calibBaseline * 1.5f + 8.0f;

  if (st.calibPeakVal > 0.0f) {
    // Inside a candidate hit: track its peak until the envelope decays back
    // down past the (lower) exit level, then record it.
    if (st.envelope > st.calibPeakVal) st.calibPeakVal = st.envelope;
    if (st.envelope < offLevel) {
      if (st.calibPeakCount < AUTO_THRESHOLD_MAX_HITS) {
        st.calibPeaks[st.calibPeakCount++] = st.calibPeakVal;
      }
      st.calibLastPeakMs = now;
      st.calibPeakVal = 0.0f;
    }
  } else if (st.envelope > onLevel && (now - st.calibLastPeakMs) > AUTO_THRESHOLD_MIN_GAP_MS) {
    st.calibPeakVal = st.envelope;
  }

  webUiSetCalibProgress(i, (uint16_t)(now < st.calibEndMs ? st.calibEndMs - now : 0), st.calibPeakCount);

  if (now < st.calibEndMs) return;

  st.calibrating = false;
  if (st.calibPeakCount == 0) {
    webUiNotifyCalibDone(i, false, 0, 0);
    return;
  }

  float minPeak = st.calibPeaks[0];
  for (uint8_t k = 1; k < st.calibPeakCount; k++) minPeak = min(minPeak, st.calibPeaks[k]);

  int newThreshold = (int)(minPeak * AUTO_THRESHOLD_MARGIN);
  newThreshold = max(newThreshold, (int)(st.calibBaseline * 2.0f + 15.0f));
  // Mic envelope is rectified around mid-scale (max ~2048); piezo reads
  // straight from 0V, so it can use the ADC's full range.
  int maxThreshold = st.activeSource == INPUT_PIEZO ? 4095 : 2048;
  newThreshold = constrain(newThreshold, 10, maxThreshold);

  // resetDetection() aborts calibration on an input switch, so the active
  // input is still the one these peaks were measured on.
  portENTER_CRITICAL(&settingsMux);
  activeThreshold(settings[i]) = newThreshold;
  portEXIT_CRITICAL(&settingsMux);
  settingsSaveDrum(i);

  webUiNotifyCalibDone(i, true, newThreshold, st.calibPeakCount);
}

// Returns a copy of c scaled by s (nscale8_video mutates in place, so this
// keeps callers from having to worry about that when composing colors).
static inline CRGB scaled(CRGB c, uint8_t s) {
  c.nscale8_video(s);
  return c;
}

static inline uint16_t wrapIndex(int idx, uint16_t count) {
  int c = (int)count;
  return (uint16_t)(((idx % c) + c) % c);
}

// Renders one hit-triggered chase sweep for drum i. Idle (off) until
// st.flashing goes true (set by triggerHit — same flag FLASH uses), then
// runs exactly one pass and stops; a new hit mid-sweep restarts it from the
// top, same as FLASH restarting its decay. Never free-runs between hits.
//
// doubleSided: two comets launch from pixel 0 and travel opposite ways
// around the strip, each covering half of it, meeting at the far side.
// persist: swept pixels are set solid and left on (instead of a fading
// comet tail) until the sweep completes, then the whole strip holds and
// fades out together over flashMs — "they all go away together".
static void renderChase(uint8_t i, unsigned long now, CRGB color, uint16_t flashMs,
                         uint16_t animSpeedMs, uint16_t animLength,
                         bool doubleSided, bool persist) {
  DrumState& st = states[i];
  CRGB* leds = ledSlots[i];
  uint16_t count = DRUMS[i].ledCount;
  if (count == 0) return;

  // A fresh trigger (flashStartMs just changed) always starts from a clean
  // buffer, so leftovers from a previous sweep/color never bleed in.
  if (st.prevAnimStart != st.flashStartMs) {
    fill_solid(leds, count, CRGB::Black);
    st.prevAnimStart = st.flashStartMs;
  }

  if (!st.flashing) {
    if (!persist) fadeToBlackBy(leds, count, 40); // let any residual comet tail keep decaying
    return;
  }

  unsigned long elapsed = now - st.flashStartMs;
  uint16_t travelMs = max((uint16_t)ANIM_SPEED_MIN_MS, animSpeedMs);
  uint16_t travelPixels = doubleSided ? (uint16_t)(count / 2) : count;
  uint16_t trailLen = (uint16_t)constrain((int)animLength, 1, (int)count);

  if (persist) {
    unsigned long totalMs = (unsigned long)travelMs + flashMs;
    if (elapsed >= totalMs) {
      st.flashing = false;
      fill_solid(leds, count, CRGB::Black);
      return;
    }
    float travelFrac = min(1.0f, (float)elapsed / (float)travelMs);
    uint16_t headOffset = (uint16_t)(travelFrac * travelPixels);
    for (uint16_t k = 0; k <= headOffset; k++) {
      leds[wrapIndex(k, count)] = color;
      if (doubleSided) leds[wrapIndex(-(int)k, count)] = color;
    }
    if (elapsed >= travelMs) {
      unsigned long holdElapsed = elapsed - travelMs;
      uint8_t level = 255 - (uint8_t)min((unsigned long)255, (255UL * holdElapsed) / max((uint16_t)1, flashMs));
      nscale8_video(leds, count, level);
    }
  } else {
    if (elapsed >= travelMs) {
      st.flashing = false; // sweep done; idle path above fades the tail out over subsequent frames
      fadeToBlackBy(leds, count, 40);
      return;
    }
    fadeToBlackBy(leds, count, 40);
    float travelFrac = (float)elapsed / (float)travelMs;
    int headOffset = (int)(travelFrac * travelPixels);
    for (uint16_t k = 0; k < trailLen; k++) {
      int off = headOffset - (int)k;
      if (off < 0) continue; // comet hasn't traveled this far yet
      leds[wrapIndex(off, count)] = color;
      if (doubleSided) leds[wrapIndex(-off, count)] = color;
    }
  }
}

// Renders ANIM_RIPPLE for drum i: a dim solid base glow at rest, and on a
// hit a bright band travels from the center out to both ends of the strip,
// fading back down to the base glow behind it as it goes. Never fully dark.
static void renderRipple(uint8_t i, unsigned long now, CRGB color, uint16_t flashMs,
                          uint16_t animSpeedMs, uint16_t animLength) {
  DrumState& st = states[i];
  CRGB* leds = ledSlots[i];
  uint16_t count = DRUMS[i].ledCount;
  if (count == 0) return;

  const uint8_t floorLevel = 22; // dim idle base glow, ~9% brightness
  fill_solid(leds, count, scaled(color, floorLevel));
  if (!st.flashing) return;

  uint16_t travelMs = max((uint16_t)ANIM_SPEED_MIN_MS, animSpeedMs);
  uint16_t waveWidth = (uint16_t)constrain((int)animLength, 1, (int)count);
  int center = count / 2;
  int maxDist = max(center, (int)count - center);

  unsigned long elapsed = now - st.flashStartMs;
  unsigned long totalMs = (unsigned long)travelMs + flashMs;
  if (elapsed >= totalMs) {
    st.flashing = false;
    return;
  }

  float travelFrac = min(1.0f, (float)elapsed / (float)travelMs);
  int front = (int)(travelFrac * maxDist);
  unsigned long fadeElapsed = elapsed > travelMs ? elapsed - travelMs : 0;
  uint8_t fadeLevel = 255 - (uint8_t)min((unsigned long)255, (255UL * fadeElapsed) / max((uint16_t)1, flashMs));

  for (int d = 0; d <= front; d++) {
    int distFromFront = front - d;
    uint8_t level = (distFromFront < (int)waveWidth) ? 255 : fadeLevel;
    level = max(level, floorLevel);
    CRGB c = scaled(color, level);
    int idxPos = center + d, idxNeg = center - d;
    if (idxPos >= 0 && idxPos < (int)count) leds[idxPos] = c;
    if (idxNeg >= 0 && idxNeg < (int)count) leds[idxNeg] = c;
  }
}

// Renders ANIM_STROBE for drum i: fully off at rest, a hit fires a rapid
// on/off strobe burst (period from animSpeedMs) for flashMs total, easing
// out over its last 30% instead of cutting off abruptly.
static void renderStrobe(uint8_t i, unsigned long now, CRGB color, uint16_t flashMs, uint16_t animSpeedMs) {
  DrumState& st = states[i];
  CRGB* leds = ledSlots[i];
  uint16_t count = DRUMS[i].ledCount;
  if (count == 0) return;

  if (!st.flashing) {
    fill_solid(leds, count, CRGB::Black);
    return;
  }

  unsigned long elapsed = now - st.flashStartMs;
  if (elapsed >= flashMs) {
    st.flashing = false;
    fill_solid(leds, count, CRGB::Black);
    return;
  }

  uint16_t periodMs = (uint16_t)constrain((int)animSpeedMs, 20, 500);
  bool on = (elapsed % periodMs) < (periodMs / 2);

  unsigned long fadeStart = (flashMs * 7) / 10;
  uint8_t level = 255;
  if (elapsed > fadeStart) {
    unsigned long fadeSpan = max((unsigned long)1, (unsigned long)flashMs - fadeStart);
    level = 255 - (uint8_t)min((unsigned long)255, (255UL * (elapsed - fadeStart)) / fadeSpan);
  }

  fill_solid(leds, count, on ? scaled(color, level) : CRGB::Black);
}

// Advances drum i's animation and writes the result into its LED buffer.
// Non-blocking — every mode is purely a function of elapsed time (plus the
// decaying "hit pulse"/chase-sweep state below), so nothing here needs to
// persist across frames except the pixel buffer itself (used as a trail).
//
// ANIM_FLASH and the whole CHASE family have no ambient pattern — fully off
// until a hit. RAINBOW/COLORCYCLE run a continuous ambient pattern and
// brighten on top of it when the drum fires.
static void updateAnimation(uint8_t i, unsigned long now) {
  const DrumConfig& cfg = DRUMS[i];
  DrumState& st = states[i];
  CRGB* leds = ledSlots[i];
  uint16_t count = cfg.ledCount;

  CRGB color;
  uint16_t flashMs, animSpeedMs, animLength;
  AnimMode mode;
  portENTER_CRITICAL(&settingsMux);
  color = settings[i].color;
  flashMs = settings[i].flashMs;
  mode = settings[i].animMode;
  animSpeedMs = settings[i].animSpeedMs;
  animLength = settings[i].animLength;
  portEXIT_CRITICAL(&settingsMux);

  switch (mode) {
    case ANIM_CHASE:
      renderChase(i, now, color, flashMs, animSpeedMs, animLength, false, false);
      return;
    case ANIM_CHASE_DOUBLE:
      renderChase(i, now, color, flashMs, animSpeedMs, animLength, true, false);
      return;
    case ANIM_CHASE_PERSIST:
      renderChase(i, now, color, flashMs, animSpeedMs, animLength, false, true);
      return;
    case ANIM_CHASE_DOUBLE_PERSIST:
      renderChase(i, now, color, flashMs, animSpeedMs, animLength, true, true);
      return;
    case ANIM_RIPPLE:
      renderRipple(i, now, color, flashMs, animSpeedMs, animLength);
      return;
    case ANIM_STROBE:
      renderStrobe(i, now, color, flashMs, animSpeedMs);
      return;
    default:
      break;
  }

  uint16_t speedMs = max((uint16_t)ANIM_SPEED_MIN_MS, animSpeedMs); // guard against 0 -> div by zero

  uint8_t pulse = 0; // 0-255, decays from 255 over flashMs after a hit
  if (st.flashing) {
    unsigned long elapsed = now - st.flashStartMs;
    if (elapsed >= flashMs) {
      st.flashing = false;
    } else {
      float t = (float)elapsed / (float)flashMs;   // 0 -> 1 over the flash
      pulse = (uint8_t)(255.0f * (1.0f - t));       // instant on, linear decay
    }
  }

  switch (mode) {
    case ANIM_RAINBOW: {
      // Continuous rotating rainbow band; a hit briefly boosts brightness.
      uint8_t hue = (uint8_t)(((now % speedMs) * 255UL) / speedMs);
      fill_rainbow(leds, count, hue, count ? (uint8_t)(255 / count + 1) : 0);
      nscale8_video(leds, count, qadd8(140, pulse));
      break;
    }
    case ANIM_COLORCYCLE: {
      // The configured color slowly shifts hue, breathing; a hit flashes it.
      CHSV base = rgb2hsv_approximate(color);
      uint8_t hueShift = (uint8_t)(((now % speedMs) * 255UL) / speedMs);
      fill_solid(leds, count, CHSV(base.hue + hueShift, base.sat, 255));
      nscale8_video(leds, count, qadd8(110, pulse));
      break;
    }
    case ANIM_EMBER: {
      // Dim breathing resting glow; a hit flares it to full brightness and
      // it decays back down to the glow (never to black). animLength is
      // repurposed as the glow's resting brightness (percent), animSpeedMs
      // as the breathe period.
      uint8_t floorPct = (uint8_t)constrain((int)animLength, 1, 100);
      float breathePhase = (float)(now % speedMs) / (float)speedMs;
      float tri = breathePhase < 0.5f ? (breathePhase * 2.0f) : (2.0f - breathePhase * 2.0f);
      uint8_t floorLevel = (uint8_t)(255.0f * (floorPct / 100.0f) * (0.7f + 0.3f * tri));
      fill_solid(leds, count, scaled(color, qadd8(floorLevel, pulse)));
      break;
    }
    case ANIM_FLASH:
    default: {
      fill_solid(leds, count, scaled(color, pulse));
      break;
    }
  }
}

void loop() {
  unsigned long now = millis();

  buttonsUpdate(now);

  for (uint8_t i = 0; i < NUM_DRUMS; i++) {
    updateDetection(i, now);
    updateCalibration(i, now);
    updateAnimation(i, now);
  }

  webUiLoop(now);

  // Master on/off suppresses only the final LED output (detection/animation
  // state keeps running underneath, so re-enabling resumes exactly where
  // things would already be). The physical POWER_SWITCH_PIN decides, unless
  // the web UI's override hands that job to its lights toggle instead.
  if (!lightsOutputEnabled()) {
    FastLED.clear();
  }
  FastLED.show();
}
