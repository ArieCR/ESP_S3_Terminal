#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/param.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "esp_heap_caps.h"

#include "display.h"
#include "font8x8_basic.h"

// Pinout from README
#define PIN_LCD_MOSI   45
#define PIN_LCD_SCLK   40
#define PIN_LCD_CS     42
#define PIN_LCD_DC     41
#define PIN_LCD_RST    39
#define PIN_LCD_BL     48

static const char *TAG = "display";

static spi_device_handle_t lcd_spi = NULL;
static uint16_t *frame = NULL; // RGB565 framebuffer
static int lcd_w = CONFIG_LCD_WIDTH;
static int lcd_h = CONFIG_LCD_HEIGHT;
static uint16_t *linebuf = NULL; // for mirrored flush
static bool mirror_h = false, mirror_v = false;
static int off_x = 0, off_y = 0;

// Console state
static int cols, rows;
static int cur_col = 0, cur_row = 0;
static const int font_w = 8;
static const int font_h = 8;
// scale = scale_num / scale_den (allowed: 1/1, 3/2, 2/1)
static int scale_num = 3; // default 1.5x as requested
static int scale_den = 2;

static inline int cell_w(void) { return (font_w * scale_num) / scale_den; }
static inline int cell_h(void) { return (font_h * scale_num) / scale_den; }
static const uint16_t color_bg = 0x0000;               // black
static const uint16_t color_fg = 0xFFFF;               // white

static inline void putpixel(int x, int y, uint16_t c)
{
    if (x < 0 || y < 0 || x >= lcd_w || y >= lcd_h) return;
    frame[y * lcd_w + x] = c;
}

static void draw_char(int x, int y, char ch, uint16_t fg, uint16_t bg)
{
    if (ch < 0x20 || ch > 0x7F) ch = '?';
    const uint8_t *glyph = font8x8_basic[ch - 0x20];
    int cw = cell_w();
    int ch_h = cell_h();
    for (int dy = 0; dy < ch_h; ++dy) {
        int src_row = (dy * scale_den) / scale_num;
        uint8_t bits = glyph[src_row];
        for (int dx = 0; dx < cw; ++dx) {
            int src_col = (dx * scale_den) / scale_num;
            uint16_t color = (bits & (1 << (7 - src_col))) ? fg : bg;
            putpixel(x + dx, y + dy, color);
        }
    }
}

static void draw_char_cell(int col, int row, char ch)
{
    int x = col * cell_w();
    int y = row * cell_h();
    draw_char(x, y, ch, color_fg, color_bg);
}

static void clear_row(int row)
{
    int y0 = row * cell_h();
    int h = cell_h();
    for (int y = y0; y < y0 + h && y < lcd_h; ++y) {
        for (int x = 0; x < lcd_w; ++x) {
            frame[y * lcd_w + x] = color_bg;
        }
    }
}

static void scroll_up(void)
{
    int ch_ = cell_h();
    int rows_px = rows * ch_;
    if (rows_px > lcd_h) rows_px = (lcd_h / ch_) * ch_;
    int copy_bytes = (rows_px - ch_) * lcd_w * sizeof(uint16_t);
    memmove(frame, frame + lcd_w * ch_, copy_bytes);
    // clear last row area
    for (int y = rows_px - ch_; y < rows_px; ++y) {
        for (int x = 0; x < lcd_w; ++x) frame[y * lcd_w + x] = color_bg;
    }
}

void display_set_backlight(bool on)
{
    gpio_set_level(PIN_LCD_BL, on ? 1 : 0);
}

void display_clear(uint16_t color)
{
    for (int i = 0; i < lcd_w * lcd_h; ++i) frame[i] = color;
}

// ---- ST7789 low-level helpers ----
#define ST77XX_SWRESET  0x01
#define ST77XX_SLPOUT   0x11
#define ST77XX_DISPON   0x29
#define ST77XX_CASET    0x2A
#define ST77XX_RASET    0x2B
#define ST77XX_RAMWR    0x2C
#define ST77XX_MADCTL   0x36
#define ST77XX_COLMOD   0x3A
#define ST77XX_INVON    0x21

static void lcd_cmd(uint8_t cmd)
{
    spi_transaction_t t = {
        .flags = SPI_TRANS_USE_TXDATA,
        .length = 8,
    };
    t.tx_data[0] = cmd;
    gpio_set_level(PIN_LCD_DC, 0);
    (void)spi_device_transmit(lcd_spi, &t);
}

static void lcd_data(const void *data, int len)
{
    if (len <= 0) return;
    spi_transaction_t t = { 0 };
    t.length = len * 8;
    t.tx_buffer = data;
    gpio_set_level(PIN_LCD_DC, 1);
    (void)spi_device_transmit(lcd_spi, &t);
}

