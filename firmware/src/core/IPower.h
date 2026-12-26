//
// Created by L Shaf on 2026-02-19.
//

#pragma once

class IPower
{
public:
  virtual ~IPower() = default;
  virtual void    begin()                       = 0;
  virtual uint8_t getBatteryPercentage()        = 0;
  virtual bool    isCharging()                  = 0;
  virtual void    lightSleep()                  {}
  virtual void    deepSleep()                   {}
  virtual void    powerOff()                    = 0;
  virtual void    setExtOutput(bool /*enable*/) {}  // Grove 5V: true=output, false=input

  // 5V on the USB port, for USB host mode. Boards that can't supply it keep
  // the defaults and need external power.
  virtual bool     hasUsbOutput()                { return false; }
  virtual bool     setUsbOutput(bool /*enable*/) { return false; }  // false = not possible
  virtual bool     isUsbOutputActive()           { return false; }  // supplying 5V right now
  virtual bool     isUsbPowered()                { return false; }  // something else feeds the port
  virtual uint16_t getUsbMillivolts()            { return 0; }      // 0 = unknown
};
