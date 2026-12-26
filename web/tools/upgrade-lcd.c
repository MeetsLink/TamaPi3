// Freestanding ESP32-S3 display handoff. Called once by the ROM before the
// standard esptool-js stub. No flash, interrupts, RTOS or USB driver required.
#include <stdint.h>
#include "upgrade_image.h"
#define REG(addr) (*(volatile uint32_t *)(addr))
#define GPIO 0x60004000u
#define SET1 REG(GPIO+0x14)
#define CLR1 REG(GPIO+0x18)
#define CS (1u<<21)
#define CLK (1u<<(38-32))
#define MOSI (1u<<(39-32))
#define RESET (1u<<(40-32))
#define DC (1u<<(45-32))
#define LIGHT (1u<<(46-32))
extern void ets_delay_us(uint32_t);
extern void flasher_entry(void);
static void output(unsigned pin) {
    // IO_MUX GPIO function, push-pull, software output via GPIO matrix.
    REG(0x60009004u+pin*4)=(1u<<12)|(2u<<10);
    REG(GPIO+0x554+pin*4)=256;
}
static inline __attribute__((always_inline)) void send(unsigned value,unsigned bit) {
    do {
        CLR1=CLK;
        if (value&bit) SET1=MOSI; else CLR1=MOSI;
        SET1=CLK;
    } while ((bit>>=1));
}
static void command(unsigned cmd) {
    CLR1=DC;
    send(cmd,128);
    SET1=DC;
}
void lcd_start(void) {
    REG(GPIO+0x08)=CS;
    SET1=RESET|DC;
    CLR1=LIGHT|CLK|MOSI;
    output(21); output(38); output(39); output(40); output(45); output(46);
    REG(GPIO+0x24)=CS;
    REG(GPIO+0x30)=CLK|MOSI|RESET|DC|LIGHT;
    CLR1=RESET;
    ets_delay_us(12000);
    SET1=RESET;
    ets_delay_us(125000);
    REG(GPIO+0x0c)=CS;
    command(0x11);
    ets_delay_us(125000);
    command(0x36); send(0,128);
    command(0x3a); send(0x55,128);
    command(0x21);
    command(0x2a); send(0,32768); send(239,32768);
    command(0x2b); send(0,32768); send(239,32768);
    command(0x2c);
    for (unsigned n=0;n<sizeof upgradeRuns/sizeof upgradeRuns[0];++n) {
        unsigned run=upgradeRuns[n];
        unsigned color=upgradeColors[run>>12];
        for (unsigned i=run&4095;i;i--) send(color,32768);
    }
    command(0x29);
    REG(GPIO+0x08)=CS;
    SET1=LIGHT;
    flasher_entry();
}
