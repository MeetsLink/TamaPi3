#include "module_api.h"
#include "tamago_display.h"
#include "tamago_v1.h"
/* One translation unit keeps the interpreter's hot bus and CPU path inline.
 * Do not include any desktop verifier or generated program in an ELF. */
#include "../cleanroom/tamago/implementation/clock.c"
#include "../cleanroom/tamago/implementation/cpu.c"
#include "../cleanroom/tamago/implementation/machine.c"
#include "../cleanroom/tamago/implementation/serial.c"
#include "../cleanroom/tamago/implementation/snapshot.c"
#include <string.h>

static tg_machine machine;
static const uint8_t *figure;
static uint32_t figure_size;

void tp_tamago_bind(const uint8_t *data, uint32_t bytes)
{
    figure = data && bytes >= 64 ? data : NULL;
    figure_size = figure ? bytes : 0;
}

/* 7x7 status symbols above and below the 48x31 LCD. */
static const uint8_t symbols[10][7] = {
    {0x1c, 0x22, 0x49, 0x41, 0x55, 0x22, 0x1c}, /* status */
    {0x55, 0x55, 0x75, 0x25, 0x27, 0x21, 0x21}, /* food */
    {0x21, 0x21, 0x3f, 0x41, 0x41, 0x41, 0x3e}, /* toilet */
    {0x1c, 0x2a, 0x49, 0x7f, 0x49, 0x2a, 0x1c}, /* destinations */
    {0x1c, 0x14, 0x1c, 0x08, 0x3e, 0x49, 0x08}, /* activities */
    {0x00, 0x7e, 0x42, 0x5a, 0x42, 0x7e, 0x20}, /* communication */
    {0x08, 0x08, 0x08, 0x7f, 0x08, 0x08, 0x08}, /* medicine */
    {0x00, 0x36, 0x49, 0x41, 0x22, 0x14, 0x08}, /* care */
    {0x00, 0x77, 0x49, 0x55, 0x49, 0x77, 0x00}, /* book */
    {0x08, 0x1c, 0x14, 0x14, 0x22, 0x7f, 0x08}, /* attention */
};
_Static_assert(TP_GO_WIDTH == 48 && TP_GO_HEIGHT == 31
    && 10 == 2 * TP_GO_ICONS_PER_ROW && TP_GO_GRAM_PITCH == 2, "Tama-Go display layout");

static void present(Emu *e)
{
    const uint8_t *pixels = tg_display(&machine);
    for (unsigned y = 0; y < GRAM_H; ++y)
        for (unsigned x = 0; x < GRAM_W; ++x) e->lcd.gram[y][x] = tp_go_gray[0];
    for (unsigned y = 0; y < TP_GO_HEIGHT; ++y) {
        unsigned row = y < 16 ? 16 + y : 31 - y;
        uint16_t *top = e->lcd.gram[TP_GO_GRAM_TOP + y * 2] + TP_GO_GRAM_LEFT;
        uint16_t *bottom = e->lcd.gram[TP_GO_GRAM_TOP + y * 2 + 1] + TP_GO_GRAM_LEFT;
        for (unsigned x = 0; x < TP_GO_WIDTH; ++x)
            top[x * 2] = top[x * 2 + 1] = bottom[x * 2] = bottom[x * 2 + 1] =
                tp_go_gray[(pixels[12 * row + x / 4] >> (6 - 2 * (x % 4))) & 3];
    }
    for (unsigned i = 0; i < 10; ++i) {
        unsigned x0 = TP_GO_ICON_LEFT + i % TP_GO_ICONS_PER_ROW * TP_GO_ICON_PITCH;
        unsigned y0 = i < TP_GO_ICONS_PER_ROW ? TP_GO_ICON_TOP : TP_GO_ICON_BOTTOM;
        unsigned position = 19 + i;
        uint16_t color = tp_go_gray[(pixels[position / 4] >> (6 - 2 * (position % 4))) & 3];
        for (unsigned y = 0; y < TP_GO_ICON_SIZE; ++y)
            for (unsigned x = 0; x < TP_GO_ICON_SIZE; ++x)
                if (symbols[i][y] & (0x40u >> x))
                    e->lcd.gram[y0 + y][x0 + x] = color;
    }
    e->lcd.sleep_out = e->lcd.disp_on = true;
    e->lcd.dx0 = e->lcd.dy0 = 0;
    e->lcd.dx1 = e->lcd.dy1 = 127;
    ++e->lcd_writes;
}

#include "tamago_session.h"

#ifdef TP_TAMAGO_ELF
extern const unsigned char tp_go_identity[40];
__attribute__((visibility("default"))) int app_main(int argc, char **argv)
{
    if (*(const volatile uint8_t *)tp_go_identity != 'T') return -2;
    if (argc != 5 || !argv || !argv[0] || !argv[4]) return -1;
    const TpModuleLoad *load = (const TpModuleLoad *)(const void *)argv[0];
    TpTamaGoLoad *tamago = (TpTamaGoLoad *)(void *)argv[4];
    if (load->magic != TP_MODULE_MAGIC || load->abi != TP_MODULE_ABI || load->size != sizeof *load
        || load->machine_size != sizeof(Emu) || tamago->size < offsetof(TpTamaGoLoad, bind_figure)) return -2;
    tamago->run = tp_tamago_run;
    if (tamago->size >= sizeof *tamago) tamago->bind_figure = tp_tamago_bind;
    return 0;
}
#endif
