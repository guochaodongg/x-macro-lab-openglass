#include "net_clock.h"

#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#if CONFIG_APP_WEATHER_SOURCE_CN
/* China Weather via a free CDN mirror: plain HTTP, no API key, reachable in CN */
#define WEATHER_URL "http://t.weather.itboy.net/api/weather/city/" CONFIG_APP_WEATHER_CITY_ID
#else
/* Open-Meteo: HTTPS, no key, but frequently unreachable from mainland China */
#define WEATHER_URL "https://api.open-meteo.com/v1/forecast"          \
                    "?latitude=" CONFIG_APP_LATITUDE                   \
                    "&longitude=" CONFIG_APP_LONGITUDE                 \
                    "&current=temperature_2m,relative_humidity_2m,weather_code" \
                    "&timezone=UTC"
#endif

#define WEATHER_RETRY_MS    (30 * 1000)
#define WEATHER_BODY_SIZE   4096
#define WEATHER_TASK_STACK  8192

/* The NTP server list must fit into CONFIG_LWIP_SNTP_MAX_SERVERS. */
#if CONFIG_LWIP_SNTP_MAX_SERVERS >= 3
#define SNTP_SERVER_COUNT   3
#define SNTP_SERVER_LIST    ESP_SNTP_SERVER_LIST("ntp.aliyun.com", "cn.pool.ntp.org", "pool.ntp.org")
#elif CONFIG_LWIP_SNTP_MAX_SERVERS == 2
#define SNTP_SERVER_COUNT   2
#define SNTP_SERVER_LIST    ESP_SNTP_SERVER_LIST("ntp.aliyun.com", "cn.pool.ntp.org")
#else
#define SNTP_SERVER_COUNT   1
#define SNTP_SERVER_LIST    ESP_SNTP_SERVER_LIST("ntp.aliyun.com")
#endif

static const char *TAG = "net_clock";

static net_clock_status_t s_status;
static SemaphoreHandle_t s_status_lock = NULL;
static bool s_wifi_started = false;
static bool s_sntp_started = false;

/* ------------------------------------------------------------------ status */

static net_clock_status_t *status_begin(void)
{
    if (s_status_lock != NULL) {
        xSemaphoreTake(s_status_lock, portMAX_DELAY);
    }
    return &s_status;
}

static void status_end(net_clock_status_t *status)
{
    status->revision++;
    if (s_status_lock != NULL) {
        xSemaphoreGive(s_status_lock);
    }
}

void net_clock_get_status(net_clock_status_t *out)
{
    if (out == NULL) {
        return;
    }
    if (s_status_lock != NULL) {
        xSemaphoreTake(s_status_lock, portMAX_DELAY);
    }
    *out = s_status;
    if (s_status_lock != NULL) {
        xSemaphoreGive(s_status_lock);
    }
}

bool net_clock_time_is_set(void)
{
    /* 2024-01-01, anything earlier means the RTC has never been seeded. */
    return time(NULL) > 1704067200;
}

/* -------------------------------------------------------------------- time */

static void log_local_time(const char *why);

static void apply_timezone(void)
{
    setenv("TZ", CONFIG_APP_TZ, 1);
    tzset();
    ESP_LOGI(TAG, "timezone \"%s\", screen label \"%s\"", CONFIG_APP_TZ, CONFIG_APP_TZ_LABEL);
}

static void log_local_time(const char *why)
{
    time_t now = time(NULL);
    struct tm local = {0};
    localtime_r(&now, &local);
    ESP_LOGI(TAG, "%s: local time %04d-%02d-%02d %02d:%02d:%02d", why,
             local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
             local.tm_hour, local.tm_min, local.tm_sec);
}

/*
 * Without a network the RTC would read 1970, which looks broken. Seed it with
 * the compile timestamp so the display is at least plausible until SNTP lands.
 */
static void seed_time_from_build(void)
{
    static const char *months = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char month_name[8] = {0};
    int day = 0, year = 0, hour = 0, minute = 0, second = 0;

    if (sscanf(__DATE__, "%3s %d %d", month_name, &day, &year) != 3) {
        return;
    }
    if (sscanf(__TIME__, "%d:%d:%d", &hour, &minute, &second) != 3) {
        return;
    }
    const char *month = strstr(months, month_name);
    if (month == NULL) {
        return;
    }

    struct tm build_tm = {
        .tm_year = year - 1900,
        .tm_mon = (int)((month - months) / 3),
        .tm_mday = day,
        .tm_hour = hour,
        .tm_min = minute,
        .tm_sec = second,
        .tm_isdst = -1,
    };
    time_t build_time = mktime(&build_tm);
    if (build_time <= 0) {
        return;
    }
    if (time(NULL) >= build_time) {
        return;
    }

    struct timeval tv = { .tv_sec = build_time, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "RTC seeded from build time, waiting for SNTP");
}

