#include "screens/game/GameDecoderScreen.h"
#include "core/Device.h"
#include "core/ConfigManager.h"
#include "core/ScreenManager.h"
#include "core/AchievementManager.h"
#include "screens/game/GameMenuScreen.h"

static constexpr char kCharDB[16] = {
  '0','1','2','3','4','5','6','7','8','9','A','B','C','D','E','F'
};

static const uint16_t kColors[4] = {
  TFT_DARKGREY, TFT_RED, TFT_ORANGE, TFT_GREEN
};

// ── Lifecycle ───────────────────────────────────────────────────────────────

void GameDecoderScreen::onInit()  { render(); }

void GameDecoderScreen::onUpdate()
{
#ifdef DEVICE_HAS_KEYBOARD
  if (_state == STATE_PLAY) {
    while (Uni.Keyboard->available()) {
      char c = Uni.Keyboard->getKey();
      if (c == '\b' || c == 127)                                            { _backChar();   break; }
      else if (c == '\n' || c == '\r')                                      { _submitGuess(); break; }
      else if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))
        _handleKeyInput((c >= 'a') ? c - ('a' - 'A') : c);
    }
  }
#endif

  if (_state == STATE_PLAY && millis() - _lastRenderMs >= 500) {
    _lastRenderMs = millis();
    if (millis() >= _endMs) {
      _state = STATE_RESULT;
      _win   = false;
      if (Uni.Speaker) Uni.Speaker->playLose();
    }
    render();
  }

  if (!Uni.Nav->wasPressed()) return;
  auto dir = Uni.Nav->readDirection();

  if (_state == STATE_MENU) {
    switch (dir) {
      case INavigation::DIR_UP:    _menuIdx = (_menuIdx - 1 + kMenuItems) % kMenuItems; render(); break;
      case INavigation::DIR_DOWN:  _menuIdx = (_menuIdx + 1) % kMenuItems;              render(); break;
      case INavigation::DIR_PRESS:
        if      (_menuIdx == 0) _initGame();
        else if (_menuIdx == 1) { _difficulty = (_difficulty + 1) % kDiffCount; render(); }
        else if (_menuIdx == 2) {
          _hsViewDiff = _difficulty;
          _loadScores(_hsViewDiff);
          _state = STATE_HIGH_SCORES;
          render();
        } else {
          Screen.goBack();
        }
        break;
      case INavigation::DIR_BACK: Screen.goBack(); break;
      default: break;
    }

  } else if (_state == STATE_PLAY) {
    switch (dir) {
#ifndef DEVICE_HAS_KEYBOARD
      case INavigation::DIR_UP: {
        int mx = kCharDBLen + (_cursor > 0 ? 1 : 0);
        _cycleIdx = (_cycleIdx - 1 + mx) % mx; render();
        break;
      }
      case INavigation::DIR_DOWN: {
        int mx = kCharDBLen + (_cursor > 0 ? 1 : 0);
        _cycleIdx = (_cycleIdx + 1) % mx; render();
        break;
      }
#endif
      case INavigation::DIR_PRESS:
#ifdef DEVICE_HAS_KEYBOARD
        _submitGuess();
#else
        _confirmChar();
#endif
        break;
      case INavigation::DIR_BACK: _backChar(); break;
      default: break;
    }

  } else if (_state == STATE_RESULT) {
    if (dir != INavigation::DIR_NONE) { _state = STATE_MENU; _menuIdx = 0; render(); }

  } else if (_state == STATE_HIGH_SCORES) {
    switch (dir) {
      case INavigation::DIR_UP:
      case INavigation::DIR_LEFT:
        _hsViewDiff = (_hsViewDiff - 1 + kDiffCount) % kDiffCount;
        _loadScores(_hsViewDiff);
        render();
        break;
      case INavigation::DIR_DOWN:
      case INavigation::DIR_RIGHT:
        _hsViewDiff = (_hsViewDiff + 1) % kDiffCount;
        _loadScores(_hsViewDiff);
        render();
        break;
      case INavigation::DIR_PRESS:
      case INavigation::DIR_BACK:
        _state   = STATE_MENU;
        _menuIdx = 0;
        render();
        break;
      default: break;
    }
  }
}

