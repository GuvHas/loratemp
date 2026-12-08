#include <unity.h>

#include <vector>

#include <cmath>
#include <cstring>
#include <string>

#include "node_config.h"
#include "orchestrator.h"
#include "payload.h"
#include "radio_profile.h"

void setUp() {}
void tearDown() {}

// ---------- formatPayload ----------

void test_formatPayload_valid_reading() {
  char buf[192];
  SensorReading reading{21.5f, 55.2f, true};
  int len = formatPayload(buf, sizeof(buf), "GarageTemp", reading, 3.9f, 3.3f, 7, 4,
                           /*includeSwVersion=*/false);

  TEST_ASSERT_GREATER_THAN(0, len);
  TEST_ASSERT_EQUAL_STRING(
      "{\"id\":\"GarageTemp\",\"t\":21.5,\"h\":55.2,\"v\":3.90,\"boot\":7,\"seq\":4,\"lb\":0,\"err\":\"none\"}",
      buf);
}

void test_formatPayload_dht_failure_emits_null_fields() {
  char buf[192];
  SensorReading reading{0.0f, 0.0f, false};
  formatPayload(buf, sizeof(buf), "GarageTemp", reading, 3.9f, 3.3f, 1, 1, /*includeSwVersion=*/false);

  TEST_ASSERT_EQUAL_STRING(
      "{\"id\":\"GarageTemp\",\"t\":null,\"h\":null,\"v\":3.90,\"boot\":1,\"seq\":1,\"lb\":0,\"err\":\"dht\"}",
      buf);
}

void test_formatPayload_low_battery_flag_set() {
  char buf[192];
  SensorReading reading{20.0f, 50.0f, true};
  formatPayload(buf, sizeof(buf), "GarageTemp", reading, 3.1f, 3.3f, 1, 1, /*includeSwVersion=*/false);

  TEST_ASSERT_NOT_NULL(strstr(buf, "\"lb\":1"));
}

void test_formatPayload_low_battery_flag_clear_at_threshold() {
  char buf[192];
  SensorReading reading{20.0f, 50.0f, true};
  // Voltage exactly at threshold is not "low" (strict less-than).
  formatPayload(buf, sizeof(buf), "GarageTemp", reading, 3.3f, 3.3f, 1, 1, /*includeSwVersion=*/false);

  TEST_ASSERT_NOT_NULL(strstr(buf, "\"lb\":0"));
}

// ---------- "sw" field ----------
// Whether "sw" is included is entirely the caller's decision (see
// runNode()'s versionReported tracking in orchestrator.cpp) -- formatPayload
// itself has no opinion on bootCount for this.

void test_formatPayload_includes_sw_field_when_requested() {
  char buf[192];
  SensorReading reading{21.5f, 55.2f, true};
  formatPayload(buf, sizeof(buf), "GarageTemp", reading, 3.9f, 3.3f, 1, 1, /*includeSwVersion=*/true);

  TEST_ASSERT_EQUAL_STRING(
      "{\"id\":\"GarageTemp\",\"t\":21.5,\"h\":55.2,\"v\":3.90,\"boot\":1,\"seq\":1,\"lb\":0,\"err\":\"none\""
      ",\"sw\":\"dev\"}",
      buf);
}

void test_formatPayload_omits_sw_field_when_not_requested() {
  char buf[192];
  SensorReading reading{21.5f, 55.2f, true};
  // Must not carry "sw" at all (not even null) when not requested, to avoid
  // spending airtime/battery on a value that can't have changed since the
  // last transmission the gateway actually received.
  formatPayload(buf, sizeof(buf), "GarageTemp", reading, 3.9f, 3.3f, 2, 1, /*includeSwVersion=*/false);

  TEST_ASSERT_NULL(strstr(buf, "\"sw\""));
}

void test_formatPayload_falls_back_when_full_message_does_not_fit() {
  // Full payload needs 84 bytes; the "fmt" fallback needs 49. This buffer
  // fits the fallback but not the full message.
  char buf[60];
  SensorReading reading{21.5f, 55.2f, true};
  int len = formatPayload(buf, sizeof(buf), "GarageTemp", reading, 3.9f, 3.3f, 7, 4,
                           /*includeSwVersion=*/false);

  TEST_ASSERT_EQUAL_STRING("{\"id\":\"GarageTemp\",\"boot\":7,\"seq\":4,\"err\":\"fmt\"}", buf);
  TEST_ASSERT_EQUAL(static_cast<int>(strlen(buf)), len);
}

void test_formatPayload_falls_back_to_fixed_literal_when_nothing_fits() {
  char buf[40];  // fits the fixed literal (30 bytes + NUL) but not the "fmt" message (49)
  SensorReading reading{21.5f, 55.2f, true};
  int len = formatPayload(buf, sizeof(buf), "GarageTemp", reading, 3.9f, 3.3f, 7, 4,
                          /*includeSwVersion=*/false);
  TEST_ASSERT_EQUAL_STRING("{\"id\":\"unknown\",\"err\":\"fmt\"}", buf);
  TEST_ASSERT_EQUAL(static_cast<int>(strlen(buf)), len);
}

// Audit 2026-12-07: a buffer too small for even the fixed literal used to
// get a truncated, invalid JSON fragment, and bufSize 0 reached strlen() on
// an unterminated buffer. Both now give a valid empty result.
void test_formatPayload_returns_empty_when_literal_does_not_fit() {
  char buf[8];
  memset(buf, 'x', sizeof(buf));
  SensorReading reading{21.5f, 55.2f, true};
  int len = formatPayload(buf, sizeof(buf), "GarageTemp", reading, 3.9f, 3.3f, 7, 4,
                          /*includeSwVersion=*/false);
  TEST_ASSERT_EQUAL(0, len);
  TEST_ASSERT_EQUAL('\0', buf[0]);
}

