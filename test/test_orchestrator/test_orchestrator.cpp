#include <unity.h>

#include <cstring>

#include "fakes.h"
#include "orchestrator.h"

void setUp() {}
void tearDown() {}

// Records how many idles the clock had seen when the radio was shut down,
// to check the radio is off before the display hold.
class OrderedRadio : public FakeRadio {
 public:
  explicit OrderedRadio(FakeClock& clock) : clock_(clock) {}
  void end() override {
    FakeRadio::end();
    idlesAtEnd = static_cast<int>(clock_.idlesMs.size());
    sleptAtEnd = clock_.sleepCalls;
  }
  int idlesAtEnd = -1;
  int sleptAtEnd = -1;

 private:
  FakeClock& clock_;
};

// ---------- DHT read retries ----------

void test_dht_succeeds_on_first_attempt() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  NodeOutcome outcome = runNode(cfg, /*bootCount=*/2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_TRUE(outcome.dhtOk);
  TEST_ASSERT_EQUAL(1, sensor.readCalls);
  // Only the initial settle wait — no DHT retry wait, no LoRa retry delay.
  // The settle wait is a low-power idle (light sleep on hardware), never a
  // busy delay: the DHT22 only needs time, not the CPU.
  TEST_ASSERT_EQUAL(0, (int)clock.delaysMs.size());
  TEST_ASSERT_EQUAL(1, (int)clock.idlesMs.size());
  TEST_ASSERT_EQUAL_UINT32(2000, clock.idlesMs[0]);
  TEST_ASSERT_EQUAL(1, (int)logger.messages.size());
  TEST_ASSERT_TRUE(logger.messages[0].rfind("Sending: {", 0) == 0);
}

void test_dht_retries_then_succeeds() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{0, 0, false}, {0, 0, false}, {22.0f, 50.0f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  NodeOutcome outcome = runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_TRUE(outcome.dhtOk);
  TEST_ASSERT_EQUAL(3, sensor.readCalls);
  // Settle wait + 2 inter-attempt retry waits, all 2000ms and all
  // low-power idles rather than busy delays.
  TEST_ASSERT_EQUAL(0, (int)clock.delaysMs.size());
  TEST_ASSERT_EQUAL(3, (int)clock.idlesMs.size());
  for (int i = 0; i < 3; i++) {
    TEST_ASSERT_EQUAL_UINT32(2000, clock.idlesMs[i]);
  }
}

void test_dht_exhausts_all_retries() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;  // empty queue -> every read() is invalid
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  NodeOutcome outcome = runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_FALSE(outcome.dhtOk);
  TEST_ASSERT_EQUAL(cfg.dhtMaxRetries, sensor.readCalls);
  TEST_ASSERT_NOT_NULL(strstr(outcome.payload, "\"t\":null"));
  TEST_ASSERT_NOT_NULL(strstr(outcome.payload, "\"err\":\"dht\""));
  // DHT failure forces the display on even on a non-scheduled boot.
  TEST_ASSERT_TRUE(outcome.displayed);
  TEST_ASSERT_EQUAL(1, display.initCalls);
  TEST_ASSERT_EQUAL(1, display.showReadingCalls);
  TEST_ASSERT_EQUAL_STRING("DHT Read Failed after retries!", logger.messages.front().c_str());
}

// ---------- LoRa TX failures ----------

void test_lora_begin_failure_aborts_before_building_or_sending_payload() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.beginResult = false;
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  NodeOutcome outcome = runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_FALSE(outcome.loraOk);
  TEST_ASSERT_EQUAL(0, radio.sendCalls);
  TEST_ASSERT_EQUAL('\0', outcome.payload[0]);
  TEST_ASSERT_EQUAL_UINT32(0, txCount);  // never incremented; no send was attempted
  TEST_ASSERT_FALSE(outcome.displayed);
  TEST_ASSERT_EQUAL(0, display.initCalls);
  // Sleep fallback still runs even though init failed.
  TEST_ASSERT_EQUAL(1, clock.sleepCalls);
  TEST_ASSERT_EQUAL(1, radio.endCalls);
  TEST_ASSERT_EQUAL_STRING("LoRa Init Failed!", logger.messages.back().c_str());
}

void test_lora_begin_failure_on_scheduled_boot_reports_display_was_on() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.beginResult = false;
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  // bootCount == displayEveryN -> display.init() already ran before the
  // LoRa init check, so the outcome must reflect that it was shown.
  NodeOutcome outcome = runNode(cfg, cfg.displayEveryN, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_EQUAL(1, display.initCalls);
  TEST_ASSERT_TRUE(outcome.displayed);
  TEST_ASSERT_EQUAL(1, display.offCalls);
}

