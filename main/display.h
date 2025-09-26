#pragma once
#include <stdbool.h>
#include <stdint.h>

// Simple text console over ST7789 using esp_lcd

void display_init(void);
void display_set_backlight(bool on);
void display_clear(uint16_t color);
void display_flush(void);
void display_flush_region(int x, int y, int w, int h);
void display_set_mirror(bool horiz, bool vert);
void display_get_mirror(bool *horiz, bool *vert);
void display_set_offsets(int x, int y);
void display_get_offsets(int *x, int *y);

// Console API (8x8 font)
void lcd_console_init(void);
void lcd_console_clear(void);
void lcd_console_putc(char c);
void lcd_console_write(const char *s);
void lcd_console_writeln(const char *s);
void lcd_console_set_cursor(int col, int row);
int  lcd_console_cols(void);
int  lcd_console_rows(void);
void lcd_console_backspace(void);
void lcd_console_set_scale(float scale); // supports 1, 1.5, 2
float lcd_console_get_scale(void);
void lcd_console_flush_cell(int col, int row);

// Color helpers (RGB565)
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