void test_formatPayload_handles_zero_size_and_null_buffer() {
  char buf[1] = {'x'};
  SensorReading reading{21.5f, 55.2f, true};
  TEST_ASSERT_EQUAL(0, formatPayload(buf, 0, "GarageTemp", reading, 3.9f, 3.3f, 7, 4, false));
  TEST_ASSERT_EQUAL('x', buf[0]);  // untouched
  TEST_ASSERT_EQUAL(0, formatPayload(nullptr, 64, "GarageTemp", reading, 3.9f, 3.3f, 7, 4, false));
}

// ---------- sleepMicros ----------

void test_sleepMicros_converts_minutes_to_micros() {
  TEST_ASSERT_EQUAL_UINT64(5ULL * 60ULL * 1000000ULL, sleepMicros(5));
  TEST_ASSERT_EQUAL_UINT64(0ULL, sleepMicros(0));
  TEST_ASSERT_EQUAL_UINT64(60ULL * 60ULL * 1000000ULL, sleepMicros(60));
}

// ---------- jitteredSleepMicros ----------
// Every node sleeping exactly 5 minutes keeps two nodes that were powered up
// together transmitting at the same moment, colliding on every wake. A
// random offset of up to +/- jitterMaxMs spreads them apart.

void test_jitteredSleepMicros_without_jitter_is_exact() {
  TEST_ASSERT_EQUAL_UINT64(sleepMicros(5), jitteredSleepMicros(5, 0, 12345));
}

void test_jitteredSleepMicros_lowest_random_value_gives_minus_jitter() {
  TEST_ASSERT_EQUAL_UINT64(sleepMicros(5) - 5000ULL * 1000ULL, jitteredSleepMicros(5, 5000, 0));
}

void test_jitteredSleepMicros_spans_plus_jitter() {
  // randomValue % (2 * 5000 + 1) == 10000 -> offset +5000 ms
  TEST_ASSERT_EQUAL_UINT64(sleepMicros(5) + 5000ULL * 1000ULL, jitteredSleepMicros(5, 5000, 10000));
}

void test_jitteredSleepMicros_stays_within_bounds_for_any_random_value() {
  const uint32_t samples[] = {1u, 4999u, 5000u, 5001u, 123456789u, 0x7FFFFFFFu, 0xFFFFFFFFu};
  for (uint32_t r : samples) {
    uint64_t us = jitteredSleepMicros(5, 5000, r);
    TEST_ASSERT_GREATER_OR_EQUAL(sleepMicros(5) - 5000ULL * 1000ULL, us);
    TEST_ASSERT_LESS_OR_EQUAL(sleepMicros(5) + 5000ULL * 1000ULL, us);
  }
}

void test_jitteredSleepMicros_never_below_one_second() {
  TEST_ASSERT_EQUAL_UINT64(1000000ULL, jitteredSleepMicros(0, 5000, 0));
}

// ---------- isScheduledDisplayBoot ----------

void test_isScheduledDisplayBoot_true_on_first_boot() {
  TEST_ASSERT_TRUE(isScheduledDisplayBoot(1, 12));
}

void test_isScheduledDisplayBoot_true_on_every_nth_boot() {
  TEST_ASSERT_TRUE(isScheduledDisplayBoot(12, 12));
  TEST_ASSERT_TRUE(isScheduledDisplayBoot(24, 12));
}

void test_isScheduledDisplayBoot_false_between_scheduled_boots() {
  TEST_ASSERT_FALSE(isScheduledDisplayBoot(2, 12));
  TEST_ASSERT_FALSE(isScheduledDisplayBoot(13, 12));
}

void test_isScheduledDisplayBoot_always_true_when_every_boot_configured() {
  TEST_ASSERT_TRUE(isScheduledDisplayBoot(1, 1));
  TEST_ASSERT_TRUE(isScheduledDisplayBoot(2, 1));
  TEST_ASSERT_TRUE(isScheduledDisplayBoot(99, 1));
}

// ---------- Radio profile, LoRa airtime and TX timeout ----------

// The node and loragateway must use identical radio settings; the gateway
// pins the same values in its own test. Change both together.
void test_radio_profile_matches_gateway() {
  TEST_ASSERT_EQUAL(868100000L, kRadioProfile.frequencyHz);
  TEST_ASSERT_EQUAL(9, kRadioProfile.spreadingFactor);
  TEST_ASSERT_EQUAL(125000L, kRadioProfile.bandwidthHz);
  TEST_ASSERT_EQUAL(5, kRadioProfile.codingRateDenominator);
  TEST_ASSERT_EQUAL(8, kRadioProfile.preambleSymbols);
  TEST_ASSERT_EQUAL(0x12, kRadioProfile.syncWord);
  TEST_ASSERT_TRUE(kRadioProfile.crc);
}

// Reference values from the Semtech SX127x airtime formula, explicit header.
static RadioProfile profileWithSf(int sf) {
  RadioProfile p = kRadioProfile;
  p.spreadingFactor = sf;
  return p;
}

void test_loraAirtimeMs_typical_json_payload_at_sf9() {
  TEST_ASSERT_EQUAL(472, (int)loraAirtimeMs(83, profileWithSf(9)));
}

