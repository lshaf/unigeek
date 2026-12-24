//
// Created by L Shaf on 2026-02-23.
//

#include "screens/MainMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/wifi/WifiMenuScreen.h"
#include "screens/ble/BleMenuScreen.h"
#include "screens/hid/KeyboardMenuScreen.h"
#ifndef MINI_BUILD
#include "screens/game/GameMenuScreen.h"
#endif
#include "screens/module/ModuleMenuScreen.h"
#include "screens/utility/UtilityMenuScreen.h"
#if APP_MAIN_MENU_LUA
#include "screens/LuaScreen.h"
#endif
#include "screens/setting/SettingScreen.h"
#include "screens/CharacterScreen.h"
#include "screens/PowerMenuScreen.h"
#include "ui/components/Icon.h"

// Grid slot indices. MINI_BUILD compiles Lua and Games out, so every entry
// after them shifts up; expressing the tail relative to Settings keeps the
// population block, the switch and ITEM_COUNT from drifting apart.
#if APP_MAIN_MENU_LUA
static constexpr uint8_t kIdxLua = 5;
#endif
#if APP_MAIN_MENU_GAMES
static constexpr uint8_t kIdxGames = 5 + APP_MAIN_MENU_LUA;
#endif
static constexpr uint8_t kIdxSettings = 5 + APP_MAIN_MENU_LUA + APP_MAIN_MENU_GAMES;
static constexpr uint8_t kIdxExtra0   = kIdxSettings + 1;
static constexpr uint8_t kIdxExtra1   = kIdxSettings + 2;

void MainMenuScreen::onInit() {
  _items[0] = {"Wifi", Icons::drawWifi};
  _items[1] = {"Bluetooth", Icons::drawBluetooth};
  _items[2] = {"USB", Icons::drawUsb};
  _items[3] = {"Modules", Icons::drawModule};
  _items[4] = {"Utilities", Icons::drawUtility};
#if APP_MAIN_MENU_LUA
  _items[kIdxLua] = {"LUA", Icons::drawLua};
#endif
#if APP_MAIN_MENU_GAMES
  _items[kIdxGames] = {"Games", Icons::drawGame};
#endif
  _items[kIdxSettings] = {"Settings", Icons::drawSetting};
#if defined(DEVICE_HAS_LIGHT_SLEEP) || defined(DEVICE_HAS_DEEP_SLEEP) || defined(DEVICE_HAS_POWER_OFF)
# ifdef DEVICE_HAS_TOUCH_NAV
  _items[kIdxExtra0] = {"Home", Icons::drawHome};
  _items[kIdxExtra1] = {"Power", Icons::drawPower};
# else
  _items[kIdxExtra0] = {"Power", Icons::drawPower};
# endif
#elif defined(APP_MENU_POWER_OFF)
# ifdef DEVICE_HAS_TOUCH_NAV
  _items[kIdxExtra0] = {"Home", Icons::drawHome};
  _items[kIdxExtra1] = {"Power Off", Icons::drawPower};
# else
  _items[kIdxExtra0] = {"Power Off", Icons::drawPower};
# endif
#elif defined(DEVICE_HAS_TOUCH_NAV)
  _items[kIdxExtra0] = {"Home", Icons::drawHome};
#endif

  _selectedIndex    = 0;
  _scrollOffset     = 0;
  _partialTopActive = false;

  _calculateLayout();

#ifdef DEVICE_HAS_TOUCH_NAV
  Uni.Nav->setSuppressKeys(true);
#endif
}

void MainMenuScreen::onRestore() {
#ifdef DEVICE_HAS_TOUCH_NAV
  Uni.Nav->drawOverlay();          // clear any lit bar before suppress turns it off
  Uni.Nav->setSuppressKeys(true);
#endif
}

void MainMenuScreen::_calculateLayout()
{
  // Measure widest label — item must be at least as wide as text + 2px each side.
  // textWidth() respects the current textSize on Uni.Lcd; force size 1 to match
  // how the sprite draws labels (sprites start at textSize=1 by default).
  Uni.Lcd.setTextSize(1);
  uint16_t maxTextW = 0;
  for (uint8_t i = 0; i < ITEM_COUNT; i++) {
    uint16_t tw = Uni.Lcd.textWidth(_items[i].label);
    if (tw > maxTextW) maxTextW = tw;
  }
  uint16_t minItemW = maxTextW + 4;
  if (minItemW < 30) minItemW = 30; // floor so the 24px icon has room

  // Item: 5px top + 24px icon + 3px gap + 8px text + 4px bottom = 44px
  _itemH = 44;

  _cols = bodyW() / minItemW;
  if (_cols == 0) _cols = 1;
  _itemW = bodyW() / _cols;

  _visibleRows = bodyH() / _itemH;
  if (_visibleRows == 0) _visibleRows = 1;

  _rows = (ITEM_COUNT + _cols - 1) / _cols;
}

