#include "ch446q.h"

#include "debug.h" /* Delay_Us() */

/* MUX.RST/MUX.STB: ordinary GPIOs regardless of backend - PIOC only ever
 * drives DAT/CS-CK (IO0/IO1), never these two. */
#define MUX_RST_PORT GPIOA /* PA1 */
#define MUX_RST_PIN  GPIO_Pin_1
#define MUX_STB_PORT GPIOA /* PA2 */
#define MUX_STB_PIN  GPIO_Pin_2

/* MUX.DAT/MUX.CS-CK: same two pins either way - AF_PP for PIOC (the
 * default) or plain Out_PP GPIOs for the CH446Q_BITBANG fallback, see the
 * #if/#else branches below. */
#define MUX_DAT_PORT  GPIOC /* PC18 */
#define MUX_DAT_PIN   GPIO_Pin_18
#define MUX_CSCK_PORT GPIOC /* PC19 */
#define MUX_CSCK_PIN  GPIO_Pin_19

#if !defined(CH446Q_BITBANG)
#include <PIOC_SFR.h>
#include <string.h>

/* The PIOC's clock enable, bit 13 of RCC->AHBPCENR. WCH's SDK V1.9 named it
 * RCC_AHBPeriph_IO2W; V2.2 dropped the name, though the bit is unchanged. */
#ifndef RCC_AHBPeriph_IO2W
#define RCC_AHBPeriph_IO2W ((uint32_t)0x00002000)
#endif

/* Generated from ch446q_pioc.asm by extra_script.py (see library.json and
 * README.md) into the build directory, which is added to the include path
 * for this reason - not checked into the repo. */
static const unsigned char PIOC_CH446Q_CODE[] =
#include "ch446q_pioc_inc.h"
    ;

#endif

void Ch446q_HoldReset(void)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_Out_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_InitStructure.GPIO_Pin = MUX_RST_PIN;
    GPIO_Init(MUX_RST_PORT, &GPIO_InitStructure);
    GPIO_WriteBit(MUX_RST_PORT, MUX_RST_PIN, Bit_SET); /* active high: all switches off */
}

void Ch446q_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOC | RCC_APB2Periph_AFIO, ENABLE);
#if !defined(CH446Q_BITBANG)
    RCC_AHBPeriphClockCmd(RCC_AHBPeriph_IO2W, ENABLE);
#endif

    /* MUX.RST/MUX.STB configured as ordinary push-pull GPIO outputs */
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_Out_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_InitStructure.GPIO_Pin = MUX_RST_PIN | MUX_STB_PIN;
    GPIO_Init(MUX_RST_PORT, &GPIO_InitStructure);

    /* RST is ACTIVE HIGH, so it idles LOW. CH446DS1: "When RST inputs high
     * level, ACT signal will be ignored and all latches will always be reset
     * to 0." MUX.RST runs straight from PA1 to U2 with no inverter, so idling
     * it high - as this used to - holds the chip in reset and every write is
     * silently ignored. */
    GPIO_WriteBit(MUX_RST_PORT, MUX_RST_PIN, Bit_RESET);
    GPIO_WriteBit(MUX_STB_PORT, MUX_STB_PIN, Bit_RESET);

    /* PC18/PC19 default to the DIO/DCK debug interface; free them for
     * GPIO/PIOC use. */
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_Disable, ENABLE);

    GPIO_InitStructure.GPIO_Pin = MUX_DAT_PIN | MUX_CSCK_PIN;
#if defined(CH446Q_BITBANG)
    GPIO_Init(MUX_DAT_PORT, &GPIO_InitStructure);

    GPIO_WriteBit(MUX_DAT_PORT, MUX_DAT_PIN, Bit_RESET);
    GPIO_WriteBit(MUX_CSCK_PORT, MUX_CSCK_PIN, Bit_RESET);
#else
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_Init(MUX_DAT_PORT, &GPIO_InitStructure);

    memcpy((uint8_t *)PIOC_SRAM_BASE, PIOC_CH446Q_CODE, sizeof(PIOC_CH446Q_CODE));
    R8_SYS_CFG |= RB_MST_RESET;                 /* hold PIOC in reset while loading code */
    R8_SYS_CFG = RB_MST_IO_EN1 | RB_MST_IO_EN0; /* release reset, enable IO0 (DAT) + IO1 (CS/CK) */
    R8_SYS_CFG |= RB_MST_CLK_GATE;              /* start the PIOC core */
