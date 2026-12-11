/* Wake-up alarm: fetch "seconds until next event" over wifi, then spend as
   much of that time as possible in deep sleep before ringing the buzzer.
   Every deep-sleep wake is a reboot; the keep-alive countdown in NVS is the
   only state that survives it. Flow and hardware notes: AGENTS.md. */

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_http_client.h"
#include "nvs_flash.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "constants.h"

static const char *TAG = "waker";

#define US_PER_S            1000000LL
#define SEC_TO_US(s)        ((int64_t)(s) * US_PER_S)
#define WIFI_CONNECTED_BIT  BIT0
#define NVS_NAMESPACE       "waker"
#define NVS_KEY_REMAIN      "evt_rem"
#define BEEP_DUTY           512     /* 50% of 10-bit resolution */

/* Retry policy from constants.h: a plain task delay between attempts, so the
   radio stays on and no state has to be rebuilt. */
static void retry_pause(int attempt)
{
    if (attempt < RETRY_MAX)
        vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_S * 1000));
}

/* Network teardown can fail on a dropped link: log it, do not abort the boot. */
static void warn_if_error(const char *what, esp_err_t err)
{
    if (err != ESP_OK)
        ESP_LOGW(TAG, "%s: %s", what, esp_err_to_name(err));
}

/* ----------------------------------------------------------------- wifi --- */

static EventGroupHandle_t s_wifi_events;
static esp_netif_t *s_netif;

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        (void)xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT); /* returns prior bits */
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        (void)xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static void wifi_start(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_netif = esp_netif_create_default_wifi_sta();
    if (!s_netif) {
        ESP_LOGE(TAG, "failed to create wifi netif");
        abort();
    }

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    s_wifi_events = xEventGroupCreate();
    if (!s_wifi_events) {
        ESP_LOGE(TAG, "failed to create wifi event group");
        abort();
    }
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &on_wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &on_wifi_event, NULL));

    wifi_config_t wifi_cfg = { 0 };
    /* strlcpy returns the source length; >= destination size means truncation. */
    if (strlcpy((char *)wifi_cfg.sta.ssid, WIFI_SSID, sizeof(wifi_cfg.sta.ssid)) >= sizeof(wifi_cfg.sta.ssid) ||
        strlcpy((char *)wifi_cfg.sta.password, WIFI_PASS, sizeof(wifi_cfg.sta.password)) >= sizeof(wifi_cfg.sta.password)) {
        ESP_LOGE(TAG, "wifi SSID or password too long");
        abort();
    }
    wifi_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
}

static void wifi_stop(void)
{
    warn_if_error("wifi disconnect", esp_wifi_disconnect());
    ESP_ERROR_CHECK(esp_wifi_stop());
    ESP_ERROR_CHECK(esp_wifi_deinit());
    esp_netif_destroy(s_netif);
    vEventGroupDelete(s_wifi_events);
    ESP_ERROR_CHECK(esp_event_loop_delete_default());
}

static bool wifi_connect(void)
{
    for (int attempt = 1; attempt <= RETRY_MAX; attempt++) {
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "wifi attempt %d/%d: connect failed (%s)",
                     attempt, RETRY_MAX, esp_err_to_name(err));
            retry_pause(attempt);
            continue;
        }
        EventBits_t bits = xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT,
                                               pdFALSE, pdFALSE,
                                               pdMS_TO_TICKS(WIFI_CONNECT_TIMEOUT_S * 1000));
        if (bits & WIFI_CONNECTED_BIT) {
            ESP_LOGI(TAG, "wifi connected (attempt %d)", attempt);
            return true;
        }
        ESP_LOGW(TAG, "wifi attempt %d/%d failed", attempt, RETRY_MAX);
        retry_pause(attempt);
    }
    return false;
}

/* ----------------------------------------------------------------- http --- */

/* API contract: the body is a bare decimal number, never JSON. Anything else is
   rejected so a malformed reply cannot be read as 0 and ring immediately. */
static bool parse_seconds(const char *buf, int len, int *out)
{
    char *end;
    errno = 0;
    long secs = strtol(buf, &end, 10);
    if (errno != 0 || end == buf || secs < 0 || secs > INT_MAX)
        return false;
    while (end < buf + len && isspace((unsigned char)*end))
        end++;
    if (end != buf + len)
        return false;
    *out = (int)secs;
    return true;
}