void test_loraAirtimeMs_short_payload_at_sf9() {
  TEST_ASSERT_EQUAL(206, (int)loraAirtimeMs(24, profileWithSf(9)));
}

void test_loraAirtimeMs_at_sf7() {
  TEST_ASSERT_EQUAL(169, (int)loraAirtimeMs(98, profileWithSf(7)));
}

void test_loraAirtimeMs_uses_low_data_rate_optimize_at_sf12() {
  // Symbol time 32.768 ms > 16 ms, so the formula's DE term is 1.
  TEST_ASSERT_EQUAL(3449, (int)loraAirtimeMs(83, profileWithSf(12)));
}

// At SF11 / 125 kHz a symbol is 16.384 ms, but Arduino LoRa 0.8.0 decides
// low data rate optimisation in whole milliseconds (16) and leaves it off.
// The airtime must match what the radio does: 741 ms with it off, not
// 823 ms with it on.
void test_loraAirtimeMs_matches_library_ldro_rule_at_sf11() {
  TEST_ASSERT_EQUAL(741, (int)loraAirtimeMs(24, profileWithSf(11)));
}

// The timeout follows the profile, so a changed coding rate or preamble
// cannot leave it computed for the old settings.
void test_loraAirtimeMs_follows_coding_rate() {
  RadioProfile p = profileWithSf(9);
  p.codingRateDenominator = 8;  // 4/8
  TEST_ASSERT_EQUAL(280, (int)loraAirtimeMs(24, p));
}

void test_loraAirtimeMs_follows_preamble_length() {
  RadioProfile p = profileWithSf(9);
  p.preambleSymbols = 12;
  TEST_ASSERT_EQUAL(222, (int)loraAirtimeMs(24, p));
}

void test_loraAirtimeMs_follows_bandwidth() {
  RadioProfile p = profileWithSf(9);
  p.bandwidthHz = 250000;
  TEST_ASSERT_EQUAL(103, (int)loraAirtimeMs(24, p));
}

void test_loraTxTimeoutMs_is_twice_airtime_plus_margin() {
  TEST_ASSERT_EQUAL(2 * 472 + 100, (int)loraTxTimeoutMs(83, profileWithSf(9)));
}

void test_loraTxTimeoutMs_covers_largest_packet() {
  // 255 bytes is the most a LoRa packet can hold; the timeout must still
  // exceed its airtime, or every full-size send would be reported failed.
  TEST_ASSERT_GREATER_THAN(loraAirtimeMs(255, kRadioProfile), loraTxTimeoutMs(255, kRadioProfile));
}

// ---------- shouldForceDisplay ----------

void test_shouldForceDisplay_false_when_all_healthy() {
  TEST_ASSERT_FALSE(shouldForceDisplay(true, true));
}

void test_shouldForceDisplay_true_on_dht_failure() {
  TEST_ASSERT_TRUE(shouldForceDisplay(false, true));
}

void test_shouldForceDisplay_true_on_lora_failure() {
  TEST_ASSERT_TRUE(shouldForceDisplay(true, false));
}

void test_shouldForceDisplay_true_when_everything_fails() {
  TEST_ASSERT_TRUE(shouldForceDisplay(false, false));
}

// ---------- encodeFrame (binary frame v1) ----------
// The hex vectors are copied from loragateway's test_parser.cpp, where the
// decoder is tested against them. Change both repos together.

static std::string hexOf(const uint8_t* data, int len) {
  static const char* kHex = "0123456789ABCDEF";
  std::string out;
  for (int i = 0; i < len; i++) {
    out.push_back(kHex[data[i] >> 4]);
    out.push_back(kHex[data[i] & 0x0F]);
  }
  return out;
}

static std::string stripSpaces(const char* s) {
  std::string out;
  for (; *s; ++s) {
    if (*s != ' ') out.push_back(*s);
  }
  return out;
}

void test_encodeFrame_matches_gateway_healthy_vector() {
  uint8_t buf[64];
  SensorReading r{21.5f, 55.2f, true};
  int len = encodeFrame(buf, sizeof(buf), "GarageTemp", r, 3.90f, 3.5f, 7, 4, nullptr);
  TEST_ASSERT_EQUAL(24, len);
  TEST_ASSERT_EQUAL_STRING(
      stripSpaces("C1 00 0A 47617261676554656D70 070000 040000 D700 2802 BE").c_str(),
      hexOf(buf, len).c_str());
}

void test_encodeFrame_matches_gateway_dht_fail_low_bat_sw_vector() {
  uint8_t buf[64];
  SensorReading r{0.0f, 0.0f, false};
  int len = encodeFrame(buf, sizeof(buf), "ToolroomTemp", r, 3.25f, 3.5f, 1, 1, "49a521c");
  TEST_ASSERT_EQUAL(34, len);
  TEST_ASSERT_EQUAL_STRING(
      stripSpaces("C1 07 0C 546F6F6C726F6F6D54656D70 010000 010000 0080 FFFF 7D 07 34396135323163")
          .c_str(),
      hexOf(buf, len).c_str());
}

