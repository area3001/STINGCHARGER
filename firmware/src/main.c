/* Sting Charger firmware for the WCH CH32X035 MCU.
 *
 * Sting Charger is a 10-channel battery charger/monitor controller board
 * (see ../Hardware/STINGCHARGER_00.pdf, U6 = CH32X035G8U6).
 *
 * Hardware overview (from the schematic):
 *   - U2 (CH446Q): a 16x8 analog crosspoint switch used as a 10:1 mux. Each
 *     of the 10 battery channels (BAT.CH0..BAT.CH9, fed from the battery
 *     connector P2) is wired to one of its X inputs. Its Y1 output
 *     ("BAT_MON") is the single analog signal that carries whichever
 *     channel is currently selected. U2 is driven in serial-address mode
 *     (P/-S tied to GND) over 4 GPIOs: MUX.RST/MUX.DAT/MUX.CS-CK/MUX.STB.
 *   - U3 (dual op-amp): wired as a unity-gain buffer between BAT_MON and
 *     BAT_MON_BUFFER, which feeds the MCU's ADC (PA0). This lets the mux
 *     drive the ADC input without loading down the selected battery channel.
 *   - U1 (XC6206P272MR): a 2.7V LDO used only to drive a charger status LED
 *     (D1); it is not consumed by the MCU.
 *   - 33 WS2812-style RGB LEDs on one chain (LED.DATA, PA7): 3 per battery
 *     channel (CH0..CH9) plus 3 for an overall STATUS group.
 *   - SW1 + T1 + a 470R resistor bank: a push-button-activated "dummy load"
 *     used to sink a test/calibration current (schematic marks this "DUMMY
 *     LOAD?" - purpose and exact load current are not finalized).
 *   - P2 (battery connector): BAT.CH0..BAT.CH9 + CHG.CONNECT (presence
 *     detect) + GND.
 *   - P3 (program connector): PRG.CONNECT (presence detect), UART.Rx/Tx,
 *     and EN0..EN9 (schematic marks these "MOSFET?" - intended to gate
 *     charging per channel on an external board, exact protocol/polarity
 *     TBD).
 *   - J1: USB-C, wired directly to the MCU's native USB pins (PC16/PC17)
 *     for power (+5V) and to WCH's USB ISP bootloader; this firmware does
 *     not implement a USB device itself (see README "Flashing").
 *
 * This firmware currently implements the plumbing for all of the above
 * (mux channel select, ADC read, per-channel/status LED feedback, the
 * dummy-load button, connector presence detection, and EN0..EN9 as
 * initialized-safe outputs) but does NOT implement charge control logic,
 * since that depends on hardware decisions ("MOSFET?"/"DUMMY LOAD?") the
 * schematic itself leaves open. See README.md for the full pinout and the
 * list of open questions.
 */

#include <ch32x035.h> /* both X033 and X035 */

#include "debug.h"

/* -----------------------------------------------------------------------
 * Pin / peripheral definitions (see README.md for the full pinout table)
 * -----------------------------------------------------------------------
 */

/* CH446Q (U2) serial-mode control lines */
#define MUX_RST_PORT  GPIOA /* PA1 */
#define MUX_RST_PIN   GPIO_Pin_1
#define MUX_STB_PORT  GPIOA /* PA2 */
#define MUX_STB_PIN   GPIO_Pin_2
#define MUX_DAT_PORT  GPIOC /* PC18 */
#define MUX_DAT_PIN   GPIO_Pin_18
#define MUX_CSCK_PORT GPIOC /* PC19 */
#define MUX_CSCK_PIN  GPIO_Pin_19

/* Battery-monitor ADC input (BAT_MON_BUFFER, buffered output of the mux) */
#define BAT_MON_PORT    GPIOA /* PA0 */
#define BAT_MON_PIN     GPIO_Pin_0
#define BAT_MON_CHANNEL ADC_Channel_0

/* Dummy-load test button (SW1) and load MOSFET gate (T1) */
#define BUTTON_PORT     GPIOA /* PA4 */
#define BUTTON_PIN      GPIO_Pin_4
#define DUMMY_LOAD_PORT GPIOA /* PA3 */
#define DUMMY_LOAD_PIN  GPIO_Pin_3

