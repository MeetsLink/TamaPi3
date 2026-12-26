#ifndef TAMAPI_LCD_SCALE_H
#define TAMAPI_LCD_SCALE_H

#include "tc.h"
#include "tamago_lcd.h"

enum { TP_PANEL_SIZE = 240 };
typedef struct {
    unsigned x0, y0, x1, y1; /* Exclusive upper bounds in panel pixels. */
} TpPanelRect;

void tp_lcd_scale_init(void);
TpPanelRect tp_lcd_scale_begin(const Lcd *lcd, bool full);
void tp_lcd_scale_row(const Lcd *lcd, TpPanelRect rect, unsigned y, uint16_t *out);
/* One complete 240-pixel row, in panel byte order. */
void tp_tamago_lcd_row(const Lcd *lcd, unsigned style, unsigned y, uint16_t *out);

#endif