void GameDecoderScreen::onRender()
{
  if      (_state == STATE_MENU)         _renderMenu();
  else if (_state == STATE_PLAY)         _renderPlay();
  else if (_state == STATE_HIGH_SCORES)  _renderHighScores();
  else                                   _renderResult();
}

// ── Helpers ─────────────────────────────────────────────────────────────────

const char* GameDecoderScreen::_diffStr() const
{
  switch (_difficulty) {
    case 0: return "Easy";   case 1: return "Medium";
    case 2: return "Hard";   case 3: return "Extreme";
    default: return "Easy";
  }
}

int GameDecoderScreen::_timerSecs()   const { return (_difficulty == 1 || _difficulty == 3) ? 90 : 180; }
int GameDecoderScreen::_maxAttempts() const {
  if (_difficulty == 0) return 14;
  if (_difficulty == 1) return 7;
  return -1;
}

int GameDecoderScreen::_colorGuess(uint8_t idx, char c) const
{
  if (c == _target[idx]) return 3;
  for (uint8_t i = 0; i < kInputLen; i++)
    if (c == _target[i]) return 2;
  return 1;
}

void GameDecoderScreen::_initGame()
{
  memset(_target, 0, sizeof(_target));
  memset(_current, 0, sizeof(_current));
  memset(_history, 0, sizeof(_history));
  _histSize = _totalInputs = _cursor = _cycleIdx = 0;
  _win     = false;
  _newRank = -1;

  for (uint8_t i = 0; i < kInputLen; i++)
    _target[i] = kCharDB[random(kCharDBLen)];

  _startMs      = millis();
  _endMs        = _startMs + (uint32_t)_timerSecs() * 1000;
  _lastRenderMs = 0;
  _state        = STATE_PLAY;

  _loadScores(_difficulty);

  int n = Achievement.inc("decoder_first_play");
  if (n == 1) Achievement.unlock("decoder_first_play");

  render();
}

void GameDecoderScreen::_pushHistory()
{
  if (_histSize < kMaxHistory) _histSize++;
  for (uint8_t i = _histSize - 1; i > 0; i--)
    memcpy(_history[i], _history[i - 1], kInputLen);
  memcpy(_history[0], _current, kInputLen);
}

void GameDecoderScreen::_submitGuess()
{
  for (uint8_t i = 0; i < kInputLen; i++)
    if (_current[i] == '\0') return;

  _pushHistory();
  _totalInputs++;

  if (memcmp(_current, _target, kInputLen) == 0) {
    _state = STATE_RESULT; _win = true;
    uint32_t elapsed = millis() - _startMs;
    _insertScore((int)_totalInputs, elapsed);
    _saveScores(_difficulty);
    if (Uni.Speaker) Uni.Speaker->playWin();
    {
      int n = Achievement.inc("decoder_first_win");
      if (n == 1) Achievement.unlock("decoder_first_win");
    }
    if (_difficulty >= 2) Achievement.unlock("decoder_win_hard");
    render(); return;
  }

  if (_maxAttempts() != -1 && _totalInputs >= (uint8_t)_maxAttempts()) {
    _state = STATE_RESULT; _win = false;
    if (Uni.Speaker) Uni.Speaker->playLose();
    render(); return;
  }

  memset(_current, 0, kInputLen);
  _cursor = _cycleIdx = 0;
  render();
}

void GameDecoderScreen::_backChar()
{
  if (_cursor <= 0) { _state = STATE_MENU; render(); return; }
  _current[--_cursor] = '\0';
  _cycleIdx = 0;
  render();
}

void GameDecoderScreen::_confirmChar()
{
  if (_cycleIdx == kCharDBLen) { _backChar(); return; }  // < selected → erase
  _current[_cursor++] = kCharDB[_cycleIdx];
  _cycleIdx = 0;
  if (_cursor >= kInputLen) _submitGuess();
  else render();
}

