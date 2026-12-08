# loratemp

Firmware for a battery-powered sensor node (LilyGo TTGO T3 V1.6.1). Each wake-up
it reads a DHT22, sends one packet over LoRa (a binary frame, or JSON) and goes
back to deep sleep.
The receiving side is [GuvHas/loragateway](https://github.com/GuvHas/loragateway).

## Commands

```sh
pio test -e native            # unit tests, no hardware needed
pio run -e ttgo-lora32-v21    # firmware build
```

CI runs both on every push and pull request. Run both before pushing.

The ESP32 platform is pinned to 8.0.0 (Arduino core 3.x, ESP-IDF 5) in
`platformio.ini`, the same version as loragateway. Before that it was unpinned,
so the version depended on what the building machine had installed. A platform
bump is its own change, and the owner tests it on the board.

Four paths under `.pio/` are tracked, and every build modifies some of them.
Stage files by name and leave `.pio/` out of commits.

## Layout

| Path | What it holds |
| --- | --- |
| `include/payload.h`, `src/payload.cpp` | Pure functions: `formatPayload()` (JSON), `encodeFrame()` (binary), `resolveNodeId()`, sleep duration, display scheduling. No Arduino headers. |
| `include/radio_profile.h` | Radio settings shared with loragateway (identical copy there). |
| `include/hal.h` | Interfaces for sensor, radio, display, power, clock and logger. |
| `include/hal_esp32.h`, `src/hal_esp32.cpp` | ESP32 implementations of those interfaces. |
| `include/orchestrator.h`, `src/orchestrator.cpp` | `runNode()`: one full wake cycle. Uses only `hal.h`. |
| `include/node_config.h` | Every per-node setting with an `#ifndef` default, overridable with `-D` from `platformio.ini`; `static_assert`s reject nonsense values. `NodeConfig` (in `orchestrator.h`) defaults each member to these. |
| `src/main.cpp` | Pin map, RTC-persisted counters, wiring; fills `NodeConfig` by member name. |
| `scripts/inject_git_version.py` | Injects the git short hash as `NODE_FW_VERSION`. |
| `test/test_payload`, `test/test_orchestrator` | Unity tests. `fakes.h` has fakes for every `hal.h` interface. |

The `native` environment does not compile `main.cpp` or `hal_esp32.cpp`, so
logic that needs a test belongs in `payload` or `orchestrator`.

## How changes are made

1. Branch from `main`.
2. Write or update the native test first, then implement.
3. Run both commands above.
4. Open a pull request against `main`. Codex reviews it automatically. Treat
   each finding as a bug report: check it, fix it with a test, reply and
   resolve the thread.
5. The owner merges, or asks for the merge, once CI is green.

Nothing here can be verified on real hardware from this repository. Say so in
the pull request and leave it as a manual check for the owner.

## Constraints that shape every change

- **No WiFi and no OTA.** WiFi and Bluetooth are switched off to save battery.
  New firmware reaches a node only when someone connects a cable to it.
- **Every wake is bounded by the task watchdog** (`WAKE_WATCHDOG_S`, 30 s,
  never fed). A hang restarts the chip; RTC memory is then re-initialised, so
  the next packet carries `boot: 1`. A change that makes a normal wake longer
  must stay well inside that timeout.
- **Every code path ends in deep sleep.** `runNode()` calls
  `clock.deepSleep()` on success, sensor failure, radio failure and radio
  init failure. A path that returns without sleeping drains the battery.
- **Airtime and wake time cost battery.** Do not add payload bytes, retries or
  delays without a reason that outweighs that cost.

## One wake cycle

`setup()` increments `bootCount`, builds the adapters and calls `runNode()`:

1. Wait `dhtSettleDelayMs` for the DHT22 (it is not always powered), then
   read it, up to 2 attempts 2 s apart. A read outside the DHT22's range
   (-40 to 80 °C, 0 to 100 %, `isPlausibleReading()`) counts as failed. Waits that need time but not the
   CPU (the settle, DHT retries, the OLED hold) use `IClock::idleMs()`, which
   is light sleep on hardware. Short waits around the radio use `delayMs()`.
2. Read the battery voltage.
3. Pick this wake's sleep: `CRITICAL_SLEEP_MINUTES` below
   `CRITICAL_BAT_VOLTAGE`, `TIER_SLEEP_MINUTES` below `TIER_BAT_VOLTAGE`
   (O2), else `SLEEP_MINUTES`. With send on change (O1, binary frames and a
   `NodeRtcState` only), skip the send and sleep when t, h and v all moved
   less than their deadbands since the last successful send, `err` and
   `lb` are unchanged, no version or health report is due, and skipping
   would not stretch the gap past `HEARTBEAT_MINUTES`. A skipped wake never
   starts the radio and does not increment `txCount`, so the gateway sees
   no gap in `seq`.
4. Start the radio. If that fails, sleep without sending.
5. Increment `txCount`, build the payload, send it, up to 2 attempts. Each
   attempt waits for the radio's TX-done interrupt for at most
   `loraTxTimeoutMs()` (twice the airtime plus 100 ms) and counts as failed
   if it does not arrive. The library's blocking `endPacket()` has no timeout,
   so do not go back to it. The radio is ended (SX127x to sleep) right after
   the attempts, and on the init-failure path, never later: it must not stay
   powered through the display hold.
6. Show the reading on the display on the first boot, every 12th boot, or
   when the sensor or the radio failed. A low battery does not force it: that
   would lengthen every wake when the battery can least afford it.
7. Deep sleep for the minutes picked in step 3, offset by a random amount
   up to `SLEEP_JITTER_MS` either way. The packet is still sent first.

Node settings (`NODE_ID`, the sleep interval, TX power, ...) are in
`include/node_config.h`; the shared radio settings are in `include/radio_profile.h`. `NODE_ID` defaults to empty, and
`resolveNodeId()` then derives the id from the MAC: `n-` plus the last 3 MAC
bytes in hex, 8 bytes in total. A fixed id still wins, so a node can keep an
id that already has history in Home Assistant. The readable name lives on
the gateway (`/devices`), not on the node.

## State that survives deep sleep

`bootCount`, `txCount`, `versionReported`, `sessionId` and `rtcState`
(`NodeRtcState`: the low-battery flag for its hysteresis) are `RTC_DATA_ATTR`.
They survive deep sleep and reset only when the node loses power or is flashed.

`sessionId` (v2) is drawn once on the first wake after that, by
`drawSessionIdIfNeeded()` in `main.cpp`, and sent in every binary frame. With
WiFi and Bluetooth off, `esp_random()` is only pseudo-random, so the draw
runs inside `bootloader_random_enable()` / `bootloader_random_disable()`
(ESP-IDF's SAR ADC entropy source). That window must not overlap any ADC use,
so it comes before the battery ADC is configured; do not move ADC setup
above it. `pickSessionId()` skips 0 (reserved); if every draw is 0 the wake
sends a v1 frame and the next wake tries again.

`faultState` (`NodeFaultState`, review A2) is `RTC_NOINIT_ATTR`: it
survives watchdog resets, panics and brownouts, which re-initialise
`RTC_DATA_ATTR`. `noteReset()` runs on every wake with
`esp_reset_reason()`: after a power-on (or a bad magic, since NOINIT holds
garbage then) it starts over; on a deep-sleep wake it changes nothing;
otherwise it records the reason and counts watchdog/panic resets and
brownouts. `runNode()` counts radio-init failures. The struct must stay
trivial (a `static_assert` checks): a constructor would wipe it at boot.

`bootCount` is incremented before it is used, so the first packet after a power
loss carries `boot: 1`. The gateway depends on this: it treats `boot == 1` as a
cold boot and resets its duplicate filter for v1 nodes; v2 nodes are
recognised by a new `sessionId` instead, so a missed first packet no longer
matters. Do not change the increment order without changing the gateway
first.

## Payload contract with loragateway

```json
{"id":"GarageTemp","t":21.5,"h":55.2,"v":3.90,"boot":7,"seq":4,"lb":0,"err":"none","sw":"fde884a"}
```

- `id` is the resolved node id, `n-xxxxxx` unless a fixed `NODE_ID` is set.
- `t` and `h` are `null` and `err` is `"dht"` when the sensor read failed.
- `seq` is `txCount`. `lb` is 1 when the battery is below `LOW_BAT_VOLTAGE`,
  and stays 1 until it is above `LOW_BAT_CLEAR_VOLTAGE` (hysteresis).
- `sw` is `NODE_FW_VERSION`. `shouldReportVersion()` decides when it goes
  out: on every send while `versionReported` is false (the flag is set only
  after a send carrying it succeeds), on the first 3 sends after power-up, and
  once a day. The gateway does not acknowledge, so the repeats cover a lost
  packet.
- `formatPayload()` falls back to a short `"err":"fmt"` payload if the full one
  does not fit, and to a fixed literal if that does not fit either. If even
  the literal does not fit (or `bufSize` is 0) it returns 0 with an empty
  string rather than a truncated, invalid fragment. The buffer is 192 bytes
  and a LoRa packet holds at most 255.

The gateway rejects a payload whose known fields have the wrong type and
ignores fields it does not know. Add fields gateway-first.

### Binary frame

With `BINARY_PAYLOAD` (the default) the node sends the same fields as a
version-1 binary frame built by `encodeFrame()`: 24 bytes for a typical
reading instead of ~83, about 206 ms on air at SF9 instead of 472 ms. The
layout is defined in loragateway's CLAUDE.md ("Binary frame v1"). The hex
vectors in `test/test_payload/test_payload.cpp` are copied from loragateway's
`test_parser.cpp`; change both together. The gateway accepts both formats,
so `-D BINARY_PAYLOAD=0` goes back to JSON (which has no session id).

Frames may end with an extension block (flag bit 4, layout in
loragateway's CLAUDE.md, "Extension block"). The node adds the reset
reason (`0x01`) and fault counters (`0x03`) on the sends that carry `sw`
(first 3 after a reset, then daily) and on the first successful send after
a counter changed. With send on change every frame also carries `0x02`,
the longest gap until the next send (`HEARTBEAT_MINUTES`, or this wake's
sleep if longer), which the gateway uses for the node's offline timeout. It needs a gateway with the
extension block: older ones reject the frame. Flash the gateway first.

Frames carry the v2 session id (flag bit 3, 4 bytes after `sw`), which needs
loragateway with v2 support: older gateways reject the longer frame. Flash
the gateway first. A node reflashed back to v1 firmware must be removed and
re-approved on the gateway's `/devices` page. `ILoRaRadio::send()` takes
bytes and a length because a frame contains NULs.

Radio settings must match the gateway exactly. They live in
`include/radio_profile.h` (868.1 MHz, SF9, 125 kHz, CR 4/5, 8-symbol
preamble, sync word 0x12, CRC on), an identical copy of loragateway's, and
`test_radio_profile_matches_gateway` pins the values in both repositories.
`LoRaRadioAdapter::begin()` applies every field and `loraTxTimeoutMs()`
computes from the same profile, so change a value there, never only in one
place. A change means flashing the gateway and every node in one session.

## Logging

`ILogger::log()` is routine output, `ILogger::error()` a failure (DHT,
radio init, TX, critical battery). `SerialLogger` filters them by
`LOG_LEVEL` (0 silent, 1 errors, 2 everything, the default); at 0
`main.cpp` never starts Serial and `Esp32Clock::idleMs()` skips the UART
flush before light sleep. Use `error()` for anything someone debugging a
node in the field needs to see.

## Known gaps

- A successful send means the radio finished transmitting. The gateway does
  not acknowledge packets, so a lost `sw` is only repeated on the first 3
  sends and then once a day.