// v2 (flag bit 3): golden vectors copied from loragateway's test_parser.cpp
// (kVectorHealthyV2, kVectorDhtFailLowBatSwV2), session id 0x12345678.
void test_encodeFrame_matches_gateway_v2_vectors() {
  uint8_t buf[64];
  SensorReading ok{21.5f, 55.2f, true};
  int len = encodeFrame(buf, sizeof(buf), "GarageTemp", ok, 3.90f, 3.5f, 7, 4, nullptr, 0x12345678u);
  TEST_ASSERT_EQUAL(28, len);
  TEST_ASSERT_EQUAL_STRING(
      stripSpaces("C1 08 0A 47617261676554656D70 070000 040000 D700 2802 BE 78563412").c_str(),
      hexOf(buf, len).c_str());

  SensorReading bad{0.0f, 0.0f, false};
  len = encodeFrame(buf, sizeof(buf), "ToolroomTemp", bad, 3.25f, 3.5f, 1, 1, "49a521c", 0x12345678u);
  TEST_ASSERT_EQUAL(38, len);
  TEST_ASSERT_EQUAL_STRING(
      stripSpaces("C1 0F 0C 546F6F6C726F6F6D54656D70 010000 010000 0080 FFFF 7D 07 34396135323163 78563412")
          .c_str(),
      hexOf(buf, len).c_str());
}

// Extension block (flag bit 4): golden vectors copied from loragateway's
// test_parser.cpp (kVectorHealthyExt, kVectorHealthyIntervalOnly).
void test_encodeFrame_matches_gateway_extension_vectors() {
  uint8_t buf[64];
  SensorReading ok{21.5f, 55.2f, true};
  FrameExtension ext;
  ext.resetReason = 9;
  ext.hasFaults = true;
  ext.faults = {2, 1, 0};
  ext.maxIntervalMin = 30;
  int len = encodeFrame(buf, sizeof(buf), "GarageTemp", ok, 3.90f, 3.5f, 7, 4, nullptr, 0x12345678u, &ext);
  TEST_ASSERT_EQUAL(40, len);
  TEST_ASSERT_EQUAL_STRING(
      stripSpaces("C1 18 0A 47617261676554656D70 070000 040000 D700 2802 BE 78563412 0B 010109 0303020100 02011E")
          .c_str(),
      hexOf(buf, len).c_str());

  FrameExtension intervalOnly;
  intervalOnly.maxIntervalMin = 30;
  len = encodeFrame(buf, sizeof(buf), "GarageTemp", ok, 3.90f, 3.5f, 7, 4, nullptr, 0x12345678u, &intervalOnly);
  TEST_ASSERT_EQUAL(32, len);
  TEST_ASSERT_EQUAL_STRING(
      stripSpaces("C1 18 0A 47617261676554656D70 070000 040000 D700 2802 BE 78563412 03 02011E").c_str(),
      hexOf(buf, len).c_str());
}

void test_encodeFrame_empty_extension_adds_nothing() {
  uint8_t buf[64];
  SensorReading ok{21.5f, 55.2f, true};
  FrameExtension none;
  int len = encodeFrame(buf, sizeof(buf), "GarageTemp", ok, 3.90f, 3.5f, 7, 4, nullptr, 0x12345678u, &none);
  TEST_ASSERT_EQUAL(28, len);
  TEST_ASSERT_EQUAL_HEX8(0x08, buf[1]);
}

void test_encodeFrame_extension_needs_room() {
  uint8_t buf[39];
  SensorReading ok{21.5f, 55.2f, true};
  FrameExtension ext;
  ext.resetReason = 9;
  ext.hasFaults = true;
  ext.maxIntervalMin = 30;
  TEST_ASSERT_EQUAL(-1, encodeFrame(buf, sizeof(buf), "GarageTemp", ok, 3.9f, 3.5f, 7, 4, nullptr, 0x12345678u, &ext));
}

// ---------- A2: fault counters in RTC_NOINIT memory ----------

void test_noteReset_power_on_clears_counters() {
  NodeFaultState s;
  s.magic = 0xDEADBEEFu;  // garbage after power-on
  s.counts.watchdogResets = 77;
  noteReset(s, kResetPanic);
  // Garbage magic: start from zero, then count this panic.
  TEST_ASSERT_EQUAL_UINT32(kFaultStateMagic, s.magic);
  TEST_ASSERT_EQUAL_UINT8(1, s.counts.watchdogResets);
  TEST_ASSERT_EQUAL_UINT8(kResetPanic, s.lastResetReason);

  noteReset(s, kResetPowerOn);
  TEST_ASSERT_EQUAL_UINT8(0, s.counts.watchdogResets);
  TEST_ASSERT_EQUAL_UINT8(0, s.counts.brownouts);
  TEST_ASSERT_EQUAL_UINT8(0, s.counts.radioInitFailures);
  TEST_ASSERT_EQUAL_UINT8(kResetPowerOn, s.lastResetReason);
}

void test_noteReset_counts_watchdogs_and_brownouts_but_not_deep_sleep() {
  NodeFaultState s;
  noteReset(s, kResetPowerOn);
  noteReset(s, kResetTaskWdt);
  noteReset(s, kResetIntWdt);
  noteReset(s, kResetPanic);
  noteReset(s, kResetOtherWdt);
  noteReset(s, kResetBrownout);
  TEST_ASSERT_EQUAL_UINT8(4, s.counts.watchdogResets);
  TEST_ASSERT_EQUAL_UINT8(1, s.counts.brownouts);
  TEST_ASSERT_EQUAL_UINT8(kResetBrownout, s.lastResetReason);
  // A deep-sleep wake is not a reset: nothing changes.
  noteReset(s, kResetDeepSleep);
  TEST_ASSERT_EQUAL_UINT8(4, s.counts.watchdogResets);
  TEST_ASSERT_EQUAL_UINT8(kResetBrownout, s.lastResetReason);
  // A software reset is recorded as the reason but counts nothing.
  noteReset(s, kResetSoftware);
  TEST_ASSERT_EQUAL_UINT8(kResetSoftware, s.lastResetReason);
  TEST_ASSERT_EQUAL_UINT8(4, s.counts.watchdogResets);
}

