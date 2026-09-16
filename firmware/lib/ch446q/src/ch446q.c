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

/* Generated from ch446q_pioc.asm by extra_script.py (see library.json and
 * README.md) into the build directory, which is added to the include path
 * for this reason - not checked into the repo. */
static const unsigned char PIOC_CH446Q_CODE[] =
#include "ch446q_pioc_inc.h"
    ;

#endif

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

    GPIO_WriteBit(MUX_RST_PORT, MUX_RST_PIN, Bit_SET);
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

/* Clear every crosspoint (all channels disconnected). */
void Ch446q_Reset(void)
{
    GPIO_WriteBit(MUX_RST_PORT, MUX_RST_PIN, Bit_RESET);
    Delay_Us(10);
    GPIO_WriteBit(MUX_RST_PORT, MUX_RST_PIN, Bit_SET);
    Delay_Us(10);
}

void Ch446q_Write(uint8_t x, uint8_t y, uint8_t on)
{
    /* Bit order (both backends): X3 X2 X1 X0 Y2 Y1 Y0 ON, MSB first. */
#if defined(CH446Q_BITBANG)
    uint8_t bits[8] = {
        (uint8_t)((x >> 3) & 1),
        (uint8_t)((x >> 2) & 1),
        (uint8_t)((x >> 1) & 1),
        (uint8_t)(x & 1),
        (uint8_t)((y >> 2) & 1),
        (uint8_t)((y >> 1) & 1),
        (uint8_t)(y & 1),
        (uint8_t)(on ? 1 : 0),
    };

    for (int i = 0; i < 8; i++)
    {
        GPIO_WriteBit(MUX_DAT_PORT, MUX_DAT_PIN, bits[i] ? Bit_SET : Bit_RESET);
        Delay_Us(1);
        GPIO_WriteBit(MUX_CSCK_PORT, MUX_CSCK_PIN, Bit_SET);
        Delay_Us(1);
        GPIO_WriteBit(MUX_CSCK_PORT, MUX_CSCK_PIN, Bit_RESET);
        Delay_Us(1);
    }
#else
    uint8_t byte = (uint8_t)(((x & 0x0F) << 4) | ((y & 0x07) << 1) | (on ? 1 : 0));

    R8_DATA_REG0 = byte;
    R8_CTRL_WR = 0xFF; /* any value: kick off the shift (PIOC's WAITB WB_DATA_MW_SR_1) */
    while ((R8_SYS_CFG & RB_INT_REQ) == 0)
        ;
    R8_CTRL_RD = 0; /* any value: clear the "done" flag */
#endif

    GPIO_WriteBit(MUX_STB_PORT, MUX_STB_PIN, Bit_SET);
    Delay_Us(1);
    GPIO_WriteBit(MUX_STB_PORT, MUX_STB_PIN, Bit_RESET);
}