/* Connector presence-detect inputs (externally pulled up to +5V by R1/R2;
 * pulled low by the mating connector when present) */
#define PRG_CONNECT_PORT GPIOC /* PC0 */
#define PRG_CONNECT_PIN  GPIO_Pin_0
#define CHG_CONNECT_PORT GPIOC /* PC3 */
#define CHG_CONNECT_PIN  GPIO_Pin_3

/* WS2812 indicator LEDs, driven over SPI1 MOSI (PA7) + DMA, same bit-encoding
 * scheme as the Fri3d DJ addon firmware: 2 SPI bits per WS2812 bit
 *   WS2812 '0' -> 0x8 (1000): short high (~333ns), long low  (~1us)
 *   WS2812 '1' -> 0xE (1110): long high  (~1us),  short low (~333ns)
 */
#define LED_PORT         GPIOA /* PA7: SPI MOSI */
#define LED_PIN          GPIO_Pin_7
#define NUM_CHANNELS     (10)
#define LEDS_PER_GROUP   (3) /* 3 LEDs per battery channel, and 3 for STATUS */
#define LEDS_NUM         ((NUM_CHANNELS * LEDS_PER_GROUP) + LEDS_PER_GROUP)
#define STATUS_LED_BASE  (NUM_CHANNELS * LEDS_PER_GROUP) /* first STATUS LED index */
#define Pixel_PRE_LEN    (12u)                           /* SPI bytes per LED: 3 channels x 4 bytes/channel */
#define Pixel_RESET_LEN  (25u)                           /* SPI bytes for WS2812 reset pulse (>50us of 0x00) */
#define COLOR_BUFFER_LEN (((LEDS_NUM * 3) * Pixel_PRE_LEN) + Pixel_RESET_LEN)
#define SPI1_DMA_TX_CH   DMA1_Channel3

#define UART_BAUDRATE (115200)

/* Approximate battery voltage window used to pick a channel LED color.
 * TODO: not calibrated - depends on confirming the ADC reference voltage
 * and the actual cell chemistry/voltage range (see Datasheets/ITEN Battery).
 */
#define BATTERY_MV_EMPTY (2500)
#define BATTERY_MV_FULL  (4200)
#define ADC_VREF_MV      (5000) /* assumes ADC reference = VDD = +5V, unity-gain buffer */

typedef struct
{
    uint8_t g; /* Green */
    uint8_t r; /* Red */
    uint8_t b; /* Blue */
} ws2812b_color_t;

static ws2812b_color_t leds[LEDS_NUM];
static uint8_t color_buf[COLOR_BUFFER_LEN] = {0};

/* Per-channel enable output, routed to the program connector (P3) as
 * EN0..EN9. Purpose/polarity TBD (schematic marks this "MOSFET?"); for now
 * these are only ever driven low (disabled) at init - see README.md.
 */
static const struct
{
    GPIO_TypeDef *port;
    uint16_t pin;
} channel_enable[NUM_CHANNELS] = {
    {GPIOB, GPIO_Pin_5},  /* EN0 */
    {GPIOB, GPIO_Pin_6},  /* EN1 (shared with the BOOT pin) */
    {GPIOB, GPIO_Pin_7},  /* EN2 */
    {GPIOB, GPIO_Pin_8},  /* EN3 */
    {GPIOB, GPIO_Pin_9},  /* EN4 */
    {GPIOB, GPIO_Pin_10}, /* EN5 */
    {GPIOB, GPIO_Pin_11}, /* EN6 */
    {GPIOB, GPIO_Pin_12}, /* EN7 */
    {GPIOC, GPIO_Pin_14}, /* EN8 */
    {GPIOC, GPIO_Pin_15}, /* EN9 */
};

/* BAT.CH<n> -> CH446Q X-input mapping, read directly off the schematic (U2):
 *   X6=BAT.CH2  X7=BAT.CH3  X8=BAT.CH4  X9=BAT.CH5  X10=BAT.CH6
 *   X11=BAT.CH7 X12=BAT.CH9 X13=BAT.CH8 X14=BAT.CH0 X15=BAT.CH1
 * (X0..X5 are unused) */
