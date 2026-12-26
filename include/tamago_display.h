#ifndef TAMAPI_TAMAGO_DISPLAY_H
#define TAMAPI_TAMAGO_DISPLAY_H

#include <stdint.h>

/* Stable layout of the 128-square thumbnail in existing modules and saves.
 * The panel can sample one exact copy of each two-bit LCD dot from it. */
enum {
    TP_GO_WIDTH = 48, TP_GO_HEIGHT = 31,
    TP_GO_GRAM_LEFT = 16, TP_GO_GRAM_TOP = 33, TP_GO_GRAM_PITCH = 2,
    TP_GO_ICON_LEFT = 9, TP_GO_ICON_PITCH = 24, TP_GO_ICON_SIZE = 7,
    TP_GO_ICON_TOP = 15, TP_GO_ICON_BOTTOM = 100, TP_GO_ICONS_PER_ROW = 5
};
static const uint16_t tp_go_gray[4] = {0xe73c, 0xad55, 0x630c, 0x1082};

#endif
