#define TC_HOST 1
#define RTC_MS 1
#define TC_IRLINK 1
#include "native_runtime.h"
#include "ir_link.h"
#include "plus_color_ir.h"
static TpColorIr color_ir;
static Emu *ir_machine;
static TpIrWire *ir_wire;
#define TC_IR_TX_ENABLED(e) ((e) == ir_machine && !(e)->dev.ir_gpio)
#define TC_IR_ACTIVE(e) (TC_IR_TX_ENABLED(e) && (ir_wire->online || g_ir.tx_ready_at))
#ifdef TP_PROFILE_NATIVE
#include "native_profile.h"
#define mem_read8 tp_read8_impl
#define mem_read16 tp_read16_impl
#define mem_read32 tp_read32_impl
#define mem_write8 tp_write8_impl
#define mem_write16 tp_write16_impl
#define mem_write32 tp_write32_impl
#endif
#include "../third_party/paramix/core/tc_mem.c"
#ifdef TP_PROFILE_NATIVE
#undef mem_read8
#undef mem_read16
#undef mem_read32
#undef mem_write8
#undef mem_write16
#undef mem_write32
#endif
#define periph_write8 tp_periph_write8_impl
#define periph_write32 tp_periph_write32_impl
#define periph_read8 tp_periph_read8_impl
#define periph_rtc_ms tp_periph_rtc_ms_impl
#include "../third_party/paramix/core/tc_periph.c"
#undef periph_rtc_ms

void periph_rtc_ms(Emu *e)
{
    /* iD L holds the BCD registers briefly to read a consistent time, even
     * with the LCD off. The divider keeps running during those reads. Leave
     * the latched digits untouched and deliver a pending carry on release.
     * The STOP bit still freezes the divider. Keep the IRQ cadence in the
     * original peripheral code, including while the digits are held. */
    bool idl = !e->dev.nfc_pn512 && !e->dev.ir_gpio;
    unsigned remainder = 0;
    if (idl && !(e->ioram[0x1908] & 2)) {
        if (e->ioram[0x190c] & 1) {
            if (++e->rtc_cyc >= 2000) e->rtc_cyc -= 1000;
        } else if (e->rtc_cyc >= 1000) {
            remainder = (e->rtc_cyc + 1) % 1000;
        }
    }
    tp_periph_rtc_ms_impl(e);
    if (remainder) e->rtc_cyc = remainder;
}
#undef periph_read8
#undef periph_write8
#undef periph_write32
#include "../third_party/paramix/core/tc_lcd.c"
#include "../third_party/paramix/core/tc_core.c"

/* In Plus Color's drawing loop the RTC normally runs on the millisecond
 * clock, with only T16 channels 2 and 5 counting. Keep the original timer
 * compare and interrupt logic and fall back for every other clock setup. */
void tp_color_draw_tick(Emu *e, uint32_t cycles)
{
    const uint8_t *io = e->ioram;
    if (!(io[0x1904] & 12u) || TC_IR_ACTIVE(e)
        || ((io[0x786] | io[0x78e] | io[0x79e] | io[0x7a6]) & 1u)
        || !(io[0x796] & io[0x7ae] & 1u)
        || (io[0x7e4] & 15u) != 12u || (io[0x7ea] & 15u) != 15u) {
        periph_tick(e, cycles);
        return;
    }
    uint32_t fast = e->t16[2].accum + cycles;
    uint32_t slow = e->t16[5].accum + cycles;
    e->t16[2].accum = fast & 63u;
    e->t16[5].accum = slow & 4095u;
    if (fast >> 6) t16_run(e, 2, fast >> 6);
    if (slow >> 12) t16_run(e, 5, slow >> 12);
    itc_scan(e);
}