void test_fault_counters_saturate() {
  NodeFaultState s;
  noteReset(s, kResetPowerOn);
  for (int i = 0; i < 300; i++) noteReset(s, kResetBrownout);
  TEST_ASSERT_EQUAL_UINT8(255, s.counts.brownouts);
}

void test_encodeFrame_v2_needs_room_for_session() {
  uint8_t buf[27];  // v1 GarageTemp frame is 24 bytes, v2 is 28
  SensorReading ok{21.5f, 55.2f, true};
  TEST_ASSERT_EQUAL(-1, encodeFrame(buf, sizeof(buf), "GarageTemp", ok, 3.9f, 3.5f, 7, 4, nullptr, 1u));
  TEST_ASSERT_EQUAL(24, encodeFrame(buf, sizeof(buf), "GarageTemp", ok, 3.9f, 3.5f, 7, 4, nullptr, 0u));
}

// ---------- session id ----------

static std::vector<uint32_t> g_draws;
static size_t g_drawIndex = 0;
static uint32_t fakeDraw() {
  uint32_t v = g_drawIndex < g_draws.size() ? g_draws[g_drawIndex] : 0;
  g_drawIndex++;
  return v;
}

void test_pickSessionId_keeps_existing_and_retries_zero() {
  g_draws = {7};
  g_drawIndex = 0;
  TEST_ASSERT_EQUAL_HEX32(0xABCD, pickSessionId(0xABCD, fakeDraw));  // kept through deep sleep
  TEST_ASSERT_EQUAL(0, (int)g_drawIndex);                            // no draw at all

  g_draws = {0, 0, 0x5150};
  g_drawIndex = 0;
  TEST_ASSERT_EQUAL_HEX32(0x5150, pickSessionId(0, fakeDraw));

  g_draws = {};
  g_drawIndex = 0;
  TEST_ASSERT_EQUAL_HEX32(0, pickSessionId(0, fakeDraw));  // all zero: v1 frame this wake
  TEST_ASSERT_EQUAL(kSessionDrawAttempts, (int)g_drawIndex);
}

void test_encodeFrame_matches_gateway_negative_temp_and_24bit_vector() {
  uint8_t buf[64];
  SensorReading r{-12.5f, 0.0f, true};
  int len = encodeFrame(buf, sizeof(buf), "n", r, 2.0f, 1.0f, 0xABCDEF, 0xFFFFFF, nullptr);
  TEST_ASSERT_EQUAL_STRING(stripSpaces("C1 00 01 6E EFCDAB FFFFFF 83FF 0000 00").c_str(),
                           hexOf(buf, len).c_str());
}

void test_encodeFrame_counters_wrap_to_24_bits() {
  uint8_t buf[64];
  SensorReading r{20.0f, 40.0f, true};
  int len = encodeFrame(buf, sizeof(buf), "n", r, 4.0f, 3.5f, 0x01000005, 0x01000006, nullptr);
  TEST_ASSERT_EQUAL(15, len);
  TEST_ASSERT_EQUAL(0x05, buf[4]);
  TEST_ASSERT_EQUAL(0x00, buf[6]);
  TEST_ASSERT_EQUAL(0x06, buf[7]);
  TEST_ASSERT_EQUAL(0x00, buf[9]);
}

void test_encodeFrame_clamps_battery_voltage_to_byte_range() {
  uint8_t buf[64];
  SensorReading r{20.0f, 40.0f, true};
  encodeFrame(buf, sizeof(buf), "n", r, 5.0f, 3.5f, 1, 1, nullptr);
  TEST_ASSERT_EQUAL(255, buf[14]);  // 4.55 V, the top of the range
  encodeFrame(buf, sizeof(buf), "n", r, 0.0f, 3.5f, 1, 1, nullptr);
  TEST_ASSERT_EQUAL(0, buf[14]);  // 2.00 V, the bottom
}

void test_encodeFrame_never_emits_null_marker_for_a_real_temperature() {
  uint8_t buf[64];
  SensorReading r{-5000.0f, 40.0f, true};  // absurd, but must not read as null
  encodeFrame(buf, sizeof(buf), "n", r, 4.0f, 3.5f, 1, 1, nullptr);
  int16_t t = static_cast<int16_t>(buf[10] | (buf[11] << 8));
  TEST_ASSERT_TRUE(t != INT16_MIN);
}

void test_encodeFrame_rejects_buffer_too_small() {
  uint8_t buf[23];
  SensorReading r{21.5f, 55.2f, true};
  TEST_ASSERT_EQUAL(-1, encodeFrame(buf, sizeof(buf), "GarageTemp", r, 3.9f, 3.5f, 7, 4, nullptr));
}

void test_encodeFrame_rejects_empty_or_too_long_id() {
  uint8_t buf[300];
  SensorReading r{21.5f, 55.2f, true};
  TEST_ASSERT_EQUAL(-1, encodeFrame(buf, sizeof(buf), "", r, 3.9f, 3.5f, 7, 4, nullptr));
  std::string longId(256, 'x');
  TEST_ASSERT_EQUAL(-1, encodeFrame(buf, sizeof(buf), longId.c_str(), r, 3.9f, 3.5f, 7, 4, nullptr));
}