static void sntp_sync_cb(struct timeval *tv)
{
    net_clock_status_t *status = status_begin();
    status->time_synced = true;
    status_end(status);

    struct tm local = {0};
    time_t now = tv->tv_sec;
    localtime_r(&now, &local);
    ESP_LOGI(TAG, "SNTP synced: %04d-%02d-%02d %02d:%02d:%02d (TZ %s)",
             local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
             local.tm_hour, local.tm_min, local.tm_sec, CONFIG_APP_TZ);
}

static void sntp_start(void)
{
    if (s_sntp_started) {
        return;
    }
    s_sntp_started = true;

    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(SNTP_SERVER_COUNT,
                                                                     SNTP_SERVER_LIST);
    config.sync_cb = sntp_sync_cb;

    esp_err_t err = esp_netif_sntp_init(&config);
    if (err != ESP_OK) {
        s_sntp_started = false;
        ESP_LOGE(TAG, "esp_netif_sntp_init failed: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "SNTP started");
}

/* ------------------------------------------------------------------- WiFi */

static const char *disconnect_reason(int reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return "wrong password / handshake failed";
    case WIFI_REASON_NO_AP_FOUND:
        return "AP not found - wrong SSID, 5 GHz only, or out of range";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_CONNECTION_FAIL:
        return "AP rejected the association (auth mode?)";
    case WIFI_REASON_BEACON_TIMEOUT:
        return "beacon lost - power supply or range problem";
    default:
        return "see esp_wifi_types.h";
    }
}

/* Lists the 2.4 GHz networks around us and checks whether the configured SSID
 * is visible at all - the fastest way to rule out a 5 GHz-only SSID. */
static void wifi_scan_report(void)
{
    wifi_scan_config_t scan_config = { .show_hidden = true };
    esp_err_t err = esp_wifi_scan_start(&scan_config, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(err));
        return;
    }

    uint16_t count = 0;
    esp_wifi_scan_get_ap_num(&count);
    if (count == 0) {
        ESP_LOGW(TAG, "scan: no AP visible at all (antenna / 2.4 GHz disabled?)");
        return;
    }
    if (count > 12) {
        count = 12;
    }

    wifi_ap_record_t *records = calloc(count, sizeof(wifi_ap_record_t));
    if (records == NULL) {
        return;
    }
    if (esp_wifi_scan_get_ap_records(&count, records) != ESP_OK) {
        free(records);
        return;
    }

    bool target_seen = false;
    ESP_LOGW(TAG, "%u nearby APs (2.4 GHz only):", count);
    for (int i = 0; i < count; i++) {
        bool is_target = strcmp((const char *)records[i].ssid, CONFIG_APP_WIFI_SSID) == 0;
        target_seen = target_seen || is_target;
        ESP_LOGW(TAG, "  %-24s ch%02d %4d dBm auth=%d%s", (const char *)records[i].ssid,
                 records[i].primary, records[i].rssi, records[i].authmode,
                 is_target ? "  <== target" : "");
    }
    free(records);

    if (!target_seen) {
        ESP_LOGE(TAG, "configured SSID \"%s\" is NOT in the scan list: 5 GHz only, "
                      "hidden, or misspelled", CONFIG_APP_WIFI_SSID);
    } else {
        ESP_LOGI(TAG, "configured SSID \"%s\" is visible, association should work",
                 CONFIG_APP_WIFI_SSID);
    }
    ESP_LOGI(TAG, "hint: SSID must be 2.4 GHz, WPA2-PSK/WPA3 mixed, and free of typos");
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        const wifi_event_sta_connected_t *event = (const wifi_event_sta_connected_t *)data;
        net_clock_status_t *status = status_begin();
        status->wifi_linked = true;
        status_end(status);
        ESP_LOGI(TAG, "associated with \"%.*s\", channel %d, waiting for DHCP",
                 event->ssid_len, (const char *)event->ssid, event->channel);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = (const wifi_event_sta_disconnected_t *)data;
        net_clock_status_t *status = status_begin();
        status->wifi_connected = false;
        status->wifi_linked = false;
        status->ip[0] = '\0';
        status_end(status);

        ESP_LOGW(TAG, "disconnected, reason %d: %s", event->reason,
                 disconnect_reason(event->reason));
        esp_wifi_connect();
    }
}

static void ip_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base != IP_EVENT || id != IP_EVENT_STA_GOT_IP) {
        return;
    }

    const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)data;
    char ip[16] = {0};
    esp_ip4addr_ntoa(&event->ip_info.ip, ip, sizeof(ip));

    net_clock_status_t *status = status_begin();
    status->wifi_connected = true;
    memcpy(status->ip, ip, sizeof(status->ip));
    status_end(status);

    ESP_LOGI(TAG, "got IP %s", ip);
    sntp_start();
}

