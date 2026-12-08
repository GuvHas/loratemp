#include <Arduino.h>
#include <WiFi.h>
#include <esp_bt.h>
#include <bootloader_random.h>
#include <esp_random.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

#include "hal_esp32.h"
#include "node_config.h"
#include "orchestrator.h"

// Per-node settings (sleep interval, battery thresholds, TX power, ...) are
// in include/node_config.h, each overridable with -D from platformio.ini.
// Frequency, spreading factor and the other radio settings are in
// include/radio_profile.h, shared with the gateway.
const char* NodeId = NODE_ID;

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
// runNode()'s other cross-wake state (low-battery hysteresis, ...).
RTC_DATA_ATTR NodeRtcState rtcState;
// Review A2: why the node last reset and how often it hit a watchdog, a
// brownout or a radio-init failure. RTC_NOINIT survives those resets
// (RTC_DATA_ATTR above does not); noteReset() starts it over after a
// power-on, when it holds garbage.
RTC_NOINIT_ATTR NodeFaultState faultState;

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

#if LOG_LEVEL > 0
  Serial.begin(115200);
#endif
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  // Before any ADC use: the entropy source borrows the SAR ADC.
  drawSessionIdIfNeeded();

  // Standard analog read setup
  analogReadResolution(12);
  analogSetPinAttenuation(BAT_PIN, ADC_11db);

  noteReset(faultState, static_cast<int>(esp_reset_reason()));
  bootCount++;
  static char macNodeId[kMacNodeIdLength + 1];
  const char* nodeId = resolveNodeId(NodeId, ESP.getEfuseMac(), macNodeId, sizeof(macNodeId));
#if LOG_LEVEL >= 2
  Serial.println("\n\n--- Boot #" + String(bootCount) + " ---");
  Serial.println("Node id: " + String(nodeId));
#endif

  DhtSensor sensor(DHTPIN, DHTTYPE);
  LoRaRadioAdapter radio(SCK_PIN, MISO_PIN, MOSI_PIN, SS_PIN, RST_PIN, DI0_PIN, kRadioProfile,
                          LORA_TX_POWER_DBM, TX_LED ? LED_PIN : -1);
  Ssd1306Display display(0x3C, SDA_PIN, SCL_PIN);
  AdcPower power(BAT_PIN, BAT_DIVIDER_RATIO);
  Esp32Clock clock(LIGHT_SLEEP_WAITS);
  SerialLogger logger(LOG_LEVEL);

  // By name: a swapped pair of ints can no longer compile into the wrong
  // fields. Anything not set here keeps its node_config.h default.
  NodeConfig cfg;
  cfg.nodeId = nodeId;
  cfg.randomValue = wakeRandom();
  cfg.sessionId = sessionId;  // v2 frames; see drawSessionIdIfNeeded()

  // runNode() emits its own diagnostics (via logger) before it sleeps, since
  // clock.deepSleep() never returns on real hardware — anything logged here
  // after the call would never actually run.
  runNode(cfg, bootCount, txCount, versionReported, sensor, radio, display, power, clock, logger,
          &rtcState, &faultState);
}

void loop() {
  // Never reached
}
