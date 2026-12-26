/* Launcher ABI 1 saves the entire a0ram array. Keep the original byte
 * ranges for RAM, LCD, ports and EEPROM, including RAMDUMP compatibility.
 * The launcher verifies the outer session CRC. Never persist host pointers. */
enum {
    TG_RAM = 0, TG_LCD = 1536, TG_IO = 2048, TG_NV = 2304, TG_FRAME = 6656,
    TG_VERSION = 7232, TG_CHIP = 7316, TG_META = 7320,
    TG_META_LEN = offsetof(tg_state, ram)
};
_Static_assert(TG_META + TG_META_LEN <= A0RAM_MAX && TG_META_LEN == 120 &&
               offsetof(tg_state, target) == 24 && offsetof(tg_state, spi) == 84 &&
               offsetof(tg_state, i2c) == 112, "Check v2 metadata layout on this target");

static bool migrate_v1(tg_machine *m, const uint8_t *raw, const Emu *e)
{
    tg_state *s = &m->s;
    /* Copy only the small tail. No unaligned cast and no large stack copy. */
    const size_t tail = offsetof(TpGoV1, anchor);
    uint8_t fields[sizeof(TpGoV1) - offsetof(TpGoV1, anchor)];
    memcpy(fields, raw + tail, sizeof fields);
#define V1(field, dst) memcpy(&(dst), fields + offsetof(TpGoV1, field) - tail, sizeof(dst))
    TpGoV1Regs r;
    TpGoV1Pins b;
    uint64_t anchor, rendered, fraction, deadline[2];
    int64_t integral;
    uint32_t refresh, half, inhibit, transfers, address;
    int32_t window, remaining;
    V1(r,r); V1(bus,b); V1(anchor,anchor); V1(rendered,rendered);
    V1(fraction,fraction); V1(integral,integral); V1(deadline,deadline);
    V1(refresh,refresh); V1(half_second,half); V1(inhibit,inhibit);
    V1(window,window); V1(remaining,remaining); V1(address,address); V1(transfers,transfers);
    if (r.pc != e->pc || b.bit > 8 || b.phase > 4 || fraction >= 250 ||
        remaining < 1 || window < remaining || window > 0x3fffffff ||
        anchor + (window - remaining) != e->cycles || rendered != 3 * e->cycles ||
        integral < -32000 || integral > 32000 || inhibit > 4000000 ||
        refresh >= 66666 || half >= 2000000) return false;
    memset(s, 0, TG_META_LEN);
    V1(filtered,s->lowpass); V1(output,s->highpass);
#undef V1
    s->cpu.cycles = e->cycles;
    s->target = e->last_tick;
    s->cpu.pc = r.pc;
    s->cpu.a = r.a; s->cpu.x = r.x; s->cpu.y = r.y; s->cpu.sp = r.sp;
    s->cpu.bank = b.bank;
    s->cpu.sleeping = b.sleeping;
    s->cpu.p = P_U | (b.negative & P_N) | (b.overflow ? P_V : 0) |
        (b.decimal ? P_D : 0) | (b.masked ? P_I : 0) | (b.zero ? 0 : P_Z) | !!b.carry;
    s->frame_left = 66666 - refresh;
    s->half_left = 2000000 - half;
    s->awake_until = e->cycles + inhibit;
    s->keys = (b.pins ^ 7) & 7;
    s->sample_phase = fraction;
    s->area = (int32_t)integral;
    for (unsigned i = 0; i < 2; ++i) {
        if (!b.enabled[i]) continue;
        uint64_t delta = deadline[i] - (e->cycles << 16);
        if (!delta || (delta & 31)) return false;
        s->timer[i] = delta >> 5;
    }
    /* Convert partially completed serial transfers when upgrading in place. */
    s->i2c.address = b.cursor & 4095;
    s->i2c.mode = b.phase == 2 ? (b.address_length ? ADDR_LOW : ADDR_HIGH) :
        b.phase == 3 ? READ_DATA : b.phase == 4 ? WRITE_DATA : b.phase;
    s->i2c.bits = b.bit + !!b.scl;
    s->i2c.shift = b.incoming;
    s->i2c.pull_low = !b.reply;
    if (s->i2c.mode == ADDR_LOW) s->i2c.address = (b.cursor & 15) << 8;
    if (s->i2c.mode && b.bit == 8 && s->i2c.mode != READ_DATA)
        s->i2c.next = receive(m);
    if (!b.selected_high && transfers) {
        s->spi.stage = !b.reading ? ECHO : transfers < 4 ? transfers : STREAM;
        s->spi.address = (address + (transfers > 4 ? transfers - 4 : 0)) & 0xffffff;
        s->spi.count = (uint8_t)(b.tail - b.head);
        if (s->spi.count > sizeof s->spi.rx) return false;
        for (unsigned i = 0; i < s->spi.count; ++i)
            s->spi.rx[i] = raw[6400 + (uint8_t)(b.head + i)];
    }
    return true;
}

