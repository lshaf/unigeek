//
// DebouncedButton — debounce for an active-LOW push button that is polled from
// a board's NavigationImpl::update(), backed by an edge interrupt so a tap that
// falls between two polls is not lost.
//
// Why: the old symmetric filter needed the pin to sit still for 150 ms before
// a level counted, so a normal tap (measured on a T-Embed CC1101: 23–120 ms,
// most 55–100 ms) never became "pressed" and was dropped (lshaf/unigeek#128).
//
//   press   → the pin read LOW for NAV_BTN_PRESS_MS in polling, OR the ISR saw
//             a complete LOW pulse of at least NAV_BTN_PRESS_MS between two
//             polls (busy screens poll only every 45–70 ms).
//             Pulses shorter than NAV_BTN_PRESS_MS are glitches (a grazing
//             touch, measured < 10 ms) and are ignored.
//   release → the pin read HIGH continuously for NAV_BTN_RELEASE_MS. Contact
//             bounce (measured ≤ 3.2 ms) restarts the window, so one physical
//             press is always exactly one event.
//
// Both thresholds can be overridden per env in build_flags, e.g.
//   -DNAV_BTN_RELEASE_MS=25
//
// The CHANGE interrupt is always attached. Light sleep's GPIO wake config
// overwrites the pin's interrupt type with LOW_LEVEL; a board whose
// Power::lightSleep() uses a nav button as wake source must restore it with
// gpio_set_intr_type(pin, GPIO_INTR_ANYEDGE) afterwards, or the level
// interrupt storms on the next press.
//
// ── Measuring ─────────────────────────────────────────────────────────────
// Build with -DNAV_TIMING_LOG and open `pio device monitor`. Every press then
// prints the real, interrupt-timed signal of the switch:
//
//   [BTN] SELECT via=poll hold=78.4ms pressBounce=0.9ms releaseBounce=3.2ms edges=6 glitches=0 pollGap=12ms
//         worst: pressBounce=1.4ms releaseBounce=4.1ms shortestHold=41.0ms maxPollGap=19ms glitches=1
//
//   via            poll = seen by polling, isr = rescued by the interrupt
//   hold           time the contact was solidly closed
//   pressBounce    chatter right before the contact settled closed
//   releaseBounce  chatter right after the contact opened
//   glitches       short LOW pulses before the press that were ignored
//   pollGap        longest gap between two update() calls during the press
//
// Pick NAV_BTN_RELEASE_MS a bit above the worst releaseBounce, and
// NAV_BTN_PRESS_MS below the shortest real hold. Debug aid only: leave the
// flag off in release builds.
//

#pragma once

#include <Arduino.h>

#ifndef NAV_BTN_PRESS_MS
#define NAV_BTN_PRESS_MS   12
#endif
#ifndef NAV_BTN_RELEASE_MS
#define NAV_BTN_RELEASE_MS 20
#endif

class DebouncedButton
{
public:
  void begin(uint8_t pin, const char* name = "BTN") {
    _pin  = pin;
    _name = name;
    pinMode(pin, INPUT_PULLUP);
    attachInterruptArg(digitalPinToInterrupt(pin), _isr, this, CHANGE);
  }

  // Call once per Nav::update(). Returns the debounced "held" state.
  bool update(unsigned long now) {
    bool low = (digitalRead(_pin) == LOW);

    // A complete tap the ISR saw since the last poll. Consumed every call, so
    // a tap that polling already tracks (or its release bounce) never counts
    // twice.
    portENTER_CRITICAL(&_mux);
    bool tapped = _tapLatched;
    _tapLatched = false;
    portEXIT_CRITICAL(&_mux);

    if (low) {
      if (!_rawLow) { _rawLow = true; _lowSince = now; }
      if (!_pressed && now - _lowSince >= NAV_BTN_PRESS_MS) _setPressed(false);
    } else {
      if (_rawLow) { _rawLow = false; _highSince = now; }
      if (!_pressed && tapped) {
        // Whole tap happened between polls: report it as held for this tick,
        // released once the normal release window has passed.
        _setPressed(true);
        _highSince = now;
      }
      if (_pressed && now - _highSince >= NAV_BTN_RELEASE_MS) {
        _pressed = false;
#ifdef NAV_TIMING_LOG
        _report();
#endif
      }
    }

#ifdef NAV_TIMING_LOG
    if (_lastPoll && _pressed) {
      unsigned long gap = now - _lastPoll;
      if (gap > _maxPollGap) _maxPollGap = gap;
    }
    _lastPoll = now;
#endif
    return _pressed;
  }

