/* Standalone test translation unit, compiled with -x c. */
#include <assert.h>
#include <string.h>
#include "core.h"

#ifdef TG_UNITY_BENCH
#include <stdio.h>
#include <time.h>
#include "machine.c"
#include "serial.c"
#include "cpu.c"
#include "clock.c"
#include "snapshot.c"
#endif

static tg_machine test;
static uint8_t image[655360];

static void reset(void)
{
    image[0x3ffc] = 0;
    image[0x3ffd] = 0xc0;
    assert(tg_init(&test, image, sizeof(image)) == 0);
}

static unsigned immediate(uint8_t op, unsigned value)
{
    test.s.cpu.pc = 0x200;
    test.s.ram[0x200] = op;
    test.s.ram[0x201] = (uint8_t)value;
    return tg_step(&test);
}

static uint8_t bcd(unsigned n)
{
    return (uint8_t)((n / 10) * 16 + n % 10);
}

static void arithmetic(void)
{
    reset();
    tg_cpu *r = &test.s.cpu;
    for (int a = 0; a < 256; ++a) {
        for (int b = 0; b < 256; ++b) {
            for (int c = 0; c < 2; ++c) {
                int sum = a + b + c;
                int diff = a - b - !c;
                int sa = a < 128 ? a : a - 256;
                int sb = b < 128 ? b : b - 256;
                int ss = sa + sb + c;
                int sd = sa - sb - !c;
                r->a = (uint8_t)a;
                r->p = P_U | c;
                assert(immediate(0x69, b) == 2);
                assert(r->a == (sum & 255));
                assert(!!(r->p & P_C) == (sum > 255));
                assert(!!(r->p & P_V) == (ss > 127 || ss < -128));
                assert(!!(r->p & P_Z) == !(sum & 255));
                assert((r->p & P_N) == (sum & P_N));
                r->a = (uint8_t)a;
                r->p = P_U | c;
                assert(immediate(0xe9, b) == 2);
                assert(r->a == (uint8_t)diff);
                assert(!!(r->p & P_C) == (diff >= 0));
                assert(!!(r->p & P_V) == (sd > 127 || sd < -128));
                assert(!!(r->p & P_Z) == !(diff & 255));
                assert((r->p & P_N) == (diff & P_N));
                if (a >= 100 || b >= 100) continue;
                int binary_sum = bcd(a) + bcd(b) + c;
                int binary_diff = bcd(a) - bcd(b) - !c;
                int left = bcd(a) < 128 ? bcd(a) : bcd(a) - 256;
                int right = bcd(b) < 128 ? bcd(b) : bcd(b) - 256;
                r->a = bcd(a);
                r->p = P_U | P_D | c;
                assert(immediate(0x69, bcd(b)) == 2);
                assert(r->a == bcd(sum % 100));
                assert(!!(r->p & P_C) == (sum >= 100));
                assert(!!(r->p & P_Z) == !(binary_sum & 255));
                assert((r->p & P_N) == (binary_sum & P_N));
                assert(!!(r->p & P_V) == (left + right + c > 127 || left + right + c < -128));
                r->a = bcd(a);
                r->p = P_U | P_D | c;
                assert(immediate(0xe9, bcd(b)) == 2);
                assert(r->a == bcd((diff + 100) % 100));
                assert(!!(r->p & P_C) == (diff >= 0));
                assert(!!(r->p & P_Z) == !(binary_diff & 255));
                assert((r->p & P_N) == (binary_diff & P_N));
                assert(!!(r->p & P_V) == (left - right - !c > 127 || left - right - !c < -128));
            }
        }
    }
}