static bool resume_state(Emu *e)
{
    tg_state *s = &machine.s;
    const uint8_t *raw = e->a0ram;
    uint32_t version;
    memcpy(&version, raw + TG_VERSION, sizeof version);
    if (version != 1 && version != 2) return false;
    memcpy(s->ram, raw + TG_RAM, sizeof s->ram);
    memcpy(s->lcd, raw + TG_LCD, sizeof s->lcd);
    memcpy(s->io, raw + TG_IO, sizeof s->io);
    memcpy(s->eeprom, raw + TG_NV, sizeof s->eeprom);
    memcpy(s->display, raw + TG_FRAME, sizeof s->display);
    if (version == 2) memcpy(s, raw + TG_META, TG_META_LEN);
    else if (!migrate_v1(&machine, raw, e)) return false;
    if (!valid(s) || s->cpu.cycles != e->cycles || s->cpu.pc != e->pc ||
        s->target != e->last_tick) return false;
    machine.rom = e->rom;
    machine.rom_len = TP_TAMAGO_ROM_BYTES;
    machine.batch_limit = 0;
    tg_map_code(&machine);
    return true;
}

void tp_tamago_run(Emu *e, uint8_t buttons, int16_t *samples)
{
    tg_state *s = &machine.s;
    uint8_t *raw = e->a0ram;
    const uint8_t id = figure ? figure[20] : 0;
    const bool fresh = !e->cycles;
    if (e->cycles ? !resume_state(e) : tg_init(&machine, e->rom, TP_TAMAGO_ROM_BYTES) != 0)
        goto invalid;
    machine.chip = figure;
    machine.chip_len = figure_size;
    if (raw[TG_CHIP] != id) tg_serial_reset(&machine);
    const uint32_t frame_before = s->frame_left;
    e->btn_mask = buttons & 7;
    if (tg_tick(&machine, e->btn_mask, samples)) goto invalid;
    e->cycles = s->cpu.cycles;
    e->last_tick = s->target;
    e->pc = s->cpu.pc;
    if (!e->lcd.disp_on || ((fresh || s->frame_left > frame_before) &&
                            memcmp(raw + TG_FRAME, s->display, sizeof s->display))) {
        present(e);
        memcpy(raw + TG_FRAME, s->display, sizeof s->display);
    }
    if ((fresh || raw[TG_VERSION] == 1 || machine.eeprom_written) &&
        memcmp(raw + TG_NV, s->eeprom, sizeof s->eeprom)) {
        e->flash_dirty = true;
        memcpy(raw + TG_NV, s->eeprom, sizeof s->eeprom);
    }
    memcpy(raw + TG_RAM, s->ram, sizeof s->ram);
    memcpy(raw + TG_LCD, s->lcd, sizeof s->lcd);
    memcpy(raw + TG_IO, s->io, sizeof s->io);
    memcpy(raw + TG_META, s, TG_META_LEN);
    const uint32_t version = 2;
    memcpy(raw + TG_VERSION, &version, sizeof version);
    raw[TG_CHIP] = id;
    return;
invalid:
    tp_fail(e, e->pc, TP_STOP_TAMAGO_STATE);
    memset(samples, 0, 48 * sizeof *samples);
}
