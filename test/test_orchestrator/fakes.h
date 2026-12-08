#pragma once

#include <string>
#include <vector>

#include "hal.h"
#include "orchestrator.h"

// Test doubles for hal.h, used to drive the orchestrator through
// hardware edge cases (timeouts, TX failures) without any real hardware.

class FakeSensor : public ISensor {
 public:
  std::vector<SensorReading> queuedReads;  // one entry consumed per read() call
  int beginCalls = 0;
  int readCalls = 0;

  void begin() override { beginCalls++; }

  SensorReading read() override {
    SensorReading result = readCalls < static_cast<int>(queuedReads.size())
                                ? queuedReads[readCalls]
                                : SensorReading{0.0f, 0.0f, false};
    readCalls++;
    return result;
  }
};

class FakeRadio : public ILoRaRadio {
 public:
  bool beginResult = true;
  std::vector<bool> queuedSendResults;  // one entry consumed per send() call
  std::vector<std::string> sentPayloads;
  int beginCalls = 0;
  int sendCalls = 0;
  int endCalls = 0;

  bool begin() override {
    beginCalls++;
    return beginResult;
  }

  bool send(const uint8_t* data, size_t len) override {
    sentPayloads.push_back(std::string(reinterpret_cast<const char*>(data), len));
    bool result = sendCalls < static_cast<int>(queuedSendResults.size())
                      ? queuedSendResults[sendCalls]
                      : false;
    sendCalls++;
    return result;
  }

  void end() override { endCalls++; }
};

class FakeDisplay : public IDisplay {
 public:
  int initCalls = 0;
  int showReadingCalls = 0;
  int offCalls = 0;
  bool lastSent = false;
  bool lastLowBat = false;
  SensorReading lastReading{0.0f, 0.0f, false};

  void init() override { initCalls++; }

  void showReading(const SensorReading& reading, float voltage, bool lowBat, bool sent) override {
    (void)voltage;
    showReadingCalls++;
    lastReading = reading;
    lastLowBat = lowBat;
    lastSent = sent;
  }

  void off() override { offCalls++; }
};

class FakePower : public IPower {
 public:
  float voltage = 3.9f;

  float readBatteryVoltage() override { return voltage; }
};

class FakeClock : public IClock {
 public:
  std::vector<uint32_t> delaysMs;  // busy waits (CPU stays awake)
  std::vector<uint32_t> idlesMs;   // low-power waits (light sleep on hardware)
  uint64_t sleptMicros = 0;
  int sleepCalls = 0;

  void delayMs(uint32_t ms) override { delaysMs.push_back(ms); }
  void idleMs(uint32_t ms) override { idlesMs.push_back(ms); }

  void deepSleep(uint64_t micros) override {
    sleptMicros = micros;
    sleepCalls++;
  }
};

class FakeLogger : public ILogger {
 public:
  std::vector<std::string> messages;

  std::vector<std::string> errors;  // the subset logged as errors

  void log(const char* msg) override { messages.push_back(msg); }
  void error(const char* msg) override {
    errors.push_back(msg);
    messages.push_back(msg);
  }
};

inline NodeConfig defaultTestConfig() {
  NodeConfig cfg;
  cfg.nodeId = "TestNode";
  cfg.dhtMaxRetries = 3;
  cfg.dhtRetryDelayMs = 2000;
  cfg.dhtSettleDelayMs = 2000;
  cfg.loraMaxRetries = 2;
  cfg.loraRetryDelayMs = 100;
  cfg.lowBatVoltage = 3.3f;
  cfg.sleepMinutes = 5;
  cfg.displayEveryN = 12;
  cfg.displaySeconds = 2;
  cfg.criticalBatVoltage = 3.2f;
  cfg.criticalSleepMinutes = 60;
  cfg.sleepJitterMs = 0;      // keeps sleep durations exact in tests
  cfg.randomValue = 0;
  cfg.binaryPayload = false;  // JSON unless a test opts in
  cfg.sessionId = 0;          // v1 unless a test opts in
  cfg.sendOnChange = false;   // every wake sends unless a test opts in
  cfg.tierBatVoltage = 0.0f;  // no middle battery tier unless a test opts in
  return cfg;
}
