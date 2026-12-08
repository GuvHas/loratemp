#pragma once

// Every per-node setting, with the default a node gets when nothing else
// is set. Override any of them for one node from platformio.ini, e.g.
//
//   [env:garage]
//   extends = env:ttgo-lora32-v21
//   build_flags = ${env:ttgo-lora32-v21.build_flags} -D SLEEP_MINUTES=10 -D LORA_TX_POWER_DBM=10
//
// Radio settings shared with the gateway (frequency, SF, bandwidth, ...)
// are not here: they live in radio_profile.h and must match the gateway.

// Node id sent with every reading. Empty (the default) derives it from the
// chip's MAC as "n-" + 6 hex digits, so every node can run the same
// firmware; give it a readable name on the gateway's /devices page. Build
// with -D NODE_ID=\"GarageTemp\" to keep an id a node already has in Home
// Assistant.
#ifndef NODE_ID
#define NODE_ID ""
#endif

// Minutes between readings.
#ifndef SLEEP_MINUTES
#define SLEEP_MINUTES 5
#endif

// Each sleep is offset by a random amount up to +/- this, so nodes powered
// up together do not keep transmitting at the same moment.
#ifndef SLEEP_JITTER_MS
#define SLEEP_JITTER_MS 5000
#endif

// Voltage threshold for the low battery warning (lb). The old, uncalibrated
// reading was about 0.25 V low, so the old 3.3 V threshold really fired
// around 3.5 V; 3.5 V keeps the warning at the same real battery level.
#ifndef LOW_BAT_VOLTAGE
#define LOW_BAT_VOLTAGE 3.5f
#endif

// Once set, lb clears only above this, so it does not flap while the
// voltage wobbles around LOW_BAT_VOLTAGE under load.
#ifndef LOW_BAT_CLEAR_VOLTAGE
#define LOW_BAT_CLEAR_VOLTAGE 3.55f
#endif

// Below this the node still sends (with lb:1), then sleeps
// CRITICAL_SLEEP_MINUTES to protect a nearly empty LiPo from over-discharge.
#ifndef CRITICAL_BAT_VOLTAGE
#define CRITICAL_BAT_VOLTAGE 3.3f
#endif
#ifndef CRITICAL_SLEEP_MINUTES
#define CRITICAL_SLEEP_MINUTES 60
#endif

// Middle battery tier (review O2): below this voltage, but above
// CRITICAL_BAT_VOLTAGE, sleep TIER_SLEEP_MINUTES instead of SLEEP_MINUTES.
// 0 turns the tier off.
#ifndef TIER_BAT_VOLTAGE
#define TIER_BAT_VOLTAGE 3.6f
#endif
#ifndef TIER_SLEEP_MINUTES
#define TIER_SLEEP_MINUTES 10
#endif

// Send on change (review O1): skip the send when temperature, humidity and
// battery moved less than these since the last packet that went out, and
// the gateway still hears from the node at least every HEARTBEAT_MINUTES.
// Binary frames only (they announce the heartbeat to the gateway, which
// needs loragateway with the frame extension block). 0 sends every wake.
#ifndef SEND_ON_CHANGE
#define SEND_ON_CHANGE 1
#endif
#ifndef HEARTBEAT_MINUTES
#define HEARTBEAT_MINUTES 30
#endif
#ifndef DEADBAND_TEMP_C
#define DEADBAND_TEMP_C 0.2f
#endif
#ifndef DEADBAND_HUMIDITY_PCT
#define DEADBAND_HUMIDITY_PCT 2.0f
#endif
#ifndef DEADBAND_VOLTS
#define DEADBAND_VOLTS 0.05f
#endif

// The board's battery divider: ADC millivolts times this is the cell voltage.
#ifndef BAT_DIVIDER_RATIO
#define BAT_DIVIDER_RATIO 2.0f
#endif