void GameDecoderScreen::_handleKeyInput(char c)
{
  if (_cursor >= kInputLen) return;
  _current[_cursor++] = c;
  render();
}

// ── Render ──────────────────────────────────────────────────────────────────

void GameDecoderScreen::_renderMenu()
{
  auto& lcd = Uni.Lcd;
  bool firstTime = (_prevState != STATE_MENU);
  if (firstTime) {
    lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);
    _prevState      = STATE_MENU;
    _lastMenuIdx    = -1;
    _lastDifficulty = 0xFF;
  }

  const char* items[kMenuItems] = {"Play", _diffStr(), "High Scores", "Exit"};
  lcd.setTextSize(2);
  const int lineH  = lcd.fontHeight() + 6;
  const int startY = (bodyH() - (int)kMenuItems * lineH) / 2;

  for (int i = 0; i < (int)kMenuItems; i++) {
    bool selNow  = (i == _menuIdx);
    bool selPrev = (i == _lastMenuIdx);
    bool diffRow = (i == 1 && _lastDifficulty != _difficulty);
    if (!firstTime && selNow == selPrev && !diffRow) continue;

    Sprite sp(&lcd);
    sp.createSprite(bodyW(), lineH);
    sp.fillSprite(TFT_BLACK);
    sp.setTextDatum(MC_DATUM);
    sp.setTextSize(2);
    sp.setTextColor(selNow ? Config.getThemeColor() : TFT_WHITE, TFT_BLACK);
    sp.drawString(items[i], bodyW() / 2, lineH / 2);
    sp.pushSprite(bodyX(), bodyY() + startY + i * lineH);
    sp.deleteSprite();
  }

  _lastMenuIdx    = _menuIdx;
  _lastDifficulty = _difficulty;
}

