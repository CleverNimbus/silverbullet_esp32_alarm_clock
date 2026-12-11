# simple_waker — AGENTS.md

ESP32-C6 firmware (ESP-IDF v5.5.6). Wakes an alarm buzzer when a remote API says an event is due. Battery powered, deep sleep most of the time.

## Build / flash

```sh
source /path/to/esp-idf/v5.5.6/export.sh
idf.py build          # from project root
idf.py -p PORT flash monitor
```

Notes:
- sdkconfig uses `CONFIG_PARTITION_TABLE_CUSTOM=y` + `partitions.csv` (factory app 3 MB). Binary needs ~1.05 MB, so do not revert to the default single-app table (1 MB factory overflows).
- CPU freq is 80 MHz on purpose (battery; wifi minimum).

## Files

- `main/constants.h` — ALL configuration. WiFi creds, API URL, retry policy (5 tries / 30 s delay / 10 min fail-sleep), sleep policy (1 h max sleep, wake 2 min pre-event, 10 s keep-alive blocks), buzzer (GPIO0 +, GPIO3 −, 2.3 kHz, 10 min). Everything tunable lives here.
- `main/main.c` — entire logic, single file with comment-header sections: `wifi`, `http`, `buzzer`, `nvs/sleep`, `main`. No extra components (esp_wifi, esp_http_client, esp_driver_ledc, nvs_flash — all built-in).
- `partitions.csv` — custom table, factory 3 MB.

## Runtime flow (app_main)

1. NVS init.
2. Check persisted remaining-time countdown (`waker`/`evt_rem` in NVS) — keep-alive wake path: subtract one 10 s block **plus the awake overhead since boot** (`esp_timer_get_time()`); if still > 0, save and deep sleep another block (no wifi); if due/passed, clear key, ring, reboot. Countdown (not absolute time) because `esp_timer` restarts on every wake.
3. Otherwise fresh boot: wifi STA connect (retries from constants.h, `vTaskDelay` between, no sleep) → HTTP GET `API_URL`, body validated as a bare number (`strtol` + full-length check) → seconds to next event → wifi fully torn down (`stop`/`deinit`/netif destroy).
4. Reflash window: on real boot/reboot only (`ESP_SLEEP_WAKEUP_UNDEFINED`), 2 min idle right here — after the fetch, before any sleep — **skipped if the event is less than 2 min away** (punctuality wins). Deep sleep timer wakes skip it. Called explicitly once per boot from `app_main` (fresh boot and fail path), **never from `sleep_for()`**: it used to be called there, which defeated the near-event skip and made the alarm ~2 min late.
5. Sleep decision (event time anchored to `boot_us` at boot, so the elapsed reflash window is naturally included):
   - secs > 3600 → deep sleep 1 h (reboot loop).
   - secs > 120 → deep sleep until 2 min before event.
   - secs ≤ 120 (or already passed) → persist remaining time, deep sleep in 10 s blocks until due (radio off between blocks), then ring.
6. Ring: LEDC square wave, 50% duty (max amplitude). **Bipolar drive**: buzzer pins are LEDC CH0 (`BUZZER_GPIO` 0) + CH1 (`BUZZER_GND_GPIO` 3) with `flags.output_invert = 1` — pins swing +/− in anti-phase, 2× voltage across buzzer, polarity irrelevant. Light-sleep requirements on C6: timer clock `LEDC_USE_RC_FAST_CLK` (~17.5 MHz, sleep-compatible; default AUTO/PLL stops), channel `sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE` (C6 default `NO_ALIVE_NO_PD` = PWM stops in light sleep — was the "one click then silence" bug), and `gpio_sleep_sel_dis()` on both pads.
7. Beep pattern: intermittent 1 s on / 1 s off (`BEEP_ON_S`/`BEEP_OFF_S`), classic alarm pattern; whole 10-min ring stays in light sleep (`beep_set()` toggles `BEEP_DUTY`/0 on both channels). After ring: `ring_and_restart()` clears the NVS key, `ledc_stop(idle 0)` both channels, then `esp_restart()` (real reboot → reflash window again).

All fetch failures (wifi/HTTP retries exhausted) → `wifi_stop()` (radio off), reflash window on real boots, then deep sleep `RETRY_FAIL_SLEEP_S` (10 min).

## Gotchas / decisions made

- NVS is deliberately kept (user asked about disabling it): it stores wifi PHY calib — disabling it recalibrates RF every boot and costs more power than it saves.
- End server `http://<server-ip>:28284/next` (see `API_URL`) has been unreachable when tested (connection refused). **While the server is down the boot looks like: fetch retries (~2.5 min of `http attempt x/5` warnings) → `wifi_stop()` → reflash window 120 s → deep sleep 600 s → reboot.** Not a code regression — "window with no wifi retrieval" = HTTP failing. Fail path logs `fetch failed: sleeping 600 s before retry`; fresh boot logs `fresh boot: fetching next event`. Radio is now off during the 120 s window.
- API contract: plain GET, body must be a bare number, never JSON. `parse_seconds()` (`strtol` + `errno` + `INT_MAX` + full-length `endptr` check, trailing whitespace OK) rejects JSON, trailing junk, negatives and overflow → retried (previously `atoi` returned 0 → instant ring).
- Every call's return is handled: hardware/init/config faults → `ESP_ERROR_CHECK` or log + `abort()`; transient network teardown faults (`esp_wifi_disconnect`, `esp_http_client_close`/`cleanup`) → `warn_if_error()` log only, no abort (avoids reboot loops); `esp_wifi_connect` error → log + retry; `esp_http_client_fetch_headers < 0` → failed attempt. Event-group setters return prior bits (not status), explicitly `(void)`.
- Keep-alive state in NVS is a remaining-time countdown; stale key after a crash mid-ring → device rings once on next boot, then self-clears.
- Event time is measured from boot start (`boot_us = esp_timer_get_time()`), so wifi connect time counts toward it; drift is a couple seconds.
- GPIO0 is an ESP32-C6 strapping pin — fine at runtime, only matters if buzzer asserts it during boot-mode selection.
- Passive buzzer volume peaks at its mechanical resonance: tune `BUZZER_FREQ_HZ` to the actual buzzer.
- `printf`/`ESP_LOG` on UART stays enabled for debugging; remove/limit for final battery build if desired.

## Conventions

- Every new config constant goes in `constants.h` with a comment, not hardcoded in main.c.
- Retry policy constants are shared by wifi and HTTP on purpose.
- Keep single-file `main.c`. It is past ~300 lines; structured with section headers rather than split.
