#ifndef NET_CLOCK_H
#define NET_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool wifi_connected;   /* association + DHCP done, IP available */
    bool wifi_linked;      /* associated with the AP, DHCP still running */
    bool time_synced;      /* SNTP has delivered at least one answer */
    bool weather_valid;    /* the weather fields below are usable */
    float temperature_c;
    int humidity;
    char weather_text[32];   /* UTF-8 description, e.g. "霾" / "多云" */
    char weather_update[12]; /* provider update time, e.g. "20:22" */
    uint32_t weather_updated; /* unix time of the last successful fetch, 0 = never */
    char ip[16];
    uint32_t revision;       /* bumped whenever any field changes */
} net_clock_status_t;

/*
 * Starts the local clock (timezone, RTC seed) and, when a SSID is configured,
 * the WiFi / SNTP / weather pipeline. Returns immediately, all work happens in
 * background tasks.
 */
void net_clock_start(void);

void net_clock_get_status(net_clock_status_t *out);

/* Stops WiFi (used right before deep sleep). */
void net_clock_stop(void);

/* True once the system clock is later than 2024-01-01. */
bool net_clock_time_is_set(void);

#ifdef __cplusplus
}
#endif

#endif