void test_encodeFrame_empty_sw_is_omitted() {
  uint8_t buf[64];
  SensorReading r{21.5f, 55.2f, true};
  int len = encodeFrame(buf, sizeof(buf), "GarageTemp", r, 3.9f, 3.5f, 7, 4, "");
  TEST_ASSERT_EQUAL(24, len);
  TEST_ASSERT_EQUAL(0, buf[1] & 0x04);
}

// ---------- shouldReportVersion ----------
// The gateway never acknowledges, so "sw" is repeated instead: on every send
// until one succeeds, on the first 3 sends after power-up, and once a day.

void test_shouldReportVersion_until_first_success() {
  TEST_ASSERT_TRUE(shouldReportVersion(false, 50, 5));
}

void test_shouldReportVersion_first_three_sends() {
  TEST_ASSERT_TRUE(shouldReportVersion(true, 1, 5));
  TEST_ASSERT_TRUE(shouldReportVersion(true, 3, 5));
  TEST_ASSERT_FALSE(shouldReportVersion(true, 4, 5));
}

void test_shouldReportVersion_daily() {
  // 5-minute wakes: 288 sends a day.
  TEST_ASSERT_TRUE(shouldReportVersion(true, 288, 5));
  TEST_ASSERT_TRUE(shouldReportVersion(true, 576, 5));
  TEST_ASSERT_FALSE(shouldReportVersion(true, 287, 5));
  TEST_ASSERT_FALSE(shouldReportVersion(true, 289, 5));
}

void test_shouldReportVersion_daily_with_zero_sleep_does_not_divide_by_zero() {
  TEST_ASSERT_FALSE(shouldReportVersion(true, 10, 0));
}

// MAC aa:bb:cc:dd:ee:ff as ESP.getEfuseMac() returns it: first byte lowest.
static const uint64_t kTestMac = 0x0000FFEEDDCCBBAAull;