bool tp_machine_profile_parse(const char *name, TpMachineProfile *profile)
{
    if (!strcmp(name, "idl")) *profile = TP_MACHINE_IDL;
    else if (!strcmp(name, "4u")) *profile = TP_MACHINE_4U;
    else if (!strcmp(name, "4u-plus")) *profile = TP_MACHINE_4U_PLUS;
    else if (!strcmp(name, "tama-go")) *profile = TP_MACHINE_TAMAGO;
    else if (!strcmp(name, "plus-color")) *profile = TP_MACHINE_PLUS_COLOR;
    else return false;
    return true;
}

void tp_machine_profile_init(DeviceProfile *device, TpMachineProfile profile)
{
    if (profile == TP_MACHINE_PLUS_COLOR) {
        tc_profile_plus_color(device);
        return;
    }
    tc_profile_idl(device);
    if (profile == TP_MACHINE_IDL) return;
    if (profile == TP_MACHINE_TAMAGO) {
        *device = (DeviceProfile){.rom_size = TP_TAMAGO_ROM_BYTES, .a0ram_size = TP_TAMAGO_WRAM_BYTES};
        return;
    }
    device->osc3_hz = 30000000u;
    device->sleep_flag = profile == TP_MACHINE_4U ? 0x1534u : 0x1440u;
    device->nfc_pn512 = true;
}

void tp_ir_bind(Emu *machine, TpIrWire *wire)
{
    ir_machine = wire ? machine : NULL;
    ir_wire = wire;
    memset(&g_ir, 0, sizeof g_ir);
    memset(&color_ir, 0, sizeof color_ir);
    if (wire && machine && !machine->dev.ir_gpio) tc_ir_setup(0, 0x00084350u);
}

int tc_ir_avail(void) { return ir_wire->rx_pos < ir_wire->rx_end; }
int tc_ir_in(void) { return ir_wire->rx[ir_wire->rx_pos++]; }
void tc_ir_out(uint8_t byte)
{
    if (ir_wire->tx_end < sizeof ir_wire->tx) ir_wire->tx[ir_wire->tx_end++] = byte;
    else ir_wire->overflow = true;
}

#ifdef TP_PROFILE_NATIVE
static bool profile_sync;

static unsigned bus_kind(const Emu *e, uint32_t address, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) {
        if (address + i - e->dev.io_base < e->dev.io_size) return TP_PROF_MMIO;
    }
    return TP_PROF_BUS;
}

