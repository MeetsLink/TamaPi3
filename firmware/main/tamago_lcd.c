#include "lcd_scale.h"
#include "tamago_display.h"

enum {
    Bottom = TP_GO_LCD_TOP + TP_GO_HEIGHT * TP_GO_LCD_SCALE,
    IconScale = 4, IconSize = IconScale * TP_GO_ICON_SIZE,
    SlotWidth = TP_PANEL_SIZE / TP_GO_ICONS_PER_ROW
};
_Static_assert(TP_GO_WIDTH * TP_GO_LCD_SCALE == TP_PANEL_SIZE
    && TP_PANEL_SIZE - Bottom == TP_GO_LCD_TOP + 1, "Tama-Go panel geometry");

/* Prequantized RGB565 in ST7789 byte order. The gutters are deliberately
 * lower contrast than the ink, so single-dot lettering remains readable. */
#define RGB(c) __builtin_bswap16((uint16_t)((((c) >> 8) & 0xf800) | (((c) >> 5) & 0x07e0) | (((c) >> 3) & 31)))
typedef struct { uint16_t dot[4], gap[4]; } Glass;
static const Glass glass[TP_LCD_STYLES] = {
    [TP_LCD_GREEN] = {
        {RGB(0xb0c66b), RGB(0x819c4a), RGB(0x39634a), RGB(0x102f29)},
        {RGB(0xbacd78), RGB(0x97b45a), RGB(0x688c4a), RGB(0x4b7142)}},
    [TP_LCD_SHADOW] = {
        {RGB(0xd2dcd2), RGB(0x849891), RGB(0x465c63), RGB(0x182a35)},
        {RGB(0xdbe3d5), RGB(0xb4c4b9), RGB(0x748780), RGB(0x465958)}},
    [TP_LCD_AMBER] = {
        {RGB(0xffd27b), RGB(0xe59542), RGB(0x97512a), RGB(0x392121)},
        {RGB(0xffde93), RGB(0xf6ac55), RGB(0xc87639), RGB(0x83402b)}},
    [TP_LCD_WATCH] = {
        {RGB(0xe6dfc9), RGB(0xa69579), RGB(0x5b5044), RGB(0x211e1b)},
        {RGB(0xe6dfc9), RGB(0xd4c9ae), RGB(0xbfb59f), RGB(0x968c79)}},
    [TP_LCD_BLUE] = {
        {RGB(0xc1ddee), RGB(0x84a9c3), RGB(0x416486), RGB(0x16284d)},
        {RGB(0xcde5f1), RGB(0x9dbcd8), RGB(0x6685a5), RGB(0x364e78)}},
    [TP_LCD_NEGATIVE] = {
        {RGB(0x102035), RGB(0x306071), RGB(0x5cb8ae), RGB(0xc0ffe4)},
        {RGB(0x081825), RGB(0x1a4555), RGB(0x397f84), RGB(0x68c8ba)}},
    [TP_LCD_CALCULATOR] = {
        {RGB(0xb2bea8), RGB(0x84937c), RGB(0x485348), RGB(0x202a23)},
        {RGB(0xc3ccb9), RGB(0x9faa92), RGB(0x798570), RGB(0x596755)}}
};

/* The high two bits distinguish the four lossless GRAM codes. */
static inline unsigned shade(uint16_t pixel) { return 3 - (pixel >> 14); }

/* A broad diagonal reflection across the whole watch-style foil, including
 * the icon bands. Ordered rounding avoids visible steps on the RGB565 LCD. */
static void foil(unsigned y, uint16_t *out)
{
    static const uint16_t metal[] = {RGB(0xccc4ae), RGB(0xd4ccb6), RGB(0xdcd4be),
        RGB(0xe4dcc6), RGB(0xece4ce), RGB(0xf4ecd6), RGB(0xfcf4de)};
    for (int x = 0; x < TP_PANEL_SIZE; ++x) {
        int d = x + (int)y / 2 - 143;
        unsigned distance = d < 0 ? -d : d;
        unsigned light = distance < 192 ? 192 - distance : 0;
        unsigned round = ((x & 1) ^ (y & 1)) * 16 + (y & 1) * 8;
        out[x] = metal[(light + round) / 32];
    }
}

