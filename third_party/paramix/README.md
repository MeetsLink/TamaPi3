# Paramix device models and reference CPU

Source is fixed at the revision in `REVISION`, copied from the existing TamaPi2
checkout. The original project is https://github.com/mameise/Paramix-Studio and
derives from https://github.com/maragotchi/tamaemu. The license is GPL-3.0 in
`core/LICENSE-tamaemu`.

The memory map, peripherals and LCD are shared by the native runtime and the
computer reference runner. `tc_cpu.c` is compiled only into the computer reference
runner. The generated game module contains scalar C register variables and
statically translated instructions.