#define TP_PROFILE_BUS_ACCESS(bits) \
uint##bits##_t mem_read##bits(Emu *e, uint32_t address) \
{ \
    TpNativeProfile *profile = tp_native_profile; \
    if (!profile || profile_sync) return tp_read##bits##_impl(e, address); \
    unsigned kind = bus_kind(e, address, bits / 8u); \
    uint32_t start = tp_profile_clock(); \
    uint##bits##_t value = tp_read##bits##_impl(e, address); \
    tp_profile_record(profile, kind, start); \
    return value; \
} \
void mem_write##bits(Emu *e, uint32_t address, uint##bits##_t value) \
{ \
    TpNativeProfile *profile = tp_native_profile; \
    if (!profile || profile_sync) { tp_write##bits##_impl(e, address, value); return; } \
    unsigned kind = bus_kind(e, address, bits / 8u); \
    uint32_t start = tp_profile_clock(); \
    tp_write##bits##_impl(e, address, value); \
    tp_profile_record(profile, kind, start); \
}

TP_PROFILE_BUS_ACCESS(8)
TP_PROFILE_BUS_ACCESS(16)
TP_PROFILE_BUS_ACCESS(32)
#undef TP_PROFILE_BUS_ACCESS

static void tick(Emu *e, uint32_t cycles)
{
    TpNativeProfile *profile = tp_native_profile;
    if (!profile) { periph_tick(e, cycles); return; }
    uint32_t start = tp_profile_clock();
    periph_tick(e, cycles);
    tp_profile_record(profile, TP_PROF_TICK, start);
}
#define TP_PREPARE static bool prepare
#else
#define tick periph_tick
#define TP_PREPARE bool tp_prepare
#endif

static bool audio_register(uint32_t address)
{
    return address - 0x300780u < 8u || address - 0x3007e0u < 2u || address - 0x301b00u < 0x28u;
}

uint8_t periph_read8(Emu *e, uint32_t address)
{
    uint8_t value = tp_periph_read8_impl(e, address);
    if (address == 0x300380u && e == ir_machine && e->dev.ir_gpio && ir_wire->online &&
        color_ir_low(&color_ir, ir_wire, e->cycles))
        value &= (uint8_t)~(1u << e->dev.ir_gpio_rx_bit);
    return value;
}

void periph_write8(Emu *e, uint32_t address, uint8_t value)
{
    if (address == 0x300380u && e == ir_machine && e->dev.ir_gpio)
        color_ir_output(&color_ir, ir_wire, e->cycles, value);
    bool audio = audio_register(address);
    if (audio && e->audio_before) e->audio_before(e->audio_context, e->cycles);
    tp_periph_write8_impl(e, address, value);
    if (audio && e->audio_after) e->audio_after(e->audio_context, periph_tone_hz(e));
}

void periph_write32(Emu *e, uint32_t address, uint32_t value)
{
    bool audio = audio_register(address);
    if (audio && e->audio_before) e->audio_before(e->audio_context, e->cycles);
    tp_periph_write32_impl(e, address, value);
    if (audio && e->audio_after) e->audio_after(e->audio_context, periph_tone_hz(e));
}

void cpu_reset(Emu *e)
{
    memset(e->r, 0, sizeof e->r);
    e->sp = e->alr = e->ahr = 0;
    e->ttbr = e->dev.ttbr_reset;
    e->idir = e->dbbr = 0;
    tp_set_psr(e, 0);
    e->ext_count = 0;
    e->halted = e->halt_hard = e->stopped = false;
    e->pc = mem_read32(e, e->ttbr);
}

void tc_exec(Emu *e, uint64_t until)
{
    tp_native_run(e, until);
}

void tp_fail(Emu *e, uint32_t pc, uint32_t reason)
{
    e->stopped = true;
    e->stop_pc = pc;
    e->stop_code = reason;
}

TP_PREPARE(Emu *e, uint64_t until)
{
    if (e->stopped) return false;
    if (e->cycles - e->last_tick >= 256) {
        tick(e, (uint32_t)(e->cycles - e->last_tick));
        e->last_tick = e->cycles;
    }
    while (e->halted && e->cycles < until) {
        if (e->pending_irq || e->wake_req || (!e->halt_hard && e->cycles >= e->wake_at)) {
            e->halted = false;
            break;
        }
        uint64_t distance = until - e->cycles;
        uint64_t next_tick = e->last_tick + 256u;
        if (distance > next_tick - e->cycles) distance = next_tick - e->cycles;
        if (!e->halt_hard && e->wake_at > e->cycles && e->wake_at - e->cycles < distance)
            distance = e->wake_at - e->cycles;
        e->cycles += distance;
        if (e->cycles - e->last_tick >= 256u) {
            tick(e, (uint32_t)(e->cycles - e->last_tick));
            e->last_tick = e->cycles;
        }
    }
    if (e->cycles >= until || e->halted) return false;
    if (e->pending_irq && e->f_ie && e->pending_level > e->il) {
        e->sp -= 4;
        mem_write32(e, e->sp, e->pc);
        e->sp -= 4;
        mem_write32(e, e->sp, tp_psr(e));
        e->f_ie = 0;
        e->il = e->pending_level;
        e->pc = mem_read32(e, e->ttbr + e->pending_irq * 4u);
        e->pending_irq = 0;
    }
    e->pc &= 0x0fffffffu;
    return true;
}

#ifdef TP_PROFILE_NATIVE
bool tp_prepare(Emu *e, uint64_t until)
{
    TpNativeProfile *profile = tp_native_profile;
    if (!profile) return prepare(e, until);
    profile_sync = true;
    uint32_t start = tp_profile_clock();
    bool ready = prepare(e, until);
    tp_profile_record(profile, TP_PROF_SYNC, start);
    profile_sync = false;
    return ready;
}
#endif
