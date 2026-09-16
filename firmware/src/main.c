/* Sting Charger firmware for the WCH CH32X035 MCU.
 *
 * Sting Charger is a 10-channel battery charger/monitor controller board
 * (see ../Hardware/STINGCHARGER_00/OUTPUT/STING CHARGER_00.PDF, U6 = CH32X035G8U6).
 *
 * Hardware overview (from the schematic):
 *   - U2 (CH446Q): a 16x8 analog crosspoint switch used as a 10:1 mux. Each
 *     of the 10 battery channels (BAT.CH0..BAT.CH9, fed from the battery
 *     connector P2) is wired to one of its X inputs. Its Y1 output
 *     ("BAT_MON") is the single analog signal that carries whichever
 *     channel is currently selected for measurement; its Y0 output is the
 *     charger output - between scans, every channel is connected to Y0 at
 *     once so all connected ITEN cells keep charging (see
 *     Mux_Connect_Charger()). U2 is driven in serial-address mode (P/-S
 *     tied to GND) over 4 GPIOs: MUX.RST/MUX.DAT/MUX.CS-CK/MUX.STB.
 *   - U3 (dual op-amp): wired as a unity-gain buffer between BAT_MON and
 *     BAT_MON_BUFFER, which feeds the MCU's ADC (PA0). This lets the mux
 *     drive the ADC input without loading down the selected battery channel.
 *   - U1 (XC6206P272MR): a 2.7V LDO used only to drive a charger status LED
 *     (D1); it is not consumed by the MCU.
 *   - 33 WS2812-style RGB LEDs on one chain (LED.DATA, PA7): 3 per battery
 *     channel (CH0..CH9) plus 3 for an overall STATUS group.
 *   - SW1: the "USER BUTTON" (PA4) that triggers a channel scan - see below.
 *   - T1 + a 470R resistor bank: a MOSFET-switched "dummy load" (schematic
 *     marks this "DUMMY LOAD?" - purpose and exact load current are not
 *     finalized). This firmware just toggles T1's gate (PA3) on/off every
 *     DUMMY_LOAD_TOGGLE_INTERVAL_S seconds via a TIM3 interrupt, as a fixed
 *     test/demo pattern - see Dummy_Load_Timer_Init()/TIM3_IRQHandler().
 *   - P2 (battery connector): BAT.CH0..BAT.CH9 + CHG.CONNECT (presence
 *     detect) + GND.
 *   - P3 (program connector): PRG.CONNECT (presence detect), UART.Rx/Tx,
 *     and EN0..EN9 (schematic marks these "MOSFET?" - intended to gate
 *     charging per channel on an external board, exact protocol/polarity
 *     TBD).
 *   - J1: USB-C, wired directly to the MCU's native USB pins (PC16/PC17)
 *     for power (+5V), to WCH's USB ISP bootloader (see README "Flashing"),
 *     and now also to two USB-CDC virtual COM ports (lib/usb_cdc/, one
 *     composite device); only USB_CDC_REPORT_PORT is used so far, to
 *     report battery voltages to a connected host.
 *
 * Pressing the user button (SW1/PA4, debounced EXTI4 interrupt) triggers a
 * one-shot scan of all 10 battery channels: for each channel in turn, the
 * CH446Q mux is cleared, settled, reconnected to that channel, settled
 * again, sampled multiple times on the ADC and averaged, then the result is
 * reported over USB-CDC (if a host is connected) and that channel's 3 LEDs
 * are set as a little VU meter. See Scan_Channel()/Run_Channel_Scan(). Once
 * every channel has been measured, all 10 are reconnected to the charger
 * output (Y0) so charging resumes until the next scan - Mux_Connect_Charger().
 * The VU meter LEDs themselves blank again after VU_METER_DISPLAY_S seconds
 * (vu_meter_off_in_ms in the main loop).
 *
 * This firmware currently implements the plumbing for all of the above
 * (mux channel select, ADC read, per-channel/status LED feedback, USB-CDC
 * reporting, connector presence detection, and EN0..EN9 as initialized-safe
 * outputs) but does NOT implement charge control logic, since that depends
 * on hardware decisions ("MOSFET?"/"DUMMY LOAD?") the schematic itself
 * leaves open. See README.md for the full pinout and the list of open
 * questions.
 */

