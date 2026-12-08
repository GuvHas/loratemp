#include <Arduino.h>
#include <WiFi.h>
#include <esp_bt.h>
#include <bootloader_random.h>
#include <esp_random.h>
#include <esp_task_wdt.h>

#include "hal_esp32.h"
#include "orchestrator.h"

// ==========================================
//              USER CONFIGURATION
// ==========================================
// Node id sent with every reading. Empty (the default) derives it from the
// chip's MAC as "n-" + 6 hex digits, so every node can run the same
// firmware; give it a readable name on the gateway's /devices page. Set a
// fixed id here, or build with -D NODE_ID=\"GarageTemp\", to keep an id a
// node already has in Home Assistant.
#ifndef NODE_ID
#define NODE_ID ""
#endif
const char* NodeId = NODE_ID;
const int SLEEP_MINUTES = 5;
const int DISPLAY_SECONDS = 2;       // How long to show data on OLED before sleep
// Voltage threshold for the low battery warning (lb). The old, uncalibrated
// reading was about 0.25 V low (3.93 V vs 4.18 V calibrated on the same
// battery), so the old 3.3 V threshold really fired around 3.5 V; 3.5 V keeps
// the warning at the same real battery level.
const float LOW_BAT_VOLTAGE = 3.5f;
// Below this the node still sends (with lb:1), then sleeps CRITICAL_SLEEP_MINUTES
// to protect a nearly empty LiPo from over-discharge.
const float CRITICAL_BAT_VOLTAGE = 3.3f;
const int CRITICAL_SLEEP_MINUTES = 60;
// Each sleep is offset by a random amount up to +/- this, so nodes powered
// up together do not keep transmitting at the same moment.
const int SLEEP_JITTER_MS = 5000;
// Send the 24-byte binary frame instead of ~83 bytes of JSON: about 206 ms
// on air at SF9 instead of 472 ms. Needs loragateway #29 or later on the
// gateway; set false to go back to JSON.
const bool BINARY_PAYLOAD = true;
// Frequency, spreading factor and the other radio settings are in
// include/radio_profile.h, shared with the gateway.

// Power saving options
// TX power in dBm at the radio (2-20, lower = less range but saves battery).
// The 868.0-868.6 MHz sub-band allows 25 mW ERP (14 dBm ERP). ERP is what
// leaves the antenna relative to a dipole: this setting plus antenna gain
// in dBd minus cable loss. 14 dBm stays inside it with the stock antenna
// (about 2 dBi, 0 dBd); lower it by the extra gain of a better antenna.
const int LORA_TX_POWER = 14;
const int DISPLAY_EVERY_N = 12;      // Show OLED every Nth boot (12 = ~1hr at 5min sleep). 1 = always
const int CPU_MHZ = 80;              // CPU frequency (80 is plenty for sensor work, default 240)
// Spend the DHT settle time and the OLED hold in light sleep (~1 mA) instead
// of a busy delay (~25 mA at 80 MHz). Set false to rule it out if the sensor
// or display misbehaves on a board.
const bool LIGHT_SLEEP_WAITS = true;

// ==========================================
//           HARDWARE PINS (TTGO V1.6)
// ==========================================
#define SCK_PIN  5
#define MISO_PIN 19
#define MOSI_PIN 27
#define SS_PIN   18
#define RST_PIN  23
#define DI0_PIN  26
#define LED_PIN  25
#define BAT_PIN  35  // GPIO35 is usually connected to the battery divider

// OLED Display (I2C)
#define SDA_PIN  21
#define SCL_PIN  22

// DHT Sensor
#define DHTPIN   13
#define DHTTYPE  DHT22
#define DHT_MAX_RETRIES 2  // 1 attempt + 1 retry; each retry waits 2 s for the DHT22

// Upper bound on one wake. A normal wake takes a few seconds (the worst
// healthy case, with every DHT retry, both LoRa attempts timing out and the
// display on, is about 10 s). If anything hangs past this, the task
// watchdog panics and the chip restarts instead of staying awake until the
// battery is empty. A restart re-initialises RTC memory, so the next packet
// carries boot: 1 and the gateway treats it as a cold boot.
#define WAKE_WATCHDOG_S 30

// Store counters in RTC memory for backend gap detection across deep sleep cycles
RTC_DATA_ATTR uint32_t bootCount = 0;
RTC_DATA_ATTR uint32_t txCount = 0;
// Resets to false only on a real power loss (flash/battery swap), same as
// the counters above. Tracks whether the gateway has actually received this
// node's firmware version yet -- see runNode()'s doc comment.
RTC_DATA_ATTR bool versionReported = false;
// v2 session id (see pickSessionId()): 0 after a power loss or flash, drawn
// once on that wake and kept through deep sleep. A new value tells the
// gateway the node lost power even if its first packet was missed.
RTC_DATA_ATTR uint32_t sessionId = 0;

