#pragma once

#include "core/Device.h"
#include "core/INavigation.h"
#include "core/ConfigManager.h"

// Word-wrapped, scrollable text region. Pure view — owner screen calls
// setContent()/updateContent(), then render(x,y,w,h) on draw and onNav(dir)
// on input. Up/Down scroll one line, Left/Right page.
class TextScrollView
{
public:
  enum WrapMode : uint8_t {
    WRAP_WORD,
    WRAP_CHARACTER,
    WRAP_NONE,       // keep full lines; pan horizontally with Left/Right
  };

  void setWrapMode(WrapMode mode)
  {
    if (_wrapMode == mode) return;
    _wrapMode = mode;
    _offsetX = 0;
    _wrapped = false;
  }

  void setContent(const String& content)
  {
    _content = content;
    _scrollOffset = 0;
    _scrollToBottomPending = false;
    _discardedRows = 0;
    _wrapped = false;  // re-wrap on next render — body width may have changed
  }

  // Replace content without necessarily resetting the user's scroll position.
  // followBottom=true is intended for live logs/terminals that should keep
  // following new content while the user is already at the bottom.
  void updateContent(const String& content, bool followBottom = false)
  {
    if (content == _content) {
      if (followBottom) _scrollToBottomPending = true;
      return;
    }

    _content = content;
    _wrapped = false;
    _scrollToBottomPending = followBottom;
  }

  void resetScroll()
  {
    _scrollOffset = 0;
    _scrollToBottomPending = false;
  }

  void scrollToBottom()
  {
    if (!_wrapped) {
      _scrollToBottomPending = true;
      return;
    }

    _scrollOffset = _maxOffset();
    _scrollToBottomPending = false;
    if (_w > 0 && _h > 0) _draw();
  }

  bool isAtBottom() const
  {
    return _scrollOffset >= _maxOffset();
  }

  void render(int x, int y, int w, int h)
  {
    _x = x; _y = y; _w = w; _h = h;
    if (!_wrapped) _wrapText();
    _draw();
  }

  bool onNav(INavigation::Direction dir)
  {
    int visible = _visibleLines();
    int maxOffset = _maxOffset();

    if (dir == INavigation::DIR_UP && _scrollOffset > 0) {
      _scrollOffset--;
      _draw();
      return true;
    }
    if (dir == INavigation::DIR_DOWN && _scrollOffset < maxOffset) {
      _scrollOffset++;
      _draw();
      return true;
    }
    // No-wrap: Left/Right pan horizontally instead of paging.
    if (_wrapMode == WRAP_NONE && (dir == INavigation::DIR_LEFT || dir == INavigation::DIR_RIGHT)) {
      const int step = max(1, _visibleCols() / 2);
      const int maxX = _maxOffsetX();
      int nx = _offsetX + (dir == INavigation::DIR_LEFT ? -step : step);
      if (nx < 0) nx = 0;
      if (nx > maxX) nx = maxX;
      if (nx == _offsetX) return false;
      _offsetX = nx;
      _draw();
      return true;
    }
    if (dir == INavigation::DIR_LEFT && _scrollOffset > 0) {
      _scrollOffset = (_scrollOffset > visible) ? _scrollOffset - visible : 0;
      _draw();
      return true;
    }
    if (dir == INavigation::DIR_RIGHT && _scrollOffset < maxOffset) {
      _scrollOffset += visible;
      if (_scrollOffset > maxOffset) _scrollOffset = maxOffset;
      _draw();
      return true;
    }
    return false;
  }

private:
  static constexpr int kLineH    = 11;
  static constexpr int kScrollW  = 3;
  static constexpr int kMaxLines = 160;

  String _content;
  String _lines[kMaxLines];
  int    _lineCount    = 0;
  int    _scrollOffset = 0;
  int    _x = 0, _y = 0, _w = 0, _h = 0;
  bool   _wrapped      = false;
  WrapMode _wrapMode    = WRAP_WORD;
  bool   _scrollToBottomPending = false;
  int    _discardedRows = 0;
  int    _wrapDiscarded = 0;
  int    _offsetX       = 0;     // horizontal pan, in characters (WRAP_NONE)
  int    _maxLineChars  = 0;     // longest wrapped line, for the pan bound

  int _charW() const { return 6; }        // fixed 6x8 font
  int _lineH() const { return kLineH; }

  int _visibleLines() const
  {
    int visible = (_h > 0) ? _h / _lineH() : 1;
    return max(1, visible);
  }

  // Columns that fit, and the max horizontal offset (WRAP_NONE only).
  int _visibleCols() const
  {
    int cols = (_w - kScrollW - 8) / _charW();
    return max(1, cols);
  }
  int _maxOffsetX() const
  {
    int over = _maxLineChars - _visibleCols();
    return over > 0 ? over : 0;
  }

  int _maxOffset() const
  {
    int visible = _visibleLines();
    return (_lineCount > visible) ? _lineCount - visible : 0;
  }

  void _pushWrappedLine(const String& line)
  {
    if ((int)line.length() > _maxLineChars) _maxLineChars = (int)line.length();
    if (_lineCount < kMaxLines) {
      _lines[_lineCount++] = line;
      return;
    }

    // Keep the newest rows. _wrapText() later compensates the scroll offset
    // by the number of newly discarded rows so browsing stays stable.
    for (int i = 1; i < kMaxLines; i++) _lines[i - 1] = _lines[i];
    _lines[kMaxLines - 1] = line;
    _wrapDiscarded++;
  }