void test_lora_send_retries_then_succeeds() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {false, true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  NodeOutcome outcome = runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_TRUE(outcome.loraOk);
  TEST_ASSERT_EQUAL(2, radio.sendCalls);
  TEST_ASSERT_EQUAL_UINT32(1, txCount);
  // One inter-retry LoRa delay (100); the settle wait is an idle.
  TEST_ASSERT_EQUAL(1, (int)clock.delaysMs.size());
  TEST_ASSERT_EQUAL_UINT32(100, clock.delaysMs[0]);
}

void test_lora_send_fails_after_all_retries() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {false, false};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  NodeOutcome outcome = runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_FALSE(outcome.loraOk);
  TEST_ASSERT_EQUAL(cfg.loraMaxRetries, radio.sendCalls);
  // TX failure forces the display on even on a non-scheduled boot.
  TEST_ASSERT_TRUE(outcome.displayed);
  TEST_ASSERT_FALSE(display.lastSent);
  TEST_ASSERT_EQUAL_STRING("LoRa TX failed after retries!", logger.messages.back().c_str());
}

// Audit 2026-12-07: the SX127x stayed powered in its post-TX state through
// the 2 s display hold, because radio.end() only ran in goToSleep(). It now
// ends right after the transmit attempts, exactly once.
void test_radio_ends_before_display_hold() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeClock clock;
  OrderedRadio radio(clock);
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;

  NodeOutcome outcome = runNode(cfg, /*bootCount=*/1, txCount, versionReported, sensor, radio,
                                display, power, clock, logger);

  TEST_ASSERT_TRUE(outcome.displayed);  // first boot shows the display
  TEST_ASSERT_EQUAL(1, radio.endCalls);
  // Only the DHT settle idle had happened; the display hold came after.
  TEST_ASSERT_EQUAL(1, radio.idlesAtEnd);
  TEST_ASSERT_EQUAL(2, (int)clock.idlesMs.size());
  TEST_ASSERT_EQUAL(0, radio.sleptAtEnd);
}

void test_radio_ends_once_when_init_fails() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeClock clock;
  OrderedRadio radio(clock);
  radio.beginResult = false;
  FakeDisplay display;
  FakePower power;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;

  runNode(cfg, /*bootCount=*/1, txCount, versionReported, sensor, radio, display, power, clock,
          logger);

  TEST_ASSERT_EQUAL(1, radio.endCalls);
  TEST_ASSERT_EQUAL(0, radio.sleptAtEnd);
  TEST_ASSERT_EQUAL(1, clock.sleepCalls);
}

// ---------- Cold-boot firmware version reporting ----------
// Codex review (loratemp PR #12): gating "sw" on bootCount == 1 alone meant
// a transient radio failure on that one boot permanently lost the node's
// only opportunity to report its version, since every later wake has
// bootCount > 1. versionReported must instead only flip to true once a send
// that actually carried "sw" succeeds, so a failure keeps retrying on the
// very next wake instead of waiting for another physical power cycle.

void test_version_reported_flag_set_after_successful_send_when_pending() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = false;  // gateway hasn't confirmed receipt yet

  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_TRUE(versionReported);
}

void test_sw_field_included_in_payload_when_not_yet_reported() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = false;

  NodeOutcome outcome =
      runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_NOT_NULL(strstr(outcome.payload, "\"sw\""));
}

void test_sw_field_omitted_from_payload_when_already_reported() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 10;  // past the first 3 sends, not a daily repeat
  bool versionReported = true;

  NodeOutcome outcome =
      runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_NULL(strstr(outcome.payload, "\"sw\""));
  TEST_ASSERT_TRUE(versionReported);  // unchanged
}

// The exact scenario Codex flagged: radio.begin() fails on the boot that
// would have reported the version. formatPayload() is never even called
// (see test_lora_begin_failure_aborts_before_building_or_sending_payload),
// so versionReported must stay false -- otherwise the node would never get
// another chance to report short of a physical power cycle.
void test_version_reported_flag_unchanged_when_lora_init_fails() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.beginResult = false;
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = false;

  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_FALSE(versionReported);
}

// The other half of Codex's scenario: radio.begin() succeeds and the
// payload (with "sw") is built, but every send attempt fails -- the packet
// carrying "sw" never actually reached the gateway, so this must not be
// treated as reported either.
void test_version_reported_flag_unchanged_when_all_send_attempts_fail() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {false, false};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = false;

  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_FALSE(versionReported);
}

// The gateway never acknowledges, so a version that was "sent" may still
// have been lost. It is repeated on the first 3 sends after power-up and
// once a day, even after a send carrying it succeeded.
void test_sw_repeated_on_first_three_sends_even_when_reported() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 2;  // this send is number 3
  bool versionReported = true;

  NodeOutcome outcome =
      runNode(cfg, 3, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_NOT_NULL(strstr(outcome.payload, "\"sw\""));
}

