//
// ShowQrCodeAction.h — render a QR code and block until dismissed.
//

#pragma once

#include "core/Device.h"
#include "utils/uart/UartFileManager.h"
#include "ui/components/QrCodeRenderer.h"

class ShowQrCodeAction
{
public:
  // Renders a QR code for `content` with `label` above it.
  // Blocks until BACK/PRESS. DOWN toggles inverted colors.
  // Wipes the area on exit.
  static void show(const char* label, const char* content, bool inverted = false) {
    QrCodeRenderer::draw(label, content, inverted);

    for (;;) {
      Uni.update();
      UartFM.poll(); // read remote input so nav works in this dialog
      if (Mirror.dirty()) Mirror.pump(); // flush only when this overlay redrew
#ifdef DEVICE_HAS_KEYBOARD
      if (Uni.Keyboard && Uni.Keyboard->available()) {
        Uni.Keyboard->getKey();
        break;
      }
#endif
      if (Uni.Nav->wasPressed()) {
        auto dir = Uni.Nav->readDirection();
        if (dir == INavigation::DIR_DOWN || dir == INavigation::DIR_UP) {
          inverted = !inverted;
          QrCodeRenderer::draw(label, content, inverted);
        } else {
          break;
        }
      }
      delay(10);
    }

    QrCodeRenderer::clear();
    Uni.lastActiveMs = millis();
  }
};