#ifndef __CH446Q_H
#define __CH446Q_H

#include <ch32x035.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CH446Q analog crosspoint mux driver. Shifts an 8-bit address+data word
 * out over MUX.DAT/MUX.CS-CK, then pulses MUX.STB to latch it. MUX.RST/
 * MUX.STB (PA1/PA2) are always plain GPIOs, configured by Ch446q_Init()
 * and driven by it and Ch446q_Write()/Ch446q_Reset().
 *
 * ch446q.c implements this one of two ways, chosen at compile time with
 * the CH446Q_BITBANG build flag (see platformio.ini) via inline
 * #if defined(CH446Q_BITBANG):
 *
 *   - defined (THE DEFAULT - set in platformio.ini): MUX.DAT/MUX.CS-CK
 *     (PC18/PC19) are bit-banged as plain GPIOs from the main CPU. This is
 *     the backend that has been verified on hardware.
 *   - unset (THE DEFAULT): the same bits are shifted out by the CH32X035's PIOC
 *     coprocessor - faster, and with deterministic timing. Also verified on
 *     hardware, but only when built with RAM capped at 16K so the stack cannot
 *     reach the PIOC code area; this is what the release/debug environments do.
 *     See ../README.md.
 *
 * Both are written to the same wire protocol and claim the same pins.
 */

/* Configures MUX.RST/MUX.STB and MUX.DAT/MUX.CS-CK (PC18/PC19), and starts
 * the PIOC core if that's the selected backend. Call once at startup. */
/* Drive RST (PA1) high and keep it there, so every switch is off, without touching
 * the debug pins. For the first instructions of main(), before the debugger window
 * that delays Ch446q_Init(); Ch446q_Init() releases it. */
void Ch446q_HoldReset(void);
void Ch446q_Init(void);

/* Blocking: shifts one address+data word into the CH446Q (x: 0-15, y: 0-7,
 * on: connect/disconnect), then pulses MUX.STB to latch it. */
void Ch446q_Write(uint8_t x, uint8_t y, uint8_t on);

/* Pulses MUX.RST high (it is active high and idles low), clearing every
 * crosspoint (all channels disconnected). */
void Ch446q_Reset(void);

#ifdef __cplusplus
}
#endif

#endif /* __CH446Q_H */