void test_sw_repeated_once_a_day() {
  NodeConfig cfg = defaultTestConfig();  // 5-minute sleep: 288 sends a day
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 287;
  bool versionReported = true;

  NodeOutcome outcome =
      runNode(cfg, 300, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_NOT_NULL(strstr(outcome.payload, "\"sw\""));
}

// ---------- Binary frame ----------

void test_binary_mode_sends_frame_bytes() {
  NodeConfig cfg = defaultTestConfig();
  cfg.binaryPayload = true;
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 10;
  bool versionReported = true;

  NodeOutcome outcome =
      runNode(cfg, 12, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_TRUE(outcome.loraOk);
  TEST_ASSERT_EQUAL(1, (int)radio.sentPayloads.size());
  const std::string& frame = radio.sentPayloads[0];
  // magic + flags + len + "TestNode" + 11 fixed bytes, no sw
  TEST_ASSERT_EQUAL(3 + 8 + 11, (int)frame.size());
  TEST_ASSERT_EQUAL(0xC1, (uint8_t)frame[0]);
  TEST_ASSERT_EQUAL(0x00, (uint8_t)frame[1]);
  TEST_ASSERT_EQUAL(11, (uint8_t)frame[14]);  // seq low byte, after id
  // The log shows the frame as hex, since the bytes are not printable.
  TEST_ASSERT_TRUE(logger.messages[0].rfind("Sending: frame C1000854657374", 0) == 0);
}

// v2: with a session id in the config, the binary frame carries it (flag
// bit 3, 4 bytes little-endian at the end).
void test_binary_mode_appends_session_id() {
  NodeConfig cfg = defaultTestConfig();
  cfg.binaryPayload = true;
  cfg.sessionId = 0xA1B2C3D4u;
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 10;
  bool versionReported = true;

  runNode(cfg, 12, txCount, versionReported, sensor, radio, display, power, clock, logger);

  const std::string& frame = radio.sentPayloads[0];
  TEST_ASSERT_EQUAL(3 + 8 + 11 + 4, (int)frame.size());
  TEST_ASSERT_EQUAL(0x08, (uint8_t)frame[1] & 0x08);
  TEST_ASSERT_EQUAL(0xD4, (uint8_t)frame[frame.size() - 4]);
  TEST_ASSERT_EQUAL(0xA1, (uint8_t)frame[frame.size() - 1]);
}

void test_binary_mode_includes_sw_and_marks_it_reported() {
  NodeConfig cfg = defaultTestConfig();
  cfg.binaryPayload = true;
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = false;

  runNode(cfg, 1, txCount, versionReported, sensor, radio, display, power, clock, logger);

  const std::string& frame = radio.sentPayloads[0];
  TEST_ASSERT_EQUAL(0x04, (uint8_t)frame[1] & 0x04);
  TEST_ASSERT_EQUAL(3 + 8 + 11 + 1 + 3, (int)frame.size());  // sw "dev" in native tests
  TEST_ASSERT_TRUE(versionReported);
}

// ---------- Display scheduling ----------

void test_display_stays_off_when_healthy_and_not_scheduled() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  NodeOutcome outcome = runNode(cfg, /*bootCount=*/2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_FALSE(outcome.displayed);
  TEST_ASSERT_EQUAL(0, display.initCalls);
  TEST_ASSERT_EQUAL(0, display.showReadingCalls);
  TEST_ASSERT_EQUAL(0, display.offCalls);
}

void test_display_shown_on_scheduled_boot_calls_init_once() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  // bootCount == displayEveryN -> scheduled boot, everything healthy.
  NodeOutcome outcome = runNode(cfg, cfg.displayEveryN, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_TRUE(outcome.displayed);
  TEST_ASSERT_EQUAL(1, display.initCalls);  // not re-init'd by the force-display branch
  TEST_ASSERT_EQUAL(1, display.showReadingCalls);
  TEST_ASSERT_EQUAL(1, display.offCalls);
}

// Holding the reading on the OLED needs time, not the CPU: the panel keeps
// its own framebuffer, so the hold is a low-power idle.
void test_display_hold_is_low_power_idle() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  runNode(cfg, cfg.displayEveryN, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_EQUAL(0, (int)clock.delaysMs.size());
  TEST_ASSERT_EQUAL(2, (int)clock.idlesMs.size());  // settle, then display hold
  TEST_ASSERT_EQUAL_UINT32(cfg.displaySeconds * 1000, clock.idlesMs[1]);
}

// ---------- Low battery ----------

// A low battery used to force the OLED on every wake, which kept the node
// awake ~2 s longer on every cycle exactly when the battery could least
// afford it. The "lb" flag still reaches the gateway every wake, and the
// scheduled display boots still show the warning.
void test_low_battery_sets_flag_without_forcing_display() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  power.voltage = 3.0f;  // below cfg.lowBatVoltage (3.3)
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  NodeOutcome outcome = runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_FALSE(outcome.displayed);
  TEST_ASSERT_EQUAL(0, display.initCalls);
  TEST_ASSERT_NOT_NULL(strstr(outcome.payload, "\"lb\":1"));
}

void test_low_battery_shown_on_scheduled_display_boot() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  power.voltage = 3.0f;  // below cfg.lowBatVoltage (3.3)
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  NodeOutcome outcome = runNode(cfg, cfg.displayEveryN, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_TRUE(outcome.displayed);
  TEST_ASSERT_TRUE(display.lastLowBat);
}

// ---------- Critical battery ----------
// Below criticalBatVoltage the node still sends (so Home Assistant sees the
// last reading and lb:1) but then sleeps criticalSleepMinutes instead of
// sleepMinutes, to stop draining a nearly empty cell.

void test_critical_battery_sends_then_sleeps_long() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  power.voltage = 3.1f;  // below cfg.criticalBatVoltage (3.2)
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  NodeOutcome outcome = runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_TRUE(outcome.loraOk);
  TEST_ASSERT_NOT_NULL(strstr(outcome.payload, "\"lb\":1"));
  TEST_ASSERT_EQUAL(1, clock.sleepCalls);
  TEST_ASSERT_EQUAL_UINT64(sleepMicros(cfg.criticalSleepMinutes), clock.sleptMicros);
}

