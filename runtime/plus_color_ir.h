#ifndef TAMAPI_PLUS_COLOR_IR_H
#define TAMAPI_PLUS_COLOR_IR_H

#include "ir_link.h"
#include <string.h>

/* Plus Color v040 drives P03 at a 512-cycle carrier period and reads the
 * demodulated, active-low envelope on P05. A 368-period leader precedes
 * short (18-period) marks. Their start-to-start times encode the bits.
 * A final 46-period mark ends the frame. Carry the bits in original order,
 * including the game's checksum, so BLE packet boundaries never stretch
 * a GPIO pulse. The receiver checks exactly 160 symbols at 0xc31e20.
 * A record is a tag, byte count and packed bits, first symbol in bit 7. */
enum { ColorIrTag = 0xc7, ColorIrBytes = 20 };
typedef struct {
    uint64_t first, last, edge;
    uint16_t pulses, bits, next;
    uint8_t tx[ColorIrBytes], rx[ColorIrBytes], size, used;
    bool sending, tag, low;
} TpColorIr;

static void color_ir_output(TpColorIr *ir, TpIrWire *wire, uint64_t now, uint8_t out)
{
    if (out != 8) {
        if (!out || !ir->pulses) return;
        if (ir->sending && ir->pulses == 46 && ir->bits == ColorIrBytes * 8) {
            if (wire->tx_end + 2u + ColorIrBytes <= sizeof wire->tx) {
                wire->tx[wire->tx_end++] = ColorIrTag;
                wire->tx[wire->tx_end++] = ColorIrBytes;
                memcpy(wire->tx + wire->tx_end, ir->tx, ColorIrBytes);
                wire->tx_end += ColorIrBytes;
            } else wire->overflow = true;
        }
        ir->pulses = 0;
        ir->sending = false;
        return;
    }
    if (ir->pulses && now - ir->last < 1024) {
        if (ir->pulses < 369) ++ir->pulses;
        ir->last = now;
        return;
    }
    uint64_t period = now - ir->first;
    if (ir->pulses == 368 && period >= 230000 && period <= 250000) {
        ir->bits = 0;
        ir->sending = true;
    } else if (ir->sending && ir->pulses == 18 && ir->bits < sizeof ir->tx * 8 &&
               period >= 21000 && period <= 39000) {
        unsigned pos = ir->bits++;
        if (!(pos & 7)) ir->tx[pos / 8] = 0;
        if (period > 30000) ir->tx[pos / 8] |= 0x80u >> (pos & 7);
    } else ir->sending = false;
    ir->first = ir->last = now;
    ir->pulses = 1;
}

static bool color_ir_low(TpColorIr *ir, TpIrWire *wire, uint64_t now)
{
    if (!ir->edge) {
        while (wire->rx_pos < wire->rx_end) {
            unsigned b = wire->rx[wire->rx_pos++];
            if (!ir->tag) { ir->tag = b == ColorIrTag; continue; }
            if (!ir->size) {
                if (b != sizeof ir->rx) ir->tag = b == ColorIrTag;
                else ir->size = b;
                continue;
            }
            ir->rx[ir->used++] = (uint8_t)b;
            if (ir->used == ir->size) {
                ir->next = 0;
                ir->low = true;
                ir->edge = now + 368u * 512u;
                break;
            }
        }
    }
    while (ir->edge && now >= ir->edge) {
        if (!ir->low) {
            ir->low = true;
            /* The ROM classifies spaces against 1.5 times the average
             * low time at P05. Model the demodulated mark, not the bare
             * carrier, while preserving both measured symbol periods. */
            ir->edge += ir->next == ir->size * 8 ? 46u * 512u : 11520u;
            ++ir->next;
        } else if (!ir->next) {
            ir->low = false;
            ir->edge += 52000u;
        } else if (ir->next <= ir->size * 8) {
            unsigned bit = ir->next - 1;
            ir->low = false;
            ir->edge += (ir->rx[bit / 8] & (0x80u >> (bit & 7))) ? 24256u : 12256u;
        } else {
            ir->edge = 0;
            ir->low = ir->tag = false;
            ir->used = ir->size = 0;
        }
    }
    return ir->low;
}

#endif