static void lcd_data_chunks(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t*)data;
    while (len) {
        size_t chunk = len > 4092 ? 4092 : len; // safe DMA chunk
        spi_transaction_t t = { 0 };
        t.length = chunk * 8;
        t.tx_buffer = p;
        gpio_set_level(PIN_LCD_DC, 1);
        (void)spi_device_polling_transmit(lcd_spi, &t);
        p += chunk;
        len -= chunk;
    }
}

static void st7789_set_addr_window(int x0, int y0, int x1, int y1)
{
    uint16_t xa0 = x0 + off_x;
    uint16_t xa1 = x1 + off_x;
    uint16_t ya0 = y0 + off_y;
    uint16_t ya1 = y1 + off_y;
    uint8_t buf[4];

    lcd_cmd(ST77XX_CASET);
    buf[0] = xa0 >> 8; buf[1] = xa0 & 0xFF; buf[2] = xa1 >> 8; buf[3] = xa1 & 0xFF;
    lcd_data(buf, 4);

    lcd_cmd(ST77XX_RASET);
    buf[0] = ya0 >> 8; buf[1] = ya0 & 0xFF; buf[2] = ya1 >> 8; buf[3] = ya1 & 0xFF;
    lcd_data(buf, 4);
}

static void st7789_init(void)
{
    // Reset line already configured as output
    gpio_set_level(PIN_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    lcd_cmd(ST77XX_SLPOUT);
    vTaskDelay(pdMS_TO_TICKS(120));

    uint8_t colmode = 0x55; // 16bpp
    lcd_cmd(ST77XX_COLMOD);
    lcd_data(&colmode, 1);

    // Orientation: landscape; MX|MV; add BGR if colors look wrong
    uint8_t madctl = 0x60; // MX|MV
    lcd_cmd(ST77XX_MADCTL);
    lcd_data(&madctl, 1);

    lcd_cmd(ST77XX_INVON);
    vTaskDelay(pdMS_TO_TICKS(10));

    lcd_cmd(ST77XX_DISPON);
    vTaskDelay(pdMS_TO_TICKS(100));
}

void display_flush(void)
{
    // Always write line by line for robustness across panels
    if (!linebuf) {
        linebuf = (uint16_t *)heap_caps_malloc(lcd_w * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
        if (!linebuf) return;
    }
    for (int y = 0; y < lcd_h; ++y) {
        int src_y = mirror_v ? (lcd_h - 1 - y) : y;
        const uint16_t *src_row = frame + src_y * lcd_w;
        if (mirror_h) {
            for (int x = 0; x < lcd_w; ++x) linebuf[x] = src_row[lcd_w - 1 - x];
        } else {
            memcpy(linebuf, src_row, lcd_w * sizeof(uint16_t));
        }
        st7789_set_addr_window(0, y, lcd_w - 1, y);
        lcd_cmd(ST77XX_RAMWR);
        lcd_data_chunks(linebuf, lcd_w * sizeof(uint16_t));
    }
}

void display_flush_region(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x >= lcd_w || y >= lcd_h) return;
    if (x + w > lcd_w) w = lcd_w - x;
    if (y + h > lcd_h) h = lcd_h - y;
    if (!linebuf) {
        linebuf = (uint16_t *)heap_caps_malloc(lcd_w * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
        if (!linebuf) return;
    }
    for (int yy = 0; yy < h; ++yy) {
        int dst_y = y + yy;
        int src_y = mirror_v ? (lcd_h - 1 - dst_y) : dst_y;
        const uint16_t *src_row = frame + src_y * lcd_w + x;
        if (mirror_h) {
            for (int xx = 0; xx < w; ++xx) {
                linebuf[xx] = frame[src_y * lcd_w + (x + w - 1 - xx)];
            }
        } else {
            memcpy(linebuf, src_row, w * sizeof(uint16_t));
        }
        st7789_set_addr_window(x, dst_y, x + w - 1, dst_y);
        lcd_cmd(ST77XX_RAMWR);
        lcd_data_chunks(linebuf, w * sizeof(uint16_t));
    }
}

void lcd_console_init(void)
{
    cols = lcd_w / cell_w();
    rows = lcd_h / cell_h();
    cur_col = cur_row = 0;
    lcd_console_clear();
}

void lcd_console_clear(void)
{
    display_clear(color_bg);
    cur_col = cur_row = 0;
    display_flush();
}

void lcd_console_set_cursor(int col, int row)
{
    if (col >= 0 && col < cols) cur_col = col;
    if (row >= 0 && row < rows) cur_row = row;
}

int lcd_console_cols(void) { return cols; }
int lcd_console_rows(void) { return rows; }

void lcd_console_putc(char c)
{
    if (c == '\r') return;
    if (c == '\n') {
        cur_col = 0;
        cur_row++;
        if (cur_row >= rows) {
            scroll_up();
            cur_row = rows - 1;
            display_flush();
        }
        return;
    }
    int dc = cur_col, dr = cur_row;
    draw_char_cell(dc, dr, c);
    lcd_console_flush_cell(dc, dr);
    cur_col++;
    if (cur_col >= cols) {
        cur_col = 0;
        cur_row++;
        if (cur_row >= rows) {
            scroll_up();
            cur_row = rows - 1;
        }
    }
}

void lcd_console_write(const char *s)
{
    while (*s) {
        lcd_console_putc(*s++);
    }
    display_flush();
}

void lcd_console_writeln(const char *s)
{
    lcd_console_write(s);
    lcd_console_putc('\n');
    display_flush();
}

void display_init(void)
{
    ESP_LOGI(TAG, "Init SPI bus and ST7789 panel");

    // Configure control pins
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << PIN_LCD_BL) | (1ULL << PIN_LCD_DC) | (1ULL << PIN_LCD_RST),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = 0,
        .pull_down_en = 0,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    display_set_backlight(false);

    spi_bus_config_t buscfg = {
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = PIN_LCD_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = CONFIG_LCD_WIDTH * CONFIG_LCD_HEIGHT * 2,
        .flags = 0,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));
    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = 26 * 1000 * 1000,
        .mode = 0,
        .spics_io_num = PIN_LCD_CS,
        .queue_size = 7,
        .flags = SPI_DEVICE_NO_DUMMY,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &devcfg, &lcd_spi));

    // Allocate framebuffer
    lcd_w = CONFIG_LCD_WIDTH;
    lcd_h = CONFIG_LCD_HEIGHT;
    off_x = CONFIG_LCD_OFFSET_X;
    off_y = CONFIG_LCD_OFFSET_Y;
    size_t fb_size = lcd_w * lcd_h * sizeof(uint16_t);
    frame = (uint16_t *)heap_caps_malloc(fb_size, MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    if (!frame) {
        ESP_LOGE(TAG, "Failed to allocate framebuffer (%d bytes)", (int)fb_size);
        abort();
    }

    st7789_init();
    display_clear(color_bg);
    display_flush();
    display_set_backlight(true);

    lcd_console_init();
}