void test_critical_battery_sleeps_long_even_when_radio_init_fails() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.beginResult = false;
  FakeDisplay display;
  FakePower power;
  power.voltage = 3.1f;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_EQUAL(1, clock.sleepCalls);
  TEST_ASSERT_EQUAL_UINT64(sleepMicros(cfg.criticalSleepMinutes), clock.sleptMicros);
}

void test_low_but_not_critical_battery_keeps_normal_sleep() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  power.voltage = 3.25f;  // below lowBatVoltage (3.3), above critical (3.2)
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_EQUAL_UINT64(sleepMicros(cfg.sleepMinutes), clock.sleptMicros);
}

// ---------- Sleep jitter ----------

void test_sleep_duration_includes_jitter_from_random_value() {
  NodeConfig cfg = defaultTestConfig();
  cfg.sleepJitterMs = 5000;
  cfg.randomValue = 0;  // lowest value -> -5000 ms
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_EQUAL_UINT64(sleepMicros(cfg.sleepMinutes) - 5000ULL * 1000ULL, clock.sleptMicros);
}

// ---------- Sleep fallback: every path must reach deep sleep exactly once ----------

void test_sleep_called_exactly_once_on_success_path() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_EQUAL(1, clock.sleepCalls);
  TEST_ASSERT_EQUAL_UINT64(5ULL * 60ULL * 1000000ULL, clock.sleptMicros);
}

void test_sleep_called_exactly_once_when_dht_fails() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;  // all reads invalid
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_EQUAL(1, clock.sleepCalls);
}

void test_sleep_called_exactly_once_when_lora_send_fails() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {false, false};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_EQUAL(1, clock.sleepCalls);
}

void test_sleep_called_exactly_once_when_lora_init_fails() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.beginResult = false;
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;  // already reported; this test is not about that

  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);

  TEST_ASSERT_EQUAL(1, clock.sleepCalls);
}

// ---------- Review Q6: plausibility and low-battery hysteresis ----------

struct Q6Rig {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  FakeRadio radio;
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;
  NodeOutcome run(NodeRtcState* rtc) {
    radio.queuedSendResults = {true};
    return runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger, rtc);
  }
};

void test_implausible_dht_read_is_retried() {
  Q6Rig rig;
  rig.sensor.queuedReads = {{150.0f, 55.0f, true}, {21.5f, 55.2f, true}};
  NodeOutcome outcome = rig.run(nullptr);
  TEST_ASSERT_TRUE(outcome.dhtOk);
  TEST_ASSERT_EQUAL(2, rig.sensor.readCalls);
  TEST_ASSERT_NOT_NULL(strstr(outcome.payload, "\"t\":21.5"));
}

void test_only_implausible_dht_reads_count_as_sensor_failure() {
  Q6Rig rig;
  rig.cfg.dhtMaxRetries = 2;
  rig.sensor.queuedReads = {{21.0f, 101.0f, true}, {-41.0f, 50.0f, true}};
  NodeOutcome outcome = rig.run(nullptr);
  TEST_ASSERT_FALSE(outcome.dhtOk);
  TEST_ASSERT_NOT_NULL(strstr(outcome.payload, "\"t\":null"));
  TEST_ASSERT_NOT_NULL(strstr(outcome.payload, "\"err\":\"dht\""));
}

static bool payloadLowBattery(const NodeOutcome& o) { return strstr(o.payload, "\"lb\":1") != nullptr; }

