#include "lcd_st7789.h"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"

/* XIAO ESP32S3 D8/D9/D10 are the default SPI pins; D6/D7/D0/D1 avoid camera pins. */
#define LCD_SPI_HOST        SPI2_HOST
#define LCD_PIN_SCLK        GPIO_NUM_7    /* D8  */
#define LCD_PIN_MOSI        GPIO_NUM_9    /* D10 */
#define LCD_PIN_CS          GPIO_NUM_43   /* D6  */
#define LCD_PIN_DC          GPIO_NUM_44   /* D7  */
#define LCD_PIN_RST         GPIO_NUM_1    /* D0  */
#define LCD_PIN_BLK         GPIO_NUM_2    /* D1  */

#define LCD_X_OFFSET        0
#define LCD_Y_OFFSET        20
#define LCD_PIXEL_CLOCK_HZ  20000000
#define LCD_SPI_MODE        3
#define LCD_INVERT_COLOR    true
#define LCD_RGB_ORDER       LCD_RGB_ELEMENT_ORDER_BGR

#define LCD_BLK_TIMER       LEDC_TIMER_1
#define LCD_BLK_CHANNEL     LEDC_CHANNEL_1
#define LCD_BLK_DUTY_FULL   1023

#define LCD_DMA_CHUNK_HEIGHT 32

static const char *TAG = "lcd_st7789";

static esp_lcd_panel_io_handle_t s_lcd_io = NULL;
static esp_lcd_panel_handle_t s_lcd_panel = NULL;
static uint16_t *s_frame_buffer = NULL;
static bool s_lcd_initialized = false;

/* The panel expects big-endian RGB565 bytes, the buffer is byte addressed. */
static inline void fb_put_pixel(int x, int y, uint16_t color)
{
    if (x < 0 || x >= LCD_H_RES || y < 0 || y >= LCD_V_RES) {
        return;
    }
    uint8_t *p = (uint8_t *)s_frame_buffer + ((size_t)y * LCD_H_RES + (size_t)x) * 2;
    p[0] = (uint8_t)(color >> 8);
    p[1] = (uint8_t)(color & 0xFF);
}

void lcd_st7789_clear(uint16_t color)
{
    lcd_st7789_fill_rect(0, 0, LCD_H_RES, LCD_V_RES, color);
}

void lcd_st7789_fill_rect(int x, int y, int w, int h, uint16_t color)
{
    if (s_frame_buffer == NULL) {
        return;
    }
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w;
    int y1 = y + h;
    if (x1 > LCD_H_RES) {
        x1 = LCD_H_RES;
    }
    if (y1 > LCD_V_RES) {
        y1 = LCD_V_RES;
    }

    for (int yy = y0; yy < y1; yy++) {
        uint8_t *row = (uint8_t *)s_frame_buffer + ((size_t)yy * LCD_H_RES + (size_t)x0) * 2;
        for (int xx = x0; xx < x1; xx++) {
            row[0] = (uint8_t)(color >> 8);
            row[1] = (uint8_t)(color & 0xFF);
            row += 2;
        }
    }
}

void lcd_st7789_draw_hline(int x, int y, int w, uint16_t color)
{
    lcd_st7789_fill_rect(x, y, w, 1, color);
}