#include <ch32x035.h> /* both X033 and X035 */

#include "debug.h"
#include "usb_cdc.h"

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

/* User button (SW1) and dummy-load MOSFET gate (T1) */
#define BUTTON_PORT       GPIOA /* PA4 */
#define BUTTON_PIN        GPIO_Pin_4
#define BUTTON_EXTI_LINE  EXTI_Line4
#define BUTTON_EXTI_IRQ   EXTI7_0_IRQn
#define BUTTON_DEBOUNCE_MS (50) /* held low after a scan finishes before re-arming the button IRQ */
#define DUMMY_LOAD_PORT   GPIOA /* PA3 */
#define DUMMY_LOAD_PIN    GPIO_Pin_3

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

/* Which of usb_cdc.h's USB_CDC_NUM_INSTANCES virtual COM ports carries the
 * channel-scan report (see Scan_Channel()), and which is bridged
 * transparently to USART3/the program connector (see Uart_Bridge_Service()). */
#define USB_CDC_REPORT_PORT      (0)
#define USB_CDC_UART_BRIDGE_PORT (1)

/* Per-channel voltage scan (triggered by the user button - see
 * Scan_Channel()): settle time after clearing/making a CH446Q crosspoint,
 * and how many ADC samples to average per channel. */
#define MUX_SETTLE_MS       (10)
#define CHANNEL_SCAN_SAMPLES (16)

#define MAIN_LOOP_PERIOD_MS (20) /* how often the main loop repeats - see Delay_Ms() at the bottom of it */

/* How long the channel LEDs keep showing the last scan's VU meter before
 * blanking - see vu_meter_off_in_ms in the main loop. */
#define VU_METER_DISPLAY_S (5)

/* How often the dummy-load gate (PA3/T1) toggles, driven by TIM3 - see
 * Dummy_Load_Timer_Init()/TIM3_IRQHandler(). 16-bit ARR at a 1ms tick caps
 * this at 65 seconds. */
#define DUMMY_LOAD_TOGGLE_INTERVAL_S (5)

/* Battery voltage window used to pick a channel LED color/VU level: the
 * ITEN PWY0150S/0250S/1500S cells (Datasheets/ITEN Battery/) all spec a
 * 1.5-2.7V charge-discharge range. The MCU (and so the ADC and the BAT_MON
 * buffer op-amp, U3) run off the +2V7 rail (U1, XC6206P272MR), so neither
 * the battery voltage nor the ADC input ever exceeds that - hence VREF also
 * being 2700mV, not the 5V USB/VBUS rail.
 * TODO: not yet verified against real hardware (ADC reference accuracy,
 * U3's actual gain).
 */
#define BATTERY_MV_EMPTY (1500)
#define BATTERY_MV_FULL  (2700)
#define ADC_VREF_MV      (2700) /* ADC reference = VDD = +2.7V (U1), unity-gain buffer */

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
    {GPIOB, GPIO_Pin_6},  /* EN1 */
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
#define MUX_Y_BAT_MON  (1) /* CH446Q Y1 = BAT_MON, feeds the buffer op-amp (U3) -> PA0 */
#define MUX_Y_CHARGER  (0) /* CH446Q Y0 = charger output, see Mux_Connect_Charger() */

static uint16_t channel_mv[NUM_CHANNELS];

/* Set by EXTI7_0_IRQHandler() on a debounced user-button press; consumed
 * (and cleared) by the main loop, which then runs the channel scan. */
static volatile uint8_t g_scan_requested = 0;

/* Milliseconds left before the channel LEDs blank (Clear_Channel_LEDs()),
 * counted down by MAIN_LOOP_PERIOD_MS per main-loop iteration; 0 means
 * already blanked/inactive. Reset to VU_METER_DISPLAY_S*1000 every time
 * Run_Channel_Scan() finishes. */
static uint32_t vu_meter_off_in_ms = 0;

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

/* How many of a channel's LEDS_PER_GROUP LEDs to light for a given voltage,
 * linearly between BATTERY_MV_EMPTY (0 lit) and BATTERY_MV_FULL (all lit). */