static void wifi_start(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(esp_netif_init());
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                       &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                       &ip_event_handler, NULL, NULL));

    wifi_config_t wifi_config = {0};
    strncpy((char *)wifi_config.sta.ssid, CONFIG_APP_WIFI_SSID, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, CONFIG_APP_WIFI_PASSWORD, sizeof(wifi_config.sta.password) - 1);
    wifi_config.sta.threshold.authmode = (CONFIG_APP_WIFI_PASSWORD[0] == '\0')
                                             ? WIFI_AUTH_OPEN
                                             : WIFI_AUTH_WPA_PSK;
    /* Phone hotspots usually run WPA2/WPA3 mixed mode with PMF enabled */
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;

    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    /* modem sleep makes phone hotspots drop the client after a while */
    esp_wifi_set_ps(WIFI_PS_NONE);

    s_wifi_started = true;
    /* Log the exact strings: a trailing space or a typo here is invisible on screen */
    ESP_LOGI(TAG, "connecting to SSID \"%s\" (%u bytes), password %u bytes",
             CONFIG_APP_WIFI_SSID, (unsigned)strlen(CONFIG_APP_WIFI_SSID),
             (unsigned)strlen(CONFIG_APP_WIFI_PASSWORD));
}

/* ---------------------------------------------------------------- weather */

static bool json_string(const char *json, const char *key, char *out, size_t out_size)
{
    char pattern[48];
    snprintf(pattern, sizeof(pattern), "\"%s\":\"", key);

    const char *value = strstr(json, pattern);
    if (value == NULL) {
        return false;
    }
    value += strlen(pattern);

    const char *end = strchr(value, '"');
    if (end == NULL) {
        return false;
    }

    size_t length = (size_t)(end - value);
    if (length >= out_size) {
        length = out_size - 1;
    }
    memcpy(out, value, length);
    out[length] = '\0';
    return true;
}

#if !CONFIG_APP_WEATHER_SOURCE_CN
static bool json_number(const char *json, const char *key, double *out)
{
    char pattern[48];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);

    const char *value = strstr(json, pattern);
    if (value == NULL) {
        return false;
    }
    value += strlen(pattern);

    char *end = NULL;
    double parsed = strtod(value, &end);
    if (end == value) {
        return false;
    }
    *out = parsed;
    return true;
}

/* WMO weather interpretation code -> Chinese label */
static const char *wmo_text(int code)
{
    if (code == 0 || code == 1) {
        return "晴";
    }
    if (code == 2) {
        return "多云";
    }
    if (code == 3) {
        return "阴";
    }
    if (code == 45 || code == 48) {
        return "雾";
    }
    if (code == 51 || code == 53 || code == 55) {
        return "毛毛雨";
    }
    if (code == 56 || code == 57 || code == 66 || code == 67) {
        return "冻雨";
    }
    if (code == 61) {
        return "小雨";
    }
    if (code == 63) {
        return "中雨";
    }
    if (code == 65) {
        return "大雨";
    }
    if (code == 71 || code == 77) {
        return "小雪";
    }
    if (code == 73) {
        return "中雪";
    }
    if (code == 75) {
        return "大雪";
    }
    if (code == 80 || code == 81) {
        return "阵雨";
    }
    if (code == 82) {
        return "强阵雨";
    }
    if (code == 85) {
        return "阵雪";
    }
    if (code == 86) {
        return "强阵雪";
    }
    if (code == 95 || code == 96 || code == 99) {
        return "雷雨";
    }
    return "--";
}
#endif /* !CONFIG_APP_WEATHER_SOURCE_CN */

static esp_err_t http_get(const char *url, char *body, size_t body_size)
{
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 12000,
#if !CONFIG_APP_WEATHER_SOURCE_CN
        .crt_bundle_attach = esp_crt_bundle_attach,
#endif
        .user_agent = "xiao-esp32s3-clock/1.0",
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "http open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGW(TAG, "http status %d", status);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    int length = 0;
    while (length < (int)body_size - 1) {
        int read = esp_http_client_read(client, body + length, (int)body_size - 1 - length);
        if (read <= 0) {
            break;
        }
        length += read;
    }
    body[length] = '\0';

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    return length > 0 ? ESP_OK : ESP_FAIL;
}

static void weather_publish(float temperature, int humidity, const char *text, const char *updated)
{
    net_clock_status_t *status = status_begin();
    status->temperature_c = temperature;
    status->humidity = humidity;
    snprintf(status->weather_text, sizeof(status->weather_text), "%s",
             (text != NULL && text[0] != '\0') ? text : "--");
    snprintf(status->weather_update, sizeof(status->weather_update), "%s",
             updated != NULL ? updated : "");
    status->weather_valid = true;
    status->weather_updated = (uint32_t)time(NULL);
    status_end(status);
}