static void dots(const Lcd *lcd, unsigned top, unsigned x0, unsigned row, unsigned style,
                 bool icon, uint16_t *out)
{
    unsigned stride = icon ? 1 : TP_GO_GRAM_PITCH, count = icon ? TP_GO_ICON_SIZE : TP_GO_WIDTH;
    unsigned pitch = icon ? IconScale : TP_GO_LCD_SCALE, phase = row % pitch;
    unsigned sy = top + row / pitch * stride;
    const uint16_t *src = lcd->gram[sy] + x0;
    if (style == TP_LCD_ORIGINAL) {
        for (unsigned x = 0; x < count; ++x) {
            uint16_t ink = __builtin_bswap16(src[x * stride]);
            for (unsigned i = 0; i < pitch; ++i) *out++ = ink;
        }
        return;
    }
    const Glass *g = &glass[style];
    if (style == TP_LCD_WATCH) {
        /* Continuous, ungridded segments. Only the exposed foil receives
         * the fine (+1,+1) shadow. Never change the four guest levels. */
        const uint16_t *caster = phase ? src : sy > top ? lcd->gram[sy - stride] + x0 : NULL;
        unsigned left = 0;
        for (unsigned x = 0; x < count; ++x, out += pitch) {
            unsigned level = shade(src[x * stride]);
            unsigned shadow = caster ? shade(caster[x * stride]) : 0;
            if (level) {
                for (unsigned i = 0; i < pitch; ++i) out[i] = g->dot[level];
            } else {
                if (left) out[0] = g->gap[left];
                if (shadow) for (unsigned i = 1; i < pitch; ++i) out[i] = g->gap[shadow];
            }
            left = shadow;
        }
        return;
    }
    if (style == TP_LCD_SHADOW) {
        /* The reflector sits behind the glass. Project the silhouette
         * (+2,+3) onto it, visible through the clear dots and gutters. */
        static const uint16_t backing[4] = {RGB(0xd2dcd2), RGB(0xb9c9bf), RGB(0x99ada3), RGB(0x7e948c)};
        const uint16_t *caster = phase >= 3 ? src : sy > top ? lcd->gram[sy - stride] + x0 : NULL;
        unsigned left = 0;
        for (unsigned x = 0; x < count; ++x) {
            unsigned level = shade(src[x * stride]);
            unsigned shadow = caster ? shade(caster[x * stride]) : 0;
            uint16_t ink = phase == pitch - 1 ? g->gap[level] : g->dot[level];
            if (level) {
                for (unsigned i = 0; i < pitch - 1; ++i) *out++ = ink;
                *out++ = g->gap[level];
            } else {
                uint16_t clear = icon ? g->gap[0] : ink;
                *out++ = left ? backing[left] : clear;
                *out++ = left ? backing[left] : clear;
                for (unsigned i = 2; i < pitch - 1; ++i) *out++ = shadow ? backing[shadow] : clear;
                *out++ = shadow ? backing[shadow] : g->gap[0];
            }
            left = shadow;
        }
        return;
    }
    for (unsigned x = 0; x < count; ++x) {
        unsigned level = shade(src[x * stride]);
        uint16_t ink = phase == pitch - 1 || (icon && !level) ? g->gap[level] : g->dot[level];
        for (unsigned i = 0; i < pitch - 1; ++i) *out++ = ink;
        *out++ = style == TP_LCD_BLUE ? ink : g->gap[level];
    }
}

void tp_tamago_lcd_row(const Lcd *lcd, unsigned style, unsigned y, uint16_t *out)
{
    if (style >= TP_LCD_STYLES) style = TP_LCD_ORIGINAL;
    if (style == TP_LCD_WATCH) foil(y, out);
    if (y >= TP_GO_LCD_TOP && y < Bottom) {
        dots(lcd, TP_GO_GRAM_TOP, TP_GO_GRAM_LEFT, y - TP_GO_LCD_TOP, style, false, out);
        return;
    }
    uint16_t paper = style ? glass[style].gap[0] : __builtin_bswap16(tp_go_gray[0]);
    if (style != TP_LCD_WATCH)
        for (unsigned x = 0; x < TP_PANEL_SIZE; ++x) out[x] = paper;
    bool lower = y >= Bottom;
    unsigned row = y - (lower ? Bottom : 0) - (TP_GO_LCD_TOP - IconSize) / 2;
    if (row >= IconSize) return;
    for (unsigned i = 0; i < TP_GO_ICONS_PER_ROW; ++i)
        dots(lcd, lower ? TP_GO_ICON_BOTTOM : TP_GO_ICON_TOP, TP_GO_ICON_LEFT + i * TP_GO_ICON_PITCH,
             row, style, true, out + i * SlotWidth + (SlotWidth - IconSize) / 2);
}