static uint8_t Vu_Level_For_mV(uint16_t mv)
{
    if (mv <= BATTERY_MV_EMPTY)
    {
        return 0;
    }
    if (mv >= BATTERY_MV_FULL)
    {
        return LEDS_PER_GROUP;
    }

    uint32_t range = BATTERY_MV_FULL - BATTERY_MV_EMPTY;
    uint32_t frac = (uint32_t)(mv - BATTERY_MV_EMPTY);
    return (uint8_t)(((frac * LEDS_PER_GROUP) + (range / 2)) / range); /* rounded */
}

/* Lights channel's LEDs as a VU meter: 0..LEDS_PER_GROUP of them, colored
 * per Channel_Color_For_mV(), proportional to how full mv is between
 * BATTERY_MV_EMPTY and BATTERY_MV_FULL; the rest are turned off. */
static void Set_Channel_VU_Meter(uint8_t channel, uint16_t mv)
{
    ws2812b_color_t color = Channel_Color_For_mV(mv);
    uint8_t level = Vu_Level_For_mV(mv);

    for (int i = 0; i < LEDS_PER_GROUP; i++)
    {
        int idx = (channel * LEDS_PER_GROUP) + i;
        leds[idx] = (i < level) ? color : (ws2812b_color_t){0};
    }
}

/* Blanks every channel's VU-meter LEDs (not the STATUS group) - see
 * vu_meter_off_in_ms in the main loop. */
static void Clear_Channel_LEDs(void)
{
    for (int i = 0; i < STATUS_LED_BASE; i++)
    {
        leds[i] = (ws2812b_color_t){0};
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

/* Averages `samples` back-to-back single-shot reads of the currently
 * mux-selected channel and converts the result to millivolts. */
static uint16_t Bat_Mon_Read_mV_Averaged(uint8_t samples)
{
    uint32_t sum = 0;

    for (uint8_t i = 0; i < samples; i++)
    {
        sum += Bat_Mon_Read_Raw();
    }

    return (uint16_t)(((sum / samples) * ADC_VREF_MV) / 4095);
}

/* -----------------------------------------------------------------------
 * Digital I/O: button, dummy load, connector presence, channel enables
 * -----------------------------------------------------------------------
 */

static void Digital_IO_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA | RCC_APB2Periph_GPIOB | RCC_APB2Periph_GPIOC, ENABLE);

    /* SW1 user button: externally pulled up (R12), active low. EXTI/IRQ
     * setup for it is separate - see Button_EXTI_Init(). */
    GPIO_InitStructure.GPIO_Pin = BUTTON_PIN;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IPU;
    GPIO_Init(BUTTON_PORT, &GPIO_InitStructure);

    /* T1 dummy-load MOSFET gate: default off, toggled on a timer - see
     * Dummy_Load_Timer_Init(). */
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

/* TIM3, free-running at a 1ms tick, periodic update interrupt every
 * DUMMY_LOAD_TOGGLE_INTERVAL_S seconds - see TIM3_IRQHandler(), which
 * toggles the dummy-load gate (PA3) on every such interrupt. */
static void Dummy_Load_Timer_Init(void)
{
    TIM_TimeBaseInitTypeDef TIM_TimeBaseInitStructure = {0};

    RCC_APB1PeriphClockCmd(RCC_APB1Periph_TIM3, ENABLE);

    /* Prescale the timer clock (= SystemCoreClock, APB1 prescaler is 1 -
     * see system_ch32x035.c) down to a 1kHz/1ms tick, then count
     * DUMMY_LOAD_TOGGLE_INTERVAL_S worth of ms into the (16-bit) ARR. */
    TIM_TimeBaseInitStructure.TIM_Prescaler = (uint16_t)((SystemCoreClock / 1000) - 1);
    TIM_TimeBaseInitStructure.TIM_CounterMode = TIM_CounterMode_Up;
    TIM_TimeBaseInitStructure.TIM_Period = (uint16_t)((DUMMY_LOAD_TOGGLE_INTERVAL_S * 1000) - 1);
    TIM_TimeBaseInitStructure.TIM_ClockDivision = TIM_CKD_DIV1;
    TIM_TimeBaseInit(TIM3, &TIM_TimeBaseInitStructure);

    TIM_ClearITPendingBit(TIM3, TIM_IT_Update);
    TIM_ITConfig(TIM3, TIM_IT_Update, ENABLE);
    NVIC_EnableIRQ(TIM3_IRQn);

    TIM_Cmd(TIM3, ENABLE);
}

/* Falling-edge interrupt on the user button (PA4 -> EXTI Line 4), used to
 * trigger a channel scan - see EXTI7_0_IRQHandler() and g_scan_requested. */
static void Button_EXTI_Init(void)
{
    EXTI_InitTypeDef EXTI_InitStructure = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_AFIO, ENABLE);
    GPIO_EXTILineConfig(GPIO_PortSourceGPIOA, GPIO_PinSource4);

    EXTI_InitStructure.EXTI_Line = BUTTON_EXTI_LINE;
    EXTI_InitStructure.EXTI_Mode = EXTI_Mode_Interrupt;
    EXTI_InitStructure.EXTI_Trigger = EXTI_Trigger_Falling;
    EXTI_InitStructure.EXTI_LineCmd = ENABLE;
    EXTI_Init(&EXTI_InitStructure);

    NVIC_EnableIRQ(BUTTON_EXTI_IRQ);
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
 * -> bridged transparently to USB_CDC_UART_BRIDGE_PORT, see
 * Uart_Bridge_Service() and USART3_IRQHandler().
 * -----------------------------------------------------------------------
 */

#define UART_RX_BUF_LEN   256
#define UART_BRIDGE_CHUNK 64 /* matches the USB-CDC bulk packet size */

static volatile uint8_t uart_rx_buf[UART_RX_BUF_LEN];
static volatile uint16_t uart_rx_head, uart_rx_tail, uart_rx_count;

static void USART3_Init(uint32_t baudrate)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};
    USART_InitTypeDef USART_InitStructure = {0};

    RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART3, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB, ENABLE);

    /* PB3 (UART.Rx net -> USART3 TX): driven by the MCU */
    GPIO_InitStructure.GPIO_Pin = GPIO_Pin_3;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_Init(GPIOB, &GPIO_InitStructure);

    /* PB4 (UART.Tx net -> USART3 RX): sensed by the MCU, pulled up so an
     * unconnected/floating program connector idles high (UART idle state)
     * instead of floating and triggering spurious framing noise. */
    GPIO_InitStructure.GPIO_Pin = GPIO_Pin_4;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IPU;
    GPIO_Init(GPIOB, &GPIO_InitStructure);

    USART_InitStructure.USART_BaudRate = baudrate;
    USART_InitStructure.USART_WordLength = USART_WordLength_8b;
    USART_InitStructure.USART_StopBits = USART_StopBits_1;
    USART_InitStructure.USART_Parity = USART_Parity_No;
    USART_InitStructure.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    USART_InitStructure.USART_Mode = USART_Mode_Rx | USART_Mode_Tx;

    USART_Init(USART3, &USART_InitStructure);
    USART_ITConfig(USART3, USART_IT_RXNE, ENABLE);
    NVIC_EnableIRQ(USART3_IRQn);
    USART_Cmd(USART3, ENABLE);
}

