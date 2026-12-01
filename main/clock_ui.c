#include "clock_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "sdkconfig.h"

#include "font_data.h"
#include "lcd_st7789.h"
#include "net_clock.h"

/* RGB565 palette. Pure black background gives the best legibility on the
 * 1.69" panel, the greys are kept bright enough to stay readable. */
#define COLOR_BG        0x0000
#define COLOR_TEXT      0xFFFF
#define COLOR_DIM       0xBDF7
#define COLOR_ACCENT    0x5DBF
#define COLOR_WARM      0xFD20
#define COLOR_RULE      0x39E7

#define DATE_TOP        30
#define TIME_TOP        60
#define TZ_TOP          104
#define RULE_Y          132
#define WEATHER_TOP     146
#define HUM_TOP         182
#define WIFI_TOP        214

/* the latin cell is shorter than the ideograph cell, align their bottoms */
#define ASCII_BASELINE_SHIFT (FONT_CJK_H - FONT_ASCII_H)

static const char *TAG = "clock_ui";

/* Glyph order of font_data.h charsets (UTF-8 bytes make strchr unreliable). */
static const uint32_t kBigChars[] = {
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', ':'
};
static const uint32_t kMidChars[] = {
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '.', '-', 0x00B0, 'C'
};

static const char *const kWeekday[7] = {
    "日", "一", "二", "三", "四", "五", "六"
};

/* ------------------------------------------------------------------- text */

static uint32_t utf8_next(const char **text)
{
    const unsigned char *s = (const unsigned char *)*text;
    uint32_t codepoint;
    int extra;

    if (s[0] < 0x80) {
        codepoint = s[0];
        extra = 0;
    } else if ((s[0] & 0xE0) == 0xC0) {
        codepoint = s[0] & 0x1F;
        extra = 1;
    } else if ((s[0] & 0xF0) == 0xE0) {
        codepoint = s[0] & 0x0F;
        extra = 2;
    } else if ((s[0] & 0xF8) == 0xF0) {
        codepoint = s[0] & 0x07;
        extra = 3;
    } else {
        *text += 1;
        return 0;
    }

    for (int i = 1; i <= extra; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            *text += 1;
            return 0;
        }
        codepoint = (codepoint << 6) | (s[i] & 0x3F);
    }
    *text += extra + 1;
    return codepoint;
}

static const uint8_t *cjk_bitmap(uint32_t codepoint)
{
    for (int i = 0; i < FONT_CJK_COUNT; i++) {
        if (font_cjk_table[i].codepoint == codepoint) {
            return font_cjk_table[i].bitmap;
        }
    }
    return NULL;
}

static int text_width(const char *text)
{
    int width = 0;
    const char *p = text;

    while (*p) {
        uint32_t codepoint = utf8_next(&p);
        if (codepoint == 0) {
            continue;
        }
        width += (codepoint >= 0x20 && codepoint <= 0x7E) ? FONT_ASCII_ADV : FONT_CJK_ADV;
    }
    return width;
}

static void draw_text(int x, int y, const char *text, uint16_t color)
{
    const char *p = text;

    while (*p) {
        uint32_t codepoint = utf8_next(&p);
        if (codepoint == 0) {
            continue;
        }
        if (codepoint >= 0x20 && codepoint <= 0x7E) {
            int index = (int)codepoint - FONT_ASCII_FIRST;
            lcd_st7789_draw_glyph(x, y + ASCII_BASELINE_SHIFT, FONT_ASCII_W, FONT_ASCII_H,
                                  FONT_ASCII_STRIDE, font_ascii_bitmap[index], color, COLOR_BG);
            x += FONT_ASCII_ADV;
        } else {
            const uint8_t *bitmap = cjk_bitmap(codepoint);
            if (bitmap != NULL) {
                lcd_st7789_draw_glyph(x, y, FONT_CJK_W, FONT_CJK_H, FONT_CJK_STRIDE,
                                      bitmap, color, COLOR_BG);
            }
            x += FONT_CJK_ADV;
        }
    }
}

static void draw_text_centered(int y, const char *text, uint16_t color)
{
    int x = (LCD_H_RES - text_width(text)) / 2;
    draw_text(x < 0 ? 0 : x, y, text, color);
}

static void draw_big_centered(int y, const char *text, uint16_t color)
{
    int count = (int)strlen(text);
    int x = (LCD_H_RES - count * FONT_BIG_ADV) / 2;
    if (x < 0) {
        x = 0;
    }

    for (int i = 0; i < count; i++) {
        int glyph = -1;
        for (size_t g = 0; g < sizeof(kBigChars) / sizeof(kBigChars[0]); g++) {
            if (kBigChars[g] == (uint32_t)text[i]) {
                glyph = (int)g;
                break;
            }
        }
        if (glyph >= 0) {
            lcd_st7789_draw_glyph(x, y, FONT_BIG_W, FONT_BIG_H, FONT_BIG_STRIDE,
                                  font_big_bitmap[glyph], color, COLOR_BG);
        }
        x += FONT_BIG_ADV;
    }
}

static int mid_width(const char *text)
{
    int count = 0;
    const char *p = text;
    while (*p) {
        if (utf8_next(&p) != 0) {
            count++;
        }
    }
    return count * FONT_MID_ADV;
}

static void draw_mid(int x, int y, const char *text, uint16_t color)
{
    const char *p = text;

    while (*p) {
        uint32_t codepoint = utf8_next(&p);
        int glyph = -1;
        for (size_t g = 0; g < sizeof(kMidChars) / sizeof(kMidChars[0]); g++) {
            if (kMidChars[g] == codepoint) {
                glyph = (int)g;
                break;
            }
        }
        if (glyph >= 0) {
            lcd_st7789_draw_glyph(x, y, FONT_MID_W, FONT_MID_H, FONT_MID_STRIDE,
                                  font_mid_bitmap[glyph], color, COLOR_BG);
        }
        x += FONT_MID_ADV;
    }
}