static const uint8_t channel_to_x[NUM_CHANNELS] = {
    14, /* BAT.CH0 */
    15, /* BAT.CH1 */
    6,  /* BAT.CH2 */
    7,  /* BAT.CH3 */
    8,  /* BAT.CH4 */
    9,  /* BAT.CH5 */
    10, /* BAT.CH6 */
    11, /* BAT.CH7 */
    13, /* BAT.CH8 */
    12, /* BAT.CH9 */
};
#define MUX_Y_BAT_MON (1) /* CH446Q Y1 = BAT_MON, feeds the buffer op-amp (U3) -> PA0 */

static uint16_t channel_mv[NUM_CHANNELS];

/* -----------------------------------------------------------------------
 * WS2812 LED driver (SPI1 + DMA, PA7)
 * -----------------------------------------------------------------------
 */

static void convToBit(uint8_t *res, uint8_t input)
{
    uint8_t mask = 0x80;
    for (int i = 0; i < 4; i++)
    {
        uint8_t result = (input & mask) ? 0xE : 0x8;
        result <<= 4;
        mask >>= 1;
        result |= (input & mask) ? 0xE : 0x8;
        mask >>= 1;
        res[i] = result;
    }
}

static void colorToBit(uint8_t *buf, uint8_t r, uint8_t g, uint8_t b)
{
    convToBit(buf, g);
    convToBit(&buf[4], r);
    convToBit(&buf[8], b);
}

static void setPixelColor(uint16_t index, uint8_t r, uint8_t g, uint8_t b)
{
    colorToBit(&color_buf[index * Pixel_PRE_LEN], r, g, b);
}

static void SPI_1Lines_HalfDuplex_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};
    SPI_InitTypeDef SPI_InitStructure = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_SPI1, ENABLE);

    GPIO_InitStructure.GPIO_Pin = LED_PIN;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(LED_PORT, &GPIO_InitStructure);

    SPI_InitStructure.SPI_Direction = SPI_Direction_1Line_Tx;
    SPI_InitStructure.SPI_Mode = SPI_Mode_Master;
    SPI_InitStructure.SPI_DataSize = SPI_DataSize_8b;
    SPI_InitStructure.SPI_CPOL = SPI_CPOL_High;
    SPI_InitStructure.SPI_CPHA = SPI_CPHA_1Edge;
    SPI_InitStructure.SPI_NSS = SPI_NSS_Soft;
    SPI_InitStructure.SPI_BaudRatePrescaler = SPI_BaudRatePrescaler_16;
    SPI_InitStructure.SPI_FirstBit = SPI_FirstBit_MSB;
    SPI_InitStructure.SPI_CRCPolynomial = 7;
    SPI_Init(SPI1, &SPI_InitStructure);

    SPI_Cmd(SPI1, ENABLE);
}

static void SPI1_DMA_Init(void)
{
    DMA_InitTypeDef DMA_InitStructure = {0};

    RCC_AHBPeriphClockCmd(RCC_AHBPeriph_DMA1, ENABLE);

    DMA_DeInit(SPI1_DMA_TX_CH);

    DMA_InitStructure.DMA_PeripheralBaseAddr = (uint32_t)&SPI1->DATAR;
    DMA_InitStructure.DMA_MemoryBaseAddr = (uint32_t)color_buf;
    DMA_InitStructure.DMA_DIR = DMA_DIR_PeripheralDST;
    DMA_InitStructure.DMA_BufferSize = COLOR_BUFFER_LEN;
    DMA_InitStructure.DMA_PeripheralInc = DMA_PeripheralInc_Disable;
    DMA_InitStructure.DMA_MemoryInc = DMA_MemoryInc_Enable;
    DMA_InitStructure.DMA_PeripheralDataSize = DMA_PeripheralDataSize_Byte;
    DMA_InitStructure.DMA_MemoryDataSize = DMA_MemoryDataSize_Byte;
    DMA_InitStructure.DMA_Mode = DMA_Mode_Normal;
    DMA_InitStructure.DMA_Priority = DMA_Priority_High;
    DMA_InitStructure.DMA_M2M = DMA_M2M_Disable;

    DMA_Init(SPI1_DMA_TX_CH, &DMA_InitStructure);

    SPI_I2S_DMACmd(SPI1, SPI_I2S_DMAReq_Tx, ENABLE);
}