void test_low_battery_flag_has_hysteresis() {
  Q6Rig rig;
  rig.cfg.lowBatVoltage = 3.50f;
  rig.cfg.lowBatClearVoltage = 3.55f;
  NodeRtcState rtc;
  const struct { float v; bool lb; } steps[] = {
      {3.52f, false}, {3.49f, true}, {3.53f, true}, {3.54f, true}, {3.56f, false}, {3.52f, false}};
  for (const auto& step : steps) {
    rig.sensor = FakeSensor();
    rig.sensor.queuedReads = {{21.5f, 55.2f, true}};
    rig.power.voltage = step.v;
    NodeOutcome outcome = rig.run(&rtc);
    TEST_ASSERT_EQUAL_MESSAGE(step.lb, payloadLowBattery(outcome), outcome.payload);
    TEST_ASSERT_EQUAL(step.lb, rtc.lowBattery);
  }
}

void test_low_battery_hysteresis_in_binary_frame() {
  Q6Rig rig;
  rig.cfg.binaryPayload = true;
  rig.cfg.lowBatVoltage = 3.50f;
  rig.cfg.lowBatClearVoltage = 3.55f;
  NodeRtcState rtc;
  rtc.lowBattery = true;
  rig.sensor.queuedReads = {{21.5f, 55.2f, true}};
  rig.power.voltage = 3.53f;
  NodeOutcome outcome = rig.run(&rtc);
  // "frame C1" then the flags byte in hex: bit 0 is lb.
  TEST_ASSERT_EQUAL_STRING_LEN("frame C1", outcome.payload, 8);
  unsigned flags = 0;
  TEST_ASSERT_EQUAL(1, sscanf(outcome.payload + 8, "%2x", &flags));
  TEST_ASSERT_EQUAL_UINT(1, flags & 1u);
}

void test_without_rtc_state_low_battery_uses_plain_threshold() {
  Q6Rig rig;
  rig.cfg.lowBatVoltage = 3.50f;
  rig.cfg.lowBatClearVoltage = 3.55f;
  rig.sensor.queuedReads = {{21.5f, 55.2f, true}};
  rig.power.voltage = 3.53f;
  TEST_ASSERT_FALSE(payloadLowBattery(rig.run(nullptr)));
}

// ---------- Review A2: reset reason and fault counters ----------

static std::string hexTail(const std::string& frame, size_t n) {
  static const char* kHex = "0123456789ABCDEF";
  std::string out;
  for (size_t i = frame.size() >= n ? frame.size() - n : 0; i < frame.size(); i++) {
    out.push_back(kHex[static_cast<uint8_t>(frame[i]) >> 4]);
    out.push_back(kHex[static_cast<uint8_t>(frame[i]) & 0x0F]);
  }
  return out;
}

struct A2Rig {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  FakeRadio radio;
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 10;
  bool versionReported = true;
  NodeRtcState rtc;
  NodeFaultState faults;
  A2Rig() {
    cfg.binaryPayload = true;
    cfg.sessionId = 0x01020304u;
    noteReset(faults, kResetPowerOn);
  }
  const std::string& wake(bool sendOk = true, bool beginOk = true) {
    sensor = FakeSensor();
    sensor.queuedReads = {{21.5f, 55.2f, true}};
    radio = FakeRadio();
    radio.beginResult = beginOk;
    radio.queuedSendResults = {sendOk, sendOk};
    runNode(cfg, 12, txCount, versionReported, sensor, radio, display, power, clock, logger, &rtc, &faults);
    static const std::string kNone;
    return radio.sentPayloads.empty() ? kNone : radio.sentPayloads[0];
  }
};

void test_first_sends_after_reset_carry_health() {
  A2Rig rig;
  noteReset(rig.faults, kResetTaskWdt);
  rig.txCount = 0;  // RTC counters start over after a reset
  rig.versionReported = false;
  const std::string& frame = rig.wake();
  TEST_ASSERT_EQUAL_HEX8(0x10, static_cast<uint8_t>(frame[1]) & 0x10);
  // ext_len 8: reset reason 6 (task watchdog), counters 1 / 0 / 0.
  TEST_ASSERT_EQUAL_STRING("08010106030301" "0000", hexTail(frame, 9).c_str());
}

void test_steady_wakes_carry_no_extension() {
  A2Rig rig;
  rig.wake();          // txCount 11: past the first 3, nothing new
  TEST_ASSERT_EQUAL_HEX8(0x00, static_cast<uint8_t>(rig.radio.sentPayloads[0][1]) & 0x10);
  TEST_ASSERT_EQUAL(3 + 8 + 11 + 4, (int)rig.radio.sentPayloads[0].size());
}

void test_changed_counters_are_reported_once() {
  A2Rig rig;
  rig.wake();
  noteReset(rig.faults, kResetBrownout);  // e.g. a brownout during TX
  const std::string first = rig.wake();
  TEST_ASSERT_EQUAL_HEX8(0x10, static_cast<uint8_t>(first[1]) & 0x10);
  TEST_ASSERT_EQUAL_STRING("08010109030300" "0100", hexTail(first, 9).c_str());
  const std::string second = rig.wake();
  TEST_ASSERT_EQUAL_HEX8(0x00, static_cast<uint8_t>(second[1]) & 0x10);
}