/* --------------------------------------------------------------- content */

/* Keeps long provider labels ("小到中雨", "强沙尘暴") inside the layout budget. */
static void truncate_utf8(const char *src, int max_chars, char *out, size_t out_size)
{
    const char *p = src;
    const char *end = src;
    int count = 0;

    while (*p != '\0' && count < max_chars) {
        if (utf8_next(&p) == 0) {
            break;
        }
        count++;
        end = p;
    }

    size_t length = (size_t)(end - src);
    if (length >= out_size) {
        length = out_size - 1;
    }
    memcpy(out, src, length);
    out[length] = '\0';
}

static void format_temperature(float celsius, char *out, size_t out_size)
{
    int tenths = (int)(celsius * 10.0f + (celsius >= 0.0f ? 0.5f : -0.5f));
    int whole = tenths / 10;
    int fraction = abs(tenths % 10);
    /* U+00B0 in UTF-8, split so the escape does not swallow the "C" */
    snprintf(out, out_size, "%d.%d\xC2\xB0" "C", whole, fraction);
}

/* ------------------------------------------------------------------- view */

void clock_ui_render(void)
{
    net_clock_status_t status;
    net_clock_get_status(&status);

    char line[64];
    time_t now_seconds = time(NULL);
    struct tm now = {0};
    bool time_ok = localtime_r(&now_seconds, &now) != NULL && net_clock_time_is_set();

    lcd_st7789_clear(COLOR_BG);

    /* date + weekday */
    if (time_ok) {
        snprintf(line, sizeof(line), "%04d-%02d-%02d 星期%s",
                 now.tm_year + 1900, now.tm_mon + 1, now.tm_mday,
                 kWeekday[now.tm_wday < 0 || now.tm_wday > 6 ? 0 : now.tm_wday]);
        draw_text_centered(DATE_TOP, line, COLOR_TEXT);
    } else {
        draw_text_centered(DATE_TOP, "TIME NOT SYNCED", COLOR_DIM);
    }

    /* HH:MM:SS */
    if (time_ok) {
        snprintf(line, sizeof(line), "%02d:%02d:%02d", now.tm_hour, now.tm_min, now.tm_sec);
    } else {
        snprintf(line, sizeof(line), "--:--:--");
    }
    draw_big_centered(TIME_TOP, line, COLOR_TEXT);

    /* timezone + time source (orange = still running on the internal RTC) */
    snprintf(line, sizeof(line), "%s %s", CONFIG_APP_TZ_LABEL,
             status.time_synced ? "NTP" : "RTC");
    draw_text_centered(TZ_TOP, line, status.time_synced ? COLOR_ACCENT : COLOR_WARM);

    lcd_st7789_draw_hline(40, RULE_Y, LCD_H_RES - 80, COLOR_RULE);

    /* weather description + temperature */
    if (status.weather_valid) {
        char description[24];
        truncate_utf8(status.weather_text, 4, description, sizeof(description));

        char temperature[16];
        format_temperature(status.temperature_c, temperature, sizeof(temperature));

        int desc_width = text_width(description);
        int temp_width = mid_width(temperature);
        int total = desc_width + 10 + temp_width;
        int x = (LCD_H_RES - total) / 2;
        if (x < 0) {
            x = 0;
        }
        draw_text(x, WEATHER_TOP + 1, description, COLOR_TEXT);
        draw_mid(x + desc_width + 10, WEATHER_TOP, temperature, COLOR_WARM);
    } else {
        draw_text_centered(WEATHER_TOP + 2, "WEATHER --", COLOR_DIM);
    }

    /* humidity + provider update time */
    if (status.weather_valid) {
        if (status.weather_update[0] != '\0') {
            snprintf(line, sizeof(line), "HUM %d%%  UP %s", status.humidity, status.weather_update);
        } else if (status.weather_updated > 0) {
            time_t updated = (time_t)status.weather_updated;
            struct tm updated_tm = {0};
            localtime_r(&updated, &updated_tm);
            snprintf(line, sizeof(line), "HUM %d%%  UP %02d:%02d",
                     status.humidity, updated_tm.tm_hour, updated_tm.tm_min);
        } else {
            snprintf(line, sizeof(line), "HUM %d%%", status.humidity);
        }
    } else {
        snprintf(line, sizeof(line), "HUM --%%  UP --:--");
    }
    draw_text_centered(HUM_TOP, line, COLOR_DIM);

    /* network */
    if (CONFIG_APP_WIFI_SSID[0] == '\0') {
        snprintf(line, sizeof(line), "NO WIFI");
    } else if (!status.wifi_linked) {
        snprintf(line, sizeof(line), "WIFI ...");
    } else if (!status.wifi_connected) {
        snprintf(line, sizeof(line), "WIFI DHCP");
    } else {
        snprintf(line, sizeof(line), "WIFI OK");
    }
    draw_text_centered(WIFI_TOP, line, COLOR_DIM);

    esp_err_t err = lcd_st7789_flush();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "flush failed: %s", esp_err_to_name(err));
    }
}

static void clock_task(void *arg)
{
    net_clock_status_t status;
    net_clock_get_status(&status);
    uint32_t last_revision = status.revision;
    time_t last_second = 0;

    while (1) {
        net_clock_get_status(&status);
        time_t now = time(NULL);
        if (now != last_second || status.revision != last_revision) {
            last_second = now;
            last_revision = status.revision;
            clock_ui_render();
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

void clock_ui_start(void)
{
    clock_ui_render();
    xTaskCreate(clock_task, "clock_ui", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "clock screen started");
}