static void flow(void)
{
    reset();
    tg_cpu *r = &test.s.cpu;
    assert(r->pc == 0xc000 && r->sp == 0xff && r->p == 0x24);
    assert(immediate(0xd0, 0xf0) == 2 && r->pc == 0x1f2);
    assert(immediate(0xf0, 0xf0) == 2 && r->pc == 0x202);
    assert(immediate(0xd0, 0x01) == 2 && r->pc == 0x203);
    assert(immediate(0x80, 0xf0) == 2 && r->pc == 0x201);
    test.s.ram[255] = 255;
    test.s.ram[0] = 3;
    test.s.ram[0x400] = 0x90;
    r->y = 1;
    assert(immediate(0xb1, 255) == 5 && r->a == 0x90);
    r->sp = 0; /* check stack wrap */
    r->p = P_D | P_U;
    image[0x3ffa] = 0x40;
    image[0x3ffb] = 0x02;
    assert(tg_interrupt(&test, 0xfffa, 0) == 0);
    assert(r->sp == 0xfd && r->pc == 0x240);
    assert(test.s.ram[0x100] == 2 && test.s.ram[0x1ff] == 2);
    assert(r->p == (P_D | P_U));
    test.s.ram[0x240] = 0x40;
    assert(tg_step(&test) == 6 && r->pc == 0x202 && r->sp == 0);
    assert(r->p == (P_D | P_U));
    test.s.ram[0x202] = 3;
    test.s.ram[0x3ff] = 0x23;
    test.s.ram[0x300] = 0x45;
    assert(immediate(0x6c, 0xff) == 5 && r->pc == 0x4523);
}

static void machine(void)
{
    reset();
    static uint8_t snapshot[sizeof(test) + 128];
    tg_cpu before, after;
    image[0] = 0x4c;
    image[1] = 0;
    image[2] = 0xc0;
    image[0x8000] = 0x11;
    tg_write(&test, 0x3000, 1);
    assert(tg_read(&test, 0x4000) == 0x11);
    assert(tg_read(&test, 0xc000) == 0x4c);
    assert(!tg_tick(&test, 7, NULL));
    assert(test.s.cpu.cycles == 4002);
    assert(!tg_tick(&test, 7, NULL));
    assert(test.s.cpu.cycles == 8001);
    assert(!tg_tick(&test, 7, NULL));
    assert(test.s.cpu.cycles == 12000);
    assert((tg_read(&test, 0x3012) & 7) == 0);
    assert(tg_snapshot_size() <= sizeof(snapshot));
    tg_inspect(&test, &before);
    assert(!tg_save(&test, snapshot, sizeof(snapshot)));
    tg_write(&test, 0x3001, 7);
    tg_write(&test, 0x1041, 0xa5);
    for (int i = 0; i < 20; ++i) assert(!tg_tick(&test, 0, NULL));
    assert(tg_display(&test)[0x41] == 0xa5);
    assert(!tg_load(&test, snapshot, sizeof(snapshot)));
    tg_inspect(&test, &after);
    assert(after.cycles == before.cycles && after.pc == before.pc);
    assert(!after.sleeping && !tg_lcd(&test)[0x41]);
}

static void pb(uint8_t data)
{
    tg_write(&test, 0x3016, data);
}

static void start(void)
{
    pb(5); pb(7); pb(6); pb(4);
}

static void stop(void)
{
    pb(4); pb(6); pb(7);
}

static int send_i2c(uint8_t data)
{
    uint8_t direction = tg_read(&test, 0x3015);
    for (unsigned mask = 128; mask; mask >>= 1) {
        uint8_t pins = 4 | !!(data & mask);
        pb(pins); pb(pins | 2); pb(pins);
    }
    tg_write(&test, 0x3015, direction & ~1);
    pb(7);
    int ack = !(tg_read(&test, 0x3016) & 1);
    pb(5);
    tg_write(&test, 0x3015, direction);
    return ack;
}

static uint8_t read_i2c(int last)
{
    uint8_t data = 0;
    tg_write(&test, 0x3015, 6);
    for (int i = 0; i < 8; ++i) {
        pb(7);
        data = (uint8_t)((data << 1) | (tg_read(&test, 0x3016) & 1));
        pb(5);
    }
    tg_write(&test, 0x3015, 7);
    pb(4 | last); pb(6 | last); pb(4 | last);
    return data;
}

static uint8_t transfer(uint8_t data)
{
    tg_write(&test, 0x30b3, data);
    return tg_read(&test, 0x30b6);
}

