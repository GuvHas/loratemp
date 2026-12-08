#pragma once

// Thin ESP32/Arduino adapters implementing the hal.h interfaces. No retry,
// scheduling, or formatting logic lives here — that's all in orchestrator.cpp.
// Not built for the native test environment (see platformio.ini).

#include <DHT.h>
#include <SSD1306.h>

#include "hal.h"
#include "radio_profile.h"

class DhtSensor : public ISensor {
 public:
  DhtSensor(uint8_t pin, uint8_t type);
  void begin() override;
  SensorReading read() override;

 private:
  DHT dht_;
};

class LoRaRadioAdapter : public ILoRaRadio {
 public:
  LoRaRadioAdapter(int sckPin, int misoPin, int mosiPin, int ssPin, int rstPin, int di0Pin,
                    const RadioProfile& radio, int txPowerDbm, int ledPin);  // ledPin -1: no TX LED
  bool begin() override;
  bool send(const uint8_t* data, size_t len) override;
  void end() override;

 private:
  int sckPin_, misoPin_, mosiPin_, ssPin_, rstPin_, di0Pin_;
  RadioProfile radio_;
  int txPowerDbm_;
  int ledPin_;
};

class Ssd1306Display : public IDisplay {
 public:
  Ssd1306Display(uint8_t address, int sdaPin, int sclPin);
  void init() override;
  void showReading(const SensorReading& reading, float voltage, bool lowBat, bool sent) override;
  void off() override;

 private:
  SSD1306 display_;
};

class AdcPower : public IPower {
 public:
  AdcPower(int batPin, float dividerRatio);
  float readBatteryVoltage() override;

 private:
  int batPin_;
  float dividerRatio_;
};

class Esp32Clock : public IClock {
 public:
  // lightSleepWaits false turns idleMs() back into a plain delay(), as a
  // switch to rule light sleep out if a board misbehaves with it.
  explicit Esp32Clock(bool lightSleepWaits);
  void delayMs(uint32_t ms) override;
  void idleMs(uint32_t ms) override;
  void deepSleep(uint64_t micros) override;

 private:
  bool lightSleepWaits_;
};

// Prints to Serial according to LOG_LEVEL (logLevelAllows()). At level 0
// main.cpp never starts Serial and nothing is printed.
class SerialLogger : public ILogger {
 public:
  explicit SerialLogger(int level) : level_(level) {}
  void log(const char* msg) override;
  void error(const char* msg) override;

 private:
  int level_;
};