void lcd_console_backspace(void)
{
    if (cur_col > 0) {
        cur_col--;
    } else if (cur_row > 0) {
        cur_row--;
        cur_col = cols - 1;
    } else {
        return;
    }
    // Erase the char cell
    int x0 = cur_col * cell_w();
    int y0 = cur_row * cell_h();
    int cw = cell_w();
    int ch = cell_h();
    for (int y = y0; y < y0 + ch && y < lcd_h; ++y) {
        for (int x = x0; x < x0 + cw && x < lcd_w; ++x) {
            frame[y * lcd_w + x] = color_bg;
        }
    }
    display_flush_region(x0, y0, cw, ch);
}

static void set_scale_pair_for(float s)
{
    if (s <= 1.25f) {
        scale_num = 1; scale_den = 1;
    } else if (s < 1.75f) {
        scale_num = 3; scale_den = 2; // 1.5x
    } else {
        scale_num = 2; scale_den = 1; // 2x
    }
}

void lcd_console_set_scale(float scale)
{
    set_scale_pair_for(scale);
    cols = lcd_w / cell_w();
    rows = lcd_h / cell_h();
    cur_col = cur_row = 0;
    lcd_console_clear();
}

float lcd_console_get_scale(void)
{
    return (float)scale_num / (float)scale_den;
}

void lcd_console_flush_cell(int col, int row)
{
    int x0 = col * cell_w();
    int y0 = row * cell_h();
    int cw = cell_w();
    int ch = cell_h();
    display_flush_region(x0, y0, cw, ch);
}

void display_set_mirror(bool horiz, bool vert)
{
    mirror_h = horiz;
    mirror_v = vert;
}

void display_get_mirror(bool *horiz, bool *vert)
{
    if (horiz) *horiz = mirror_h;
    if (vert) *vert = mirror_v;
}

void display_set_offsets(int x, int y)
{
    off_x = x < 0 ? 0 : x;
    off_y = y < 0 ? 0 : y;
}

void display_get_offsets(int *x, int *y)
{
    if (x) *x = off_x;
    if (y) *y = off_y;
}
