#include <string.h>
#include "core.h"

/* Portable snapshot format. Integer fields have explicit little-endian
 * widths. Buffer sizes come from the state declaration, and no pointer
 * or compiler-inserted padding is serialized. */
#define SCALARS(F) \
    F(cpu.cycles, 8) F(cpu.pc, 2) F(cpu.a, 1) F(cpu.x, 1) F(cpu.y, 1) \
    F(cpu.sp, 1) F(cpu.p, 1) F(cpu.bank, 1) F(cpu.sleeping, 1) F(cpu.fault, 1) \
    F(target, 8) F(awake_until, 8) F(timer[0], 8) F(timer[1], 8) \
    F(frame_left, 4) F(half_left, 4) F(sample_phase, 4) F(nmi, 1) F(keys, 1) \
    F(spi.address, 4) F(spi.stage, 1) F(spi.bits, 1) F(spi.shift, 1) \
    F(spi.miso, 1) F(spi.head, 1) F(spi.count, 1) \
    F(i2c.address, 2) F(i2c.mode, 1) F(i2c.next, 1) F(i2c.bits, 1) \
    F(i2c.shift, 1) F(i2c.pull_low, 1)
#define BUFFERS(F) F(spi.rx) F(ram) F(lcd) F(display) F(eeprom) F(io)

#define SCALAR_SIZE(field, width) + width
#define BUFFER_SIZE(field) + sizeof(((tg_state *)0)->field)
enum {
    HEADER = 8, AUDIO_STATE = 12,
    SNAPSHOT = HEADER + AUDIO_STATE SCALARS(SCALAR_SIZE) BUFFERS(BUFFER_SIZE)
};

size_t tg_snapshot_size(void) { return SNAPSHOT; }

static void put(uint8_t **dst, uint64_t value, unsigned width)
{
    for (unsigned i = 0; i < width; ++i) {
        *(*dst)++ = (uint8_t)value;
        value >>= 8;
    }
}

static uint64_t get(const uint8_t **src, unsigned width)
{
    uint64_t result = 0;
    for (unsigned i = 0; i < width; ++i)
        result |= (uint64_t)*(*src)++ << (8 * i);
    return result;
}

static int32_t signed_word(const uint8_t **src)
{
    uint32_t value = (uint32_t)get(src, 4);
    return value <= INT32_MAX ? (int32_t)value : -1 - (int32_t)~value;
}

static uint32_t checksum(const uint8_t *p)
{
    uint32_t sum = 2166136261u;
    for (size_t i = HEADER; i < SNAPSHOT; ++i)
        sum = (sum ^ p[i]) * 16777619u;
    return sum;
}

static const uint8_t format[4] = {'T', 'G', 'S', 2};

int tg_save(const tg_machine *m, void *dst, size_t bytes)
{
    if (!m || !m->rom || !dst || bytes < SNAPSHOT) return -1;
    const tg_state *s = &m->s;
    uint8_t *out = (uint8_t *)dst + HEADER;
#define STORE(field, width) put(&out, s->field, width);
    SCALARS(STORE)
#undef STORE
    put(&out, (uint32_t)s->area, 4);
    put(&out, (uint32_t)s->lowpass, 4);
    put(&out, (uint32_t)s->highpass, 4);
#define COPY(field) memcpy(out, s->field, sizeof(s->field)); out += sizeof(s->field);
    BUFFERS(COPY)
#undef COPY
    memcpy(dst, format, sizeof(format));
    out = (uint8_t *)dst + sizeof(format);
    put(&out, checksum(dst), 4);
    return 0;
}

/* Fold 16 bits at a time so the loader uses only 32-bit constant
 * remainders on embedded targets without 64-bit division. */
static int whole_millisecond(uint64_t target)
{
    uint32_t rem = (uint32_t)(target >> 32) % 4000u;
    rem = ((rem << 16) | (uint16_t)(target >> 16)) % 4000u;
    return ((rem << 16) | (uint16_t)target) % 4000u == 0;
}

static int valid(const tg_state *s)
{
    uint64_t excess = s->cpu.cycles - s->target;
    if (s->cpu.bank >= 20 || s->cpu.sleeping > 1 || s->cpu.fault ||
        s->target > UINT64_MAX - 4004000 || !whole_millisecond(s->target) || excess > 6 ||
        s->frame_left == 0 || s->frame_left > 66666 ||
        s->half_left == 0 || s->half_left > 2000000 ||
        s->timer[0] > 67108864u || s->timer[1] > UINT64_C(16384000000) ||
        s->keys > 7 || s->nmi > 1)
        return 0;
    if (s->sample_phase != 3 * excess ||
        s->area < -128 * (int)s->sample_phase ||
        s->area > 127 * (int)s->sample_phase ||
        s->lowpass < -32768 || s->lowpass > 32767 ||
        s->highpass < -131072 || s->highpass > 131072)
        return 0;
    return s->spi.stage <= 5 && s->spi.bits <= 7 && s->spi.miso <= 1 &&
           s->spi.head < sizeof(s->spi.rx) && s->spi.count <= sizeof(s->spi.rx) &&
           s->i2c.address < sizeof(s->eeprom) && s->i2c.bits <= 9 &&
           s->i2c.mode <= 5 && s->i2c.next <= 5 && s->i2c.pull_low <= 1;
}

int tg_load(tg_machine *m, const void *src, size_t bytes)
{
    if (!m || !m->rom || !src || bytes < SNAPSHOT) return -1;
    if (memcmp(src, format, sizeof(format))) return -1;
    const uint8_t *in = (const uint8_t *)src + sizeof(format);
    if (get(&in, 4) != checksum(src)) return -1;

    /* Keep only the small scalar region for rollback. Large arrays remain
     * untouched until all clocks, counters and indices have been checked. */
    tg_state *s = &m->s;
    uint8_t original[offsetof(tg_state, ram)];
    memcpy(original, s, sizeof(original));
#define RESTORE(field, width) s->field = get(&in, width);
    SCALARS(RESTORE)
#undef RESTORE
    s->area = signed_word(&in);
    s->lowpass = signed_word(&in);
    s->highpass = signed_word(&in);
    if (!valid(s)) {
        memcpy(s, original, sizeof(original));
        return -1;
    }
#define COPY(field) memcpy(s->field, in, sizeof(s->field)); in += sizeof(s->field);
    BUFFERS(COPY)
#undef COPY
    tg_map_code(m);
    m->eeprom_written = 0;
    return 0;
}