#endif
}

/* Clear every crosspoint (all channels disconnected): a HIGH pulse on the
 * active-high RST, then back to its low idle - see Ch446q_Init(). */
void Ch446q_Reset(void)
{
    GPIO_WriteBit(MUX_RST_PORT, MUX_RST_PIN, Bit_SET);
    Delay_Us(10);
    GPIO_WriteBit(MUX_RST_PORT, MUX_RST_PIN, Bit_RESET);
    Delay_Us(10);
}

void Ch446q_Write(uint8_t x, uint8_t y, uint8_t on)
{
    /* CH446DS1 section 5, serial address mode: CS/CK "shall provide 7 rising
     * edges to get the 7-bit address", clocked ADDR6 first, where ADDR6..ADDR0
     * are AY2 AY1 AY0 AX3 AX2 AX1 AX0 - Y first, then X. The switch state is
     * NOT clocked: DAT carries it through the STB pulse and "shall remain
     * stable until the end of ACT signal (i.e., before the falling edge of
     * STB)".
     *
     * So the wire order is Y2 Y1 Y0 X3 X2 X1 X0 over seven edges, then DAT held
     * at `on` across the strobe. Packing the address into bits 7..1 and `on`
     * into bit 0 lets both backends walk the same byte from bit 7 down, taking
     * a clock on every bit except the last. */
    uint8_t byte = (uint8_t)(((((y & 0x07) << 4) | (x & 0x0F)) << 1) | (on ? 1 : 0));

#if defined(CH446Q_BITBANG)
    for (int i = 7; i >= 1; i--) /* seven address bits, seven clocks */
    {
        GPIO_WriteBit(MUX_DAT_PORT, MUX_DAT_PIN, ((byte >> i) & 1) ? Bit_SET : Bit_RESET);
        Delay_Us(1); /* TAS: DAT setup before the rising edge */
        GPIO_WriteBit(MUX_CSCK_PORT, MUX_CSCK_PIN, Bit_SET);
        Delay_Us(1); /* TCKH */
        GPIO_WriteBit(MUX_CSCK_PORT, MUX_CSCK_PIN, Bit_RESET);
        Delay_Us(1); /* TCKL */
    }

    /* Switch state: presented on DAT, never clocked. */
    GPIO_WriteBit(MUX_DAT_PORT, MUX_DAT_PIN, (byte & 1) ? Bit_SET : Bit_RESET);
    Delay_Us(1); /* TDS */
#else

    R8_DATA_REG0 = byte;
    R8_CTRL_WR = 0xFF; /* any value: kick off the shift (PIOC's WAITB WB_DATA_MW_SR_1) */

    /* Bounded wait. The shift is seven bit-times of ~3 us plus overhead, so a
     * millisecond is two orders of magnitude of headroom.
     *
     * This used to be an unbounded `while ((R8_SYS_CFG & RB_INT_REQ) == 0);`,
     * and that is how this backend's failure went unnoticed: the coprocessor
     * never runs at all, so the first write from Ch446q_Init()'s caller spins
     * forever, before USB is up. The board then flashes, verifies, and appears
     * dead, with nothing on the mux lines and no port to ask. A timeout turns
     * that into a write that visibly does nothing, which can at least be
     * debugged. It does NOT fix the backend - see ../../README.md. */
    int waited = 0;
    while ((R8_SYS_CFG & RB_INT_REQ) == 0)
    {
        if (++waited > 1000)
        {
            /* The shift did not happen, so do not strobe: STB would latch
             * whatever the CH446Q's shift register happens to hold. */
            return;
        }
        Delay_Us(1);
    }
    R8_CTRL_RD = 0; /* any value: clear the "done" flag */
#endif

    GPIO_WriteBit(MUX_STB_PORT, MUX_STB_PIN, Bit_SET);
    Delay_Us(1);
    GPIO_WriteBit(MUX_STB_PORT, MUX_STB_PIN, Bit_RESET);
}
