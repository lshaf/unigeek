//
// Created by L Shaf on 2026-03-26.
//

#pragma once

#include "ui/templates/ListScreen.h"
#include "ui/views/ScrollListView.h"
#include "ui/views/LogView.h"
#include "utils/gps/GpsModule.h"
#include "utils/gps/WiGLEUtil.h"
#include "ui/views/WardriveMapView.h"

class GpsScreen : public ListScreen
{
public:
  const char* title() override { return "GPS"; }
  bool inhibitPowerOff() override { return _state == STATE_WARDRIVING; }

  void onInit() override;
  void onUpdate() override;
  void onRender() override;
  void onBack() override;
  void onItemSelected(uint8_t index) override;

private:
  enum State {
    STATE_LOADING,
    STATE_MENU,
    STATE_INFO,
    STATE_WARDRIVING,
    STATE_STATS,
    STATE_UPLOAD,
    STATE_MAP_PICK,
    STATE_MAP,
  } _state = STATE_LOADING;

  WardriveMapView _map;

  GpsModule _gps;
  unsigned long _lastRender = 0;
  unsigned long _initTime = 0;
  bool _infoInitialized = false;
  bool _loadingChromeDrawn = false;
  uint8_t _menuReturnIndex = 0;

  // GPS pin config (set in onInit)
  int8_t _txPin = -1;
  int8_t _rxPin = -1;
  uint32_t _baudRate = 9600;

  ListItem _menuItems[9] = {
    {"View GPS Info"},
    {"Scan Mode"},
    {"Wardrive Mode"},
    {"Wardriver"},
    {"Internet"},
    {"WiGLE Token"},
    {"Wardrive Stat"},
    {"Upload Wardrive"},
    {"Map View"},
  };

  ScrollListView _infoView;
  ScrollListView::Row _infoRows[8];

  // Wigle stats
  ScrollListView _statsView;
  ScrollListView::Row _statsRows[WiGLEUtil::MAX_STAT_ROWS];

  // Wigle upload
  ListItem _uploadItems[WiGLEUtil::MAX_FILES];
  String _fileNames[WiGLEUtil::MAX_FILES];
  String _fileLabels[WiGLEUtil::MAX_FILES];
  bool _fileUploaded[WiGLEUtil::MAX_FILES];
  uint8_t _fileCount = 0;

  String _wigleTokenSub;
  String _internetSub;
  String _scanModeSub;
  String _wardModeSub;
  GpsModule::ScanMode _scanMode = GpsModule::SCAN_WIFI_BLE;
  GpsModule::WardriveMode _wardMode = GpsModule::MODE_DRIVING;

  void _showMenu();
  void _selectScanMode();
  void _selectWardriveMode();
  void _connectInternet();
  void _editWigleToken();
  void _showWigleStats();
  void _showUploadMenu();
  void _uploadFile(uint8_t fileIndex);
  void _showMapPickMenu();
  void _openMap(uint8_t fileIndex);
  void _renderInfo();
  void _renderWardriver();
  static void _wardStatusCb(Sprite& sp, int barY, int width, void* userData);
  LogView _wardLog;

  void _enableGnssPower();
  void _disableGnssPower();
};