/* Re-encode leds[] into color_buf and kick off a DMA transfer to the LEDs. */
static void w2812_sync(void)
{
    for (int i = 0; i < LEDS_NUM; i++)
    {
        setPixelColor(i, leds[i].r, leds[i].g, leds[i].b);
    }

    while (DMA_GetCurrDataCounter(SPI1_DMA_TX_CH) != 0)
        ;
    DMA_ClearFlag(DMA1_FLAG_TC3);
    DMA_Cmd(SPI1_DMA_TX_CH, DISABLE);
    DMA_SetCurrDataCounter(SPI1_DMA_TX_CH, COLOR_BUFFER_LEN);
    DMA_Cmd(SPI1_DMA_TX_CH, ENABLE);
}

static void Set_Channel_Color(uint8_t channel, uint8_t r, uint8_t g, uint8_t b)
{
    for (int i = 0; i < LEDS_PER_GROUP; i++)
    {
        int idx = (channel * LEDS_PER_GROUP) + i;
        leds[idx].r = r;
        leds[idx].g = g;
        leds[idx].b = b;
    }
}

static void Set_Status_Color(uint8_t r, uint8_t g, uint8_t b)
{
    for (int i = 0; i < LEDS_PER_GROUP; i++)
    {
        leds[STATUS_LED_BASE + i].r = r;
        leds[STATUS_LED_BASE + i].g = g;
        leds[STATUS_LED_BASE + i].b = b;
    }
}

/* -----------------------------------------------------------------------
 * CH446Q analog mux driver (serial-address mode, P/-S tied to GND)
 * -----------------------------------------------------------------------
 *
 * NOTE: the exact serial bit order/clock edge below follows the common
 * "shift 7 address bits (X3..X0, Y2..Y0) + 1 data bit, MSB first, then
 * pulse STB to latch" convention used by this class of crosspoint switch.
 * It has not been verified against a CH446Q timing diagram or on real
 * hardware - check with a logic analyzer before relying on it.
 */

static void Mux_GPIO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_AFIO | RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOC, ENABLE);

    /* PC18/PC19 default to the DIO/DCK debug interface; free them for GPIO use. */
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_Disable, ENABLE);

    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_Out_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;

    GPIO_InitStructure.GPIO_Pin = MUX_RST_PIN | MUX_STB_PIN;
    GPIO_Init(MUX_RST_PORT, &GPIO_InitStructure);

    GPIO_InitStructure.GPIO_Pin = MUX_DAT_PIN | MUX_CSCK_PIN;
    GPIO_Init(MUX_DAT_PORT, &GPIO_InitStructure);

    GPIO_WriteBit(MUX_RST_PORT, MUX_RST_PIN, Bit_SET);
    GPIO_WriteBit(MUX_STB_PORT, MUX_STB_PIN, Bit_RESET);
    GPIO_WriteBit(MUX_CSCK_PORT, MUX_CSCK_PIN, Bit_RESET);
}

/* Clear every crosspoint (all channels disconnected). */
static void Mux_Reset(void)
{
    GPIO_WriteBit(MUX_RST_PORT, MUX_RST_PIN, Bit_RESET);
    Delay_Us(10);
    GPIO_WriteBit(MUX_RST_PORT, MUX_RST_PIN, Bit_SET);
    Delay_Us(10);
}

/* Program one crosspoint (x: 0-15, y: 0-7, on: connect/disconnect). */
static void Mux_Write(uint8_t x, uint8_t y, uint8_t on)
{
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

    GPIO_WriteBit(MUX_STB_PORT, MUX_STB_PIN, Bit_SET);
    Delay_Us(1);
    GPIO_WriteBit(MUX_STB_PORT, MUX_STB_PIN, Bit_RESET);
}

/* Select battery channel 0-9 onto BAT_MON (Y1), disconnecting all others. */
static void Mux_Select_Channel(uint8_t channel)
{
    Mux_Reset();
    Mux_Write(channel_to_x[channel], MUX_Y_BAT_MON, 1);
}

/* -----------------------------------------------------------------------
 * Battery-monitor ADC (single channel, PA0)
 * -----------------------------------------------------------------------
 */

