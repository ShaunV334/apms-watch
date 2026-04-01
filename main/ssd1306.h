#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "driver/i2c.h"

#define SSD1306_I2C_ADDR    0x3C
#define SSD1306_W           128
#define SSD1306_H           64

bool ssd1306_init(i2c_port_t port);
bool ssd1306_is_ready(void);
void ssd1306_clear(void);
void ssd1306_flush(void);
void ssd1306_draw_char(int col, int row, char c);     // row in pixel rows
void ssd1306_draw_string(int x_px, int y_px, const char *s);