void MainMenuScreen::_scrollIfNeeded()
{
  uint8_t currentRow = _selectedIndex / _cols;
  if (currentRow < _scrollOffset) {
    _scrollOffset     = currentRow;
    _partialTopActive = false;
  } else if (currentRow >= _scrollOffset + _visibleRows) {
    _scrollOffset     = currentRow - _visibleRows + 1;
    _partialTopActive = true;
  }
}

#ifdef DEVICE_HAS_TOUCH_NAV
int16_t MainMenuScreen::_itemAtTouch(int16_t tx, int16_t ty) {
  int16_t lx = tx - (int16_t)bodyX();
  int16_t ly = ty - (int16_t)bodyY();
  if (lx < 0 || lx >= (int16_t)bodyW() || ly < 0 || ly >= (int16_t)bodyH()) return -1;

  int16_t leftover = (int16_t)bodyH() - _visibleRows * (int16_t)_itemH;
  bool hasPartial = leftover >= 5;
  bool showPartialTop = hasPartial && _scrollOffset > 0 && _partialTopActive;
  int16_t fullStartY = showPartialTop ? leftover : 0;

  if (ly < fullStartY) return -1;
  int16_t fly = ly - fullStartY;
  uint8_t rowInView = fly / _itemH;
  if (rowInView >= _visibleRows) return -1;

  uint8_t col = lx / _itemW;
  if (col >= _cols) return -1;

  uint8_t rowIdx = _scrollOffset + rowInView;
  uint8_t idx = rowIdx * _cols + col;
  if (idx >= ITEM_COUNT) return -1;
  return (int16_t)idx;
}
#endif

void MainMenuScreen::onUpdate() {
#ifdef DEVICE_HAS_TOUCH_NAV
  // Hover highlight while the finger is held down
  if (Uni.Nav->isPressed()) {
    int16_t tx = Uni.Nav->lastTouchX();
    int16_t ty = Uni.Nav->lastTouchY();
    if (tx >= 0) {
      int16_t hit = _itemAtTouch(tx, ty);
      if (hit >= 0 && (uint8_t)hit != _selectedIndex) {
        _selectedIndex = (uint8_t)hit;
        onRender();
      }
    }
  }
#endif

  if (Uni.Nav->wasPressed()) {
    auto dir = Uni.Nav->readDirection();

#ifdef DEVICE_HAS_TOUCH_NAV
    const int16_t tx = Uni.Nav->lastTouchX();
    const int16_t ty = Uni.Nav->lastTouchY();
    if (tx >= 0) {
      int16_t hit = _itemAtTouch(tx, ty);
      if (hit >= 0) {
        _selectedIndex = (uint8_t)hit;
        Uni.Nav->setSuppressKeys(false);
        onItemSelected(_selectedIndex);
        return;
      }
    }
    if (dir == INavigation::DIR_BACK) {
      Uni.Nav->setSuppressKeys(false);
      onBack();
      return;
    }
    return;
#endif

    if (dir == INavigation::DIR_BACK) {
      onBack();
      return;
    }

    constexpr uint8_t eff = ITEM_COUNT;

    const bool nav4 = Uni.Nav->is4Way();
    if (nav4 && dir == INavigation::DIR_UP) {
      if (_selectedIndex >= _cols) {
        _selectedIndex -= _cols;
      } else {
        uint8_t bottomRow = (_rows - 1);
        uint8_t newIndex = bottomRow * _cols + _selectedIndex;
        if (newIndex >= eff) newIndex -= _cols;
        _selectedIndex = newIndex;
      }
      _scrollIfNeeded();
      onRender();
      if (Uni.Speaker) Uni.Speaker->beep();
    }
    else if (nav4 && dir == INavigation::DIR_DOWN) {
      uint8_t nextIndex = _selectedIndex + _cols;
      if (nextIndex < eff) {
        _selectedIndex = nextIndex;
      } else if (_selectedIndex == eff - 1) {
        _selectedIndex = _selectedIndex % _cols;
      } else {
        _selectedIndex = eff - 1;
      }
      _scrollIfNeeded();
      onRender();
      if (Uni.Speaker) Uni.Speaker->beep();
    }
    else if (dir == INavigation::DIR_LEFT || dir == INavigation::DIR_UP) {
      _selectedIndex = (_selectedIndex == 0) ? eff - 1 : _selectedIndex - 1;
      _scrollIfNeeded();
      onRender();
      if (Uni.Speaker) Uni.Speaker->beep();
    }
    else if (dir == INavigation::DIR_RIGHT || dir == INavigation::DIR_DOWN) {
      _selectedIndex = (_selectedIndex >= eff - 1) ? 0 : _selectedIndex + 1;
      _scrollIfNeeded();
      onRender();
      if (Uni.Speaker) Uni.Speaker->beep();
    }
    else if (dir == INavigation::DIR_PRESS) {
      onItemSelected(_selectedIndex);
    }
  }
}