/* Drains USART3's RX ring (filled by USART3_IRQHandler()) into
 * USB_CDC_UART_BRIDGE_PORT, and USB_CDC_UART_BRIDGE_PORT's RX into USART3 -
 * a transparent byte-for-byte bridge, no protocol of its own. Call every
 * main-loop iteration, same as USB_CDC_Poll(). */
static void Uart_Bridge_Service(void)
{
    uint8_t chunk[UART_BRIDGE_CHUNK];
    uint16_t n = 0;

    /* UART -> USB */
    NVIC_DisableIRQ(USART3_IRQn);
    while (n < sizeof(chunk) && uart_rx_count > 0)
    {
        chunk[n++] = uart_rx_buf[uart_rx_tail];
        uart_rx_tail = (uint16_t)((uart_rx_tail + 1) % UART_RX_BUF_LEN);
        uart_rx_count--;
    }
    NVIC_EnableIRQ(USART3_IRQn);

    if (n > 0)
    {
        USB_CDC_Write(USB_CDC_UART_BRIDGE_PORT, chunk, n);
    }

    /* USB -> UART */
    uint16_t m = USB_CDC_Read(USB_CDC_UART_BRIDGE_PORT, chunk, sizeof(chunk));
    for (uint16_t i = 0; i < m; i++)
    {
        while (USART_GetFlagStatus(USART3, USART_FLAG_TXE) == RESET)
            ;
        USART_SendData(USART3, chunk[i]);
    }
}

