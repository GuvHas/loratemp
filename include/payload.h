#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "radio_profile.h"

// Pure, hardware-independent logic extracted from main.cpp so it can be
// exercised with native unit tests (no ESP32/Arduino toolchain required).

struct SensorReading {
  float temperatureC;
  float humidityPct;
  bool valid;  // false if the DHT22 read failed after all retries
};

// DHT22 measuring range: -40 to 80 C and 0 to 100 % RH. A read outside it
// (or NaN, or one already marked invalid) is a bad read, so runNode()
// retries it instead of sending a spike to Home Assistant.
bool isPlausibleReading(const SensorReading& reading);

// The low-battery flag with hysteresis: set below setBelow, cleared only
// above clearAbove, so a voltage that wobbles under load around the
// threshold does not flap the lb binary sensor. wasLow is the previous
// wake's flag. clearAbove <= setBelow behaves as a plain threshold.
bool lowBatteryWithHysteresis(bool wasLow, float voltage, float setBelow, float clearAbove);

// Builds the JSON payload sent over LoRa. Always emits every field (using
// JSON null for t/h when the reading is invalid) so downstream MQTT
// subscribers/HA templates never see a missing key. Falls back to a
// minimal error payload if the full message doesn't fit in buf, and to a
// fixed literal if even that doesn't fit.
//
// Appends "sw": NODE_FW_VERSION when includeSwVersion is true, and omits it
// entirely otherwise. The caller (runNode(), via its versionReported
// parameter) decides this based on whether the gateway has actually
// confirmed receipt of this node's version yet -- not simply "is this boot
// number 1" -- so a cold boot whose LoRa radio fails to init, or whose send
// never gets through after all retries, keeps trying on every subsequent
// wake instead of permanently missing its one window to report (a node has
// no OTA path, so losing that window meant not until the next physical
// flash/battery-swap). Every packet after a *successful* report omits "sw"
// entirely: the gateway remembers whatever version it was last told (see
// loragateway's GatewayOrchestrator::swVersionByNode_), so repeating a
// value that can't have changed since the last packet would waste airtime
// and battery for nothing.
//
// Returns the number of bytes written (excluding the null terminator).
int formatPayload(char* buf, size_t bufSize, const char* nodeId,
                   const SensorReading& reading, float batteryVoltage,
                   float lowBatteryThreshold, uint32_t bootCount,
                   uint32_t txCount, bool includeSwVersion);

// Builds a binary frame (layout in loragateway's CLAUDE.md, "Binary frame
// v1"): 0xC1, flags, id length + id, uint24 boot and seq,
// int16 t in 0.1 C (0x8000 = null), uint16 h in 0.1 % (0xFFFF = null),
// uint8 v as (mV - 2000) / 10, then sw as length + ASCII when swVersion is
// non-null and non-empty. Counters keep their low 24 bits; out-of-range
// values are clamped. Returns the frame length, or -1 if nodeId is empty or
// longer than 255 bytes, or the frame does not fit in bufSize.
//
// A non-zero sessionId makes it a v2 frame: flag bit 3 and the id as 4
// little-endian bytes at the end. 0 sends v1 (no session).
//
// A non-null ext with anything set adds the extension block (flag bit 4,
// always last): ext_len, then type/len/value entries in the order 0x01
// reset reason, 0x03 fault counters, 0x02 max interval. Layout in
// loragateway's CLAUDE.md ("Extension block"); gateways without it reject
// such frames, so the gateway ships first.
// Trivial on purpose (no member initializers): it lives in RTC_NOINIT
// memory, which must not get a constructor. Use FaultCounts{} for zeros.
struct FaultCounts {
  uint8_t watchdogResets;
  uint8_t brownouts;
  uint8_t radioInitFailures;
};
struct FrameExtension {
  int resetReason = -1;        // 0x01, esp_reset_reason_t; -1 leaves it out
  bool hasFaults = false;      // 0x03
  FaultCounts faults{};
  uint8_t maxIntervalMin = 0;  // 0x02, longest gap until the next send; 0 leaves it out
  bool empty() const { return resetReason < 0 && !hasFaults && maxIntervalMin == 0; }
};
int encodeFrame(uint8_t* buf, size_t bufSize, const char* nodeId, const SensorReading& reading,
                float batteryVoltage, float lowBatteryThreshold, uint32_t bootCount,
                uint32_t txCount, const char* swVersion, uint32_t sessionId = 0,
                const FrameExtension* ext = nullptr);

// esp_reset_reason_t values (ESP-IDF 5) the fault counters care about.
constexpr int kResetPowerOn = 1;
constexpr int kResetSoftware = 3;
constexpr int kResetPanic = 4;
constexpr int kResetIntWdt = 5;
constexpr int kResetTaskWdt = 6;
constexpr int kResetOtherWdt = 7;
constexpr int kResetDeepSleep = 8;
constexpr int kResetBrownout = 9;