void GameDecoderScreen::_renderPlay()
{
#ifdef DEVICE_HAS_KEYBOARD
  constexpr bool noKb = false;
#else
  constexpr bool noKb = true;
#endif

  bool firstTime = (_prevState != STATE_PLAY);
  if (firstTime) {
    Uni.Lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);
    _prevState       = STATE_PLAY;
    _lastTotalInputs = 0xFF;
    _lastTimerSec    = -1;
  }

  const int arrowH   = noKb ? 8 : 0;
  const int arrowV   = noKb ? 6 : 0;
  const int cellW    = 14, cellH = 14, cellStep = 16;
  const int inputX   = 16;
  const int inputY   = noKb ? arrowH - 2 : 2;
  const int histY0   = inputY + cellH + (noKb ? arrowV : 3);
  const int histRowH = 16;
  const int maxAtt   = _maxAttempts();
  const int attCap   = (maxAtt == -1) ? (int)kMaxHistory : maxAtt;
  const int visRows  = min(min((int)kMaxHistory, (bodyH() - histY0) / histRowH), attCap);
  const int leftZoneW = inputX + kInputLen * cellStep + 4;
  const int rightZoneW = bodyW() - leftZoneW;
  const int rightCXLocal = rightZoneW / 2;

  {
    Sprite sp(&Uni.Lcd);
    sp.createSprite(leftZoneW, bodyH());
    sp.fillSprite(TFT_BLACK);

    sp.setTextDatum(MC_DATUM);
    sp.setTextSize(1);

    if (_cursor > 0) {
      sp.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
      sp.drawString("<", 7, inputY + cellH / 2);
    }

    if (noKb) {
      const int cx = inputX + _cursor * cellStep + cellW / 2;
      sp.fillTriangle(cx, inputY - 5, cx - 2, inputY - 2, cx + 2, inputY - 2, TFT_LIGHTGREY);
      sp.fillTriangle(cx, inputY + cellH + 4, cx - 2, inputY + cellH + 1, cx + 2, inputY + cellH + 1, TFT_LIGHTGREY);
    }

    for (uint8_t ci = 0; ci < kInputLen; ci++) {
      const int x      = inputX + ci * cellStep;
      bool active      = (ci == _cursor);
      bool eraseActive = active && noKb && (_cycleIdx == kCharDBLen);
      char c           = _current[ci];
      if (active && noKb) c = eraseActive ? '<' : kCharDB[_cycleIdx];

      uint16_t bg = eraseActive ? TFT_MAROON : (active ? TFT_DARKCYAN : TFT_DARKGREY);
      sp.fillRoundRect(x, inputY, cellW, cellH, 2, bg);
      if (c != '\0') {
        char buf[2] = {c, '\0'};
        sp.setTextColor(TFT_WHITE, bg);
        sp.drawString(buf, x + cellW / 2, inputY + cellH / 2);
      }
    }

    bool showColors = (_difficulty < 2);
    for (int row = 0; row < visRows; row++) {
      const int y   = histY0 + row * histRowH + 1;
      bool hasEntry = (row < _histSize);
      int  hints[4] = {};

      for (uint8_t ci = 0; ci < kInputLen; ci++) {
        const int x = inputX + ci * cellStep;
        char hc     = hasEntry ? _history[row][ci] : '\0';
        int  color  = hasEntry ? _colorGuess(ci, hc) : 0;
        hints[ci]   = color;

        uint16_t bg = showColors ? kColors[color] : TFT_DARKGREY;
        sp.fillRoundRect(x, y, cellW, cellH, 2, bg);
        if (hc != '\0') {
          char buf[2] = {hc, '\0'};
          sp.setTextColor(TFT_WHITE, bg);
          sp.drawString(buf, x + cellW / 2, y + cellH / 2);
        }
      }

      if (hasEntry) {
        for (int a = 0; a < 3; a++)
          for (int b = a + 1; b < 4; b++)
            if (hints[a] > hints[b]) { int t = hints[a]; hints[a] = hints[b]; hints[b] = t; }
        uint8_t k = 0;
        for (uint8_t dy = 0; dy < 2; dy++)
          for (uint8_t dx = 0; dx < 2; dx++)
            sp.fillRoundRect(dx * 7 + 1, y + dy * 6 + 1, 5, 5, 1, kColors[hints[k++]]);
      }
    }

    sp.pushSprite(bodyX(), bodyY());
    sp.deleteSprite();
  }

  const int rightPanelH = 70;
  int rem = (_endMs > millis()) ? (int)((_endMs - millis()) / 1000) : 0;

  if (firstTime || _lastTotalInputs != _totalInputs || _lastTimerSec != rem) {
    Sprite sp(&Uni.Lcd);
    sp.createSprite(rightZoneW, rightPanelH);
    sp.fillSprite(TFT_BLACK);

    sp.setTextDatum(TC_DATUM);
    sp.setTextSize(1);
    sp.setTextColor(TFT_DARKGREY, TFT_BLACK);

    char valBuf[8];
    if (_maxAttempts() == -1) {
      sp.drawString("Turn", rightCXLocal, 2);
      snprintf(valBuf, sizeof(valBuf), "%d", _totalInputs);
    } else {
      sp.drawString("Left", rightCXLocal, 2);
      snprintf(valBuf, sizeof(valBuf), "%d", _maxAttempts() - _totalInputs);
    }
    sp.setTextSize(2);
    sp.setTextColor(TFT_WHITE, TFT_BLACK);
    sp.drawString(valBuf, rightCXLocal, 12);

    char timerBuf[8];
    if (rem >= 60) snprintf(timerBuf, sizeof(timerBuf), "%d:%02d", rem / 60, rem % 60);
    else           snprintf(timerBuf, sizeof(timerBuf), "%ds",     rem);
    sp.setTextSize(1);
    sp.setTextColor(TFT_DARKGREY, TFT_BLACK);
    sp.drawString("Time", rightCXLocal, 38);
    sp.setTextSize(2);
    sp.setTextColor(TFT_WHITE, TFT_BLACK);
    sp.drawString(timerBuf, rightCXLocal, 48);

    sp.pushSprite(bodyX() + leftZoneW, bodyY());
    sp.deleteSprite();

    _lastTotalInputs = _totalInputs;
    _lastTimerSec    = rem;
  }
}

