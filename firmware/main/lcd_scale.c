#include "lcd_scale.h"

/* The 2x nearest image is 256 square. Sampling its pixel centres at 240
 * gives (x + 0.5) * 256 / 240 - 0.5 = (32*x + 1) / 30 on each axis. */
_Static_assert(GRAM_W == 128 && GRAM_H == 128 && TP_PANEL_SIZE == 240, "LCD geometry");
typedef struct { uint8_t first, weight; } AxisSample;
static AxisSample axis[TP_PANEL_SIZE];
static uint8_t first_output[GRAM_W], end_output[GRAM_W];
static uint32_t lines[2][TP_PANEL_SIZE];
static int cached_y[2];

void tp_lcd_scale_init(void)
{
    for (unsigned x = 0; x < GRAM_W; ++x) first_output[x] = TP_PANEL_SIZE;
    for (unsigned x = 0; x < TP_PANEL_SIZE; ++x) {
        unsigned position = 32 * x + 1;
        unsigned texel = position / 30;
        unsigned first = texel / 2;
        unsigned weight = (texel & 1) ? position % 30 : 0;
        axis[x] = (AxisSample){first, weight};
        for (unsigned src = first; src <= first + (weight != 0); ++src) {
            if (first_output[src] == TP_PANEL_SIZE) first_output[src] = x;
            end_output[src] = x + 1;
        }
    }
}

TpPanelRect tp_lcd_scale_begin(const Lcd *lcd, bool full)
{
    cached_y[0] = cached_y[1] = -1;
    if (full) return (TpPanelRect){0, 0, TP_PANEL_SIZE, TP_PANEL_SIZE};
    if (lcd->dx0 > lcd->dx1 || lcd->dy0 > lcd->dy1) return (TpPanelRect){0};
    return (TpPanelRect){first_output[lcd->dx0], first_output[lcd->dy0],
                         end_output[lcd->dx1], end_output[lcd->dy1]};
}

static const uint32_t *horizontal(const Lcd *lcd, TpPanelRect rect, unsigned y)
{
    uint32_t *line = lines[y & 1];
    if (cached_y[y & 1] == (int)y) return line;
    cached_y[y & 1] = y;
    unsigned first = axis[rect.x0].first;
    AxisSample last = axis[rect.x1 - 1];
    unsigned end = last.first + (last.weight != 0) + 1;
    uint32_t colors[GRAM_W];
    unsigned invert = lcd->inverted ? 0xffff : 0;
    for (unsigned x = first; x < end; ++x) {
        unsigned c = lcd->gram[y][x] ^ invert;
        unsigned r = c >> 11, b = c & 31;
        if (lcd->madctl & 8) { unsigned swap = r; r = b; b = swap; }
        /* 10 blue, 11 green and 10 red bits hold exact channel sums up to 30x. */
        colors[x] = (r << 21) | ((c & 0x7e0) << 5) | b;
    }
    for (unsigned x = rect.x0; x < rect.x1; ++x) {
        AxisSample s = axis[x];
        uint32_t a = colors[s.first];
        uint32_t sum = a * 30;
        if (s.weight) sum += (colors[s.first + 1] - a) * s.weight;
        line[x] = sum;
    }
    return line;
}

static inline uint16_t wire_pixel(unsigned r, unsigned g, unsigned b)
{
    return __builtin_bswap16((uint16_t)((r << 11) | (g << 5) | b));
}

void tp_lcd_scale_row(const Lcd *lcd, TpPanelRect rect, unsigned y, uint16_t *out)
{
    AxisSample s = axis[y];
    const uint32_t *a = horizontal(lcd, rect, s.first);
    if (!s.weight) {
        for (unsigned x = rect.x0; x < rect.x1; ++x) {
            uint32_t p = a[x];
            *out++ = wire_pixel(((p >> 21) + 15) / 30, (((p >> 10) & 2047) + 15) / 30,
                                ((p & 1023) + 15) / 30);
        }
        return;
    }
    const uint32_t *b = horizontal(lcd, rect, s.first + 1);
    for (unsigned x = rect.x0; x < rect.x1; ++x) {
        uint32_t p = a[x], q = b[x];
        /* Red and blue each fit a 16-bit lane through the vertical blend. */
        uint32_t rb0 = ((p >> 5) & 0x03ff0000u) | (p & 1023);
        uint32_t rb1 = ((q >> 5) & 0x03ff0000u) | (q & 1023);
        uint32_t rb = rb0 * (30 - s.weight) + rb1 * s.weight;
        unsigned g = ((p >> 10) & 2047) * (30 - s.weight) + ((q >> 10) & 2047) * s.weight;
        *out++ = wire_pixel(((rb >> 16) + 450) / 900, (g + 450) / 900, ((rb & 65535) + 450) / 900);
    }
}
