//
// LilyGO T-Embed CC1101 navigation implementation
//

#include "core/Navigation.h"
#include "core/LedRing.h"

static RotaryEncoder* _encoderPtr = nullptr;

void IRAM_ATTR checkPosition() {
  if (_encoderPtr) _encoderPtr->tick();
}

void NavigationImpl::begin() {
  _sel.begin(ENCODER_BTN, "SELECT");
  _bk.begin(ENCODER_BK,   "BACK");

  // TWO03 (2 latch points per cycle) is more tolerant of a dropped quadrature
  // edge than FOUR3 (single latch on state 3): a bounced final edge delays the
  // step by half a detent instead of losing the whole click.
  _encoder    = new RotaryEncoder(ENCODER_A, ENCODER_B, RotaryEncoder::LatchMode::TWO03);
  _encoderPtr = _encoder;

  attachInterrupt(digitalPinToInterrupt(ENCODER_A), checkPosition, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENCODER_B), checkPosition, CHANGE);

  _lastPos = 0;
  _posDiff = 0;
}

void NavigationImpl::update() {
  unsigned long now = millis();

  // ── Encoder position ────────────────────────────────────────────────────
  int newPos = _encoder->getPosition();
  if (newPos != _lastPos) {
    _posDiff += (newPos - _lastPos);
    _lastPos  = newPos;
  }

  // ── Buttons (active LOW, see core/DebouncedButton.h) ─────────────────────
  bool bkDown  = _bk.update(now);
  bool selDown = _sel.update(now);

  // ── Emit direction ───────────────────────────────────────────────────────
  if (bkDown) {
    updateState(DIR_BACK);
  } else if (selDown) {
    updateState(DIR_PRESS);
  } else if (_posDiff <= -DETENT_COUNTS) {
    updateState(DIR_DOWN);
    LedRing::addEncoderDelta(-1);
    _posDiff += DETENT_COUNTS;   // carry remainder, don't discard
  } else if (_posDiff >= DETENT_COUNTS) {
    updateState(DIR_UP);
    LedRing::addEncoderDelta(+1);
    _posDiff -= DETENT_COUNTS;   // carry remainder, don't discard
  } else {
    updateState(DIR_NONE);
  }
}