/* -----------------------------------------------------------------------
 * Channel scan: triggered by the user button (see Button_EXTI_Init() and
 * g_scan_requested). Steps mirror the per-channel state machine below.
 * -----------------------------------------------------------------------
 */

typedef enum
{
    SCAN_STATE_MUX_DISABLE = 0,   /* 1. disable all CH446Q outputs */
    SCAN_STATE_SETTLE_DISABLE,    /* 2. wait MUX_SETTLE_MS */
    SCAN_STATE_MUX_CONNECT,       /* 3+4. connect BAT.CH<n> -> BAT_MON and enable it */
    SCAN_STATE_SETTLE_CONNECT,    /* 5. wait MUX_SETTLE_MS to let it settle */
    SCAN_STATE_SAMPLE,            /* 6+7. average multiple ADC reads */
    SCAN_STATE_REPORT,            /* 8. report over USB-CDC + update the VU meter */
    SCAN_STATE_DONE,
} scan_state_t;

/* Measures one battery channel end-to-end and reports it - see the
 * scan_state_t states above (steps 1-8 of README.md's channel-scan
 * procedure). Step 9 (move to the next channel) is Run_Channel_Scan()'s
 * loop below. Every state here is a single, short, blocking operation, same
 * as the rest of this file's mux/ADC/LED helpers - there's no background
 * timer to make the MUX_SETTLE_MS waits non-blocking. */
static void Scan_Channel(uint8_t channel)
{
    scan_state_t state = SCAN_STATE_MUX_DISABLE;
    uint16_t mv = 0;

    while (state != SCAN_STATE_DONE)
    {
        switch (state)
        {
        case SCAN_STATE_MUX_DISABLE:
            Mux_Reset(); /* clears every CH446Q crosspoint */
            state = SCAN_STATE_SETTLE_DISABLE;
            break;

        case SCAN_STATE_SETTLE_DISABLE:
            Delay_Ms(MUX_SETTLE_MS);
            state = SCAN_STATE_MUX_CONNECT;
            break;

        case SCAN_STATE_MUX_CONNECT:
            /* The CH446Q has no separate global output-enable: its STB
             * pulse both programs and enables the new crosspoint in the
             * same operation, so "configure" and "enable" collapse into
             * this one Mux_Write() call. */
            Mux_Write(channel_to_x[channel], MUX_Y_BAT_MON, 1);
            state = SCAN_STATE_SETTLE_CONNECT;
            break;

        case SCAN_STATE_SETTLE_CONNECT:
            Delay_Ms(MUX_SETTLE_MS);
            state = SCAN_STATE_SAMPLE;
            break;

        case SCAN_STATE_SAMPLE:
            mv = Bat_Mon_Read_mV_Averaged(CHANNEL_SCAN_SAMPLES);
            state = SCAN_STATE_REPORT;
            break;

        case SCAN_STATE_REPORT:
            channel_mv[channel] = mv;
            Set_Channel_VU_Meter(channel, mv);

            if (USB_CDC_IsOpen(USB_CDC_REPORT_PORT))
            {
                char line[32];
                int len = snprintf(line, sizeof(line), "CH%u %u mV\r\n", (unsigned)channel, (unsigned)mv);
                if (len > 0)
                {
                    USB_CDC_Write(USB_CDC_REPORT_PORT, (uint8_t *)line, (uint16_t)len);
                }
            }
            USB_CDC_Poll(); /* flush this channel's report before moving on */

            PRINT("CH%u: %u mV\r\n", (unsigned)channel, (unsigned)mv);
            state = SCAN_STATE_DONE;
            break;

        case SCAN_STATE_DONE:
        default:
            break;
        }
    }
}

/* After a scan finishes, reconnects every BAT.CHx channel to the charger
 * output (Y0) so all connected ITEN cells resume charging between scans. */
static void Mux_Connect_Charger(void)
{
    Mux_Reset(); /* 1. disable all outputs */
    Delay_Ms(MUX_SETTLE_MS); /* 2. wait 10ms */

    for (uint8_t channel = 0; channel < NUM_CHANNELS; channel++)
    {
        /* 3+4. connect *and* enable BAT.CH<n> -> Y0: as in Scan_Channel(),
         * the CH446Q's STB pulse does both atomically per crosspoint. */
        Mux_Write(channel_to_x[channel], MUX_Y_CHARGER, 1);
    }
}

