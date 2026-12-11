#pragma once

/* --- WiFi --- */
#define WIFI_SSID           "YOUR_WIFI_SSID"
#define WIFI_PASS           "YOUR_WIFI_PASSWORD"
#define WIFI_CONNECT_TIMEOUT_S 15   /* per-attempt wait for DHCP */

/* --- API --- */
#define API_URL             "http://<server-ip>:28284/next"
#define HTTP_TIMEOUT_MS     10000

/* --- Retries (wifi and http share this policy) --- */
#define RETRY_MAX           5
#define RETRY_DELAY_S       30      /* pause between retries, no sleep */
#define RETRY_FAIL_SLEEP_S  600     /* deep sleep after all retries fail */

/* --- Sleep policy --- */
#define SLEEP_MAX_S         3600    /* event further than this: sleep this long */
#define PRE_EVENT_WAKE_S    120     /* sleep until 2 min before event */
#define KEEPALIVE_POLL_S    10      /* keep-alive check block (deep sleep between checks) */
/* keep-alive window: deep sleep in blocks; wake overhead makes ring ~1 s late max */

/* --- Boot window --- */
#define REFLASH_WINDOW_S    120     /* idle after real boot/reboot, just before sleeping, for reflashing.
                                       Deep sleep timer wakes skip it; elapsed time is subtracted from
                                       the wait so the ring stays punctual. */

/* --- Buzzer --- */
#define BUZZER_GPIO         0       /* buzzer pin A (drives + and - in anti-phase) */
#define BUZZER_GND_GPIO     3       /* buzzer pin B (drives + and - in anti-phase) */
#define BUZZER_FREQ_HZ      4000    /* passive buzzer is loudest at resonance; tune here */
#define BEEP_ON_S           1       /* intermittent alarm: beep length */
#define BEEP_OFF_S          1       /* intermittent alarm: pause length */
#define RING_DURATION_S     600     /* 10 minutes */
