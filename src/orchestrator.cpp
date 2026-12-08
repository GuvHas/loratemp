#include "orchestrator.h"

#include <cstdio>
#include <cstring>
#include <limits>

namespace {

// The radio is already off by now: runNode() ends it as soon as it is done
// with it, so the SX127x does not stay powered through the display hold.
void goToSleep(const NodeConfig& cfg, IClock& clock, IDisplay& display, bool displayed,
               int minutes, NodeRtcState* rtc) {
  if (displayed) {
    display.off();
  }
  if (rtc) rtc->lastSleepMinutes = static_cast<uint32_t>(minutes);
  clock.deepSleep(jitteredSleepMicros(minutes, cfg.sleepJitterMs, cfg.randomValue));
}

int chooseSleepMinutes(const NodeConfig& cfg, float voltage) {
  if (voltage < cfg.criticalBatVoltage) return cfg.criticalSleepMinutes;
  if (cfg.tierBatVoltage > 0.0f && voltage < cfg.tierBatVoltage) return cfg.tierSleepMinutes;
  return cfg.sleepMinutes;
}

// Moved at least `band` (with a little slack, so 21.7 - 21.5 counts as 0.2).
bool movedBy(float now, float before, float band) {
  float d = now > before ? now - before : before - now;
  return d >= band - 1e-3f;
}

// O1: whether this wake has nothing worth sending. Everything that is not
// a plain reading (a sensor failure, a low-battery change, a version or
// health report) always goes out.
bool unchangedSinceLastSend(const NodeConfig& cfg, const NodeRtcState& rtc, const SensorReading& reading,
                            float voltage, bool lowBat, int sleepMinutes) {
  if (!rtc.hasLastSent) return false;
  // Skipping now would push the next chance to send past the heartbeat.
  if (rtc.minutesSinceSend + static_cast<uint32_t>(sleepMinutes) > static_cast<uint32_t>(cfg.heartbeatMinutes)) {
    return false;
  }
  if (reading.valid != rtc.lastSentValid || lowBat != rtc.lastSentLowBattery) return false;
  if (movedBy(voltage, rtc.lastSentVolts, cfg.deadbandVolts)) return false;
  if (reading.valid && (movedBy(reading.temperatureC, rtc.lastSentTempC, cfg.deadbandTempC) ||
                        movedBy(reading.humidityPct, rtc.lastSentHumidityPct, cfg.deadbandHumidityPct))) {
    return false;
  }
  return true;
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
    logger.error("DHT Read Failed after retries!");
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
    logger.error("Battery critical, sleeping longer");
  }
  const int sleepMinutes = chooseSleepMinutes(cfg, voltage);
  const bool sendOnChange = cfg.sendOnChange && cfg.binaryPayload && rtc != nullptr;
  if (rtc) rtc->minutesSinceSend += rtc->lastSleepMinutes;

  // The version goes out while the gateway hasn't actually received it yet
  // (see versionReported's doc comment on runNode()) and on its cadence.
  // Node health is due with the version cadence, and once more after any
  // counter changes (a radio-init failure, a reset counted by noteReset())
  // until a send carrying it succeeds. Decided before the radio starts, on
  // the seq this send would get, so send-on-change cannot skip it.
  const bool reportVersion = shouldReportVersion(versionReported, txCount + 1, cfg.sleepMinutes);
  bool healthDue = false;
  if (faults) {
    const FaultCounts& c = faults->counts;
    const FaultCounts& r = faults->reported;
    bool changed = c.watchdogResets != r.watchdogResets || c.brownouts != r.brownouts ||
                   c.radioInitFailures != r.radioInitFailures;
    healthDue = reportVersion || changed;
  }

  if (sendOnChange && !reportVersion && !healthDue &&
      unchangedSinceLastSend(cfg, *rtc, reading, voltage, lowBat, sleepMinutes)) {
    logger.log("Reading unchanged, not sending");
    outcome.skipped = true;
    outcome.displayed = showDisplay;
    if (showDisplay) {
      display.showReading(reading, voltage, lowBat, true);
      clock.idleMs(cfg.displaySeconds * 1000);
    }
    goToSleep(cfg, clock, display, showDisplay, sleepMinutes, rtc);
    return outcome;
  }

  if (!radio.begin()) {
    radio.end();  // clean up a partial initialization
    logger.error("LoRa Init Failed!");
    if (faults && faults->counts.radioInitFailures < 255) faults->counts.radioInitFailures++;
    outcome.displayed = showDisplay;
    goToSleep(cfg, clock, display, showDisplay, sleepMinutes, rtc);
    return outcome;
  }

  txCount++;
  // reportVersion (decided above, on this txCount) is fixed for the whole
  // wake, so a mid-cycle flip doesn't change what this payload claims
  // partway through its own retries.
  FrameExtension ext;
  if (healthDue) {
    ext.resetReason = faults->lastResetReason;
    ext.hasFaults = true;
    ext.faults = faults->counts;
  }
  // A send-on-change node tells the gateway the longest it may stay quiet,
  // so it is not reported offline between changes.
  if (sendOnChange) {
    int gap = cfg.heartbeatMinutes > sleepMinutes ? cfg.heartbeatMinutes : sleepMinutes;
    ext.maxIntervalMin = static_cast<uint8_t>(gap > 255 ? 255 : gap);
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
    logger.error("LoRa TX failed after retries!");
  } else {
    if (faults && ext.hasFaults && frameLen > 0) faults->reported = ext.faults;
    if (rtc) {
      rtc->hasLastSent = true;
      rtc->lastSentValid = reading.valid;
      rtc->lastSentLowBattery = lowBat;
      rtc->lastSentTempC = reading.temperatureC;
      rtc->lastSentHumidityPct = reading.humidityPct;
      rtc->lastSentVolts = voltage;
      rtc->minutesSinceSend = 0;
    }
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

  goToSleep(cfg, clock, display, showDisplay, sleepMinutes, rtc);
  return outcome;
}