// Send the 24-byte binary frame (1) instead of ~83 bytes of JSON (0): about
// 206 ms on air at SF9 instead of 472 ms.
#ifndef BINARY_PAYLOAD
#define BINARY_PAYLOAD 1
#endif

// TX power in dBm at the radio. The 868.0-868.6 MHz sub-band allows 25 mW
// ERP (14 dBm ERP). ERP is this setting plus antenna gain in dBd minus cable
// loss. 14 dBm stays inside it with the stock antenna (about 2 dBi, 0 dBd);
// lower it by the extra gain of a better antenna, or where SNR is high.
#ifndef LORA_TX_POWER_DBM
#define LORA_TX_POWER_DBM 14
#endif

// Send attempts per wake, and the pause between them.
#ifndef LORA_MAX_RETRIES
#define LORA_MAX_RETRIES 2
#endif
#ifndef LORA_RETRY_DELAY_MS
#define LORA_RETRY_DELAY_MS 100
#endif

// Light the board LED while transmitting (1) or not (0, saves a little).
#ifndef TX_LED
#define TX_LED 1
#endif

// DHT22: wait after power-up, read attempts, and the wait between them.
#ifndef DHT_SETTLE_MS
#define DHT_SETTLE_MS 2000
#endif
#ifndef DHT_MAX_RETRIES
#define DHT_MAX_RETRIES 2
#endif
#ifndef DHT_RETRY_MS
#define DHT_RETRY_MS 2000
#endif

// Show the reading on the OLED on the first boot and then about every this
// many minutes (0: first boot only), and for this many seconds.
#ifndef DISPLAY_EVERY_MINUTES
#define DISPLAY_EVERY_MINUTES 60
#endif
#ifndef DISPLAY_SECONDS
#define DISPLAY_SECONDS 2
#endif

// Serial logging: 0 silent (Serial is never started, which also skips the
// UART flush before each light sleep), 1 errors only, 2 everything.
#ifndef LOG_LEVEL
#define LOG_LEVEL 2
#endif

// CPU frequency (80 is plenty for sensor work, default 240).
#ifndef CPU_MHZ
#define CPU_MHZ 80
#endif

// Spend the DHT settle time and the OLED hold in light sleep (~1 mA) instead
// of a busy delay (~25 mA at 80 MHz). Set 0 to rule it out if the sensor or
// display misbehaves on a board.
#ifndef LIGHT_SLEEP_WAITS
#define LIGHT_SLEEP_WAITS 1
#endif

static_assert(SLEEP_MINUTES >= 1, "SLEEP_MINUTES must be at least 1");
static_assert(CRITICAL_SLEEP_MINUTES >= SLEEP_MINUTES, "critical sleep must not be shorter than normal sleep");
static_assert(LORA_TX_POWER_DBM >= 2 && LORA_TX_POWER_DBM <= 14,
              "LORA_TX_POWER_DBM: 2 to 14 (25 mW limit in 868.0-868.6 MHz)");
static_assert(HEARTBEAT_MINUTES >= SLEEP_MINUTES && HEARTBEAT_MINUTES <= 255,
              "HEARTBEAT_MINUTES: at least SLEEP_MINUTES, at most 255 (sent as one byte)");
static_assert(CRITICAL_SLEEP_MINUTES <= 255, "CRITICAL_SLEEP_MINUTES is announced as one byte");
static_assert(TIER_SLEEP_MINUTES >= SLEEP_MINUTES && TIER_SLEEP_MINUTES <= CRITICAL_SLEEP_MINUTES,
              "TIER_SLEEP_MINUTES: between SLEEP_MINUTES and CRITICAL_SLEEP_MINUTES");
static_assert(LOG_LEVEL >= 0 && LOG_LEVEL <= 2, "LOG_LEVEL: 0, 1 or 2");
static_assert(DHT_MAX_RETRIES >= 1 && LORA_MAX_RETRIES >= 1, "at least one attempt");
