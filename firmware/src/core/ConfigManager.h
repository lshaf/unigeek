//
// Created by L Shaf on 2026-02-22.
//

#pragma once
#include <map>
#include "core/IStorage.h"
#include "core/IDisplay.h"

// ─── Config keys & defaults (mirrors puteros GlobalState) ─────────────────
#define APP_CONFIG_DEVICE_NAME                  "device_name"
#define APP_CONFIG_DEVICE_NAME_DEFAULT          "UniGeek"
#define APP_CONFIG_ENABLE_POWER_SAVING          "enable_power_saving"
#define APP_CONFIG_ENABLE_POWER_SAVING_DEFAULT  "1"
#define APP_CONFIG_ENABLE_POWER_OFF             "enable_power_off"
#define APP_CONFIG_ENABLE_POWER_OFF_DEFAULT     "1"
#define APP_CONFIG_INTERVAL_DISPLAY_OFF         "interval_display_off"
#define APP_CONFIG_INTERVAL_DISPLAY_OFF_DEFAULT "10"
#define APP_CONFIG_INTERVAL_POWER_OFF           "interval_power_off"
#define APP_CONFIG_INTERVAL_POWER_OFF_DEFAULT   "60"
#define APP_CONFIG_TERMINAL_WRAP                "terminal_wrap"
#define APP_CONFIG_TERMINAL_WRAP_DEFAULT        "0"
#define APP_CONFIG_BRIGHTNESS                   "brightness"
#define APP_CONFIG_BRIGHTNESS_DEFAULT           "70"
#define APP_CONFIG_VOLUME                       "volume"
#define APP_CONFIG_VOLUME_DEFAULT               "75"
#define APP_CONFIG_NAV_SOUND                    "nav_sound"
#define APP_CONFIG_NAV_SOUND_DEFAULT            "1"
// On-screen text keyboard layout. "full" is the 6x5 per-letter grid; "classic"
// restores the phone-style 12-key multi-tap pad used before the keyboard rework.
#define APP_CONFIG_KEYBOARD_STYLE               "kbd_style"
#define APP_CONFIG_KEYBOARD_STYLE_DEFAULT       "full"
#define APP_CONFIG_CONFIRM_ACTIONS              "confirm_actions"
#define APP_CONFIG_CONFIRM_ACTIONS_DEFAULT      "1"
#define APP_CONFIG_PRIMARY_COLOR                "primary_color"
#define APP_CONFIG_PRIMARY_COLOR_DEFAULT        "Blue"
#define APP_CONFIG_NAV_MODE                     "nav_mode"
#define APP_CONFIG_NAV_MODE_DEFAULT             "default"
#define APP_CONFIG_WEB_PASSWORD                 "web_password"
#define APP_CONFIG_WEB_PASSWORD_DEFAULT         "admin"
#define APP_CONFIG_WIFI_AP_SSID                 "wifi_ap_ssid"
#define APP_CONFIG_WIFI_AP_SSID_DEFAULT         "UniGeek"
#define APP_CONFIG_WIFI_AP_PASSWORD             "wifi_ap_password"
#define APP_CONFIG_WIFI_AP_PASSWORD_DEFAULT     ""
#define APP_CONFIG_AGENT_TITLE                  "agent_title"
#define APP_CONFIG_AGENT_TITLE_DEFAULT          ""
#define APP_CONFIG_SHOW_OVERLAY                 "show_overlay"
#define APP_CONFIG_SHOW_OVERLAY_DEFAULT         "1"
#define APP_CONFIG_SCREEN_ORIENT                "screen_orient"
#define APP_CONFIG_SCREEN_ORIENT_DEFAULT        "normal"
#define APP_CONFIG_TOUCH_GUIDE_SHOWN            "touch_guide_shown"
#define APP_CONFIG_TOUCH_GUIDE_SHOWN_DEFAULT    "0"
#define APP_CONFIG_TOUCH_SWAP_XY                "cyd_touch_swap_xy"
#define APP_CONFIG_TOUCH_SWAP_XY_DEFAULT        "0"
#define APP_CONFIG_TOUCH_CALIBRATED             "cyd_touch_calibrated"
#define APP_CONFIG_TOUCH_CALIBRATED_DEFAULT     "0"
#define APP_CONFIG_WIKI_LANG                    "wiki_lang"
#define APP_CONFIG_WIKI_LANG_DEFAULT            "en"
#define APP_CONFIG_LED_MODE                     "led_mode"
#define APP_CONFIG_LED_MODE_DEFAULT             "off"
#define APP_CONFIG_MASCOT                       "mascot"
#define APP_CONFIG_MASCOT_DEFAULT               "hacker"
#define APP_CONFIG_HIDDEN_MODULES               "hidden_modules"
#define APP_CONFIG_HIDDEN_MODULES_DEFAULT       "0"
#define APP_CONFIG_UNIGOTCHI_STYLE              "unigotchi_style"
#define APP_CONFIG_UNIGOTCHI_STYLE_DEFAULT      "gotchi"

class ConfigManager
{
public:
  static ConfigManager& getInstance() {
    static ConfigManager instance;
    return instance;
  }

  void load(IStorage* storage) {
    if (!storage || !storage->isAvailable()) return;
    String content = storage->readFile("/unigeek/config");
    if (content.length() == 0) return;
    _data.clear();
    int start = 0;
    while (start < (int)content.length()) {
      int nl = content.indexOf('\n', start);
      if (nl < 0) nl = content.length();
      String line = content.substring(start, nl);
      line.trim();
      int sep = line.indexOf('=');
      if (sep > 0) _data[line.substring(0, sep)] = line.substring(sep + 1);
      start = nl + 1;
    }
  }

  void save(IStorage* storage) {
    if (!storage || !storage->isAvailable()) return;
    storage->makeDir("/unigeek");
    String content;
    for (auto& kv : _data) content += kv.first + "=" + kv.second + "\n";
    storage->writeFile("/unigeek/config", content.c_str());
  }

  String get(const String& key, const String& def = "") const {
    auto it = _data.find(key);
    return it != _data.end() ? it->second : def;
  }

  void set(const String& key, const String& value) {
    _data[key] = value;
  }

  uint16_t getThemeColor() {
    String c = get(APP_CONFIG_PRIMARY_COLOR, APP_CONFIG_PRIMARY_COLOR_DEFAULT);
    if (c == "Blue")   return TFT_BLUE;
    if (c == "Red")    return TFT_RED;
    if (c == "Green")  return TFT_DARKGREEN;
    if (c == "Cyan")   return TFT_DARKCYAN;
    if (c == "Purple") return TFT_PURPLE;
    if (c == "Brown")  return TFT_BROWN;
    if (c == "Orange") return TFT_ORANGE;
    if (c == "Violet") return TFT_VIOLET;
    return TFT_NAVY;
  }

  ConfigManager(const ConfigManager&)            = delete;
  ConfigManager& operator=(const ConfigManager&) = delete;

private:
  ConfigManager() = default;
  std::map<String, String> _data;
};

#define Config ConfigManager::getInstance()