void test_failed_send_keeps_health_pending() {
  A2Rig rig;
  rig.wake();
  noteReset(rig.faults, kResetPanic);
  rig.wake(/*sendOk=*/false);
  const std::string again = rig.wake();
  TEST_ASSERT_EQUAL_HEX8(0x10, static_cast<uint8_t>(again[1]) & 0x10);
}

void test_radio_init_failure_is_counted_and_reported() {
  A2Rig rig;
  rig.wake();
  rig.wake(true, /*beginOk=*/false);
  TEST_ASSERT_EQUAL_UINT8(1, rig.faults.counts.radioInitFailures);
  const std::string next = rig.wake();
  TEST_ASSERT_EQUAL_STRING("08010101030300" "0001", hexTail(next, 9).c_str());
}

void test_json_mode_sends_no_extension() {
  A2Rig rig;
  rig.cfg.binaryPayload = false;
  noteReset(rig.faults, kResetBrownout);
  const std::string payload = rig.wake();
  TEST_ASSERT_EQUAL('{', payload[0]);
}

// ---------- Review O2: battery-tiered interval ----------

static uint64_t sleepAt(float volts, float tier) {
  NodeConfig cfg = defaultTestConfig();  // sleep 5, critical 60 below 3.2
  cfg.tierBatVoltage = tier;
  cfg.tierSleepMinutes = 10;
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  power.voltage = volts;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 10;
  bool versionReported = true;
  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);
  return clock.sleptMicros;
}

void test_battery_tier_sleeps_longer_below_tier_voltage() {
  TEST_ASSERT_EQUAL_UINT64(sleepMicros(5), sleepAt(3.90f, 3.6f));
  TEST_ASSERT_EQUAL_UINT64(sleepMicros(10), sleepAt(3.59f, 3.6f));
  TEST_ASSERT_EQUAL_UINT64(sleepMicros(60), sleepAt(3.10f, 3.6f));  // critical wins
  TEST_ASSERT_EQUAL_UINT64(sleepMicros(5), sleepAt(3.59f, 0.0f));   // tier off
}

// ---------- Review O1: send on change with a heartbeat ----------

struct O1Rig {
  NodeConfig cfg = defaultTestConfig();
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  FakeRadio radio;
  uint32_t txCount = 10;
  bool versionReported = true;
  NodeRtcState rtc;
  O1Rig() {
    cfg.binaryPayload = true;
    cfg.sessionId = 0x01020304u;
    cfg.sendOnChange = true;
    cfg.heartbeatMinutes = 30;
    cfg.deadbandTempC = 0.2f;
    cfg.deadbandHumidityPct = 2.0f;
    cfg.deadbandVolts = 0.05f;
  }
  // One wake; returns true if it transmitted.
  bool wake(float t, float h = 55.0f, float v = 3.90f, bool valid = true, bool sendOk = true) {
    FakeSensor sensor;
    sensor.queuedReads = {{t, h, valid}, {t, h, valid}};
    radio = FakeRadio();
    radio.queuedSendResults = {sendOk, sendOk};
    power.voltage = v;
    clock = FakeClock();
    runNode(cfg, 12, txCount, versionReported, sensor, radio, display, power, clock, logger, &rtc);
    return radio.sendCalls > 0;
  }
};

void test_unchanged_reading_is_not_sent() {
  O1Rig rig;
  TEST_ASSERT_TRUE(rig.wake(21.5f));   // nothing sent yet: always send
  uint32_t seq = rig.txCount;
  TEST_ASSERT_FALSE(rig.wake(21.6f));  // within 0.2 C
  TEST_ASSERT_EQUAL(0, rig.radio.beginCalls);  // radio never powered
  TEST_ASSERT_EQUAL_UINT32(seq, rig.txCount);  // seq only counts sends
  TEST_ASSERT_EQUAL(1, rig.clock.sleepCalls);
  TEST_ASSERT_EQUAL_UINT64(sleepMicros(5), rig.clock.sleptMicros);
}

void test_change_beyond_deadband_is_sent() {
  O1Rig rig;
  rig.wake(21.5f);
  TEST_ASSERT_TRUE(rig.wake(21.7f));              // t moved 0.2 C
  TEST_ASSERT_TRUE(rig.wake(21.7f, 57.0f));       // h moved 2 %
  TEST_ASSERT_TRUE(rig.wake(21.7f, 57.0f, 3.85f)); // v moved 50 mV
  TEST_ASSERT_FALSE(rig.wake(21.7f, 57.0f, 3.85f));
}