static bool http_get_number(int *out)
{
    esp_http_client_config_t cfg = {
        .url = API_URL,
        .timeout_ms = HTTP_TIMEOUT_MS,
    };

    for (int attempt = 1; attempt <= RETRY_MAX; attempt++) {
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        bool ok = false;

        if (!client) {
            ESP_LOGW(TAG, "http attempt %d/%d: init failed", attempt, RETRY_MAX);
        } else {
            if (esp_http_client_open(client, 0) == ESP_OK) {
                int64_t content_len = esp_http_client_fetch_headers(client);
                int status = esp_http_client_get_status_code(client);
                char buf[32] = { 0 };
                int n = esp_http_client_read_response(client, buf, sizeof(buf) - 1);
                warn_if_error("http close", esp_http_client_close(client));

                if (content_len < 0) {
                    ESP_LOGW(TAG, "http attempt %d/%d: fetch headers failed", attempt, RETRY_MAX);
                } else if (status >= 200 && status < 300 && n > 0 && parse_seconds(buf, n, out)) {
                    ok = true;
                } else {
                    ESP_LOGW(TAG, "http attempt %d/%d: status %d, body %.*s",
                             attempt, RETRY_MAX, status, n > 0 ? n : 0, buf);
                }
            } else {
                ESP_LOGW(TAG, "http attempt %d/%d: open failed", attempt, RETRY_MAX);
            }
            warn_if_error("http cleanup", esp_http_client_cleanup(client));
        }

        if (ok) return true;
        retry_pause(attempt);
    }
    return false;
}

/* --------------------------------------------------------------- buzzer --- */

/* Both buzzer pins are LEDC channels, CH1 inverted: each pin swings between +
   and - in anti-phase, doubling the voltage across the buzzer. */
static void beep_set(bool on)
{
    uint32_t duty = on ? BEEP_DUTY : 0;
    ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty));
    ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0));
    ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, duty));
    ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1));
}

static void buzzer_start(void)
{
    /* 50% duty square wave for max volume. RC_FAST clock + KEEP_ALIVE keep PWM
       running through light sleep (C6 default sleep mode stops LEDC output). */
    ledc_timer_config_t timer_cfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .timer_num = LEDC_TIMER_0,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .freq_hz = BUZZER_FREQ_HZ,
        .clk_cfg = LEDC_USE_RC_FAST_CLK, /* ~17.5 MHz: sleep compatible, 4 kHz x 10-bit fits */
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer_cfg));

    ledc_channel_config_t channel_cfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .timer_sel = LEDC_TIMER_0,
        .duty = BEEP_DUTY,
        .hpoint = 0,
        .sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE,
    };
    channel_cfg.gpio_num = BUZZER_GPIO;
    channel_cfg.channel = LEDC_CHANNEL_0;
    ESP_ERROR_CHECK(ledc_channel_config(&channel_cfg));
    channel_cfg.gpio_num = BUZZER_GND_GPIO;
    channel_cfg.channel = LEDC_CHANNEL_1;
    channel_cfg.flags.output_invert = 1; /* anti-phase: - while the other pin is + */
    ESP_ERROR_CHECK(ledc_channel_config(&channel_cfg));

    /* keep pads under LEDC control during sleep */
    ESP_ERROR_CHECK(gpio_sleep_sel_dis(BUZZER_GPIO));
    ESP_ERROR_CHECK(gpio_sleep_sel_dis(BUZZER_GND_GPIO));
}

static void ring_buzzer(void)
{
    buzzer_start();

    /* Intermittent 1 s on / 1 s off: the pause pattern is what people wake to.
       Light sleep throughout, so the LEDC keep-alive settings above are needed. */
    int64_t deadline = esp_timer_get_time() + SEC_TO_US(RING_DURATION_S);
    while (esp_timer_get_time() < deadline) {
        beep_set(true);
        ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup(SEC_TO_US(BEEP_ON_S)));
        ESP_ERROR_CHECK(esp_light_sleep_start());
        beep_set(false);
        ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup(SEC_TO_US(BEEP_OFF_S)));
        ESP_ERROR_CHECK(esp_light_sleep_start());
    }

    ESP_ERROR_CHECK(ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0));
    ESP_ERROR_CHECK(ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 0));
}