// Review A2. Lives in RTC_NOINIT memory (main.cpp), which survives
// watchdog resets, panics and brownouts where RTC_DATA_ATTR is
// re-initialised, so the node can say why it restarted and how often.
// After a power-on it holds garbage, hence the magic. Trivial on purpose,
// like FaultCounts: no constructor may touch it at boot.
constexpr uint32_t kFaultStateMagic = 0xC1FA1702u;
struct NodeFaultState {
  uint32_t magic;
  uint8_t lastResetReason;
  FaultCounts counts;
  // What the last successful send carried, so a change is sent once.
  FaultCounts reported;
};

static_assert(std::is_trivial<NodeFaultState>::value, "RTC_NOINIT state must have no constructor");

// Call once per wake with esp_reset_reason(). A power-on (or bad magic)
// starts the state over; a deep-sleep wake changes nothing; any other
// reason becomes lastResetReason, and watchdog/panic resets and brownouts
// are counted, saturating at 255.
void noteReset(NodeFaultState& state, int resetReason);

// v2 session id: drawn once per cold boot (RTC memory reset leaves it 0) and
// kept through deep sleep, so the gateway can tell a power cycle from an old
// packet. Returns `current` unchanged when it is already set; otherwise up
// to kSessionDrawAttempts draws, skipping 0 (reserved). Returns 0 if every
// draw was 0: that wake sends a v1 frame and the next wake tries again.
constexpr int kSessionDrawAttempts = 4;
uint32_t pickSessionId(uint32_t current, uint32_t (*draw)());

// Length of a MAC-derived node id ("n-" + 6 hex digits), without the NUL.
constexpr size_t kMacNodeIdLength = 8;

// Writes the node id to use into out (at least kMacNodeIdLength + 1 bytes):
// configuredId when it is non-null and non-empty, otherwise "n-" plus the
// last 3 bytes of the chip's MAC in lowercase hex. efuseMac is
// ESP.getEfuseMac(), which holds the first MAC byte in its lowest 8 bits,
// so MAC aa:bb:cc:dd:ee:ff gives "n-ddeeff", matching the printed MAC.
// Returns out, or configuredId itself when that is used.
const char* resolveNodeId(const char* configuredId, uint64_t efuseMac, char* out, size_t outSize);

// This build's firmware version (NODE_FW_VERSION, or "dev").
const char* nodeFirmwareVersion();

// Whether this send should carry the firmware version. The gateway never
// acknowledges, so a send that "succeeded" may still have been lost: the
// version goes out on every send until one succeeds, on the first 3 sends
// after power-up (txCount 1 to 3), and once a day (every 1440 / sleepMinutes
// sends). It costs a few bytes on a handful of packets a day.
bool shouldReportVersion(bool versionReported, uint32_t txCount, int sleepMinutes);

// Deep-sleep duration in microseconds, for esp_sleep_enable_timer_wakeup.
uint64_t sleepMicros(int sleepMinutes);

// sleepMicros(sleepMinutes) offset by a uniformly chosen amount in
// [-jitterMaxMs, +jitterMaxMs], picked by randomValue. Never less than 1 s.
uint64_t jitteredSleepMicros(int sleepMinutes, int jitterMaxMs, uint32_t randomValue);

// Time on air in milliseconds (rounded) for one LoRa packet of payloadLen
// bytes with the given radio settings, using the Semtech SX127x formula with
// an explicit header. Low data rate optimisation is on when the symbol time
// in whole milliseconds exceeds 16, the same rule as the radio library.
uint32_t loraAirtimeMs(size_t payloadLen, const RadioProfile& radio);

// How long a send may wait for the radio's TX-done signal before it is
// treated as failed: twice the airtime plus 100 ms. A radio that never
// signals TX-done must not keep the node awake (and draining) forever.
uint32_t loraTxTimeoutMs(size_t payloadLen, const RadioProfile& radio);

// Display cadence in boots for a cadence in minutes: displayEveryMinutes /
// sleepMinutes, rounded, at least 1. 0 (also for a sleepMinutes of 0) means
// only the first boot shows the display on schedule.
constexpr int displayEveryNFromMinutes(int displayEveryMinutes, int sleepMinutes) {
  return (displayEveryMinutes <= 0 || sleepMinutes <= 0)
             ? 0
             : ((displayEveryMinutes + sleepMinutes / 2) / sleepMinutes < 1
                    ? 1
                    : (displayEveryMinutes + sleepMinutes / 2) / sleepMinutes);
}

// Log levels (LOG_LEVEL in node_config.h): a message at messageLevel is
// printed when configuredLevel is at least that.
constexpr int kLogError = 1;
constexpr int kLogInfo = 2;
constexpr bool logLevelAllows(int configuredLevel, int messageLevel) {
  return configuredLevel >= messageLevel;
}

// True on the regular display cadence: the very first boot, or every
// Nth boot thereafter.
bool isScheduledDisplayBoot(uint32_t bootCount, int displayEveryN);

// True if the display should be forced on outside its normal cadence
// because the sensor or the radio failed. A low battery deliberately does
// not force it: that would add the display hold to every wake exactly when
// the battery can least afford it. The "lb" flag still goes out every wake
// and the scheduled display boots still show the warning.
bool shouldForceDisplay(bool dhtOk, bool loraOk);
