# silverbullet_esp32_alarm_clock

A battery-powered alarm clock that rings at the alarms you keep in your
[SilverBullet](https://silverbullet.md) notes. Three small pieces work together:

1. **SilverBullet snippet** — a `space-lua` command that reads an alarms page
   (lines like `Monday 7:30:00`), converts each alarm to seconds-from-Monday,
   and pushes them to the server.
2. **Waker server** — a ~40-line, dependency-free Python HTTP server (deployed
   with Docker Compose) that answers one question: *how many seconds until the
   next alarm?*
3. **ESP32-C6 firmware** (ESP-IDF v5.5) — fetches that number over WiFi, then
   spends as much of it as possible in deep sleep before ringing a passive
   buzzer.

```
SilverBullet page          ESP32-C6                     buzzer
┌───────────────┐   POST   ┌─────────────┐   deep sleep   ┌───────┐
│ Monday 7:30   │ ───────▶ │ waker server│                │       │
│ Saturday 9:00 │          │  /events    │                │       │
└───────────────┘          └─────────────┘                │       │
                       GET  ┌─────────────┐    ring        │   ♫   │
         ┌─────────────────▶│  /next      │ ─────────────▶ └───────┘
         │   "seconds to    └─────────────┘
         │    next alarm"
         │
   ┌─────┴───────┐  deep sleep ~99% of the time
   │ ESP32-C6    │
   └─────────────┘
```

## Why deep sleep?

The firmware is designed around a single fetch-sleep-ring cycle, so a small
battery lasts effectively forever:

- Fetch `seconds-to-next-event` once per wake, tear WiFi fully down, then deep
  sleep until 2 minutes before the event.
- In the final 2 minutes, deep sleep in 10 s blocks and keep a countdown in
  NVS (the only state that survives a deep-sleep reboot) until the alarm is
  due — punctual to within ~1 s, with the radio off.
- Ring for 10 minutes with an intermittent 1 s on / 1 s off pattern (light
  sleep in between), then reboot.
- All WiFi/HTTP failures retry 5 times, then deep sleep 10 minutes and try
  again. Nothing ever gets stuck awake.

## Repository layout

```
esp32/                 ESP-IDF firmware project (project name: simple_waker)
  main/main.c          entire firmware logic, single file
  main/constants.h     all tunable configuration (WiFi, API, retries, buzzer…)
  partitions.csv       custom partition table (3 MB factory app)
server/
  waker_server.py      the server (embedded verbatim into docker-compose.yaml)
  docker-compose.yaml  deployment: python:3.11-alpine, port 28284, persistent volume
silverbullet/
  Alarm updater.md     SilverBullet page: command + configuration docs
```

## Server API

Plain text, no JSON — deliberately trivial to parse on a microcontroller.

| Method   | Path     | Body                              | Response                                   |
|----------|----------|-----------------------------------|--------------------------------------------|
| `POST`   | `/events`| space-separated ints, seconds from Monday 0:00 (`0`–`604799`), e.g. `23400 594000` | `200` stored, `400` invalid |
| `GET`    | `/next`  | —                                 | `200` seconds until the next alarm, `404` none stored |

The server runs on port `8080` inside the container, published as `28284`.
Alarm data is persisted in the `ascii-server-data` volume at `/data/events.txt`.

## Setup

### 1. Server

```sh
cd server
docker compose up -d
curl http://<server-ip>:28284/next     # 404 until alarms are sent
```

`waker_server.py` reads alarms in the server's local timezone — set it with
`TZ` (the compose file uses `Europe/Madrid`; edit or override as needed).

### 2. ESP32 firmware

Set your WiFi credentials and the server URL in `esp32/main/constants.h`:

```c
#define WIFI_SSID  "YOUR_WIFI_SSID"
#define WIFI_PASS  "YOUR_WIFI_PASSWORD"
#define API_URL    "http://<server-ip>:28284/next"
```

Then build and flash with [ESP-IDF v5.5](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32c6/get-started/):

```sh
source /path/to/esp-idf/v5.5/export.sh
cd esp32
idf.py build
idf.py -p PORT flash monitor
```

Hardware notes:

- Target: ESP32-C6 (works on other ESP-IDF targets; the light-sleep buzzer
  keep-alive settings are C6-specific, see `AGENTS.md` for details).
- Passive buzzer driven in anti-phase from GPIO0 + GPIO3 (2× voltage swing).
  Tune `BUZZER_FREQ_HZ` to your buzzer's mechanical resonance for max volume.
- On a real boot (power-on/reset/flash) the firmware idles 2 minutes before
  the first sleep, so a USB reflash is always possible — except when an alarm
  is less than 2 minutes away, punctuality wins.

### 3. SilverBullet

Import `silverbullet/Alarm updater.md` into your space (e.g. as a
`Library/` page), then configure it on `Library/Config`:

```yaml
alarms:
  page: Diary/Alarms        # alarms page, one "<Day> h:mm:ss" per line
  endpoint: http://<server-ip>:28284/events
  retries: 3
```

Write your alarms on a page:

```text
Monday 7:30:00
Saturday 9:00:00
```

Run the **Alarms: Send Events** command once after each change — the device
fetches them on its next wake (at most 1 hour later, immediately after a ring
or a failed-fetch sleep).

## Design details

The full firmware state machine, sleep policy and the decisions behind them
are documented in [`AGENTS.md`](AGENTS.md); the server's behavior and
conventions in [`server/AGENTS.md`](server/AGENTS.md).

## License

[GPL-3.0](LICENSE)