  void _wrapText()
  {
    int oldDiscarded = _discardedRows;
    _wrapDiscarded = 0;
    _lineCount = 0;
    _maxLineChars = 0;
    int maxChars = (_w - kScrollW - 8) / _charW();
    if (maxChars < 8) maxChars = 8;

    int pos = 0;
    int len = (int)_content.length();
    while (pos <= len) {
      int nl = _content.indexOf('\n', pos);
      int segEnd = (nl < 0) ? len : nl;

      if (pos == segEnd) {
        _pushWrappedLine("");
      } else if (_wrapMode == WRAP_NONE) {
        _pushWrappedLine(_content.substring(pos, segEnd));   // full line, pan horizontally
        pos = segEnd;
      } else {
        while (pos < segEnd) {
          int remain = segEnd - pos;
          if (remain <= maxChars) {
            _pushWrappedLine(_content.substring(pos, segEnd));
            pos = segEnd;
            break;
          }

          int wrapAt = pos + maxChars;

          // Terminal/transcript mode must preserve every character position:
          // wrapping at whitespace would consume the separator and distort
          // column-oriented output such as `ls`. Other users retain the
          // existing word-wrap behavior by default.
          if (_wrapMode == WRAP_CHARACTER) {
            _pushWrappedLine(_content.substring(pos, wrapAt));
            pos = wrapAt;
            continue;
          }

          int lastSpace = -1;
          for (int i = wrapAt; i > pos; i--) {
            if (_content[i] == ' ') { lastSpace = i; break; }
          }

          if (lastSpace > pos) {
            _pushWrappedLine(_content.substring(pos, lastSpace));
            pos = lastSpace + 1;
          } else {
            _pushWrappedLine(_content.substring(pos, wrapAt));
            pos = wrapAt;
          }
        }
      }

      if (nl < 0) break;
      pos = nl + 1;
    }

    _wrapped = true;

    int maxOffset = _maxOffset();
    if (_scrollToBottomPending) {
      _scrollOffset = maxOffset;
      _scrollToBottomPending = false;
    } else {
      int newlyDiscarded = _wrapDiscarded - oldDiscarded;
      if (newlyDiscarded > 0)
        _scrollOffset = max(0, _scrollOffset - newlyDiscarded);
      if (_scrollOffset > maxOffset) _scrollOffset = maxOffset;
    }
    _discardedRows = _wrapDiscarded;
    if (_offsetX > _maxOffsetX()) _offsetX = _maxOffsetX();
  }

  void _draw()
  {
    auto& lcd = Uni.Lcd;
    int visible = _visibleLines();
    bool hasScrollbar = _lineCount > visible;
    int textColW = _w - (hasScrollbar ? kScrollW : 0);

    const int lineH = _lineH();
    const int textX = 4 - _offsetX * _charW();   // horizontal pan (WRAP_NONE)
    int rendered = 0;
    for (int i = 0; i < visible; i++) {
      int idx = i + _scrollOffset;
      if (idx >= _lineCount) break;

      Sprite sp(&lcd);
      sp.createSprite(textColW, lineH);
      sp.fillSprite(TFT_BLACK);
      sp.setTextSize(1);
      sp.setTextDatum(TL_DATUM);
      sp.setTextColor(TFT_WHITE, TFT_BLACK);
      sp.drawString(_lines[idx].c_str(), textX, 1);
      sp.pushSprite(_x, _y + i * lineH);
      sp.deleteSprite();
      rendered++;
    }

    int usedH = rendered * lineH;
    if (usedH < _h) {
      lcd.fillRect(_x, _y + usedH, _w, _h - usedH, TFT_BLACK);
    }

    int sbX = _x + _w - kScrollW;
    if (hasScrollbar) {
      lcd.fillRect(sbX, _y, kScrollW, _h, 0x2104);
      int sbH = max(4, _h * visible / _lineCount);
      if (sbH > _h) sbH = _h;
      int maxOffset = _lineCount - visible;
      int sbY = (_h - sbH) * _scrollOffset / max(1, maxOffset);
      if (sbY < 0)              sbY = 0;
      if (sbY > _h - sbH)       sbY = _h - sbH;
      lcd.fillRect(sbX, _y + sbY, kScrollW, sbH, Config.getThemeColor());
    }

    // Horizontal scroll indicator (no-wrap): a thin bar along the bottom.
    if (_wrapMode == WRAP_NONE && _maxOffsetX() > 0) {
      const int track = textColW;
      const int barY  = _y + _h - kScrollW;
      lcd.fillRect(_x, barY, track, kScrollW, 0x2104);
      int thumbW = max(8, track * _visibleCols() / max(1, _maxLineChars));
      if (thumbW > track) thumbW = track;
      int thumbX = (track - thumbW) * _offsetX / max(1, _maxOffsetX());
      if (thumbX < 0)              thumbX = 0;
      if (thumbX > track - thumbW) thumbX = track - thumbW;
      lcd.fillRect(_x + thumbX, barY, thumbW, kScrollW, Config.getThemeColor());
    }
  }
};