static void ports(void)
{
    static const uint8_t chip[3] = {0, 0x47, 0x95};
    reset();
    pb(7);
    tg_write(&test, 0x3015, 7);
    start();
    assert(!send_i2c(0xb0));
    stop();
    start();
    assert(send_i2c(0xa0) && send_i2c(0x09) && send_i2c(0xfe));
    assert(send_i2c(0x83) && send_i2c(0x24));
    stop();
    assert(tg_eeprom(&test)[0x9fe] == 0x83);
    start();
    assert(send_i2c(0xa0) && send_i2c(0x09) && send_i2c(0xfe));
    start();
    assert(send_i2c(0xa1));
    assert(read_i2c(0) == 0x83 && read_i2c(1) == 0x24);
    stop();
    start();
    assert(send_i2c(0xae) && send_i2c(0x0f) && send_i2c(0xff));
    for (int bit = 0; bit < 7; ++bit) { pb(5); pb(7); pb(5); }
    pb(7);
    assert(tg_eeprom(&test)[4095] == 0);
    test.eeprom_written = 0;
    pb(5);
    assert(test.eeprom_written);
    assert(tg_eeprom(&test)[4095] == 255 && test.s.i2c.address == 0);
    tg_write(&test, 0x3015, 6);
    pb(7);
    assert(tg_read(&test, 0x3016) == 6);
    pb(5);
    tg_write(&test, 0x3015, 7);
    stop();
    assert(!tg_tick(&test, 0, NULL));
    assert(!test.eeprom_written);
    tg_attach(&test, chip, sizeof(chip));
    pb(0x10);
    tg_write(&test, 0x3015, 0x10);
    assert(transfer(3) == 0xff);
    pb(0);
    assert(!transfer(3) && !transfer(0) && !transfer(0) && !transfer(1));
    assert(transfer(0) == 0x47 && transfer(0) == 0x95 && transfer(0) == 0);
    pb(0x10);
    pb(0);
    assert(transfer(0x29) == 0x29);
    tg_attach(&test, NULL, 0);
    assert(transfer(0x29) == 0xff);
}

static void restore_checks(void)
{
    static uint8_t snapshot[sizeof(test) + 128];
    reset();
    assert(!tg_save(&test, snapshot, sizeof(snapshot)));
    snapshot[tg_snapshot_size() - 1] ^= 1;
    assert(tg_load(&test, snapshot, sizeof(snapshot)) != 0);
    assert(tg_load(&test, snapshot, tg_snapshot_size() - 1) != 0);
    test.s.i2c.address = 4096;
    assert(!tg_save(&test, snapshot, sizeof(snapshot)));
    reset();
    test.s.ram[0] = 1;
    test.s.cpu.x = 3;
    assert(tg_load(&test, snapshot, sizeof(snapshot)) != 0);
    assert(!test.s.i2c.address && test.s.cpu.x == 3 && test.s.ram[0] == 1);

    static const uint64_t targets[] = {
        UINT64_C(4294968000), UINT64_C(18446744073600000000)
    };
    for (unsigned i = 0; i < sizeof(targets) / sizeof(targets[0]); ++i) {
        reset();
        test.s.cpu.cycles = test.s.target = targets[i];
        test.s.timer[0] = 1;
        test.s.io[0x31] = 0x20;
        test.s.io[0x32] = test.s.io[0x33] = 255;
        image[0] = 0; /* Seven-clock BRK crosses the one-unit deadline. */
        assert(!tg_save(&test, snapshot, sizeof(snapshot)));
        assert(!tg_load(&test, snapshot, sizeof(snapshot)));
        assert(!tg_tick(&test, 0, NULL));
        assert(test.s.timer[0] > 0 && test.s.timer[0] <= 8 * 2048);
        ++test.s.target;
        ++test.s.cpu.cycles;
        assert(!tg_save(&test, snapshot, sizeof(snapshot)));
        assert(tg_load(&test, snapshot, sizeof(snapshot)) != 0);
    }
}

static void devices(void)
{
    reset();
    image[0] = 0x4c;
    image[1] = 0;
    image[2] = 0xc0;
    tg_write(&test, 0x3070, 0x80);
    tg_write(&test, 0x3032, 0xe0);
    tg_write(&test, 0x3033, 0xff);
    tg_write(&test, 0x3031, 0x22);
    assert(test.s.timer[1] == UINT64_C(16384000000));
    tg_write(&test, 0x3001, 7);
    assert(test.s.cpu.sleeping);
    int16_t samples[48];
    tg_write(&test, 0x3060, 1);
    tg_write(&test, 0x3065, 2);
    assert(!tg_tick(&test, 0, samples));
    assert(samples[0] == 128 && samples[1] == 191);
    assert(!test.s.cpu.sleeping);
    assert(tg_read(&test, 0x3073) == 0x80);
    tg_write(&test, 0x3073, 0x80);
    assert(!tg_read(&test, 0x3073));

    reset();
    tg_write(&test, 0x3001, 7);
    tg_write(&test, 0x3071, 4);
    for (unsigned ms = 0; ms < 500; ++ms)
        assert(!tg_tick(&test, 0, NULL));
    assert(test.s.cpu.sleeping && tg_read(&test, 0x3074) == 4);
    tg_write(&test, 0x3071, 0);
    assert(!tg_tick(&test, 0, NULL));
    assert(!test.s.cpu.sleeping);
}