/* 9. Sweep every channel in turn, then resume charging on all of them. */
static void Run_Channel_Scan(void)
{
    for (uint8_t channel = 0; channel < NUM_CHANNELS; channel++)
    {
        Scan_Channel(channel);
    }

    Mux_Connect_Charger();

    /* Start (or restart) the VU-meter display timeout - see
     * vu_meter_off_in_ms's decrement in the main loop. */
    vu_meter_off_in_ms = VU_METER_DISPLAY_S * 1000;
}

/* -----------------------------------------------------------------------
 * Main
 * -----------------------------------------------------------------------
 */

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
    Dummy_Load_Timer_Init();
    Button_EXTI_Init();
    Mux_GPIO_Init();
    Mux_Connect_Charger(); /* charge every connected cell by default until the first scan */
    Bat_Mon_ADC_Init();
    USB_CDC_Init();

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
        USB_CDC_Poll();
        Uart_Bridge_Service();

        if (g_scan_requested)
        {
            g_scan_requested = 0;
            Run_Channel_Scan();

            /* Re-arm the button IRQ: by now the scan (tens of ms per
             * channel) plus this guard delay have long outlasted any
             * contact bounce from the press that triggered it. */
            Delay_Ms(BUTTON_DEBOUNCE_MS);
            EXTI_ClearITPendingBit(BUTTON_EXTI_LINE);
            NVIC_EnableIRQ(BUTTON_EXTI_IRQ);
        }

        if (vu_meter_off_in_ms > 0)
        {
            vu_meter_off_in_ms = (vu_meter_off_in_ms > MAIN_LOOP_PERIOD_MS) ? (vu_meter_off_in_ms - MAIN_LOOP_PERIOD_MS) : 0;
            if (vu_meter_off_in_ms == 0)
            {
                Clear_Channel_LEDs();
            }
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
        Delay_Ms(MAIN_LOOP_PERIOD_MS);
    }
}

/* -----------------------------------------------------------------------
 * Interrupt handlers
 * -----------------------------------------------------------------------
 */

/* USER BUTTON (SW1/PA4, EXTI Line 4). Debounced by masking this IRQ (see
 * NVIC_DisableIRQ() below) until the main loop has finished the scan it
 * requests and re-arms it (see BUTTON_DEBOUNCE_MS in main()) - so any
 * further edges from contact bounce on the same press are simply ignored,
 * rather than needing a separate bounce timer. */
void EXTI7_0_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void EXTI7_0_IRQHandler(void)
{
    if (EXTI_GetITStatus(BUTTON_EXTI_LINE) != RESET)
    {
        EXTI_ClearITPendingBit(BUTTON_EXTI_LINE);
        NVIC_DisableIRQ(BUTTON_EXTI_IRQ); /* re-enabled by the main loop once the scan is done */
        g_scan_requested = 1;
    }
}

/* Dummy-load toggle (TIM3 update, every DUMMY_LOAD_TOGGLE_INTERVAL_S). */
void TIM3_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void TIM3_IRQHandler(void)
{
    if (TIM_GetITStatus(TIM3, TIM_IT_Update) != RESET)
    {
        TIM_ClearITPendingBit(TIM3, TIM_IT_Update);
        GPIO_WriteBit(DUMMY_LOAD_PORT, DUMMY_LOAD_PIN,
                      GPIO_ReadOutputDataBit(DUMMY_LOAD_PORT, DUMMY_LOAD_PIN) ? Bit_RESET : Bit_SET);
    }
}

/* UART3 RX (program connector) - queues received bytes for
 * Uart_Bridge_Service() to forward to USB_CDC_UART_BRIDGE_PORT. */
void USART3_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void USART3_IRQHandler(void)
{
    if (USART_GetITStatus(USART3, USART_IT_RXNE) != RESET)
    {
        uint8_t byte = (uint8_t)USART_ReceiveData(USART3); /* also clears RXNE */

        if (uart_rx_count < UART_RX_BUF_LEN)
        {
            uart_rx_buf[uart_rx_head] = byte;
            uart_rx_head = (uint16_t)((uart_rx_head + 1) % UART_RX_BUF_LEN);
            uart_rx_count++;
        }
        /* else: ring full, drop the byte - USB host isn't draining fast enough */
    }
}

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