static void Bat_Mon_ADC_Init(void)
{
    ADC_InitTypeDef ADC_InitStructure = {0};
    GPIO_InitTypeDef GPIO_InitStructure = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_ADC1 | RCC_APB2Periph_GPIOA, ENABLE);

    GPIO_InitStructure.GPIO_Pin = BAT_MON_PIN;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_AIN;
    GPIO_Init(BAT_MON_PORT, &GPIO_InitStructure);

    ADC_DeInit(ADC1);
    ADC_CLKConfig(ADC1, ADC_CLK_Div16);

    ADC_InitStructure.ADC_Mode = ADC_Mode_Independent;
    ADC_InitStructure.ADC_ScanConvMode = DISABLE;
    ADC_InitStructure.ADC_ContinuousConvMode = DISABLE;
    ADC_InitStructure.ADC_ExternalTrigConv = ADC_ExternalTrigConv_None;
    ADC_InitStructure.ADC_DataAlign = ADC_DataAlign_Right;
    ADC_InitStructure.ADC_NbrOfChannel = 1;
    ADC_Init(ADC1, &ADC_InitStructure);

    ADC_RegularChannelConfig(ADC1, BAT_MON_CHANNEL, 1, ADC_SampleTime_11Cycles);

    ADC_Cmd(ADC1, ENABLE);
}

/* Blocking single-shot read of the currently mux-selected channel. */
static uint16_t Bat_Mon_Read_Raw(void)
{
    ADC_SoftwareStartConvCmd(ADC1, ENABLE);
    while (ADC_GetFlagStatus(ADC1, ADC_FLAG_EOC) == RESET)
        ;
    return ADC_GetConversionValue(ADC1);
}

static uint16_t Bat_Mon_Read_mV(void)
{
    uint32_t raw = Bat_Mon_Read_Raw();
    return (uint16_t)((raw * ADC_VREF_MV) / 4095);
}

/* -----------------------------------------------------------------------
 * Digital I/O: button, dummy load, connector presence, channel enables
 * -----------------------------------------------------------------------
 */

static void Digital_IO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOB | RCC_APB2Periph_GPIOC, ENABLE);

    /* SW1 dummy-load button: externally pulled up (R12), active low */
    GPIO_InitStructure.GPIO_Pin = BUTTON_PIN;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IPU;
    GPIO_Init(BUTTON_PORT, &GPIO_InitStructure);

    /* T1 dummy-load MOSFET gate: default off */
    GPIO_InitStructure.GPIO_Pin = DUMMY_LOAD_PIN;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_Out_PP;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(DUMMY_LOAD_PORT, &GPIO_InitStructure);
    GPIO_WriteBit(DUMMY_LOAD_PORT, DUMMY_LOAD_PIN, Bit_RESET);

    /* PRG.CONNECT / CHG.CONNECT: externally pulled up (R1/R2), active low */
    GPIO_InitStructure.GPIO_Pin = PRG_CONNECT_PIN;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IPU;
    GPIO_Init(PRG_CONNECT_PORT, &GPIO_InitStructure);

    GPIO_InitStructure.GPIO_Pin = CHG_CONNECT_PIN;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IPU;
    GPIO_Init(CHG_CONNECT_PORT, &GPIO_InitStructure);

    /* EN0..EN9: default disabled until charge-control logic is defined */
    for (int i = 0; i < NUM_CHANNELS; i++)
    {
        GPIO_InitStructure.GPIO_Pin = channel_enable[i].pin;
        GPIO_InitStructure.GPIO_Mode = GPIO_Mode_Out_PP;
        GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
        GPIO_Init(channel_enable[i].port, &GPIO_InitStructure);
        GPIO_WriteBit(channel_enable[i].port, channel_enable[i].pin, Bit_RESET);
    }
}

static uint8_t Button_Pressed(void)
{
    return GPIO_ReadInputDataBit(BUTTON_PORT, BUTTON_PIN) == Bit_RESET;
}

static uint8_t Prg_Connected(void)
{
    return GPIO_ReadInputDataBit(PRG_CONNECT_PORT, PRG_CONNECT_PIN) == Bit_RESET;
}

static uint8_t Chg_Connected(void)
{
    return GPIO_ReadInputDataBit(CHG_CONNECT_PORT, CHG_CONNECT_PIN) == Bit_RESET;
}

/* -----------------------------------------------------------------------
 * UART3 (PB3=TX/UART.Rx net, PB4=RX/UART.Tx net), to the program connector
 * -----------------------------------------------------------------------
 */