static esp_err_t weather_fetch(void)
{
    static char body[WEATHER_BODY_SIZE];

    esp_err_t err = http_get(WEATHER_URL, body, sizeof(body));
    if (err != ESP_OK) {
        return err;
    }

#if CONFIG_APP_WEATHER_SOURCE_CN
    char wendu[12] = {0}, shidu[12] = {0}, type[32] = {0}, updated[12] = {0};
    if (!json_string(body, "wendu", wendu, sizeof(wendu)) ||
        !json_string(body, "shidu", shidu, sizeof(shidu))) {
        ESP_LOGW(TAG, "unexpected weather payload (wendu/shidu missing)");
        return ESP_FAIL;
    }
    /* "type" first appears in forecast[0], updateTime in cityInfo */
    json_string(body, "type", type, sizeof(type));
    json_string(body, "updateTime", updated, sizeof(updated));

    float temperature = strtof(wendu, NULL);
    int humidity = atoi(shidu); /* "82%" */
    weather_publish(temperature, humidity, type, updated);
    ESP_LOGI(TAG, "weather %.1f C, %d %%, \"%s\", provider update %s",
             temperature, humidity, type, updated[0] ? updated : "?");
#else
    /* Only look inside the "current" object: "current_units" carries strings. */
    const char *current = strstr(body, "\"current\":");
    if (current == NULL) {
        ESP_LOGW(TAG, "unexpected weather payload");
        return ESP_FAIL;
    }

    double temperature = 0, humidity = 0, code = 0;
    if (!json_number(current, "temperature_2m", &temperature) ||
        !json_number(current, "relative_humidity_2m", &humidity) ||
        !json_number(current, "weather_code", &code)) {
        ESP_LOGW(TAG, "weather payload missing fields");
        return ESP_FAIL;
    }

    char updated[12] = {0};
    time_t now = time(NULL);
    struct tm local = {0};
    localtime_r(&now, &local);
    snprintf(updated, sizeof(updated), "%02d:%02d", local.tm_hour, local.tm_min);

    weather_publish((float)temperature, (int)(humidity + 0.5), wmo_text((int)(code + 0.5)), updated);
    ESP_LOGI(TAG, "weather %.1f C, %d %%, code %d", temperature, humidity, (int)code);
#endif

    return ESP_OK;
}

static void sntp_restart(void)
{
    if (!s_sntp_started) {
        return;
    }
    esp_netif_sntp_deinit();
    s_sntp_started = false;
    sntp_start();
}

static void weather_task(void *arg)
{
    uint32_t last_sntp_retry = 0;
    bool scan_done = false;

    for (;;) {
        net_clock_status_t *status = status_begin();
        bool online = status->wifi_connected;
        bool linked = status->wifi_linked;
        bool synced = status->time_synced;
        status_end(status);

        if (!online) {
            uint32_t uptime_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
            if (!scan_done && !linked && uptime_ms > 15000) {
                scan_done = true;
                ESP_LOGW(TAG, "still not associated after 15 s, scanning for the AP");
                wifi_scan_report();
            }
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        /* A silent SNTP failure would leave the clock on the build timestamp,
         * so kick the client again if nothing arrived within two minutes. */
        if (!synced) {
            uint32_t uptime_ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
            if (last_sntp_retry == 0 || uptime_ms - last_sntp_retry > 120000) {
                last_sntp_retry = uptime_ms;
                ESP_LOGW(TAG, "no NTP reply yet, restarting SNTP client");
                sntp_restart();
            }
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        esp_err_t err = weather_fetch();
        uint32_t delay_ms = (err == ESP_OK)
                                ? (uint32_t)CONFIG_APP_WEATHER_PERIOD_MIN * 60 * 1000
                                : WEATHER_RETRY_MS;
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

/* ------------------------------------------------------------------- init */

void net_clock_start(void)
{
    if (s_status_lock == NULL) {
        s_status_lock = xSemaphoreCreateMutex();
    }

    apply_timezone();
    seed_time_from_build();
    log_local_time("boot");

    if (CONFIG_APP_WIFI_SSID[0] == '\0') {
        ESP_LOGW(TAG, "CONFIG_APP_WIFI_SSID is empty - clock runs offline, no weather");
        return;
    }

    xTaskCreate(weather_task, "weather", WEATHER_TASK_STACK, NULL, 4, NULL);
    wifi_start();
}

void net_clock_stop(void)
{
    if (s_wifi_started) {
        esp_wifi_stop();
        s_wifi_started = false;
    }
}