/* RGB565 blend: level 0 = bg, 3 = fg, 1/2 = in between. */
static inline uint16_t blend565(uint16_t bg, uint16_t fg, int level)
{
    if (level <= 0) {
        return bg;
    }
    if (level >= 3) {
        return fg;
    }

    int br = (bg >> 11) & 0x1F, bg_g = (bg >> 5) & 0x3F, bb = bg & 0x1F;
    int fr = (fg >> 11) & 0x1F, fg_g = (fg >> 5) & 0x3F, fb = fg & 0x1F;

    int r = br + ((fr - br) * level) / 3;
    int g = bg_g + ((fg_g - bg_g) * level) / 3;
    int b = bb + ((fb - bb) * level) / 3;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

void lcd_st7789_draw_glyph(int x, int y, int w, int h, int stride,
                           const uint8_t *bits, uint16_t fg, uint16_t bg)
{
    if (s_frame_buffer == NULL || bits == NULL) {
        return;
    }

    uint16_t palette[4];
    for (int level = 0; level < 4; level++) {
        palette[level] = blend565(bg, fg, level);
    }

    for (int row = 0; row < h; row++) {
        const uint8_t *line = bits + (size_t)row * (size_t)stride;
        int py = y + row;
        if (py < 0 || py >= LCD_V_RES) {
            continue;
        }
        for (int col = 0; col < w; col++) {
            int bit = col * 2;
            int level = (line[bit >> 3] >> (6 - (bit & 6))) & 0x03;
            if (level != 0) {
                fb_put_pixel(x + col, py, palette[level]);
            }
        }
    }
}

esp_err_t lcd_st7789_flush(void)
{
    if (!s_lcd_initialized || s_lcd_panel == NULL || s_frame_buffer == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_lcd_panel_draw_bitmap(s_lcd_panel, 0, 0, LCD_H_RES, LCD_V_RES, s_frame_buffer);
}

esp_err_t lcd_st7789_set_backlight(bool on)
{
    if (!s_lcd_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    ledc_set_duty(LEDC_LOW_SPEED_MODE, LCD_BLK_CHANNEL, on ? LCD_BLK_DUTY_FULL : 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LCD_BLK_CHANNEL);
    return ESP_OK;
}

esp_err_t lcd_st7789_sleep(void)
{
    if (!s_lcd_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = esp_lcd_panel_disp_on_off(s_lcd_panel, false);
    if (err != ESP_OK) {
        return err;
    }
    return lcd_st7789_set_backlight(false);
}

esp_err_t lcd_st7789_init(void)
{
    esp_err_t err;

    const size_t frame_size = (size_t)LCD_H_RES * LCD_V_RES * sizeof(uint16_t);
    /* PSRAM first: a full frame costs 131 KB, internal RAM is needed by WiFi/TLS. */
    s_frame_buffer = heap_caps_malloc(frame_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_frame_buffer == NULL) {
        s_frame_buffer = heap_caps_malloc(frame_size, MALLOC_CAP_DMA);
    }
    if (s_frame_buffer == NULL) {
        ESP_LOGE(TAG, "alloc frame buffer failed (%u bytes)", (unsigned)frame_size);
        return ESP_ERR_NO_MEM;
    }

    spi_bus_config_t bus_config = {
        .sclk_io_num = LCD_PIN_SCLK,
        .mosi_io_num = LCD_PIN_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_H_RES * LCD_DMA_CHUNK_HEIGHT * 2,
    };
    err = spi_bus_initialize(LCD_SPI_HOST, &bus_config, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(err));
        return err;
    }

    ledc_timer_config_t blk_timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .timer_num = LCD_BLK_TIMER,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    err = ledc_timer_config(&blk_timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_timer_config failed: %s", esp_err_to_name(err));
        return err;
    }

    ledc_channel_config_t blk_channel = {
        .gpio_num = LCD_PIN_BLK,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LCD_BLK_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LCD_BLK_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    err = ledc_channel_config(&blk_channel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ledc_channel_config failed: %s", esp_err_to_name(err));
        return err;
    }
    s_lcd_initialized = true;

    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = LCD_PIN_DC,
        .cs_gpio_num = LCD_PIN_CS,
        .spi_mode = LCD_SPI_MODE,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .trans_queue_depth = 8,
    };
    err = esp_lcd_new_panel_io_spi(LCD_SPI_HOST, &io_config, &s_lcd_io);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_lcd_new_panel_io_spi failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_PIN_RST,
        .rgb_ele_order = LCD_RGB_ORDER,
        .bits_per_pixel = 16,
    };
    err = esp_lcd_new_panel_st7789(s_lcd_io, &panel_config, &s_lcd_panel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_lcd_new_panel_st7789 failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_lcd_panel_reset(s_lcd_panel);
    if (err == ESP_OK) {
        err = esp_lcd_panel_init(s_lcd_panel);
    }
    if (err == ESP_OK) {
        err = esp_lcd_panel_set_gap(s_lcd_panel, LCD_X_OFFSET, LCD_Y_OFFSET);
    }
    if (err == ESP_OK) {
        err = esp_lcd_panel_invert_color(s_lcd_panel, LCD_INVERT_COLOR);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "panel init failed: %s", esp_err_to_name(err));
        return err;
    }

    lcd_st7789_clear(0x0000);
    err = lcd_st7789_flush();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "flush failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_lcd_panel_disp_on_off(s_lcd_panel, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "disp_on failed: %s", esp_err_to_name(err));
        return err;
    }

    err = lcd_st7789_set_backlight(true);
    if (err != ESP_OK) {
        return err;
    }

    ESP_LOGI(TAG, "ST7789 ready: %dx%d @ %d MHz", LCD_H_RES, LCD_V_RES, LCD_PIXEL_CLOCK_HZ / 1000000);
    return ESP_OK;
}
