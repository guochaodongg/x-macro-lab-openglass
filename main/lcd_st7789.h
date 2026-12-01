#ifndef LCD_ST7789_H
#define LCD_ST7789_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LCD_H_RES 240
#define LCD_V_RES 280

esp_err_t lcd_st7789_init(void);
esp_err_t lcd_st7789_set_backlight(bool on);
esp_err_t lcd_st7789_sleep(void);

/*
 * Drawing works on a 240x280 RGB565 back buffer living in PSRAM. Draw as much
 * as needed, then call lcd_st7789_flush() once to push the whole frame.
 * None of these calls block on the SPI bus, only the flush does.
 */
void lcd_st7789_clear(uint16_t color);
void lcd_st7789_fill_rect(int x, int y, int w, int h, uint16_t color);
void lcd_st7789_draw_hline(int x, int y, int w, uint16_t color);

/*
 * 2 bpp row-major glyph bitmap (4 ink levels, rows padded to bytes). Pixels are
 * blended from `bg` towards `fg`, gaps are left untouched.
 */
void lcd_st7789_draw_glyph(int x, int y, int w, int h, int stride,
                           const uint8_t *bits, uint16_t fg, uint16_t bg);

esp_err_t lcd_st7789_flush(void);

#ifdef __cplusplus
}
#endif

#endif
