/*
 * clock_miyoo.c -- the CPU clock, moved between 1200 and 1500 MHz as the drawing needs it
 * (gfx_sw.c, resdin_pick, decides when).
 *
 * The PLL is set from here with the registers and the sequence of OnionOS's cpuclock, without
 * starting a program in the middle of a race: about 0.13 ms a change. Every Miyoo Mini model
 * runs at 1500 MHz. A clock the player set higher than 1200 for the whole system is never
 * lowered, and the clock found at the start is put back when the game closes.
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

#include "port_miyoo.h"

#define PLL_BASE 0x1F206000
#define PLL_K (432ull * 524288ull * 16ull)   /* MHz = PLL_K / the divider in the registers */

int port_opt_clock = 0;      /* -clock=N: a fixed clock instead (1200: never above the usual one) */
int port_clock_lo = 1200, port_clock_hi = 1200, port_clock_mhz = 1200;
unsigned port_clock_changes;
static volatile uint16_t *pll;
static int first_mhz;

static int pll_set(int mhz) {
    const uint32_t div = (uint32_t) (PLL_K / (unsigned) mhz);
    if ((pll[0x232] & 0xF) != 1)   /* (another post divider: not the clocks this sequence is for) */
        return 0;
    const double t0 = port_now_ms();
    pll[0x2A8] = 0;
    pll[0x2AE] = 0x000F;
    pll[0x2A4] = div & 0xFFFF;
    pll[0x2A6] = div >> 16;
    pll[0x2B0] = 1;
    pll[0x2B2] |= 0x1000;
    pll[0x2A8] = 1;
    while (!(pll[0x2BA] & 1))
        if (port_now_ms() - t0 > 20.0)
            return 0;
    pll[0x2A0] = div & 0xFFFF;
    pll[0x2A2] = div >> 16;
    return 1;
}

void port_clock_set(int mhz) {
    if (mhz < port_clock_lo) mhz = port_clock_lo;
    if (mhz > port_clock_hi) mhz = port_clock_hi;
    if (!pll || mhz == port_clock_mhz)
        return;
    if (!pll_set(mhz)) {
        printf("clock: o PLL nao aceitou %d MHz; fica como esta\n", mhz);
        port_clock_lo = port_clock_hi = port_clock_mhz;
        pll = NULL;
        return;
    }
    port_clock_mhz = mhz;
    port_clock_changes++;
}

void port_clock_init(void) {
    const int fd = open("/dev/mem", O_RDWR | O_SYNC);
    void *m = fd >= 0 ? mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, PLL_BASE) : MAP_FAILED;
    if (fd >= 0)
        close(fd);
    if (m == MAP_FAILED) {
        printf("clock: sem acesso ao PLL, fica como esta\n");
        return;
    }
    pll = m;
    const uint32_t div = (uint32_t) pll[0x2A4] | (uint32_t) pll[0x2A6] << 16;
    first_mhz = div ? (int) ((PLL_K + div / 2) / div) : 0;
    if ((pll[0x232] & 0xF) != 1 || first_mhz < 1100 || first_mhz > 2000) {
        printf("clock: PLL em %d MHz (divisor %d), fica como esta\n", first_mhz, pll[0x232] & 0xF);
        pll = NULL;
        return;
    }
    port_clock_mhz = first_mhz;
    port_clock_lo = first_mhz > 1200 ? first_mhz : 1200;
    port_clock_hi = port_clock_lo > 1500 ? port_clock_lo : 1500;
    if (port_opt_clock) {
        port_clock_lo = port_clock_hi = port_opt_clock;
        port_clock_set(port_opt_clock);
    }
    printf("clock: %d MHz no inicio, de %d a %d\n", first_mhz, port_clock_lo, port_clock_hi);
}

/* closing: the clock as it was found */
void port_clock_done(void) {
    if (!pll || !first_mhz)
        return;
    port_clock_lo = port_clock_hi = first_mhz;
    port_clock_set(first_mhz);
    printf("clock: de volta a %d MHz (%u mudancas)\n", port_clock_mhz, port_clock_changes);
    pll = NULL;
}