/* ------------------------------------------------------------- nvs/sleep --- */

/* Keep-alive state is a remaining-time countdown: esp_timer restarts on every
   wake, so an absolute event time would be stale. */
static bool load_remaining_us(int64_t *out)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
        return false;
    esp_err_t err = nvs_get_i64(handle, NVS_KEY_REMAIN, out);
    nvs_close(handle);
    return err == ESP_OK;
}

static void save_remaining_us(int64_t value)
{
    nvs_handle_t handle;
    ESP_ERROR_CHECK(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle));
    ESP_ERROR_CHECK(nvs_set_i64(handle, NVS_KEY_REMAIN, value));
    ESP_ERROR_CHECK(nvs_commit(handle));
    nvs_close(handle);
}

static void clear_remaining_us(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        ESP_ERROR_CHECK(nvs_erase_key(handle, NVS_KEY_REMAIN));
        ESP_ERROR_CHECK(nvs_commit(handle));
        nvs_close(handle);
    }
}

/* Real boot/reboot only (power-on, reset, reflash reset): idle before the first
   deep sleep so USB reflashing is possible. Called once per boot, and only when
   the event leaves room for it. */
static void reflash_window(void)
{
    if (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_UNDEFINED)
        return;
    ESP_LOGI(TAG, "reflash window: %d s", REFLASH_WINDOW_S);
    vTaskDelay(pdMS_TO_TICKS(REFLASH_WINDOW_S * 1000));
}

static void sleep_for(int64_t delay_us)
{
    ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup((uint64_t)delay_us));
    esp_deep_sleep_start(); /* never returns: reboots on wake */
}

static void ring_and_restart(void)
{
    clear_remaining_us();
    ring_buzzer();
    esp_restart(); /* real reboot, so the reflash window opens again next boot */
}

/* ------------------------------------------------------------------ main --- */

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* Keep-alive wake: countdown was persisted, no wifi needed. esp_timer
       starts at boot, so its current value is the awake overhead since wake. */
    int64_t remaining_us = 0;
    if (load_remaining_us(&remaining_us)) {
        remaining_us -= SEC_TO_US(KEEPALIVE_POLL_S) + esp_timer_get_time();
        if (remaining_us > 0) {
            save_remaining_us(remaining_us);
            sleep_for(SEC_TO_US(KEEPALIVE_POLL_S));
        }
        ring_and_restart();
    }

    /* Fresh boot: fetch seconds-to-event, then tear wifi fully down. */
    int64_t boot_us = esp_timer_get_time();
    ESP_LOGI(TAG, "fresh boot: fetching next event");
    wifi_start();

    int secs = 0;
    if (!wifi_connect() || !http_get_number(&secs))
        goto fetch_failed;

    wifi_stop();
    ESP_LOGI(TAG, "next event in %d s", secs);

    /* Event time anchored at boot, so wifi connect and the reflash window are
       already included in the elapsed time. */
    int64_t event_us = boot_us + SEC_TO_US(secs);

    if (event_us - esp_timer_get_time() > SEC_TO_US(REFLASH_WINDOW_S))
        reflash_window(); /* skip when the event is too close: punctuality wins */

    if (secs > SLEEP_MAX_S)
        sleep_for(SEC_TO_US(SLEEP_MAX_S));

    if (secs > PRE_EVENT_WAKE_S) {
        int64_t pre_us = event_us - SEC_TO_US(PRE_EVENT_WAKE_S) - esp_timer_get_time();
        if (pre_us > 0)
            sleep_for(pre_us);
    }

    /* Event is within the keep-alive window (or already passed): deep sleep in
       short blocks with the radio off, then ring. */
    int64_t until_event_us = event_us - esp_timer_get_time();
    if (until_event_us > 0) {
        save_remaining_us(until_event_us);
        sleep_for(SEC_TO_US(KEEPALIVE_POLL_S));
    }
    ring_and_restart();

fetch_failed:
    ESP_LOGW(TAG, "fetch failed: sleeping %d s before retry", RETRY_FAIL_SLEEP_S);
    wifi_stop();
    reflash_window();
    sleep_for(SEC_TO_US(RETRY_FAIL_SLEEP_S));
}