void GameDecoderScreen::_renderResult()
{
  if (_prevState == STATE_RESULT) return;
  _prevState = STATE_RESULT;

  const bool won = _win;

  auto& lcd = Uni.Lcd;
  lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);

  const int cx = bodyX() + bodyW() / 2;
  char ans[5] = {}, buf[32];
  memcpy(ans, _target, kInputLen);

  lcd.setTextDatum(TC_DATUM);
  lcd.setTextSize(2);
  lcd.setTextColor(won ? Config.getThemeColor() : TFT_RED, TFT_BLACK);
  lcd.drawString(won ? "YOU WIN!" : "GAME OVER", cx, bodyY() + 4);

  lcd.drawFastHLine(bodyX() + 8, bodyY() + 24, bodyW() - 16, TFT_DARKGREY);

  lcd.setTextSize(1);
  lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
  lcd.drawString("Answer was", cx, bodyY() + 28);
  lcd.setTextSize(2);
  lcd.setTextColor(TFT_WHITE, TFT_BLACK);
  lcd.drawString(ans, cx, bodyY() + 38);

  lcd.setTextSize(1);
  if (won) {
    uint32_t ms   = (_newRank >= 0) ? _scores[_newRank].ms : (millis() - _startMs);
    uint32_t secs = ms / 1000;
    uint32_t mins = secs / 60;
    secs %= 60;
    snprintf(buf, sizeof(buf), "%d turns  %um%02us", (int)_totalInputs, (unsigned)mins, (unsigned)secs);
  } else {
    snprintf(buf, sizeof(buf), "%d turns used", (int)_totalInputs);
  }
  lcd.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  lcd.drawString(buf, cx, bodyY() + 58);

  if (won && _newRank >= 0) {
    snprintf(buf, sizeof(buf), "New #%d Best!", _newRank + 1);
    lcd.setTextSize(2);
    lcd.setTextColor(TFT_YELLOW, TFT_BLACK);
    lcd.drawString(buf, cx, bodyY() + 72);
  }

  lcd.setTextSize(1);
  lcd.setTextDatum(BC_DATUM);
  lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
  lcd.drawString("Press to continue", cx, bodyY() + bodyH() - 2);
}

// ── Score storage ─────────────────────────────────────────────────────────────

void GameDecoderScreen::_loadScores(uint8_t diff)
{
  _scoreCount = 0;

  char path[48];
  snprintf(path, sizeof(path), "/unigeek/games/decoder_%d.txt", diff);
  if (!Uni.Storage->exists(path)) return;

  String data = Uni.Storage->readFile(path);
  int pos = 0, len = data.length();

  while (pos < len && _scoreCount < kMaxScores) {
    int nl = data.indexOf('\n', pos);
    if (nl < 0) nl = len;
    String line = data.substring(pos, nl);
    pos = nl + 1;
    int comma = line.indexOf(',');
    if (comma < 0) continue;
    _scores[_scoreCount].turns = line.substring(0, comma).toInt();
    _scores[_scoreCount].ms    = (uint32_t)line.substring(comma + 1).toInt();
    _scoreCount++;
  }
}

void GameDecoderScreen::_saveScores(uint8_t diff)
{
  Uni.Storage->makeDir("/unigeek/games");

  char path[48];
  snprintf(path, sizeof(path), "/unigeek/games/decoder_%d.txt", diff);

  String data = "";
  for (uint8_t i = 0; i < _scoreCount; i++)
    data += String(_scores[i].turns) + "," + String((int)_scores[i].ms) + "\n";

  Uni.Storage->writeFile(path, data.c_str());
}

