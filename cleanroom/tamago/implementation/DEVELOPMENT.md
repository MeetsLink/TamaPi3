# Tama-Go implementation journal

## 1. CPU design

The implementation starts from general 6502 instruction semantics and the
hardware and behavioral specifications supplied by the coordinator. Tests in
this directory use synthetic instruction sequences and synthetic devices.

The first decoder draft covered NMOS and CMOS instructions. After the
coordinator confirmed the target behavior, the decoder was narrowed to the
151 documented NMOS operations. Unassigned opcodes each consume one byte
and two cycles. Only meaningful data transfers reach the bus. There are
no dummy reads. All conditional branches take two clocks, indexed reads
have no page penalty and hardware interrupt entry has no extra clocks.
These are compatibility rules for this target.

The bus wraps in the specified RAM, LCD and I/O ranges. The bank latch
retains the raw byte and the selected physical bank wraps modulo 20.
The caller owns ROM and cartridge memory. The core does not allocate.

## 2. Scheduler and device model

An absolute millisecond target preserves instruction overshoot. The two
programmable timers use 1/2048 CPU clock units to exactly represent both
clock sources. Pending IRQs are masked at assertion time, wake the CPU at
the next instruction boundary and persist until acknowledged. A separate
periodic NMI can interrupt a masked CPU. The display latch is sampled at
the end of the relevant millisecond.

The DAC integrator works in thirds of a CPU clock, with 250 units in each
48 kHz sample. A low-pass stage and a DC blocker use integer arithmetic.
The I²C receiver samples on rising SCL and acknowledges on falling SCL.
The cartridge serial engine accepts read command 03 with a 24-bit address
and shares its transaction state between byte transfers and GPIO clocks.

## 3. Feedback and revisions

The coordinator supplied hardware-level discrepancies from external tests.
Early timing differences established the CPU dialect and timing above.
Subsequent corrections covered rounding the low-pass delta toward zero,
waking only at an instruction boundary, accounting for actual elapsed
clocks at the start of a millisecond when applying sleep inhibition, and
committing an EEPROM byte only at the falling edge after all eight bits.
Decimal arithmetic uses the binary result for N, Z and V.

The snapshot has a versioned little-endian wire format and an integrity
checksum. It excludes pointers, ROM data and compiler padding. Before
committing arrays the loader checks dynamic indices, oscillator phases,
clock ranges and audio state. A failed load restores the scalar region.

## 4. Local verification

The implementation author used hand-written synthetic inputs only. The
standalone test unit uses an .inc suffix to keep production source globs
free of a test entry point. From this directory, a Linux or WSL build is

```sh
cc -std=c11 -Wall -Wextra -Werror -pedantic -O2 -I../interface \
  -fsanitize=address -fsanitize=undefined -fno-sanitize-recover=all \
  cpu.c machine.c clock.c serial.c snapshot.c -x c synthetic.inc \
  -o /tmp/tg-synthetic
/tmp/tg-synthetic
```

The tests exercise every opcode's cycle count, all binary ADC/SBC inputs,
all valid packed-decimal ADC/SBC inputs, stack wrap, indirect page wrap,
interrupts, sleep, DAC output, memory banking, display latching, cartridge
transactions, EEPROM edge behavior and snapshot rollback. A replay test
starts with partially completed I²C, SPI and audio transfers and compares
both the subsequent PCM samples and the complete serialized machine state.
The suite passed under WSL with GCC 15.2, AddressSanitizer and
UndefinedBehaviorSanitizer. Hardware behavior outside the specified
register and protocol subset remains unverified.

## 5. Cartridge boundary checks

Additional synthetic probes supplied by the coordinator identified three
serial cases. The controller accepts a read command and address even with
an empty socket, then reads FF for the absent data. Continuous reads wrap
at 24 bits. With PB4 configured for output and the PB latch cleared, the
other inputs read low for both empty and populated sockets. The model
associates the pull-up with PB2 power. The added tests queue complete
transfers before draining the receive buffer. They passed alongside the
rest of the synthetic suite with both sanitizers enabled.

## 6. Event batching in the interpreter

The interpreter executes complete instructions until the next timer, frame,
half-second or millisecond boundary. A write that can change timing or DAC
output ends the batch. The scheduler settles all previous instructions,
commits the write, then advances the final instruction with its new device
state. Pending masked interrupts take a separate loop that checks I after
every instruction. The snapshot format is unchanged. Only temporary fields
in the caller-allocated machine are new, so callers must use tg_size().

An optional unity test compares each millisecond of a two-second synthetic
workload against a one-instruction scheduler, including sleep, timer reload,
masked IRQ, NMI and DAC transitions. It compares all serialized state fields
and every PCM sample. Run from this directory with

```sh
cc -std=c11 -O3 -Wall -Wextra -Werror -pedantic -I../interface \
  -DTG_UNITY_BENCH -x c synthetic.inc -o /tmp/tg-unity
/tmp/tg-unity
```

The differential test passed. A second synthetic loop with repeated DAC
and timer writes gave a combined state and PCM checksum of 6673a740 before
and after batching. WSL GCC 15.2 host CPU time for 120 million emulated
clocks was 0.827 seconds before batching and 0.253–0.289 seconds after
batching and fetch-path changes. Timing varies across runs. Device-level
throughput on ESP32-S3 requires a measurement on that target.

## 7. Shared port inputs

A separate reference-model probe established that the powered EEPROM bus level
also appears on PB7 when a cartridge is selected. A synthetic test writes
A5 to the EEPROM and reads each bit back with direction 7E and latch 07.
The input register alternates between 87 for high bits and 06 for low
bits. This passed with the full ASan and UBSan test suite.

## 8. Interpreter dispatch

The production interpreter selects a handler from the opcode just fetched.
GCC on Xtensa uses a table of relative label offsets for common cases.
Ordinary C11 builds use a switch. Both paths fall back to the full bus
handler near a page boundary and for infrequent opcodes. No ROM-derived
program is built. Bus writes update the ROM window pointers. Only the
bank number is saved. After importing session metadata the host must
rebuild the transient pointers with tg_map_code before running the next tick.

The production host also reads eeprom_written after each millisecond to
skip an unnecessary comparison of 4 KiB when no EEPROM write occurred.
The internal structure changed, so hosts allocating it must use tg_size().
