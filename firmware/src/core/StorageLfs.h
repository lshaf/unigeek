//
// Created by L Shaf on 2026-02-23.
//

#pragma once

#include "core/IStorage.h"
#include <FS.h>
#include <LittleFS.h>

class StorageLfs : public IStorage
{
public:
  bool begin() {
    _available = LittleFS.begin(true);  // true = format on fail
    return _available;
  }

  bool     isAvailable() override { return _available; }
  uint64_t totalBytes()  override { return _available ? LittleFS.totalBytes() : 0; }
  uint64_t usedBytes()   override { return _available ? LittleFS.usedBytes()  : 0; }
  uint64_t freeBytes()   override {
    uint64_t t = totalBytes(), u = usedBytes();
    return (u < t) ? (t - u) : 0;
  }
  fs::File open(const char* path, const char* mode) override {
    if (!_available) return fs::File();
    return LittleFS.open(path, mode);
  }

  bool exists(const char* path) override {
    if (!_available) return false;
    return LittleFS.exists(path);
  }

  String readFile(const char* path) override {
    if (!_available) return "";
    fs::File f = LittleFS.open(path, FILE_READ);
    if (!f) return "";
    String content = f.readString();
    f.close();
    return content;
  }

  bool writeFile(const char* path, const char* content) override {
    if (!_available) return false;
    _makeDir(path);
    fs::File f = LittleFS.open(path, FILE_WRITE);
    if (!f) return false;
    f.print(content);
    f.close();
    return true;
  }

  bool deleteFile(const char* path) override {
    if (!_available) return false;
    return LittleFS.remove(path);
  }

  bool makeDir(const char* path) override {
    if (!_available) return false;
    String p = path;
    for (int i = 1; i < (int)p.length(); i++) {
      if (p[i] == '/') {
        String sub = p.substring(0, i);
        if (!LittleFS.exists(sub.c_str())) LittleFS.mkdir(sub.c_str());
      }
    }
    if (!LittleFS.exists(path)) return LittleFS.mkdir(path);
    return true;
  }

  bool renameFile(const char* from, const char* to) override {
    if (!_available) return false;
    return LittleFS.rename(from, to);
  }

  bool removeDir(const char* path) override {
    if (!_available) return false;
    return LittleFS.rmdir(path);
  }

  uint8_t listDir(const char* path, DirEntry* out, uint8_t max) override {
    if (!_available) return 0;
    fs::File dir = LittleFS.open(path);
    if (!dir) return 0;
    uint8_t count = 0;
    while (count < max) {
      // Lightweight iteration — no File handle allocated per entry. Matches
      // Bruce's readFs and dramatically reduces open/close overhead on
      // directories with many entries.
      bool   isDir;
      String full = dir.getNextFileName(&isDir);
      if (full.length() == 0) break;
      int slash = full.lastIndexOf('/');
      out[count].name  = (slash >= 0) ? full.substring(slash + 1) : full;
      out[count].isDir = isDir;
      count++;
    }
    dir.close();
    return count;
  }

  fs::FS& getFS() override { return LittleFS; }

private:
  bool _available = false;

  // create parent dirs before writing
  void _makeDir(const char* filePath) {
    String p = filePath;
    int last = p.lastIndexOf('/');
    if (last <= 0) return;
    makeDir(p.substring(0, last).c_str());
  }
};