void GameDecoderScreen::_insertScore(int turns, uint32_t ms)
{
  int8_t insertAt = -1;
  for (int8_t i = 0; i < (int8_t)_scoreCount; i++) {
    if (turns < _scores[i].turns || (turns == _scores[i].turns && ms < _scores[i].ms)) {
      insertAt = i;
      break;
    }
  }
  if (insertAt < 0) {
    if (_scoreCount < kMaxScores) insertAt = (int8_t)_scoreCount;
    else { _newRank = -1; return; }
  }
  uint8_t newCount = _scoreCount < kMaxScores ? _scoreCount + 1 : kMaxScores;
  for (int8_t i = (int8_t)newCount - 1; i > insertAt; i--)
    _scores[i] = _scores[i - 1];
  _scores[insertAt].turns = turns;
  _scores[insertAt].ms    = ms;
  _scoreCount = newCount;
  _newRank    = insertAt;
}

// ── _renderHighScores ─────────────────────────────────────────────────────────

void GameDecoderScreen::_renderHighScores()
{
  static constexpr const char* kDiffNames[4] = { "Easy", "Medium", "Hard", "Extreme" };

  auto& lcd = Uni.Lcd;
  bool firstTime = (_prevState != STATE_HIGH_SCORES);
  if (firstTime) {
    lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);
    _prevState      = STATE_HIGH_SCORES;
    _lastHsViewDiff = 0xFF;

    // Static hint — drawn once
    lcd.setTextSize(1);
    lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
    lcd.setTextDatum(BC_DATUM);
    lcd.drawString("[Up/Dn] Switch diff  [Back] Return", bodyX() + bodyW() / 2, bodyY() + bodyH() - 1);
  }

  if (_lastHsViewDiff == _hsViewDiff) return;
  _lastHsViewDiff = _hsViewDiff;

  const int headerH  = 14;
  const int lineH    = 14;
  const int startY   = 18;
  const int listH    = lineH * kMaxScores + 4;

  // Header sprite
  {
    Sprite sp(&lcd);
    sp.createSprite(bodyW(), headerH);
    sp.fillSprite(TFT_BLACK);
    sp.setTextSize(1);
    sp.setTextDatum(TC_DATUM);
    sp.setTextColor(Config.getThemeColor(), TFT_BLACK);
    char title[20];
    snprintf(title, sizeof(title), "Top %s", kDiffNames[_hsViewDiff]);
    sp.drawString(title, bodyW() / 2, 2);

    char pageBuf[8];
    snprintf(pageBuf, sizeof(pageBuf), "%u/%u", _hsViewDiff + 1, kDiffCount);
    sp.setTextDatum(TR_DATUM);
    sp.setTextColor(TFT_DARKGREY, TFT_BLACK);
    sp.drawString(pageBuf, bodyW() - 1, 2);
    sp.pushSprite(bodyX(), bodyY());
    sp.deleteSprite();
  }

  // List sprite
  {
    Sprite sp(&lcd);
    sp.createSprite(bodyW(), listH);
    sp.fillSprite(TFT_BLACK);
    sp.setTextSize(1);

    char buf[24];
    for (uint8_t i = 0; i < kMaxScores; i++) {
      bool     has = (i < _scoreCount);
      uint16_t col = has ? (i == 0 ? TFT_YELLOW : TFT_WHITE) : TFT_DARKGREY;
      sp.setTextColor(col, TFT_BLACK);

      sp.setTextDatum(TL_DATUM);
      snprintf(buf, sizeof(buf), "#%u", i + 1);
      sp.drawString(buf, 8, i * lineH);

      sp.setTextDatum(TR_DATUM);
      if (has) {
        uint32_t secs = _scores[i].ms / 1000;
        uint32_t mins = secs / 60;
        secs %= 60;
        snprintf(buf, sizeof(buf), "%dt  %um%02us", _scores[i].turns, (unsigned)mins, (unsigned)secs);
      } else {
        snprintf(buf, sizeof(buf), "--");
      }
      sp.drawString(buf, bodyW() - 8, i * lineH);
    }
    sp.pushSprite(bodyX(), bodyY() + startY);
    sp.deleteSprite();
  }
}