  bool pressed() const { return _pressed; }

private:
  uint8_t       _pin       = 0;
  const char*   _name      = "BTN";
  bool          _rawLow    = false;
  bool          _pressed   = false;
  unsigned long _lowSince  = 0;
  unsigned long _highSince = 0;

  // ISR state.
  portMUX_TYPE      _mux        = portMUX_INITIALIZER_UNLOCKED;
  volatile uint32_t _fallUs     = 0;
  volatile bool     _isLow      = false;
  volatile bool     _tapLatched = false;

  // Defined out of line in DebouncedButton.cpp: an IRAM_ATTR function that
  // is inline (in-class) fails to link on Xtensa ("literal placed after use").
  static void IRAM_ATTR _isr(void* arg);

  void _setPressed(bool viaIsr) {
    _pressed = true;
#ifdef NAV_TIMING_LOG
    _viaIsr     = viaIsr;
    _maxPollGap = 0;
#else
    (void)viaIsr;
#endif
  }

#ifdef NAV_TIMING_LOG
  static constexpr uint8_t  kMaxEdges   = 64;
  static constexpr uint32_t kClusterUs  = 10000;  // edges closer than this = bounce

  // Written by the ISR, read in _report() under _mux.
  volatile uint32_t _edgeUs[kMaxEdges]  = {};
  volatile uint8_t  _edgeLvl[kMaxEdges] = {};
  volatile uint8_t  _edgeCount = 0;
  volatile bool     _overflow  = false;

  bool          _viaIsr     = false;
  unsigned long _lastPoll   = 0;
  unsigned long _maxPollGap = 0;

  // Worst case seen since boot.
  uint32_t      _worstPressUs   = 0;
  uint32_t      _worstReleaseUs = 0;
  uint32_t      _shortestHoldUs = UINT32_MAX;
  unsigned long _worstPollGap   = 0;
  uint32_t      _glitchTotal    = 0;

  void _report() {
    uint32_t us[kMaxEdges];
    uint8_t  lv[kMaxEdges];
    uint8_t  n;
    bool     ovf;
    portENTER_CRITICAL(&_mux);
    n   = _edgeCount;
    ovf = _overflow;
    for (uint8_t i = 0; i < n; i++) { us[i] = _edgeUs[i]; lv[i] = _edgeLvl[i]; }
    _edgeCount = 0;
    _overflow  = false;
    portEXIT_CRITICAL(&_mux);

    if (n < 2) {
      Serial.printf("[BTN] %s press seen by polling only (edges=%u)\n", _name, n);
      return;
    }

    // The longest LOW stretch between two edges is the real contact closure.
    uint8_t  hi = 0;
    uint32_t holdUs = 0;
    for (uint8_t i = 0; i + 1 < n; i++) {
      if (lv[i] != 0) continue;
      uint32_t d = us[i + 1] - us[i];
      if (d > holdUs) { holdUs = d; hi = i; }
    }
    // Press bounce = the tight edge cluster right before the hold; anything
    // earlier is a separate short pulse that was rejected as a glitch.
    uint8_t first = hi;
    while (first > 0 && us[first] - us[first - 1] < kClusterUs) first--;
    uint8_t glitches = 0;
    for (uint8_t i = 0; i < first; i++) if (lv[i] == 0) glitches++;
    uint8_t last = hi + 1;
    while (last + 1 < n && us[last + 1] - us[last] < kClusterUs) last++;

    uint32_t pressUs   = us[hi] - us[first];
    uint32_t releaseUs = us[last] - us[hi + 1];

    if (pressUs   > _worstPressUs)   _worstPressUs   = pressUs;
    if (releaseUs > _worstReleaseUs) _worstReleaseUs = releaseUs;
    if (holdUs && holdUs < _shortestHoldUs) _shortestHoldUs = holdUs;
    if (_maxPollGap > _worstPollGap) _worstPollGap = _maxPollGap;
    _glitchTotal += glitches;

    Serial.printf("[BTN] %s via=%s hold=%.1fms pressBounce=%.1fms releaseBounce=%.1fms edges=%u%s glitches=%u pollGap=%lums\n",
                  _name, _viaIsr ? "isr" : "poll", holdUs / 1000.0f,
                  pressUs / 1000.0f, releaseUs / 1000.0f,
                  n, ovf ? "+" : "", glitches, _maxPollGap);
    Serial.printf("      worst: pressBounce=%.1fms releaseBounce=%.1fms shortestHold=%.1fms maxPollGap=%lums glitches=%lu\n",
                  _worstPressUs / 1000.0f, _worstReleaseUs / 1000.0f,
                  _shortestHoldUs == UINT32_MAX ? 0.0f : _shortestHoldUs / 1000.0f,
                  _worstPollGap, (unsigned long)_glitchTotal);
  }
#endif
};