static uint32_t hardwareRandom() { return esp_random(); }

// With WiFi and Bluetooth off, esp_random() is only pseudo-random. ESP-IDF's
// documented way to get true entropy without RF is the SAR ADC noise source:
// bootloader_random_enable(), draw, bootloader_random_disable(). It must not
// overlap any ADC use, so this runs before the battery ADC is configured,
// and only on the wake that needs a new id.
static void drawSessionIdIfNeeded() {
  if (sessionId != 0) return;
  bootloader_random_enable();
  delayMicroseconds(200);  // let ADC noise mix into the RNG before drawing
  sessionId = pickSessionId(0, hardwareRandom);
  bootloader_random_disable();
}

// With WiFi and Bluetooth off, the hardware RNG has no RF entropy source and
// esp_random() is only pseudo-random. Mixing in this chip's MAC guarantees
// that two nodes woken in step still get different sleep offsets and drift
// apart, which is all the jitter needs.
static uint32_t wakeRandom() {
  uint64_t mac = ESP.getEfuseMac();
  return esp_random() ^ static_cast<uint32_t>(mac) ^ static_cast<uint32_t>(mac >> 32) ^
         (bootCount * 2654435761u);
}

// Arduino core 3.x starts the task watchdog before setup(), so it is
// reconfigured rather than initialised (same approach as loragateway).
static void startWakeWatchdog() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t wdtConfig = {
      .timeout_ms = WAKE_WATCHDOG_S * 1000,
      .idle_core_mask = (1 << 0),
      .trigger_panic = true,
  };
  if (esp_task_wdt_reconfigure(&wdtConfig) == ESP_ERR_INVALID_STATE) {
    esp_task_wdt_init(&wdtConfig);
  }
#else
  esp_task_wdt_init(WAKE_WATCHDOG_S, true);
#endif
  // Subscribe this task and never feed it: the whole wake must finish
  // inside the timeout and end in deep sleep, which stops the watchdog.
  esp_task_wdt_add(NULL);
}

void setup() {
  startWakeWatchdog();

  // --- Power savings: disable unused radios and lower CPU ---
  setCpuFrequencyMhz(CPU_MHZ);
  WiFi.mode(WIFI_OFF);
  esp_bt_controller_disable();

  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);

  // Before any ADC use: the entropy source borrows the SAR ADC.
  drawSessionIdIfNeeded();

  // Standard analog read setup
  analogReadResolution(12);
  analogSetPinAttenuation(BAT_PIN, ADC_11db);

  bootCount++;
  static char macNodeId[kMacNodeIdLength + 1];
  const char* nodeId = resolveNodeId(NodeId, ESP.getEfuseMac(), macNodeId, sizeof(macNodeId));
  Serial.println("\n\n--- Boot #" + String(bootCount) + " ---");
  Serial.println("Node id: " + String(nodeId));

  DhtSensor sensor(DHTPIN, DHTTYPE);
  LoRaRadioAdapter radio(SCK_PIN, MISO_PIN, MOSI_PIN, SS_PIN, RST_PIN, DI0_PIN, kRadioProfile,
                          LORA_TX_POWER, LED_PIN);
  Ssd1306Display display(0x3C, SDA_PIN, SCL_PIN);
  AdcPower power(BAT_PIN);
  Esp32Clock clock(LIGHT_SLEEP_WAITS);
  SerialLogger logger;

  NodeConfig cfg{
      nodeId,             // nodeId
      DHT_MAX_RETRIES,    // dhtMaxRetries
      2000,               // dhtRetryDelayMs
      2000,               // dhtSettleDelayMs
      2,                  // loraMaxRetries (1 initial attempt + 1 retry, matching original)
      100,                // loraRetryDelayMs
      LOW_BAT_VOLTAGE,    // lowBatVoltage
      SLEEP_MINUTES,      // sleepMinutes
      DISPLAY_EVERY_N,    // displayEveryN
      DISPLAY_SECONDS,    // displaySeconds
      CRITICAL_BAT_VOLTAGE,    // criticalBatVoltage
      CRITICAL_SLEEP_MINUTES,  // criticalSleepMinutes
      SLEEP_JITTER_MS,         // sleepJitterMs
      wakeRandom(),            // randomValue
      BINARY_PAYLOAD,          // binaryPayload
      sessionId,               // sessionId (v2 frames; see drawSessionIdIfNeeded())
  };

  // runNode() emits its own diagnostics (via logger) before it sleeps, since
  // clock.deepSleep() never returns on real hardware — anything logged here
  // after the call would never actually run.
  runNode(cfg, bootCount, txCount, versionReported, sensor, radio, display, power, clock, logger);
}

void loop() {
  // Never reached
}