void test_deadband_compares_with_last_sent_not_last_read() {
  O1Rig rig;
  rig.wake(21.5f);
  TEST_ASSERT_FALSE(rig.wake(21.6f));
  TEST_ASSERT_TRUE(rig.wake(21.7f));  // creeping drift still gets sent
}

void test_heartbeat_sends_at_least_every_interval() {
  O1Rig rig;
  rig.wake(21.5f);  // sent at minute 0
  // Wakes at 5, 10, 15, 20, 25 min skip; skipping at 30 would leave a 35
  // min gap, so the wake at 30 sends.
  for (int i = 0; i < 5; i++) TEST_ASSERT_FALSE_MESSAGE(rig.wake(21.5f), "skip");
  TEST_ASSERT_TRUE(rig.wake(21.5f));
  TEST_ASSERT_FALSE(rig.wake(21.5f));
}

void test_sensor_failure_and_low_battery_change_are_sent() {
  O1Rig rig;
  rig.wake(21.5f);
  TEST_ASSERT_TRUE(rig.wake(21.5f, 55.0f, 3.90f, /*valid=*/false));
  TEST_ASSERT_FALSE(rig.wake(21.5f, 55.0f, 3.90f, false));  // still failed: no news
  TEST_ASSERT_TRUE(rig.wake(21.5f));                        // recovered
  rig.cfg.lowBatVoltage = 3.95f;                            // lb flips at the same voltage
  TEST_ASSERT_TRUE(rig.wake(21.5f));
}

void test_failed_send_is_retried_next_wake() {
  O1Rig rig;
  rig.wake(21.5f);
  TEST_ASSERT_TRUE(rig.wake(22.0f, 55.0f, 3.90f, true, /*sendOk=*/false));
  TEST_ASSERT_TRUE(rig.wake(22.0f));  // unchanged since the failed try, still owed
  TEST_ASSERT_FALSE(rig.wake(22.0f));
}

void test_version_report_forces_a_send() {
  O1Rig rig;
  rig.wake(21.5f);
  rig.versionReported = false;
  TEST_ASSERT_TRUE(rig.wake(21.5f));
}

void test_send_on_change_frames_announce_max_interval() {
  O1Rig rig;
  rig.wake(21.5f);
  const std::string& f = rig.radio.sentPayloads[0];
  TEST_ASSERT_EQUAL_HEX8(0x10, static_cast<uint8_t>(f[1]) & 0x10);
  TEST_ASSERT_EQUAL_STRING("0302011E", hexTail(f, 4).c_str());  // 30 min
  // On a critical battery the gap is the 60 min sleep, and every wake sends.
  rig.wake(21.5f, 55.0f, 3.10f);
  TEST_ASSERT_EQUAL_STRING("0302013C", hexTail(rig.radio.sentPayloads[0], 4).c_str());
  TEST_ASSERT_TRUE(rig.wake(21.5f, 55.0f, 3.10f));
}

void test_json_mode_never_skips() {
  O1Rig rig;
  rig.cfg.binaryPayload = false;  // JSON cannot announce the interval
  rig.wake(21.5f);
  TEST_ASSERT_TRUE(rig.wake(21.5f));
}

void test_without_rtc_state_every_wake_sends() {
  NodeConfig cfg = defaultTestConfig();
  cfg.sendOnChange = true;
  cfg.binaryPayload = true;
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 10;
  bool versionReported = true;
  runNode(cfg, 12, txCount, versionReported, sensor, radio, display, power, clock, logger);
  TEST_ASSERT_EQUAL(1, radio.sendCalls);
}

// ---------- Review O8: log levels ----------

void test_failures_are_logged_as_errors() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;  // no queued reads: every DHT read fails
  FakeRadio radio;
  radio.queuedSendResults = {false, false};
  FakeDisplay display;
  FakePower power;
  power.voltage = 3.1f;  // critical
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;
  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);
  TEST_ASSERT_EQUAL(3, (int)logger.errors.size());
  TEST_ASSERT_EQUAL_STRING("DHT Read Failed after retries!", logger.errors[0].c_str());
  TEST_ASSERT_EQUAL_STRING("Battery critical, sleeping longer", logger.errors[1].c_str());
  TEST_ASSERT_EQUAL_STRING("LoRa TX failed after retries!", logger.errors[2].c_str());
}

void test_radio_init_failure_is_an_error() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.beginResult = false;
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;
  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);
  TEST_ASSERT_EQUAL(1, (int)logger.errors.size());
  TEST_ASSERT_EQUAL_STRING("LoRa Init Failed!", logger.errors[0].c_str());
}

