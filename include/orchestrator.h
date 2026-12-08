#pragma once

#include <cstdint>

#include "hal.h"
#include "node_config.h"
#include "payload.h"

// Filled by name in main.cpp. Every member defaults to its node_config.h
// value, so a member that is not set still gets a sane one.
struct NodeConfig {
  const char* nodeId = NODE_ID;
  int dhtMaxRetries = DHT_MAX_RETRIES;
  int dhtRetryDelayMs = DHT_RETRY_MS;
  int dhtSettleDelayMs = DHT_SETTLE_MS;
  int loraMaxRetries = LORA_MAX_RETRIES;
  int loraRetryDelayMs = LORA_RETRY_DELAY_MS;
  float lowBatVoltage = LOW_BAT_VOLTAGE;
  // With NodeRtcState, lb stays set until the voltage is above this.
  float lowBatClearVoltage = LOW_BAT_CLEAR_VOLTAGE;
  int sleepMinutes = SLEEP_MINUTES;
  // Show the display every Nth boot (see displayEveryNFromMinutes()).
  int displayEveryN = displayEveryNFromMinutes(DISPLAY_EVERY_MINUTES, SLEEP_MINUTES);
  int displaySeconds = DISPLAY_SECONDS;
  // Below this the node still sends, then sleeps criticalSleepMinutes
  // instead of sleepMinutes to stop draining a nearly empty cell.
  float criticalBatVoltage = CRITICAL_BAT_VOLTAGE;
  int criticalSleepMinutes = CRITICAL_SLEEP_MINUTES;
  // Each sleep is offset by up to +/- sleepJitterMs so nodes powered up
  // together drift apart instead of colliding on every wake.
  int sleepJitterMs = SLEEP_JITTER_MS;
  // A fresh random number for this wake (esp_random() on hardware); fixed
  // in tests so sleep durations are predictable.
  uint32_t randomValue = 0;
  // Send the compact binary frame (see encodeFrame()) instead of JSON. The
  // gateway must already decode it (loragateway #29 or later).
  bool binaryPayload = BINARY_PAYLOAD != 0;
  // v2 session id for binary frames (see pickSessionId()); 0 sends v1.
  uint32_t sessionId = 0;
  // O2: below tierBatVoltage (and above criticalBatVoltage) sleep
  // tierSleepMinutes. 0 turns the tier off.
  float tierBatVoltage = TIER_BAT_VOLTAGE;
  int tierSleepMinutes = TIER_SLEEP_MINUTES;
  // O1: skip unchanged readings, send at least every heartbeatMinutes.
  // Needs binaryPayload and a NodeRtcState; otherwise every wake sends.
  bool sendOnChange = SEND_ON_CHANGE != 0;
  int heartbeatMinutes = HEARTBEAT_MINUTES;
  float deadbandTempC = DEADBAND_TEMP_C;
  float deadbandHumidityPct = DEADBAND_HUMIDITY_PCT;
  float deadbandVolts = DEADBAND_VOLTS;
};

// State runNode() keeps across deep sleep (RTC_DATA_ATTR in main.cpp).
// Like the other RTC counters it resets when the node loses power.
struct NodeRtcState {
  // The low-battery flag of the last wake, for the hysteresis.
  bool lowBattery = false;
  // Send on change (O1): what the last successful send carried, and the
  // minutes slept since then (lastSleepMinutes is added on each wake).
  bool hasLastSent = false;
  bool lastSentValid = false;
  bool lastSentLowBattery = false;
  float lastSentTempC = 0.0f;
  float lastSentHumidityPct = 0.0f;
  float lastSentVolts = 0.0f;
  uint32_t minutesSinceSend = 0;
  uint32_t lastSleepMinutes = 0;
};

struct NodeOutcome {
  bool dhtOk;
  bool loraOk;
  // True when send-on-change skipped this wake's send (radio never started).
  bool skipped;
  bool displayed;
  // What was sent, as text: the JSON payload, or "frame " plus the binary
  // frame in hex. Used for logging and tests.
  char payload[192];
};

// Runs one full sensor-node cycle: read (with retry), transmit (with
// retry), decide whether to light the display, and sleep. bootCount is
// the caller's already-incremented per-boot counter; txCount is the
// caller's RTC-persisted send counter, incremented here only when a send
// is actually attempted (matching the original firmware's behavior).
// versionReported is the caller's RTC-persisted "has the gateway actually
// received this node's firmware version yet" flag (false only right after a
// real power-on, since RTC memory resets then): while false, the outgoing
// payload includes "sw" (see formatPayload()), and this only flips it to
// true once a send carrying that field actually succeeds -- so a cold boot
// whose radio fails to init, or whose every send attempt fails, leaves it
// false and keeps retrying on the next wake, rather than permanently
// missing its one window to report (this node has no OTA path, so losing
// that window meant not reporting again until a physical flash/battery
// swap; Codex review on loratemp PR #12).
// rtc, when given, carries state across wakes (low-battery hysteresis);
// without it lb is a plain threshold. faults, when given (RTC_NOINIT, see
// noteReset()), counts radio-init failures, and binary frames carry the
// reset reason and counters in the extension block on the sends that also
// carry the version (first 3 after a reset, then daily) and on the first
// successful send after a counter changed.
// Always ends by calling clock.deepSleep(), which never returns on real
// hardware, so every code path — success, DHT failure, LoRa failure, or
// LoRa init failure — is guaranteed to put the node back to sleep.
NodeOutcome runNode(const NodeConfig& cfg, uint32_t bootCount, uint32_t& txCount,
                     bool& versionReported, ISensor& sensor, ILoRaRadio& radio,
                     IDisplay& display, IPower& power, IClock& clock, ILogger& logger,
                     NodeRtcState* rtc = nullptr, NodeFaultState* faults = nullptr);
