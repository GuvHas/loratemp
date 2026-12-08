# loratemp

Firmware for a battery-powered LoRa temperature and humidity node. Each wake-up
it reads a DHT22, sends one packet over LoRa and goes back to deep sleep. The
readings reach Home Assistant through the companion gateway,
[GuvHas/loragateway](https://github.com/GuvHas/loragateway).

## Hardware

- LilyGo TTGO T3 V1.6.1 LoRa board (868 MHz)
- DHT22 on GPIO 13
- SSD1306 OLED on I2C, SDA 21 and SCL 22
- Green LED on GPIO 25, lit while a packet is being sent
- Battery voltage read on GPIO 35 through the board's divider

WiFi and Bluetooth are switched off to save battery, so there is no OTA:
new firmware reaches a node over USB.

## What a node does

1. Wakes from deep sleep (every 5 minutes by default, offset by up to ±5 s of
   random jitter so nodes powered up together drift apart instead of
   transmitting at the same moment).
2. Reads the DHT22, with one retry. The settle time and the retry wait are
   spent in light sleep rather than a busy loop.
3. Reads the calibrated battery voltage.
4. Sends one packet, with one retry, unless nothing changed (see "Send on
   change"). Each send has a TX-done timeout, so a stuck radio can't keep
   the node awake.
5. Shows the reading on the OLED on the first boot, every 12th boot (about
   once an hour), or when the sensor or radio failed.
6. Goes back to deep sleep.

Every wake is also bounded by a 30 s watchdog. If anything hangs, the chip
restarts and the next packet carries `boot: 1`, which the gateway treats as a
fresh start.

### Battery handling

- **Low battery** (`lb: 1`, shown as "Low Battery" in Home Assistant) below
  3.5 V on the calibrated reading. It clears only above 3.55 V, so it does
  not flap while the voltage wobbles around 3.5 V.
- **Low tier** below 3.6 V: the node wakes every 10 minutes instead of 5.
- **Critical battery** below 3.3 V: the node still sends its reading, then
  sleeps 60 minutes instead of 5 to protect a nearly empty LiPo.

### Send on change

The radio is the most expensive part of a wake, so a node whose reading has
not moved does not send it. A wake skips its packet when temperature moved
less than 0.2 °C, humidity less than 2 % and the battery less than 50 mV
since the last packet that went out, and the sensor-error and low-battery
flags are unchanged. It still sends at least every 30 minutes, and its
packets tell the gateway that, so a quiet node is not shown as offline in
Home Assistant. Home Assistant therefore updates a stable room only every
30 minutes. Build with `-D SEND_ON_CHANGE=0` to send every wake. This needs
a gateway with frame extension support: flash the gateway first.

A DHT22 read outside -40 to 80 °C or 0 to 100 % is treated as a failed
read and retried, so a glitch does not reach Home Assistant as a spike.

## Packet format

By default (`BINARY_PAYLOAD` 1) the node sends a compact binary frame:
22 bytes for a typical reading with a MAC-derived id (24 with `GarageTemp`)
instead of about 83 bytes of JSON, which cuts airtime at SF9 from about
472 ms to 206 ms. This needs loragateway #29 or
later. Build with `-D BINARY_PAYLOAD=0` to send JSON instead:

```json
{"id":"GarageTemp","t":21.5,"h":55.2,"v":3.90,"boot":7,"seq":4,"lb":0,"err":"none","sw":"fde884a"}
```

Both formats carry the same fields. `sw` (the firmware's git short hash) is
not in every packet: it is sent on the first 3 sends after power-up, until one
send carrying it succeeds, and once a day after that. The binary layout is
documented in loragateway's CLAUDE.md ("Binary frame v1").

Radio settings must match the gateway exactly: 868.1 MHz, spreading factor
9, 125 kHz bandwidth, coding rate 4/5, 8-symbol preamble, sync word 0x12,
CRC on. They are in `include/radio_profile.h`, which loragateway has an
identical copy of. Flash the gateway and every node in the same session
when they change.

## Node id

By default a node identifies itself as `n-` plus the last 6 hex digits of
its MAC address, for example `n-ddeeff` for MAC `aa:bb:cc:dd:ee:ff`. The id
is printed on the serial console at every boot (`Node id: n-ddeeff`), and it
appears under **Pending Devices** on the gateway's `/devices` page when the
node first transmits. Give it a readable name there after approving it; the
gateway uses that name in Home Assistant. Replacing a board gives the node a
new id, so it shows up as a new device.

To keep a fixed id instead, for example for a node that already has history
in Home Assistant under that name, build with a flag (or give the node its
own env, see "Configuration"):

```sh
PLATFORMIO_BUILD_FLAGS='-D NODE_ID=\"GarageTemp\"' pio run -e ttgo-lora32-v21 -t upload
```

## In Home Assistant

Once the node is approved on the gateway's `http://<gateway-ip>/devices` page,
it shows up as its own device with Temperature, Humidity, Battery, Low Battery
and Signal sensors, plus diagnostics for Wake Count, Sequence, Error, SNR,
Packet Loss, Last Reset Reason, Watchdog Resets, Brownouts and Radio Init
Failures. The last four come from the node itself: it remembers why it last
restarted and how often it hit a watchdog, a brownout or a radio that would
not start (memory that survives those resets but not a power loss), and
sends them on its first packets after a reset, once a day and whenever a
count changes. They need a gateway with frame extension support (flash
the gateway first).

<!--
  SCREENSHOT PLACEHOLDER: insert a new screenshot of this node's device page
  in Home Assistant here (sensors plus diagnostics, including SNR and Packet
  Loss). Upload the image by dragging it into a GitHub comment or edit box,
  then replace the line below with the generated <img> tag or an
  ![...](...) link.

  ![Home Assistant sensors for a loratemp node](docs/ha-node-sensors.png)
-->

## Download firmware

Every push to `main` builds the firmware and publishes it to the
[**firmware-latest** release](https://github.com/GuvHas/loratemp/releases/tag/firmware-latest).
The links work without a GitHub account.

| File | Use it for | Flash at |
| --- | --- | --- |
| [`firmware.bin`](https://github.com/GuvHas/loratemp/releases/download/firmware-latest/firmware.bin) | Updating a node that already runs this project | `0x10000` |
| [`firmware-full.bin`](https://github.com/GuvHas/loratemp/releases/download/firmware-latest/firmware-full.bin) | A blank or erased board: bootloader, partition table and app in one image | `0x0` |

```sh
esptool.py --chip esp32 write_flash 0x10000 firmware.bin       # existing node
esptool.py --chip esp32 write_flash 0x0 firmware-full.bin      # new board
```

Without installing anything, Espressif's browser flasher
[esptool-js](https://espressif.github.io/esptool-js/) (Chrome or Edge) can
write either file: connect, pick the file and enter its offset.

The prebuilt firmware uses the default settings. Each node takes its id
from its own MAC address (see "Node id" below), so the same file works for
every node. To change any other setting, override it with a build flag and
build it yourself (see "Building and testing").

Each pull request builds the same files as a workflow artifact, on the run's
page under **Artifacts** (needs a GitHub sign-in).

## Configuration

Every setting has a default in `include/node_config.h`. Override one for a
build with a `-D` flag, or give a node its own env in `platformio.ini`:

```ini
[env:garage]
extends = env:ttgo-lora32-v21
build_flags = -D NODE_ID=\"GarageTemp\" -D LORA_TX_POWER_DBM=10
```

then `pio run -e garage -t upload`. The build refuses values that make no
sense, such as TX power above 14 dBm.

| Setting | Default | Meaning |
| --- | --- | --- |
| `NODE_ID` | `""` | Fixed node id; empty derives it from the MAC (see "Node id") |
| `SLEEP_MINUTES` | 5 | Time between readings |
| `SLEEP_JITTER_MS` | 5000 | Random offset applied to each sleep, ± |
| `LOW_BAT_VOLTAGE` | 3.5 | Below this the packet carries `lb: 1` |
| `LOW_BAT_CLEAR_VOLTAGE` | 3.55 | Once set, `lb` clears only above this |
| `CRITICAL_BAT_VOLTAGE` | 3.3 | Below this the node sleeps `CRITICAL_SLEEP_MINUTES` |
| `CRITICAL_SLEEP_MINUTES` | 60 | Sleep time on a critical battery |
| `TIER_BAT_VOLTAGE` | 3.6 | Below this the node sleeps `TIER_SLEEP_MINUTES` (0 turns the tier off) |
| `TIER_SLEEP_MINUTES` | 10 | Sleep time in the low battery tier |
| `SEND_ON_CHANGE` | 1 | Skip unchanged readings (see "Send on change"); binary frames only |
| `HEARTBEAT_MINUTES` | 30 | Longest gap between packets with send on change |
| `DEADBAND_TEMP_C` | 0.2 | Temperature change that counts as a change |
| `DEADBAND_HUMIDITY_PCT` | 2.0 | Humidity change that counts as a change |
| `DEADBAND_VOLTS` | 0.05 | Battery change that counts as a change |
| `BAT_DIVIDER_RATIO` | 2.0 | Battery divider on the board |
| `BINARY_PAYLOAD` | 1 | Binary frame (1) or JSON (0) |
| `LORA_TX_POWER_DBM` | 14 | TX power in dBm, 2 to 14 |
| `LORA_MAX_RETRIES` | 2 | Send attempts per wake |
| `LORA_RETRY_DELAY_MS` | 100 | Pause between send attempts |
| `TX_LED` | 1 | Light the board LED while sending (0 saves a little) |
| `DHT_SETTLE_MS` | 2000 | Wait after powering the DHT22 |
| `DHT_MAX_RETRIES` | 2 | DHT22 read attempts |
| `DHT_RETRY_MS` | 2000 | Wait between DHT22 attempts |
| `DISPLAY_EVERY_MINUTES` | 60 | Show the OLED about this often (and on the first boot); 0 for first boot only |
| `DISPLAY_SECONDS` | 2 | How long the OLED stays on |
| `LIGHT_SLEEP_WAITS` | 1 | Spend sensor and display waits in light sleep; 0 if the sensor or display misbehaves |
| `CPU_MHZ` | 80 | CPU frequency |
| `LOG_LEVEL` | 2 | Serial output: 0 none (Serial is not even started), 1 errors only, 2 everything |

Spreading factor and the other radio settings are in
`include/radio_profile.h` and must match the gateway.

## Building and testing

This is a [PlatformIO](https://platformio.org/) project. The ESP32 platform is
pinned to `espressif32 @ 8.0.0` (Arduino core 3.x, ESP-IDF 5), the same
version as loragateway.

```sh
pio test -e native            # unit tests, no hardware needed
pio run -e ttgo-lora32-v21    # firmware build
pio run -e ttgo-lora32-v21 -t upload
```

CI runs the tests and the firmware build on every push and pull request.
[CLAUDE.md](CLAUDE.md) describes the code layout, the wake cycle and the
payload contract with the gateway in more detail.

## Troubleshooting (PlatformIO)

If you see an error like `ModuleNotFoundError: No module named "intelhex"` while generating `bootloader.bin`, the pre-build script in this repo attempts to install it automatically.

If your local PlatformIO environment is still broken, run:

```bash
pio system prune --force
pio pkg update --global
```

Then retry the build.
