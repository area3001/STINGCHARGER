#ifndef __CH446Q_PIOC_H
#define __CH446Q_PIOC_H

#include <ch32x035.h>

#ifdef __cplusplus
extern "C" {
#endif

/* PIOC-based CH446Q driver: shifts the 8-bit address+data word out over
 * IO0/IO1 (PC18/PC19 = MUX.DAT/MUX.CS-CK) using the PIOC coprocessor
 * instead of bit-banging it on the main CPU. MUX.STB/MUX.RST are still
 * ordinary GPIOs, driven by the caller (see ../src/main.c's Mux_Reset()
 * and the STB pulse in Ch446q_PIOC_Write()).
 *
 * See ../pioc/README.md: this needs ch446q_pioc_inc.h, which does not
 * exist until you assemble ch446q_pioc.asm with WCH's PIOC toolchain.
 */

/* Loads the PIOC program, configures PC18/PC19, and starts the PIOC core.
 * Call once at startup, in place of (or alongside) Mux_GPIO_Init(). */
void Ch446q_PIOC_Init(void);

/* Blocking: shifts one address+data word into the CH446Q (x: 0-15, y: 0-7,
 * on: connect/disconnect), then pulses MUX.STB to latch it. Same semantics
 * as main.c's Mux_Write(), just clocked out by PIOC instead of the CPU. */
void Ch446q_PIOC_Write(uint8_t x, uint8_t y, uint8_t on);

#ifdef __cplusplus
}
#endif

#endif /* __CH446Q_PIOC_H */
