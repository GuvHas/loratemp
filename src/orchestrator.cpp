#include "orchestrator.h"

#include <cstdio>
#include <cstring>
#include <limits>

namespace {

// The radio is already off by now: runNode() ends it as soon as it is done
// with it, so the SX127x does not stay powered through the display hold.
void goToSleep(const NodeConfig& cfg, IClock& clock, IDisplay& display, bool displayed,
               bool criticalBattery) {
  if (displayed) {
    display.off();
  }
  int minutes = criticalBattery ? cfg.criticalSleepMinutes : cfg.sleepMinutes;
  clock.deepSleep(jitteredSleepMicros(minutes, cfg.sleepJitterMs, cfg.randomValue));
}

}  // namespace

NodeOutcome runNode(const NodeConfig& cfg, uint32_t bootCount, uint32_t& txCount,
                     bool& versionReported, ISensor& sensor, ILoRaRadio& radio,
                     IDisplay& display, IPower& power, IClock& clock, ILogger& logger,
                     NodeRtcState* rtc, NodeFaultState* faults) {
  NodeOutcome outcome{};
  outcome.payload[0] = '\0';

  bool showDisplay = isScheduledDisplayBoot(bootCount, cfg.displayEveryN);
  if (showDisplay) {
    display.init();
  }

  sensor.begin();
  clock.idleMs(cfg.dhtSettleDelayMs);  // let sensor and voltage rail stabilize

  SensorReading reading{0.0f, 0.0f, false};
  for (int attempt = 0; attempt < cfg.dhtMaxRetries; attempt++) {
    reading = sensor.read();
    if (reading.valid && !isPlausibleReading(reading)) {
      logger.log("DHT read out of range, discarded");
      reading.valid = false;
    }
    if (reading.valid) {
      break;
    }
    if (attempt < cfg.dhtMaxRetries - 1) {
      clock.idleMs(cfg.dhtRetryDelayMs);
    }
  }
  outcome.dhtOk = reading.valid;
  if (!outcome.dhtOk) {
    logger.log("DHT Read Failed after retries!");
  }

  float voltage = power.readBatteryVoltage();
  bool lowBat = rtc ? lowBatteryWithHysteresis(rtc->lowBattery, voltage, cfg.lowBatVoltage,
                                               cfg.lowBatClearVoltage)
                    : voltage < cfg.lowBatVoltage;
  if (rtc) rtc->lowBattery = lowBat;
  // formatPayload() and encodeFrame() set lb from `voltage < threshold`.
  // This threshold makes that comparison give lowBat, hysteresis included.
  const float lbThreshold =
      lowBat ? std::numeric_limits<float>::infinity() : -std::numeric_limits<float>::infinity();
  bool criticalBat = voltage < cfg.criticalBatVoltage;
  if (criticalBat) {
    logger.log("Battery critical, sleeping longer");
  }

  if (!radio.begin()) {
    radio.end();  // clean up a partial initialization
    logger.log("LoRa Init Failed!");
    if (faults && faults->counts.radioInitFailures < 255) faults->counts.radioInitFailures++;
    outcome.displayed = showDisplay;
    goToSleep(cfg, clock, display, showDisplay, criticalBat);
    return outcome;
  }

  txCount++;
  // Only reported while the gateway hasn't actually confirmed receipt yet
  // (see versionReported's doc comment on runNode()); decided once, before
  // the send attempts below, so a mid-cycle flip doesn't change what this
  // specific payload claims partway through its own retries.
  bool reportVersion = shouldReportVersion(versionReported, txCount, cfg.sleepMinutes);

  // Node health rides along with the version cadence, and once more after
  // any counter changes (a radio-init failure, a reset counted by
  // noteReset()) until a send carrying it succeeds.
  FrameExtension ext;
  if (faults) {
    const FaultCounts& c = faults->counts;
    const FaultCounts& r = faults->reported;
    bool changed = c.watchdogResets != r.watchdogResets || c.brownouts != r.brownouts ||
                   c.radioInitFailures != r.radioInitFailures;
    if (reportVersion || changed) {
      ext.resetReason = faults->lastResetReason;
      ext.hasFaults = true;
      ext.faults = c;
    }
  }

  uint8_t packet[sizeof(outcome.payload)];
  size_t packetLen = 0;
  int frameLen = -1;
  if (cfg.binaryPayload) {
    frameLen = encodeFrame(packet, sizeof(packet), cfg.nodeId, reading, voltage,
                           lbThreshold, bootCount, txCount,
                           reportVersion ? nodeFirmwareVersion() : nullptr, cfg.sessionId, &ext);
  }
  if (frameLen > 0) {
    packetLen = static_cast<size_t>(frameLen);
    // Log text: "frame " + hex, truncated to fit if the frame is very long.
    static const char* kHex = "0123456789ABCDEF";
    size_t pos = static_cast<size_t>(snprintf(outcome.payload, sizeof(outcome.payload), "frame "));
    for (size_t i = 0; i < packetLen && pos + 2 < sizeof(outcome.payload); i++) {
      outcome.payload[pos++] = kHex[packet[i] >> 4];
      outcome.payload[pos++] = kHex[packet[i] & 0x0F];
    }
    outcome.payload[pos] = '\0';
  } else {
    // JSON, also the fallback if a binary frame cannot be built (an id
    // longer than 255 bytes): formatPayload() always produces something.
    int len = formatPayload(outcome.payload, sizeof(outcome.payload), cfg.nodeId, reading,
                            voltage, lbThreshold, bootCount, txCount, reportVersion);
    packetLen = len > 0 ? static_cast<size_t>(len) : 0;
    memcpy(packet, outcome.payload, packetLen);
  }

  char sendMsg[sizeof(outcome.payload) + 16];
  snprintf(sendMsg, sizeof(sendMsg), "Sending: %s", outcome.payload);
  logger.log(sendMsg);

  bool sent = false;
  for (int attempt = 0; attempt < cfg.loraMaxRetries; attempt++) {
    sent = radio.send(packet, packetLen);
    if (sent) {
      break;
    }
    if (attempt < cfg.loraMaxRetries - 1) {
      clock.delayMs(cfg.loraRetryDelayMs);
    }
  }
  // Done with the radio: power it down before the display hold.
  radio.end();
  outcome.loraOk = sent;
  if (!outcome.loraOk) {
    logger.log("LoRa TX failed after retries!");
  } else {
    if (faults && ext.hasFaults && frameLen > 0) faults->reported = ext.faults;
  }
  if (outcome.loraOk && reportVersion) {
    // The payload that just went out over the air actually carried "sw";
    // only now is it safe to stop repeating it. Left false on any failure
    // above (or if radio.begin() failed before this point at all) so the
    // next wake retries with "sw" included again.
    versionReported = true;
  }

  if (!showDisplay && shouldForceDisplay(outcome.dhtOk, outcome.loraOk)) {
    showDisplay = true;
    display.init();
  }

  outcome.displayed = showDisplay;
  if (showDisplay) {
    display.showReading(reading, voltage, lowBat, outcome.loraOk);
    clock.idleMs(cfg.displaySeconds * 1000);
  }

  goToSleep(cfg, clock, display, showDisplay, criticalBat);
  return outcome;
}