static void instruction_times(void)
{
    /* A dot denotes a single-byte unassigned opcode. */
    static const char durations[16][17] = {
        "76...35.322..46.",
        "25...46.24...47.",
        "66..335.422.446.",
        "25...46.24...47.",
        "66...35.322.346.",
        "25...46.24...47.",
        "66...35.422.546.",
        "25...46.24...47.",
        ".6..333.2.2.444.",
        "26..444.252..5..",
        "262.333.222.444.",
        "25..444.242.444.",
        "26..335.222.446.",
        "25...46.24...47.",
        "26..335.222.446.",
        "25...46.24...47.",
    };
    unsigned documented = 0;
    for (unsigned op = 0; op < 256; ++op) {
        reset();
        char entry = durations[op >> 4][op & 15];
        unsigned clocks = immediate((uint8_t)op, 0x35);
        if (entry == '.') {
            assert(clocks == 2 && test.s.cpu.pc == 0x201);
            assert(test.s.cpu.a == 0 && test.s.cpu.x == 0 && test.s.cpu.y == 0);
            assert(test.s.cpu.sp == 255 && test.s.cpu.p == 0x24);
        } else {
            ++documented;
            assert(clocks == (unsigned)(entry - '0'));
        }
    }
    assert(documented == 151);
}

static void replay(void)
{
    static const uint8_t chip[5] = {25, 66, 87, 0x20, 0xb4};
    static uint8_t begin[sizeof(test) + 128], end[2][sizeof(test) + 128];
    int16_t pcm[2][48];

    reset();
    image[0] = 0x4c;
    image[1] = 0;
    image[2] = 0xc0;
    tg_attach(&test, chip, sizeof(chip));
    tg_write(&test, 0x3060, 0x99);
    tg_write(&test, 0x3065, 2);
    tg_write(&test, 0x3030, 1);
    tg_write(&test, 0x3031, 2);
    assert(!tg_tick(&test, 0, NULL));
    assert(test.s.sample_phase && test.s.timer[1]);
    pb(0x17);
    tg_write(&test, 0x3015, 0x17);
    pb(7);
    start();
    assert(send_i2c(0xa0) && send_i2c(0x04));
    assert(!transfer(3) && !transfer(0));
    assert(!tg_save(&test, begin, sizeof(begin)));

    for (unsigned pass = 0; pass < 2; ++pass) {
        if (pass) assert(!tg_load(&test, begin, sizeof(begin)));
        assert(!transfer(0) && !transfer(3));
        assert(transfer(0) == 0x20 && transfer(0) == 0xb4);
        assert(send_i2c(0x79) && send_i2c(0xe6));
        stop();
        assert(tg_eeprom(&test)[0x479] == 0xe6);
        tg_write(&test, 0x3060, 0x29);
        assert(!tg_tick(&test, 3, pcm[pass]));
        assert(!tg_save(&test, end[pass], sizeof(end[pass])));
    }
    assert(!memcmp(end[0], end[1], tg_snapshot_size()));
    assert(!memcmp(pcm[0], pcm[1], sizeof(pcm[0])));
}

static void spi_boundaries(void)
{
    static const uint8_t no_chip[] = {3, 0, 0, 0x14, 0};
    static const uint8_t wrap[] = {3, 0xff, 0xff, 0xff, 0, 0, 0};
    static const uint8_t chip[] = {0x97, 0x34};
    reset();
    tg_write(&test, 0x3015, 0x10);
    pb(0x10);
    pb(0);
    assert(tg_read(&test, 0x3016) == 0);
    for (size_t i = 0; i < sizeof(no_chip); ++i)
        tg_write(&test, 0x30b3, no_chip[i]);
    for (unsigned i = 0; i < 4; ++i) assert(tg_read(&test, 0x30b6) == 0);
    assert(tg_read(&test, 0x30b6) == 0xff);
    assert(tg_read(&test, 0x3016) == 0);

    tg_attach(&test, chip, sizeof(chip));
    pb(0x10);
    pb(0);
    assert(tg_read(&test, 0x3016) == 0);
    for (size_t i = 0; i < sizeof(wrap); ++i)
        tg_write(&test, 0x30b3, wrap[i]);
    for (unsigned i = 0; i < 5; ++i) assert(tg_read(&test, 0x30b6) == 0);
    assert(tg_read(&test, 0x30b6) == chip[0]);
    assert(tg_read(&test, 0x30b6) == chip[1]);
    assert(tg_read(&test, 0x30b6) == 0xff);
    assert(tg_read(&test, 0x3016) == 0);
}