static void USART3_Init(uint32_t baudrate)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};
    USART_InitTypeDef USART_InitStructure = {0};

    RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART3, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB, ENABLE);

    GPIO_InitStructure.GPIO_Pin = GPIO_Pin_3 | GPIO_Pin_4;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_Init(GPIOB, &GPIO_InitStructure);

    USART_InitStructure.USART_BaudRate = baudrate;
    USART_InitStructure.USART_WordLength = USART_WordLength_8b;
    USART_InitStructure.USART_StopBits = USART_StopBits_1;
    USART_InitStructure.USART_Parity = USART_Parity_No;
    USART_InitStructure.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    USART_InitStructure.USART_Mode = USART_Mode_Rx | USART_Mode_Tx;

    USART_Init(USART3, &USART_InitStructure);
    USART_Cmd(USART3, ENABLE);
}

/* -----------------------------------------------------------------------
 * Main
 * -----------------------------------------------------------------------
 */

static ws2812b_color_t Channel_Color_For_mV(uint16_t mv)
{
    if (mv < BATTERY_MV_EMPTY)
    {
        return (ws2812b_color_t){.g = 0x00, .r = 0x40, .b = 0x00}; /* red: low/empty */
    }
    if (mv < BATTERY_MV_FULL)
    {
        return (ws2812b_color_t){.g = 0x40, .r = 0x40, .b = 0x00}; /* yellow: charging */
    }
    return (ws2812b_color_t){.g = 0x40, .r = 0x00, .b = 0x00}; /* green: full */
}

int main(void)
{
    SystemInit();
#ifdef NVIC_PriorityGroup_2
    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_2);
#else
    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_1);
#endif
    SystemCoreClockUpdate();
    Delay_Init();

    /* 1-second window for the SWD debugger to attach before Mux_GPIO_Init()
     * disables the DIO/DCK debug interface to reclaim PC18/PC19. */
    Delay_Ms(1000);

    USART_Printf_Init(UART_BAUDRATE); /* debug PRINT() output; PB0/UART4 in the "debug" env, see debug.h's DEBUG define */
    USART3_Init(UART_BAUDRATE);
    Digital_IO_Init();
    Mux_GPIO_Init();
    Bat_Mon_ADC_Init();

    SPI_1Lines_HalfDuplex_Init();
    SPI1_DMA_Init();
    DMA_Cmd(SPI1_DMA_TX_CH, ENABLE);

    for (int i = 0; i < LEDS_NUM; i++)
    {
        leds[i] = (ws2812b_color_t){0};
    }
    w2812_sync();

    PRINT("Sting Charger firmware started, SystemClk: %u\r\n", (unsigned)SystemCoreClock);

    while (1)
    {
        for (uint8_t channel = 0; channel < NUM_CHANNELS; channel++)
        {
            Mux_Select_Channel(channel);
            Delay_Us(50); /* let the mux + buffer amp settle before sampling */

            channel_mv[channel] = Bat_Mon_Read_mV();

            ws2812b_color_t color = Channel_Color_For_mV(channel_mv[channel]);
            Set_Channel_Color(channel, color.r, color.g, color.b);
        }

        if (Button_Pressed())
        {
            GPIO_WriteBit(DUMMY_LOAD_PORT, DUMMY_LOAD_PIN, Bit_SET);
        }
        else
        {
            GPIO_WriteBit(DUMMY_LOAD_PORT, DUMMY_LOAD_PIN, Bit_RESET);
        }

        if (Chg_Connected())
        {
            Set_Status_Color(0x00, 0x40, 0x00); /* green: battery pack connected */
        }
        else if (Prg_Connected())
        {
            Set_Status_Color(0x00, 0x00, 0x40); /* blue: programmer connected */
        }
        else
        {
            Set_Status_Color(0, 0, 0);
        }

        w2812_sync();
        Delay_Ms(20);
    }
}

/* -----------------------------------------------------------------------
 * Interrupt handlers
 * -----------------------------------------------------------------------
 */

void NMI_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void NMI_Handler(void)
{
    PRINT("NMI_Handler\r\n");
}

void HardFault_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void HardFault_Handler(void)
{
    PRINT("HARDFAULT\r\n");
    while (1)
    {
    }
}