void test_resolveNodeId_uses_mac_when_not_configured() {
  char buf[16];
  TEST_ASSERT_EQUAL_STRING("n-ddeeff", resolveNodeId(nullptr, kTestMac, buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_STRING("n-ddeeff", resolveNodeId("", kTestMac, buf, sizeof(buf)));
  TEST_ASSERT_EQUAL_UINT32(kMacNodeIdLength, strlen(buf));
}

void test_resolveNodeId_pads_small_bytes_with_zeros() {
  char buf[16];
  TEST_ASSERT_EQUAL_STRING("n-010a00", resolveNodeId(nullptr, 0x00000A01000000ull, buf, sizeof(buf)));
}

void test_resolveNodeId_prefers_configured_id() {
  char buf[16];
  TEST_ASSERT_EQUAL_STRING("GarageTemp", resolveNodeId("GarageTemp", kTestMac, buf, sizeof(buf)));
}

void test_resolveNodeId_buffer_too_small_gives_empty_id() {
  char buf[kMacNodeIdLength];
  TEST_ASSERT_EQUAL_STRING("", resolveNodeId(nullptr, kTestMac, buf, sizeof(buf)));
}

void test_resolveNodeId_result_fits_binary_frame() {
  char id[16];
  resolveNodeId(nullptr, kTestMac, id, sizeof(id));
  SensorReading reading{21.5f, 55.2f, true};
  uint8_t frame[64];
  // 3 header bytes + 8-byte id + 11 bytes of boot, seq, t, h and v: two
  // bytes shorter than "GarageTemp".
  TEST_ASSERT_EQUAL_INT(22, encodeFrame(frame, sizeof(frame), id, reading, 3.9f, 3.5f, 7, 4, nullptr));
}

// Review Q5: every node setting has a default in node_config.h that a
// platformio.ini env can override with -D. The defaults are the values
// main.cpp used before, so a node built without flags behaves as before.
void test_node_config_defaults_match_previous_firmware() {
  TEST_ASSERT_EQUAL_STRING("", NODE_ID);
  TEST_ASSERT_EQUAL_INT(5, SLEEP_MINUTES);
  TEST_ASSERT_EQUAL_INT(2, DISPLAY_SECONDS);
  TEST_ASSERT_EQUAL_INT(60, DISPLAY_EVERY_MINUTES);
  TEST_ASSERT_EQUAL_FLOAT(3.5f, LOW_BAT_VOLTAGE);
  TEST_ASSERT_EQUAL_FLOAT(3.3f, CRITICAL_BAT_VOLTAGE);
  TEST_ASSERT_EQUAL_INT(60, CRITICAL_SLEEP_MINUTES);
  TEST_ASSERT_EQUAL_INT(5000, SLEEP_JITTER_MS);
  TEST_ASSERT_TRUE(BINARY_PAYLOAD);
  TEST_ASSERT_EQUAL_INT(14, LORA_TX_POWER_DBM);
  TEST_ASSERT_EQUAL_INT(80, CPU_MHZ);
  TEST_ASSERT_TRUE(LIGHT_SLEEP_WAITS);
  TEST_ASSERT_EQUAL_INT(2000, DHT_SETTLE_MS);
  TEST_ASSERT_EQUAL_INT(2000, DHT_RETRY_MS);
  TEST_ASSERT_EQUAL_INT(2, DHT_MAX_RETRIES);
  TEST_ASSERT_EQUAL_INT(2, LORA_MAX_RETRIES);
  TEST_ASSERT_EQUAL_INT(100, LORA_RETRY_DELAY_MS);
  TEST_ASSERT_EQUAL_FLOAT(2.0f, BAT_DIVIDER_RATIO);
  TEST_ASSERT_TRUE(TX_LED);
  // O1/O2 (review 2026-12): new behaviour, on by default.
  TEST_ASSERT_TRUE(SEND_ON_CHANGE);
  TEST_ASSERT_EQUAL_INT(30, HEARTBEAT_MINUTES);
  TEST_ASSERT_EQUAL_FLOAT(0.2f, DEADBAND_TEMP_C);
  TEST_ASSERT_EQUAL_FLOAT(2.0f, DEADBAND_HUMIDITY_PCT);
  TEST_ASSERT_EQUAL_FLOAT(0.05f, DEADBAND_VOLTS);
  TEST_ASSERT_EQUAL_FLOAT(3.6f, TIER_BAT_VOLTAGE);
  TEST_ASSERT_EQUAL_INT(10, TIER_SLEEP_MINUTES);
  TEST_ASSERT_EQUAL_INT(2, LOG_LEVEL);  // everything, as before
}

// Review O8: 0 silent (Serial never started), 1 errors, 2 everything.
void test_logLevelAllows() {
  TEST_ASSERT_FALSE(logLevelAllows(0, kLogError));
  TEST_ASSERT_FALSE(logLevelAllows(0, kLogInfo));
  TEST_ASSERT_TRUE(logLevelAllows(1, kLogError));
  TEST_ASSERT_FALSE(logLevelAllows(1, kLogInfo));
  TEST_ASSERT_TRUE(logLevelAllows(2, kLogError));
  TEST_ASSERT_TRUE(logLevelAllows(2, kLogInfo));
}

// The display cadence is set in minutes, so it keeps its meaning when the
// sleep interval changes (DISPLAY_EVERY_N = 12 was an hour only at 5 min).
void test_displayEveryN_from_minutes() {
  TEST_ASSERT_EQUAL_INT(12, displayEveryNFromMinutes(60, 5));
  TEST_ASSERT_EQUAL_INT(6, displayEveryNFromMinutes(60, 10));
  TEST_ASSERT_EQUAL_INT(9, displayEveryNFromMinutes(60, 7));   // 8.57 rounds to 9
  TEST_ASSERT_EQUAL_INT(1, displayEveryNFromMinutes(5, 10));   // never below every wake
  TEST_ASSERT_EQUAL_INT(0, displayEveryNFromMinutes(0, 5));    // 0: first boot only
  TEST_ASSERT_EQUAL_INT(0, displayEveryNFromMinutes(60, 0));   // guard, no divide by 0
}

// NodeConfig has defaults for every member, so main.cpp can fill it by
// name and a member it forgets still gets a sane value.
void test_node_config_struct_defaults() {
  NodeConfig cfg{};
  TEST_ASSERT_EQUAL_INT(SLEEP_MINUTES, cfg.sleepMinutes);
  TEST_ASSERT_EQUAL_INT(DHT_MAX_RETRIES, cfg.dhtMaxRetries);
  TEST_ASSERT_EQUAL_INT(LORA_MAX_RETRIES, cfg.loraMaxRetries);
  TEST_ASSERT_EQUAL_FLOAT(LOW_BAT_VOLTAGE, cfg.lowBatVoltage);
  TEST_ASSERT_EQUAL_INT(12, cfg.displayEveryN);
  TEST_ASSERT_EQUAL_UINT32(0, cfg.sessionId);
}

// Review Q6: DHT22 range is -40 to 80 C and 0 to 100 % RH; anything outside
// is a bad read, not a reading.
void test_isPlausibleReading_bounds() {
  TEST_ASSERT_TRUE(isPlausibleReading({21.5f, 55.2f, true}));
  TEST_ASSERT_TRUE(isPlausibleReading({-40.0f, 0.0f, true}));
  TEST_ASSERT_TRUE(isPlausibleReading({80.0f, 100.0f, true}));
  TEST_ASSERT_FALSE(isPlausibleReading({-40.1f, 50.0f, true}));
  TEST_ASSERT_FALSE(isPlausibleReading({80.1f, 50.0f, true}));
  TEST_ASSERT_FALSE(isPlausibleReading({20.0f, -0.1f, true}));
  TEST_ASSERT_FALSE(isPlausibleReading({20.0f, 100.1f, true}));
  TEST_ASSERT_FALSE(isPlausibleReading({NAN, 50.0f, true}));
  TEST_ASSERT_FALSE(isPlausibleReading({20.0f, NAN, true}));
  TEST_ASSERT_FALSE(isPlausibleReading({21.5f, 55.2f, false}));
}

void test_lowBatteryWithHysteresis() {
  TEST_ASSERT_TRUE(lowBatteryWithHysteresis(false, 3.49f, 3.50f, 3.55f));
  TEST_ASSERT_FALSE(lowBatteryWithHysteresis(false, 3.50f, 3.50f, 3.55f));
  TEST_ASSERT_TRUE(lowBatteryWithHysteresis(true, 3.55f, 3.50f, 3.55f));
  TEST_ASSERT_FALSE(lowBatteryWithHysteresis(true, 3.56f, 3.50f, 3.55f));
  // A clear threshold at or below the set threshold means no hysteresis.
  TEST_ASSERT_FALSE(lowBatteryWithHysteresis(true, 3.51f, 3.50f, 3.50f));
}

int main(int argc, char** argv) {
  UNITY_BEGIN();
  RUN_TEST(test_logLevelAllows);
  RUN_TEST(test_encodeFrame_matches_gateway_extension_vectors);
  RUN_TEST(test_encodeFrame_empty_extension_adds_nothing);
  RUN_TEST(test_encodeFrame_extension_needs_room);
  RUN_TEST(test_noteReset_power_on_clears_counters);
  RUN_TEST(test_noteReset_counts_watchdogs_and_brownouts_but_not_deep_sleep);
  RUN_TEST(test_fault_counters_saturate);
  RUN_TEST(test_isPlausibleReading_bounds);
  RUN_TEST(test_lowBatteryWithHysteresis);
  RUN_TEST(test_node_config_defaults_match_previous_firmware);
  RUN_TEST(test_displayEveryN_from_minutes);
  RUN_TEST(test_node_config_struct_defaults);
  RUN_TEST(test_resolveNodeId_uses_mac_when_not_configured);
  RUN_TEST(test_resolveNodeId_pads_small_bytes_with_zeros);
  RUN_TEST(test_resolveNodeId_prefers_configured_id);
  RUN_TEST(test_resolveNodeId_buffer_too_small_gives_empty_id);
  RUN_TEST(test_resolveNodeId_result_fits_binary_frame);

  RUN_TEST(test_formatPayload_valid_reading);
  RUN_TEST(test_formatPayload_dht_failure_emits_null_fields);
  RUN_TEST(test_formatPayload_low_battery_flag_set);
  RUN_TEST(test_formatPayload_low_battery_flag_clear_at_threshold);
  RUN_TEST(test_formatPayload_includes_sw_field_when_requested);
  RUN_TEST(test_formatPayload_omits_sw_field_when_not_requested);
  RUN_TEST(test_formatPayload_falls_back_when_full_message_does_not_fit);
  RUN_TEST(test_formatPayload_falls_back_to_fixed_literal_when_nothing_fits);
  RUN_TEST(test_formatPayload_returns_empty_when_literal_does_not_fit);
  RUN_TEST(test_formatPayload_handles_zero_size_and_null_buffer);

  RUN_TEST(test_sleepMicros_converts_minutes_to_micros);

  RUN_TEST(test_encodeFrame_matches_gateway_healthy_vector);
  RUN_TEST(test_encodeFrame_matches_gateway_v2_vectors);
  RUN_TEST(test_encodeFrame_v2_needs_room_for_session);
  RUN_TEST(test_pickSessionId_keeps_existing_and_retries_zero);
  RUN_TEST(test_encodeFrame_matches_gateway_dht_fail_low_bat_sw_vector);
  RUN_TEST(test_encodeFrame_matches_gateway_negative_temp_and_24bit_vector);
  RUN_TEST(test_encodeFrame_counters_wrap_to_24_bits);
  RUN_TEST(test_encodeFrame_clamps_battery_voltage_to_byte_range);
  RUN_TEST(test_encodeFrame_never_emits_null_marker_for_a_real_temperature);
  RUN_TEST(test_encodeFrame_rejects_buffer_too_small);
  RUN_TEST(test_encodeFrame_rejects_empty_or_too_long_id);
  RUN_TEST(test_encodeFrame_empty_sw_is_omitted);
  RUN_TEST(test_shouldReportVersion_until_first_success);
  RUN_TEST(test_shouldReportVersion_first_three_sends);
  RUN_TEST(test_shouldReportVersion_daily);
  RUN_TEST(test_shouldReportVersion_daily_with_zero_sleep_does_not_divide_by_zero);
  RUN_TEST(test_jitteredSleepMicros_without_jitter_is_exact);
  RUN_TEST(test_jitteredSleepMicros_lowest_random_value_gives_minus_jitter);
  RUN_TEST(test_jitteredSleepMicros_spans_plus_jitter);
  RUN_TEST(test_jitteredSleepMicros_stays_within_bounds_for_any_random_value);
  RUN_TEST(test_jitteredSleepMicros_never_below_one_second);

  RUN_TEST(test_isScheduledDisplayBoot_true_on_first_boot);
  RUN_TEST(test_isScheduledDisplayBoot_true_on_every_nth_boot);
  RUN_TEST(test_isScheduledDisplayBoot_false_between_scheduled_boots);
  RUN_TEST(test_isScheduledDisplayBoot_always_true_when_every_boot_configured);

  RUN_TEST(test_radio_profile_matches_gateway);
  RUN_TEST(test_loraAirtimeMs_typical_json_payload_at_sf9);
  RUN_TEST(test_loraAirtimeMs_follows_coding_rate);
  RUN_TEST(test_loraAirtimeMs_matches_library_ldro_rule_at_sf11);
  RUN_TEST(test_loraAirtimeMs_follows_preamble_length);
  RUN_TEST(test_loraAirtimeMs_follows_bandwidth);
  RUN_TEST(test_loraAirtimeMs_short_payload_at_sf9);
  RUN_TEST(test_loraAirtimeMs_at_sf7);
  RUN_TEST(test_loraAirtimeMs_uses_low_data_rate_optimize_at_sf12);
  RUN_TEST(test_loraTxTimeoutMs_is_twice_airtime_plus_margin);
  RUN_TEST(test_loraTxTimeoutMs_covers_largest_packet);

  RUN_TEST(test_shouldForceDisplay_false_when_all_healthy);
  RUN_TEST(test_shouldForceDisplay_true_on_dht_failure);
  RUN_TEST(test_shouldForceDisplay_true_on_lora_failure);
  RUN_TEST(test_shouldForceDisplay_true_when_everything_fails);

  return UNITY_END();
}