#ifdef TG_UNITY_BENCH
static void benchmark(void)
{
    static const uint8_t loop[] = {
        0xe8, 0x86, 0x30, 0x8e, 0x60, 0x30, 0x8a, 0x69, 0x87, 0x85, 0x31,
        0x8d, 0x33, 0x30, 0xa0, 0x20, 0x45, 0x30, 0x65, 0x31, 0x88,
        0xd0, 0xf9, 0x84, 0x32, 0x8d, 0x32, 0x30, 0x4c, 0x00, 0xc0
    };
    static uint8_t state[sizeof(test) + 128];
    memcpy(image, loop, sizeof(loop));
    reset();
    tg_write(&test, 0x3065, 2);
    tg_write(&test, 0x3031, 0x22);
    tg_write(&test, 0x3034, 0xbb);
    tg_write(&test, 0x3035, 0xff);
    tg_write(&test, 0x3030, 1);
    unsigned sum = 0;
    for (unsigned ms = 0; ms < 2000; ++ms) {
        int16_t pcm[48];
        assert(!tg_tick(&test, (ms / 33) & 7, pcm));
        assert(!tg_save(&test, state, sizeof(state)));
        for (unsigned j = 0; j < tg_snapshot_size(); ++j) sum = sum * 257u + state[j];
        for (unsigned j = 0; j < 48; ++j) sum = sum * 257u + (uint16_t)pcm[j];
    }
    printf("2s state and PCM checksum %08x\n", sum);
    clock_t t = clock();
    for (unsigned ms = 0; ms < 30000; ++ms)
        assert(!tg_tick(&test, 0, NULL));
    printf("120M emulated cycles %.3f s\n", (double)(clock() - t) / CLOCKS_PER_SEC);
}
#endif

#ifdef TG_UNITY_BENCH
/* A deliberately slow, single-instruction timeline for verifying the
 * scheduler. It shares CPU and device behavior, but never batches and
 * only visits the zero-key path used by this differential test. */
static void single_steps(tg_machine *m, int16_t pcm[48])
{
    tg_state *s = &m->s;
    int latch = !s->target;
    s->target += CLOCKS_PER_MS;
    unsigned count = 0;
    while (s->cpu.cycles < s->target) {
        interrupts(m);
        unsigned clocks = s->cpu.sleeping ? 1 : tg_step(m);
        count = audio(s, clocks, pcm, count);
        s->cpu.cycles += clocks;
        timer_advance(s, 0, clocks);
        timer_advance(s, 1, clocks);
        if (s->frame_left <= clocks) {
            s->frame_left += FRAME_CLOCKS;
            latch = 1;
            tg_request(s, 10);
            if (s->io[0x76] & 2) s->nmi = 1;
        }
        if (s->half_left <= clocks) {
            s->half_left += HALF_CLOCKS;
            tg_request(s, 13);
        }
        s->frame_left -= clocks;
        s->half_left -= clocks;
    }
    if (latch) memcpy(s->display, s->lcd, sizeof(s->display));
    assert(count == 48);
}