void test_normal_wake_logs_no_errors() {
  NodeConfig cfg = defaultTestConfig();
  FakeSensor sensor;
  sensor.queuedReads = {{21.5f, 55.2f, true}};
  FakeRadio radio;
  radio.queuedSendResults = {true};
  FakeDisplay display;
  FakePower power;
  FakeClock clock;
  FakeLogger logger;
  uint32_t txCount = 0;
  bool versionReported = true;
  runNode(cfg, 2, txCount, versionReported, sensor, radio, display, power, clock, logger);
  TEST_ASSERT_EQUAL(0, (int)logger.errors.size());
  TEST_ASSERT_EQUAL(1, (int)logger.messages.size());  // "Sending: ..." at info level
}

int main(int argc, char** argv) {
  UNITY_BEGIN();
  RUN_TEST(test_failures_are_logged_as_errors);
  RUN_TEST(test_radio_init_failure_is_an_error);
  RUN_TEST(test_normal_wake_logs_no_errors);
  RUN_TEST(test_battery_tier_sleeps_longer_below_tier_voltage);
  RUN_TEST(test_unchanged_reading_is_not_sent);
  RUN_TEST(test_change_beyond_deadband_is_sent);
  RUN_TEST(test_deadband_compares_with_last_sent_not_last_read);
  RUN_TEST(test_heartbeat_sends_at_least_every_interval);
  RUN_TEST(test_sensor_failure_and_low_battery_change_are_sent);
  RUN_TEST(test_failed_send_is_retried_next_wake);
  RUN_TEST(test_version_report_forces_a_send);
  RUN_TEST(test_send_on_change_frames_announce_max_interval);
  RUN_TEST(test_json_mode_never_skips);
  RUN_TEST(test_without_rtc_state_every_wake_sends);
  RUN_TEST(test_first_sends_after_reset_carry_health);
  RUN_TEST(test_steady_wakes_carry_no_extension);
  RUN_TEST(test_changed_counters_are_reported_once);
  RUN_TEST(test_failed_send_keeps_health_pending);
  RUN_TEST(test_radio_init_failure_is_counted_and_reported);
  RUN_TEST(test_json_mode_sends_no_extension);
  RUN_TEST(test_implausible_dht_read_is_retried);
  RUN_TEST(test_only_implausible_dht_reads_count_as_sensor_failure);
  RUN_TEST(test_low_battery_flag_has_hysteresis);
  RUN_TEST(test_low_battery_hysteresis_in_binary_frame);
  RUN_TEST(test_without_rtc_state_low_battery_uses_plain_threshold);

  RUN_TEST(test_dht_succeeds_on_first_attempt);
  RUN_TEST(test_dht_retries_then_succeeds);
  RUN_TEST(test_dht_exhausts_all_retries);

  RUN_TEST(test_lora_begin_failure_aborts_before_building_or_sending_payload);
  RUN_TEST(test_lora_begin_failure_on_scheduled_boot_reports_display_was_on);
  RUN_TEST(test_lora_send_retries_then_succeeds);
  RUN_TEST(test_lora_send_fails_after_all_retries);

  RUN_TEST(test_version_reported_flag_set_after_successful_send_when_pending);
  RUN_TEST(test_sw_field_included_in_payload_when_not_yet_reported);
  RUN_TEST(test_sw_field_omitted_from_payload_when_already_reported);
  RUN_TEST(test_sw_repeated_on_first_three_sends_even_when_reported);
  RUN_TEST(test_sw_repeated_once_a_day);
  RUN_TEST(test_binary_mode_sends_frame_bytes);
  RUN_TEST(test_binary_mode_includes_sw_and_marks_it_reported);
  RUN_TEST(test_version_reported_flag_unchanged_when_lora_init_fails);
  RUN_TEST(test_version_reported_flag_unchanged_when_all_send_attempts_fail);

  RUN_TEST(test_display_stays_off_when_healthy_and_not_scheduled);
  RUN_TEST(test_display_shown_on_scheduled_boot_calls_init_once);

  RUN_TEST(test_display_hold_is_low_power_idle);
  RUN_TEST(test_low_battery_sets_flag_without_forcing_display);
  RUN_TEST(test_low_battery_shown_on_scheduled_display_boot);

  RUN_TEST(test_critical_battery_sends_then_sleeps_long);
  RUN_TEST(test_critical_battery_sleeps_long_even_when_radio_init_fails);
  RUN_TEST(test_low_but_not_critical_battery_keeps_normal_sleep);
  RUN_TEST(test_sleep_duration_includes_jitter_from_random_value);
  RUN_TEST(test_sleep_called_exactly_once_on_success_path);
  RUN_TEST(test_sleep_called_exactly_once_when_dht_fails);
  RUN_TEST(test_sleep_called_exactly_once_when_lora_send_fails);
  RUN_TEST(test_sleep_called_exactly_once_when_lora_init_fails);
  RUN_TEST(test_binary_mode_appends_session_id);
  RUN_TEST(test_radio_ends_before_display_hold);
  RUN_TEST(test_radio_ends_once_when_init_fails);

  return UNITY_END();
}