void MainMenuScreen::onRender() {
  constexpr uint8_t eff = ITEM_COUNT;
  auto& lcd = Uni.Lcd;

  int16_t leftover = (int16_t)bodyH() - _visibleRows * (int16_t)_itemH;
  bool hasPartial  = leftover >= 5;

  auto renderRow = [&](uint8_t rowIdx, int16_t screenY, int16_t rowH, int16_t dy) {
    uint8_t renderedCols = 0;
    for (uint8_t c = 0; c < _cols; c++) {
      uint8_t idx = rowIdx * _cols + c;
      if (idx >= eff) break;

      const GridItem* item = &_items[idx];
      bool     sel = (idx == _selectedIndex);
      uint16_t bg  = sel ? Config.getThemeColor() : TFT_BLACK;
      uint16_t fg  = sel ? TFT_WHITE : TFT_LIGHTGREY;

      Sprite sprite(&lcd);
      sprite.createSprite(_itemW, rowH);
      sprite.fillSprite(TFT_BLACK);
      sprite.setTextDatum(TC_DATUM);

      if (sel) sprite.fillRoundRect(1, 1 + dy, _itemW - 2, _itemH - 2, 3, bg);
      item->drawIcon(sprite, (_itemW - 24) / 2, 5 + dy, fg);
      sprite.setTextColor(fg, bg);
      sprite.drawString(item->label, _itemW / 2, 32 + dy);

      sprite.pushSprite(bodyX() + c * _itemW, bodyY() + screenY);
      sprite.deleteSprite();
      renderedCols++;
    }
    if (renderedCols < _cols)
      lcd.fillRect(bodyX() + renderedCols * _itemW, bodyY() + screenY,
                   bodyW() - renderedCols * _itemW, rowH, TFT_BLACK);
  };

  int16_t curY  = 0;
  int16_t usedH = 0;

  bool showPartialTop = hasPartial && _scrollOffset > 0 && _partialTopActive;

  // Scrolled down: show bottom `leftover` px of row above, top clipped.
  if (showPartialTop) {
    int16_t dy = -(int16_t)(_itemH - leftover);
    renderRow(_scrollOffset - 1, 0, leftover, dy);
    curY = leftover;
  }

  // Full rows.
  uint8_t renderedRows = 0;
  for (uint8_t r = 0; r < _visibleRows; r++) {
    uint8_t rowIdx = r + _scrollOffset;
    if (rowIdx >= _rows) break;
    renderRow(rowIdx, curY + r * _itemH, _itemH, 0);
    renderedRows++;
  }
  usedH = curY + renderedRows * _itemH;

  // Peek of next row at bottom (when no partial top is shown).
  if (hasPartial && !showPartialTop) {
    uint8_t rowIdx = _scrollOffset + renderedRows;
    if (rowIdx < _rows) {
      renderRow(rowIdx, usedH, leftover, 0);
      usedH += leftover;
    }
  }

  if (usedH < (int16_t)bodyH())
    lcd.fillRect(bodyX(), bodyY() + usedH, bodyW(), bodyH() - usedH, TFT_BLACK);
}

void MainMenuScreen::onBack() {
  Screen.goBack();
}

void MainMenuScreen::onItemSelected(uint8_t index) {
  switch (index) {
  case 0: Screen.push(new WifiMenuScreen());     break;
  case 1: Screen.push(new BleMenuScreen());      break;
  case 2: Screen.push(new KeyboardMenuScreen()); break;
  case 3: Screen.push(new ModuleMenuScreen());   break;
  case 4: Screen.push(new UtilityMenuScreen());  break;
#if APP_MAIN_MENU_LUA
  case kIdxLua: Screen.push(new LuaScreen()); break;
#endif
#if APP_MAIN_MENU_GAMES
  case kIdxGames: Screen.push(new GameMenuScreen()); break;
#endif
  case kIdxSettings: Screen.push(new SettingScreen()); break;
#if defined(DEVICE_HAS_LIGHT_SLEEP) || defined(DEVICE_HAS_DEEP_SLEEP) || defined(DEVICE_HAS_POWER_OFF)
# ifdef DEVICE_HAS_TOUCH_NAV
  case kIdxExtra0: onBack(); break;
  case kIdxExtra1: Screen.push(new PowerMenuScreen()); break;
# else
  case kIdxExtra0: Screen.push(new PowerMenuScreen()); break;
# endif
#elif defined(APP_MENU_POWER_OFF)
# ifdef DEVICE_HAS_TOUCH_NAV
  case kIdxExtra0: onBack(); break;
  case kIdxExtra1: Uni.Power.powerOff(); break;
# else
  case kIdxExtra0: Uni.Power.powerOff(); break;
# endif
#elif defined(DEVICE_HAS_TOUCH_NAV)
  case kIdxExtra0: onBack(); break;
#endif
  }
}