static void compare_timeline(void)
{
    static tg_machine slow;
    static const uint8_t loop[] = {
        0x58, 0xe8, 0x8e, 0x60, 0x30, 0x8e, 0x32, 0x30,
        0x8e, 0x00, 0x10, 0x78, 0xa9, 0xff, 0x8d, 0x33, 0x30,
        0xa9, 0x07, 0x8d, 0x01, 0x30, 0x58, 0x4c, 0x00, 0xc0
    };
    static const uint8_t handler[] = {
        0x48, 0xa9, 0xff, 0x8d, 0x73, 0x30,
        0x8d, 0x74, 0x30, 0x68, 0x40
    };
    memcpy(image, loop, sizeof(loop));
    memcpy(image + 0x100, handler, sizeof(handler));
    for (unsigned off = 0x3fc0; off <= 0x3fde; off += 2) {
        image[off] = 0;
        image[off + 1] = 0xc1;
    }
    image[0x3ffa] = 0x40;
    image[0x3ffb] = 0xc1;
    image[0x140] = 0x40;
    reset();
    tg_write(&test, 0x3065, 2);
    tg_write(&test, 0x3031, 0x22);
    tg_write(&test, 0x3034, 0xbb);
    tg_write(&test, 0x3035, 0xff);
    tg_write(&test, 0x3030, 1);
    tg_write(&test, 0x3070, 0x80);
    tg_write(&test, 0x3071, 0x2c);
    tg_write(&test, 0x3076, 2);
    slow = test;
    for (unsigned ms = 0; ms < 2000; ++ms) {
        int16_t a[48], b[48];
        assert(!tg_tick(&test, 0, a));
        single_steps(&slow, b);
        assert(!memcmp(a, b, sizeof(a)));
        assert(!memcmp(&test.s, &slow.s, sizeof(test.s)));
    }
}
#endif

static void shared_port_inputs(void)
{
    static const uint8_t chip[1] = {0};
    reset();
    tg_attach(&test, chip, sizeof(chip));
    pb(7);
    tg_write(&test, 0x3015, 0x7f);
    start();
    assert(send_i2c(0xa0) && send_i2c(0) && send_i2c(0));
    assert(send_i2c(0xa5));
    stop();
    start();
    assert(send_i2c(0xa0) && send_i2c(0) && send_i2c(0));
    start();
    assert(send_i2c(0xa1));
    tg_write(&test, 0x3015, 0x7e);
    for (unsigned mask = 128; mask; mask >>= 1) {
        pb(7);
        assert(tg_read(&test, 0x3016) == ((0xa5 & mask) ? 0x87 : 0x06));
        pb(5);
    }
    pb(7);
    pb(5);
    tg_write(&test, 0x3015, 0x7f);
    stop();
}

/* Execute each opcode with and without the direct ROM window. */
static void compare_fetch_paths(void)
{
    static tg_machine slow;
    static const uint16_t pc[] = {0xd200, 0x5200, 0x9200, 0xbfff, 0xffff};
    static const uint8_t high[] = {0, 0x10, 0x30, 0xc1};
    static uint8_t snapshot[sizeof(test) + 128];
    for (unsigned bank = 0; bank < sizeof(pc) / sizeof(pc[0]); ++bank) {
        for (unsigned op = 0; op < 256; ++op) {
            for (unsigned k = 0; k < sizeof(high); ++k) {
                reset();
                tg_write(&test, 0x3000, 1);
                test.s.cpu.pc = pc[bank];
                test.s.cpu.p = (uint8_t)(0x20 | 7 * k);
                test.s.cpu.a = (uint8_t)(op + k);
                test.s.cpu.sp = (uint8_t)(k - 1);
                test.s.ram[0x16] = 0xfe;
                uint8_t bytes[] = {(uint8_t)op, 0x16, high[k]};
                for (unsigned i = 0; i < 3; ++i) {
                    uint16_t a = (uint16_t)(pc[bank] + i);
                    if (a >= 0xc000) image[a - 0xc000] = bytes[i];
                    else if (a >= 0x4000) image[0x8000u + a - 0x4000u] = bytes[i];
                    else test.s.ram[a] = bytes[i];
                }
                slow = test;
                memset(slow.code, 0, sizeof(slow.code));
                assert(tg_step(&test) == tg_step(&slow));
                assert(!memcmp(&test.s, &slow.s, sizeof(test.s)));
            }
        }
    }
    reset();
    image[0x8000] = 0xa9;
    image[0x8001] = 0xab;
    test.s.cpu.pc = 0x4000;
    tg_write(&test, 0x3000, 1);
    assert(!tg_save(&test, snapshot, sizeof(snapshot)));
    tg_write(&test, 0x3000, 0);
    assert(!tg_load(&test, snapshot, sizeof(snapshot)));
    assert(tg_step(&test) == 2 && test.s.cpu.a == 0xab);
}

int main(void)
{
    arithmetic();
    instruction_times();
    flow();
    machine();
    ports();
    spi_boundaries();
    shared_port_inputs();
    restore_checks();
    devices();
    replay();
    compare_fetch_paths();
#ifdef TG_UNITY_BENCH
    benchmark();
    compare_timeline();
#endif
    return 0;
}
