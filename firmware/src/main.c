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
 *   - 33 WS2812-style RGB LEDs on one chain (LED.DATA, PA7): 3 for an overall
 *     STATUS group first, then 3 per battery channel, CH9 down to CH0.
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
 *     and to two USB-CDC virtual COM ports (lib/usb_cdc/, one composite
 *     device): USB_CDC_REPORT_PORT carries the host command protocol (see
 *     PROTOCOL.md and Protocol_Service() below) - request/response control
 *     of per-channel measurement/enable/charge/monitor, plus the
 *     button-triggered channel scan's output, now sent as unsolicited
 *     "!..." events on the same port; USB_CDC_UART_BRIDGE_PORT is a
 *     transparent bridge to the program connector's UART, off by default and
 *     switched on with the PROG command (see Protocol_Cmd_Prog()).
 *
 * Pressing the user button (SW1/PA4, debounced EXTI4 interrupt) triggers a
 * one-shot scan of all 10 battery channels: for each channel in turn, the
 * CH446Q mux is cleared, settled, reconnected to that channel, settled
 * again, sampled multiple times on the ADC and averaged, then the result is
 * reported over USB-CDC (if a host is connected) and that channel's 3 LEDs
 * are set as a little VU meter. See Scan_Channel()/Run_Channel_Scan(). Once
 * every channel has been measured, all 10 are reconnected to the charger
 * output (Y0) so charging resumes until the next scan - Mux_Connect_Charger().
 * After VU_METER_DISPLAY_S seconds the channel LEDs go back to showing each
 * channel's charge status (vu_meter_off_in_ms in the main loop,
 * Set_Channel_Charge_Status()).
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

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <ch32x035_flash.h>

#include "ch446q.h"
#include "debug.h"
#include "usb_cdc.h"

/* -----------------------------------------------------------------------
 * Pin / peripheral definitions (see README.md for the full pinout table)
 * -----------------------------------------------------------------------
 */

/* Battery-monitor ADC input (BAT_MON_BUFFER, buffered output of the mux) */
#define BAT_MON_PORT    GPIOA /* PA0 */
#define BAT_MON_PIN     GPIO_Pin_0
#define BAT_MON_CHANNEL ADC_Channel_0

/* User button (SW1) and dummy-load MOSFET gate (T1) */
#define BUTTON_PORT        GPIOA /* PA4 */
#define BUTTON_PIN         GPIO_Pin_4
#define BUTTON_EXTI_LINE   EXTI_Line4
#define BUTTON_EXTI_IRQ    EXTI7_0_IRQn
#define BUTTON_DEBOUNCE_MS (50)  /* held low after a scan finishes before re-arming the button IRQ */
#define DUMMY_LOAD_PORT    GPIOA /* PA3 */
#define DUMMY_LOAD_PIN     GPIO_Pin_3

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
#define STATUS_LED_BASE  (0)              /* STATUS is the first group on the chain */
#define CHANNEL_LED_BASE (LEDS_PER_GROUP) /* first channel LED, right after STATUS */

/* LED i (0..LEDS_PER_GROUP-1) of a channel's group. The chain runs from CH9 down
 * to CH0: CH9 is LEDs 3-5, right after STATUS, and CH0 is LEDs 30-32 at the far
 * end. Index through this rather than by channel * LEDS_PER_GROUP. */
#define CHANNEL_LED(ch, i) \
    (CHANNEL_LED_BASE + (((NUM_CHANNELS - 1) - (ch)) * LEDS_PER_GROUP) + (i))
#define Pixel_PRE_LEN    (12u)                           /* SPI bytes per LED: 3 channels x 4 bytes/channel */
#define Pixel_RESET_LEN  (25u)                           /* SPI bytes for WS2812 reset pulse (>50us of 0x00) */
#define COLOR_BUFFER_LEN (((LEDS_NUM * 3) * Pixel_PRE_LEN) + Pixel_RESET_LEN)
#define SPI1_DMA_TX_CH   DMA1_Channel3

#define UART_BAUDRATE (115200)

/* Which of usb_cdc.h's USB_CDC_NUM_INSTANCES virtual COM ports carries the
 * channel-scan report (see Scan_Channel()), and which is bridged
 * transparently to USART3/the program connector (see Uart_Bridge_Service()).
 * The host sees them by their interface strings, "config" and "prog" - see
 * lib/usb_cdc/usb_cdc_desc.c, which has to follow if these are swapped. */
#define USB_CDC_REPORT_PORT      (0) /* "config" */
#define USB_CDC_UART_BRIDGE_PORT (1) /* "prog" - only present while PROG is ON, see Protocol_Cmd_Prog() */

/* How long after the PROG reply is queued the re-enumeration happens. The
 * host's own port disappears with every other one (see
 * USB_CDC_SetActiveInstances()), so the OK line has to be not just sent but
 * read before that; a few main-loop passes of USB_CDC_Poll() are needed to
 * push it out at all. Generous rather than tight - this runs at most once per
 * session, and losing the confirmation makes the command look broken. */
#define PROG_SWITCH_DELAY_MS (250)

/* How often the board re-measures every channel on its own.
 *
 * Without this the only readings the board ever has are from boot and from a
 * button press, so the status LEDs and the charge display assert a verdict as old
 * as the last time somebody asked - "all full" stays lit after the sheet has been
 * swapped, and a sheet that fills up while nobody is looking never turns green.
 *
 * A sweep costs tens of milliseconds per channel with that channel off the
 * charger, so a minute's period gives up well under 1% of charging time. */
#define AUTO_SCAN_PERIOD_MS (60000)

/* Per-channel voltage scan (triggered by the user button - see
 * Scan_Channel()): settle time after clearing/making a CH446Q crosspoint,
 * and how many ADC samples to average per channel. */
#define MUX_SETTLE_MS        (10)
#define CHANNEL_SCAN_SAMPLES (16)

#define MAIN_LOOP_PERIOD_MS (20) /* how often the main loop repeats - see Delay_Ms() at the bottom of it */

/* How long the channel LEDs keep showing the last scan's VU meter before
 * going back to each channel's charge status - see vu_meter_off_in_ms in the
 * main loop. */
#define VU_METER_DISPLAY_S (5)

/* How often the dummy-load gate (PA3/T1) toggles, driven by TIM3 - see
 * Dummy_Load_Timer_Init()/TIM3_IRQHandler(). 16-bit ARR at a 1ms tick caps
 * this at 65 seconds. */
#define DUMMY_LOAD_TOGGLE_INTERVAL_S (5)

/* The dummy load exists to keep a USB power bank awake, and it has to be HELD
 * while charging rather than blinked.
 *
 * Ten solid-state cells take milliamps only briefly - they reach most of their
 * charge within minutes - after which the whole panel falls to microamps. That
 * is far below the load at which a bank concludes nothing is connected, and
 * banks switch off under negligible load by design, under the power-saving
 * rules they are sold to. Observed: a bank charging a panel of empty tags shut
 * itself off partway through.
 *
 * What makes that bad rather than merely inconvenient is that the panel then
 * feeds the board backwards through the charge rail - a charged panel with no
 * USB cable attached still lights the LEDs - so a stalled charger looks exactly
 * like a working one while the cells drain.
 *
 * A load that is on for five seconds and off for five is off for half the time,
 * and a bank only has to notice once. So it follows the charge state. */
static void Dummy_Load_Update(void);
static uint8_t Dummy_Load_Wanted(void);

/* Battery voltage window used to pick a channel LED color/VU level: the
 * ITEN PWY0150S/0250S/1500S cells (Datasheets/ITEN Battery/) all spec a
 * 1.5-2.7V charge-discharge range. The MCU (and so the ADC and the BAT_MON
 * buffer op-amp, U3) run off the +2V7 rail (U1, XC6206P272MR), so neither
 * the battery voltage nor the ADC input ever exceeds that - hence VREF also
 * being 2700mV, not the 5V USB/VBUS rail.
 * Partly verified since. U3 is a single SOT-23-5 op-amp wired unity-gain, so
 * there is no gain to characterise, and a Fluke 179 on TP6 read the rail at
 * 2.704 V moving at most 3 mV - within 0.15 % of the 2700 assumed here, with no
 * load on the charge path.
 *
 * What remains open is structural rather than a calibration: the reference IS
 * the rail being measured against, so the ADC cannot see its own reference
 * move. Cell readings come out high exactly when the rail sags, and the sag is
 * real - healthy cells sit 21-51 mV low whenever another channel draws. Reading
 * the internal bandgap on ADC channel 15 would fix it, with two caveats: the
 * part-to-part spread is +/-3.3 %, larger than the sag it would correct, so it
 * needs calibrating per part against a meter; and channel 15 does not exist on
 * parts whose lot number ends with 0 as the fifth-to-last digit, so its
 * availability has to be detected rather than assumed.
 */
/* "Empty" is 1100, not the datasheet's 1.5 V. The ITEN cells spec a 1.5-2.7 V
 * charge-discharge range, but the InPlay IN100 runs down to 1.1 V and a tag
 * goes on beaconing the whole way, so a display bottoming out at 1500 shows
 * nothing for the last 400 mV of genuine working range - a cell that is still
 * doing its job reads as flat and red. Measured: healthy cells take 105-114
 * minutes to fall from full to 1100 mV on their own enable dividers. */
#define BATTERY_MV_EMPTY (1100)

/* "Full" is 2630, not the 2700 rail. A cell on charge never reaches the rail
 * voltage: measured healthy cells sit 21-51 mV below it whenever another
 * channel is drawing, because the charge path is shared, and cells coming off
 * a five-hour charge read 2646-2654 mV. A 2700 threshold therefore means the
 * green "full" indication can essentially never appear, and never at all while
 * a neighbouring channel charges. 2630 sits below the observed full range and
 * above a partially charged cell. */
#define BATTERY_MV_FULL  (2630)
#define ADC_VREF_MV      (2700) /* ADC reference = VDD = +2.7V (U1), unity-gain buffer */

typedef struct
{
    uint8_t g; /* Green */
    uint8_t r; /* Red */
    uint8_t b; /* Blue */
} ws2812b_color_t;

static ws2812b_color_t leds[LEDS_NUM];
static uint8_t color_buf[COLOR_BUFFER_LEN] = {0};

/* CHANNEL NUMBERS ARE THE ORDER THE CELLS ARE USED IN, NOT THE SCHEMATIC'S
 * BAT.CH<n> NET NAMES. Channel 0 is the first cell used and channel 9 the last.
 * The schematic labels the charge lines the other way round: BAT.CH9 charges
 * channel 0, and BAT.CH0 charges channel 9.
 *
 * Measured on hardware (a known voltage injected on one tail, reading which tag
 * responded): the BAT.CH0 net (P2 pin 5) serves beacon 10, gated by EN9 (P3
 * contact 7). So:
 *
 *   channel 0 = BAT.CH9 = EN0 = beacon 1   (first cell used)
 *   channel 9 = BAT.CH0 = EN9 = beacon 10  (last cell used)
 *
 * The EN names already run with the channels; only BAT.CH<n> is reversed, and
 * CHANNEL_X() is the one place that deals with it. */

/* Enable outputs, routed to the program connector (P3) as EN0..EN9, indexed by
 * channel - EN<n> gates channel n. Each one enables the IN100 on its beacon,
 * which powers up and starts transmitting. They are not charge control -
 * charging is done entirely through Y0. */
static const struct
{
    GPIO_TypeDef *port;
    uint16_t pin;
} channel_enable[NUM_CHANNELS] = {
    {GPIOB, GPIO_Pin_5},  /* EN0 - channel 0, beacon 1 */
    {GPIOB, GPIO_Pin_6},  /* EN1 */
    {GPIOB, GPIO_Pin_7},  /* EN2 */
    {GPIOB, GPIO_Pin_8},  /* EN3 */
    {GPIOB, GPIO_Pin_9},  /* EN4 */
    {GPIOB, GPIO_Pin_10}, /* EN5 */
    {GPIOB, GPIO_Pin_11}, /* EN6 */
    {GPIOB, GPIO_Pin_12}, /* EN7 */
    {GPIOC, GPIO_Pin_14}, /* EN8 */
    {GPIOC, GPIO_Pin_15}, /* EN9 - channel 9, beacon 10 */
};

/* BAT.CH<n> net -> CH446Q X-input mapping, read directly off the schematic (U2)
 * and INDEXED BY NET NAME, NOT BY CHANNEL:
 *   X6=BAT.CH2  X7=BAT.CH3  X8=BAT.CH4  X9=BAT.CH5  X10=BAT.CH6
 *   X11=BAT.CH7 X12=BAT.CH9 X13=BAT.CH8 X14=BAT.CH0 X15=BAT.CH1
 * (X0..X5 are unused). Use CHANNEL_X() to reach a channel; indexing this with a
 * channel number switches the mirror-image cell, which looks entirely
 * reasonable in a code review. */
static const uint8_t bat_ch_to_x[NUM_CHANNELS] = {
    14, /* BAT.CH0 - channel 9 */
    15, /* BAT.CH1 */
    6,  /* BAT.CH2 */
    7,  /* BAT.CH3 */
    8,  /* BAT.CH4 */
    9,  /* BAT.CH5 */
    10, /* BAT.CH6 */
    11, /* BAT.CH7 */
    13, /* BAT.CH8 */
    12, /* BAT.CH9 - channel 0 */
};

/* A channel's CH446Q X input. See the note above bat_ch_to_x[]. */
#define CHANNEL_X(ch) (bat_ch_to_x[(NUM_CHANNELS - 1) - (ch)])

#define MUX_Y_BAT_MON (1) /* CH446Q Y1 = BAT_MON, feeds the buffer op-amp (U3) -> PA0 */
#define MUX_Y_CHARGER (0) /* CH446Q Y0 = charger output, see Mux_Connect_Charger() */
#define MUX_Y_EXT_MON (7) /* CH446Q Y7 = EXT_MON, broken out to test header P1 */

/* Where Measure_Channel_mV() drains a channel's node before reading it. On this
 * board that is EXT_MON, because the 100k across P1 is the only defined pull-down
 * on the X side; a revision that gives the drain its own output should point this
 * at it and leave EXT_MON as the pure observation point it was meant to be. */
#define MUX_Y_DRAIN   MUX_Y_EXT_MON
/* An unused X input, closed onto two Y outputs at once to join them - the
 * CH446Q only switches X to Y, so two Ys can only meet through a common X. The
 * drain uses it to reach BAT_MON, the presence pass to read the bare rail. */
#define MUX_X_JUMPER (0)

/* How long a channel's node and BAT_MON are held on the drain together - see
 * Mux_Drain(). The RC is about 10 us (100k against ~100 pF), so this is
 * generous; it is the figure the lab firmware and its self-test use, which is
 * what has been run on hardware.
 *
 * The drain used to reach the X node only, for 50 us, and an empty channel then
 * read 0.605 of whichever channel was measured before it: BAT_MON is shared by
 * every channel and kept the previous reading. Several variants were measured
 * then (b32847f), including this one reading worse - but with MUX.RST idling
 * at the level that, per the CH446Q datasheet, holds every crosspoint open. That
 * was wrong (see Ch446q_Init()), so those figures need re-measuring against this
 * method before they are taken to describe the board. */
#define DRAIN_MS (10)

/* Set at boot by Drain_Probe(): whether the 100k across P1 is fitted, so that
 * Y7 really is a drain. Without it "draining" does nothing, and the readings
 * that follow look like data rather than like a mistake. Never fit a wire link
 * there instead: it would short a cell through the mux. */
static uint8_t g_drain_fitted = 0;

/* Free-running counter for the STATUS animations, advanced once per main loop. */
static uint32_t status_ms = 0;

/* Drain probe verdict: BAT_MON charged from the rail must read above this, and
 * collapse to under a quarter of it on the drain. The lab self-test's criterion. */
#define DRAIN_PROBE_MIN_COUNTS (1000)

/* PRESENCE, from the lab firmware, which measured it (its PROTOCOL.md). Two
 * tests, and a channel is present if EITHER passes, because each misses the
 * end of the range the other catches:
 *
 * Pull-down: with a channel on the rail (Y0) and BAT_MON (Y1) together, BAT_MON
 * reads that channel's node while the rail feeds it. Nothing attached, it
 * follows the bare rail (rail0, read through MUX_X_JUMPER); a cell drags it
 * down while it charges. Present if at least PRESENT_PULLDOWN_COUNTS below.
 *
 * Level: after the drain, a cell that holds CELL_PRESENT_MV. Only meaningful
 * when the drain is fitted, so skipped otherwise.
 *
 *   case          level     pull-down   caught by
 *   flat cell      15 mV      3334      pull-down only
 *   1.9 V cell   1924 mV      1174      both
 *   2.47 V cell  2467 mV       351      both
 *   full cell    2650 mV        73      level only
 *   empty slot     33 mV         1      neither
 *
 * Measured on the lab firmware, not yet on this one. */
#define PRESENT_PULLDOWN_COUNTS (200)
#define CELL_PRESENT_MV         (500)

static uint16_t channel_mv[NUM_CHANNELS];

/* Which channels should be connected to the charger (Y0) whenever they
 * aren't being measured/monitored - defaults to "every channel" (matching
 * Mux_Connect_Charger()'s startup/button-scan behavior), updated by the
 * CHARGE command (Protocol_Cmd_Charge()) and consulted by
 * Measure_Channel_mV()/Protocol_Cmd_Monitor() to restore a channel's
 * charger connection afterward. A channel can't be both charging and
 * measured/monitored at once - see PROTOCOL.md. */
static uint16_t g_charge_mask = (1u << NUM_CHANNELS) - 1;

/* Channels the last scan found cut off the sheet - see Panel_First_On_Sheet().
 * They are kept off the charger whatever g_charge_mask says, and kept apart
 * from it so that a host's own CHARGE exclusions survive a scan, and a cut can
 * be undone. Cleared when a panel is plugged in (see the main loop), and
 * recomputed by every scan. */
static uint16_t g_cut_mask = 0;

/* Channels a person has told the board not to charge - see EXCLUDE in PROTOCOL.md.
 * It overrides g_charge_mask: a later CHARGE ... 1 does not put an excluded channel
 * back on. By default it lasts until the next reset; "EXCLUDE ... SAVE" also stores
 * it in flash (Settings_*), so it is back at power-up - for a cell found bad on a
 * sheet that stays on this charger until its tags are used up. The channel LEDs
 * show it, so a stored one is not left on by accident for the next sheet. */
static uint16_t g_exclude_mask = 0;
static uint16_t g_exclude_stored = 0; /* what the flash record holds - see Settings_* */

/* What the last scan found, kept so the idle display can tell "on the rail with
 * a cell in it" from "on the rail with nothing in it". Run_Channel_Scan()
 * computed this and threw it away, so every channel the charge mask selected
 * looked identical whether or not it held a cell - and the mask defaults to all
 * ten. */
static uint16_t g_present_mask = 0;
static uint8_t  g_have_scanned = 0;

/* The last sweep's !PANEL payload, kept so a host that connects afterwards can be
 * told exactly what the sweep told whoever happened to be listening at the time -
 * see Protocol_Report_Cached_State(). Stored rather than recomputed so the replay
 * cannot disagree with the original. */
static uint8_t  g_panel_first = NUM_CHANNELS;
static uint16_t g_panel_faults = 0;

/* Whether a channel goes on the charger: selected, and not cut. */
/* The beacon a channel holds: the tag's position on the sheet, counted from 1 in the
 * order tags are cut. Physical and convention-free, which the channel number is not -
 * this firmware numbers channel 0 as the first cell used, while the lab firmware
 * numbers it the other way round, so the same channel number means a different cell
 * in each. Reported alongside the channel in every per-cell record so a capture says
 * what it measured without the reader having to know which build produced it.
 *
 * Both numberings agree on the physical mapping (BAT.CH0 is beacon 10 either way), so
 * a beacon number is comparable across them where a channel number is not. */
#define CHANNEL_BEACON(ch) ((ch) + 1)

#define CHARGING_MASK() ((uint16_t)(g_charge_mask & (uint16_t)~g_cut_mask & (uint16_t)~g_exclude_mask))
#define CHANNEL_CHARGES(ch) (((CHARGING_MASK() >> (ch)) & 1u) != 0)

/* Channel currently connected to the external-monitor header (Y7,
 * EXT_MON), or -1 if none - see Protocol_Cmd_Monitor(). Only one channel
 * can be monitored at a time, and MEAS refuses to run while this is set -
 * see Protocol_Cmd_Meas(). */
static int8_t g_monitor_channel = -1;

/* Set by EXTI7_0_IRQHandler() on a debounced user-button press; consumed
 * (and cleared) by the main loop, which then runs the channel scan. */
static volatile uint8_t g_scan_requested = 0;

/* Milliseconds left before the channel LEDs go back from the last scan's VU
 * meter to charge status (Set_Channel_Charge_Status()), counted down by
 * MAIN_LOOP_PERIOD_MS per main-loop iteration; 0 means charge status is
 * showing. Reset to VU_METER_DISPLAY_S*1000 every time Run_Channel_Scan()
 * finishes. */
static uint32_t vu_meter_off_in_ms = 0;

/* Deferred PROG switch: the CDC instance count to re-enumerate with, and the
 * milliseconds left before doing it - counted down by MAIN_LOOP_PERIOD_MS per
 * main-loop iteration, same as vu_meter_off_in_ms above. 0 means nothing
 * pending. Deferred rather than done inside the command because it takes the
 * commanding port down with it - see PROG_SWITCH_DELAY_MS. */
static uint8_t prog_switch_to = 0;
static uint32_t prog_switch_in_ms = 0;

/* Milliseconds until the next unprompted channel sweep, counted down per
 * main-loop iteration - see AUTO_SCAN_PERIOD_MS. Reset by any scan, so a button
 * press also postpones the next automatic one. */
static uint32_t auto_scan_in_ms = AUTO_SCAN_PERIOD_MS;

/* AUTOSCAN 0 stops the unprompted sweeps until AUTOSCAN 1 or a reset. Every sweep
 * closes each channel onto the charge rail for its presence test (Rail_Pass()),
 * whether that channel is charging or not, so a minute's sweeps top up a cell that
 * a capacity test is deliberately discharging. Button scans and SCAN still run. */
static uint8_t g_autoscan_enabled = 1;

/* Set when the scan the main loop is about to run was not asked for by a person:
 * it reports and updates exactly as a button scan does, but leaves the channel
 * LEDs showing charge status instead of taking them over with the VU meter. A
 * display that reshuffles itself every minute is worse than no display. */
static volatile uint8_t g_scan_quiet = 0;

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
        leds[CHANNEL_LED(channel, i)] = (i < level) ? color : (ws2812b_color_t){0};
    }
}

/* All of a channel's LEDs red: it reads empty but cannot have been cut - see
 * Panel_First_On_Sheet(). The VU meter never lights red on its own, since
 * anything under BATTERY_MV_EMPTY lights nothing, so this cannot be mistaken
 * for a reading. */
static void Set_Channel_Fault(uint8_t channel)
{
    for (int i = 0; i < LEDS_PER_GROUP; i++)
    {
        leds[CHANNEL_LED(channel, i)] = (ws2812b_color_t){.g = 0x00, .r = 0x40, .b = 0x00};
    }
}

/* What every channel's LEDs show when no scan result is on display - see
 * vu_meter_off_in_ms in the main loop. The STATUS group is left alone.
 *
 * "Charging" means connected to the charger output (Y0), which is all this
 * board can know: there is no current sense, so a full cell on the rail looks
 * the same as a filling one. Dim, because this is on for hours.
 *
 *   blue, three  - on the charge rail with a cell in the slot
 *   blue, one    - on the rail, but no scan has run, so the slot is unconfirmed
 *   purple       - on the external monitor, so off the rail (see MONITOR)
 *   purple, one  - kept off the rail by EXCLUDE
 *   off          - not charging, or charging an empty slot
 *
 * Needs its own colours: red, yellow and green belong to the VU meter and the
 * fault indication, so a charge status cannot be misread as a measurement. */
static void Set_Channel_Charge_Status(void)
{
    for (uint8_t channel = 0; channel < NUM_CHANNELS; channel++)
    {
        ws2812b_color_t color = {0};

        uint8_t lit = LEDS_PER_GROUP;

        if (g_monitor_channel == (int8_t)channel)
        {
            color = (ws2812b_color_t){.g = 0x00, .r = 0x08, .b = 0x10}; /* purple: monitored */
        }
        else if (g_exclude_mask & (1u << channel))
        {
            /* One purple LED: excluded by EXCLUDE. Seen through the orange sheet
             * every colour is already taken - red/yellow/green by the VU meter,
             * blue by charging, purple by the monitor - and a new one does not
             * survive the filter (dim white read as orange, cyan as green), so this
             * differs from the monitor by lighting one LED rather than three.
             * Chosen on a board with a sheet over it. */
            color = (ws2812b_color_t){.g = 0x00, .r = 0x08, .b = 0x10};
            lit = 1;
        }
        else if (CHANNEL_CHARGES(channel))
        {
            if (!g_have_scanned)
            {
                /* On the rail, but nothing is known about the slot yet. One LED
                 * rather than three says "connected, unconfirmed": the board
                 * should not claim ten cells before it has looked. */
                color = (ws2812b_color_t){.g = 0x00, .r = 0x00, .b = 0x10};
                lit = 1;
            }
            else if (g_present_mask & (1u << channel))
            {
                color = (ws2812b_color_t){.g = 0x00, .r = 0x00, .b = 0x10}; /* blue: charging a cell */
            }
            /* else: on the rail with nothing in it - stays dark */
        }

        for (int i = 0; i < LEDS_PER_GROUP; i++)
        {
            leds[CHANNEL_LED(channel, i)] = (i < lit) ? color : (ws2812b_color_t){0};
        }
    }
}

/* -----------------------------------------------------------------------
 * CH446Q analog mux driver (serial-address mode, P/-S tied to GND)
 * -----------------------------------------------------------------------
 *
 * MUX.DAT/MUX.CS-CK (PC18/PC19) are shifted out by Ch446q_Write(), and
 * MUX.RST/MUX.STB (PA1/PA2) are configured and driven by Ch446q_Init()/
 * Ch446q_Reset()/Ch446q_Write() themselves - either the CH32X035's PIOC
 * coprocessor (default) or a plain-GPIO bit-banged fallback selected with
 * the CH446Q_BITBANG build flag - see ../lib/ch446q/ (inc/ch446q.h,
 * src/ch446q.c and README.md).
 *
 * NOTE: the exact serial bit order/clock edge follows the common "shift 7
 * address bits (X3..X0, Y2..Y0) + 1 data bit, MSB first, then pulse STB to
 * latch" convention used by this class of crosspoint switch. It has not
 * been verified against a CH446Q timing diagram or on real hardware -
 * check with a logic analyzer before relying on it.
 */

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

/* Blocking single-shot read of the currently mux-selected channel.
 *
 * The wait is bounded. An 11-cycle sample plus conversion is a few
 * microseconds, so 1 ms is three orders of magnitude of headroom; if
 * end-of-conversion has not arrived by then it is not going to. This is on the
 * hot path - every MEAS, every channel of every scan - so an unbounded spin
 * here would hang the firmware before USB had anything to say about it, giving
 * a board that flashes, verifies and then does nothing. That exact failure mode
 * cost an evening to diagnose elsewhere in this tree (see lib/ch446q/README.md),
 * and it is not worth risking twice for a loop that cannot usefully block.
 *
 * On timeout it returns 0, which surfaces as 0 mV: visibly wrong rather than
 * invisibly absent. */
static uint16_t Bat_Mon_Read_Raw(void)
{
    ADC_SoftwareStartConvCmd(ADC1, ENABLE);

    for (int waited = 0; ADC_GetFlagStatus(ADC1, ADC_FLAG_EOC) == RESET; waited++)
    {
        if (waited > 1000)
        {
            return 0;
        }
        Delay_Us(1);
    }

    return ADC_GetConversionValue(ADC1);
}

/* Averages `samples` back-to-back single-shot reads of the currently
 * mux-selected channel and converts the result to millivolts. */
static uint16_t Bat_Mon_Read_Counts_Averaged(uint8_t samples)
{
    uint32_t sum = 0;

    for (uint8_t i = 0; i < samples; i++)
    {
        sum += Bat_Mon_Read_Raw();
    }

    return (uint16_t)(sum / samples);
}

static uint16_t Bat_Mon_Counts_To_mV(uint16_t counts)
{
    return (uint16_t)(((uint32_t)counts * ADC_VREF_MV) / 4095);
}

static uint16_t Bat_Mon_Read_mV_Averaged(uint8_t samples)
{
    return Bat_Mon_Counts_To_mV(Bat_Mon_Read_Counts_Averaged(samples));
}


/* -----------------------------------------------------------------------
 * The STATUS group: three independent indicators
 *
 * These three LEDs were driven as one lump - all green for "pack connected", all
 * blue for "programmer", all off otherwise - three pixels carrying one bit. They
 * now carry three separate things:
 *
 *   0  link       green: panel on P2.  blue: programmer on P3.  off: neither.
 *   1  activity   breathing amber while charging; solid green once every
 *                 selected cell is charged; a slow dim pulse when idle.
 *   2  attention  red when a cell is on the rail and still flat; a slow amber
 *                 blink when the drain resistor is missing.
 *
 * Two of these exist because of specific things that went wrong.
 *
 * THE IDLE PULSE. LED 1 never goes fully dark, deliberately. A firmware that has
 * hung looks exactly like one sitting idle: this board has flashed, verified and
 * then done nothing at all, with no USB to ask and nothing on the LEDs. A
 * heartbeat that stops only when the main loop stops turns that into a glance.
 *
 * THE FLAT-CELL ATTENTION. A cell that is present, on the rail and still below
 * BATTERY_MV_EMPTY is not charging, whatever the mask says. One behaved exactly
 * like that for hours - near 700 mV while its nine neighbours climbed past 2500 -
 * and nothing on the board showed it; it was visible only over the serial link.
 *
 * Green is used sparingly. The channel groups already mean "charged" by green, so
 * a status group showing green for something else reads as a full cell - three
 * solid green LEDs beside the channels were repeatedly taken for a charged
 * beacon. LED 1's green therefore means "all selected cells charged", the one
 * meaning consistent with its neighbours.
 * -----------------------------------------------------------------------
 */
static uint8_t Prg_Connected(void);

#define STATUS_BREATHE_MS (2600) /* shared by both activity pulses - see Update_Status_Leds() */ /* charging: dim -> bright -> dim */
#define STATUS_IDLE_MS    (4000) /* idle heartbeat: slower, much dimmer */
#define STATUS_BLINK_MS   (1600) /* attention blink for a missing drain resistor */

/* Triangle wave over `period`, scaled between lo and hi. */
static uint8_t Status_Wave(uint32_t period, uint8_t lo, uint8_t hi)
{
    uint32_t ph = status_ms % period;
    uint32_t tri = (ph < period / 2) ? ph : (period - ph);
    return (uint8_t)(lo + ((uint32_t)(hi - lo) * tri) / (period / 2));
}

static void Update_Status_Leds(uint8_t chg_connected)
{
    uint8_t charging = 0, all_charged = 1, selected = 0, flat_on_rail = 0;

    for (uint8_t ch = 0; ch < NUM_CHANNELS; ch++)
    {
        if (!CHANNEL_CHARGES(ch))
        {
            continue;
        }
        selected = 1;
        charging = 1;
        if (channel_mv[ch] < BATTERY_MV_FULL)
        {
            all_charged = 0;
        }
        if (channel_mv[ch] >= CELL_PRESENT_MV && channel_mv[ch] < BATTERY_MV_EMPTY)
        {
            flat_on_rail = 1;
        }
    }

    /* 0: link */
    if (chg_connected)
    {
        leds[STATUS_LED_BASE + 0] = (ws2812b_color_t){.g = 0x40, .r = 0x00, .b = 0x00};
    }
    else if (Prg_Connected())
    {
        leds[STATUS_LED_BASE + 0] = (ws2812b_color_t){.g = 0x00, .r = 0x00, .b = 0x40};
    }
    else
    {
        leds[STATUS_LED_BASE + 0] = (ws2812b_color_t){0};
    }

    /* 1: activity - never fully off, so a hung board is distinguishable */
    if (charging && selected && all_charged)
    {
        /* Green, but pulsing rather than solid: every selected cell read full at
         * the last sweep, and the charger is still pushing into them, because
         * nothing here terminates a charge - there is no current sense to
         * terminate on. Solid green would claim the job is finished when what is
         * true is "full as far as voltage can tell, and still connected".
         *
         * Deliberately a deep pulse: nearly dark to brighter than any other state
         * here. Perceived brightness goes roughly as the square of the PWM value,
         * so a narrow range reads as a steady light with a flicker in it rather
         * than as a pulse - the first attempt at this ran 0x16..0x40, a 2.9x
         * ratio, and was too subtle to notice. This is ~56x.
         *
         * Same period as the amber breathe below, on purpose: colour already says
         * which state this is, so giving the two different periods only made the
         * board look busier without telling anyone anything. */
        uint8_t v = Status_Wave(STATUS_BREATHE_MS, 0x02, 0x70);
        leds[STATUS_LED_BASE + 1] = (ws2812b_color_t){.g = v, .r = 0x00, .b = 0x00};
    }
    else if (charging)
    {
        uint8_t v = Status_Wave(STATUS_BREATHE_MS, 6, 0x40);
        leds[STATUS_LED_BASE + 1] = (ws2812b_color_t){.g = v, .r = v, .b = 0x00};
    }
    else
    {
        uint8_t v = Status_Wave(STATUS_IDLE_MS, 1, 10);
        leds[STATUS_LED_BASE + 1] = (ws2812b_color_t){.g = 0x00, .r = 0x00, .b = v};
    }

    /* 2: attention */
    if (flat_on_rail)
    {
        leds[STATUS_LED_BASE + 2] = (ws2812b_color_t){.g = 0x00, .r = 0x40, .b = 0x00};
    }
    else if (!g_drain_fitted && (status_ms % STATUS_BLINK_MS) < (STATUS_BLINK_MS / 4))
    {
        leds[STATUS_LED_BASE + 2] = (ws2812b_color_t){.g = 0x18, .r = 0x30, .b = 0x00};
    }
    else
    {
        leds[STATUS_LED_BASE + 2] = (ws2812b_color_t){0};
    }
}


/* -----------------------------------------------------------------------
 * Internal reference (VREFINT, ADC channel 15)
 *
 * The ADC's reference is VDD, which is the +2V7 rail itself, so BAT_MON cannot
 * see that rail move: when the rail sags a cell reads HIGH by exactly the amount
 * the reference dropped, and nothing in the conversion can tell. VREFINT can see
 * it, being a fixed bandgap measured against that same moving reference:
 * counts = V_bandgap / VDD * 4095, so VDD = V_bandgap * 4095 / counts.
 *
 * REPORTED, NEVER APPLIED. mV keeps its fixed-2700 meaning. The datasheet gives
 * V_bandgap as 1.16/1.20/1.24 V - a +/-3.3% part-to-part spread, larger than the
 * rail sag it would correct - so deriving mV from an uncalibrated bandgap would
 * make every reading worse. VDD is only derived once VDDCAL has calibrated this
 * particular part against a meter.
 *
 * Note the ratio needs no calibration: counts1/counts2 gives VDD2/VDD1 directly,
 * so rail MOVEMENT can be measured without a meter even when VDD cannot be
 * stated in volts.
 *
 * The datasheet also says channel 15 does not work on some lots, so availability
 * is detected rather than assumed: across VDD 2.6-2.8 V and the whole bandgap
 * spread a working reference reads 1696-1953 counts, well inside the window
 * below. Anything outside it means absent.
 * -----------------------------------------------------------------------
 */
#define VREF_CHANNEL    ADC_Channel_Vrefint
#define VREF_SAMPLES    (16)
#define VREF_MIN_COUNTS (1600)
#define VREF_MAX_COUNTS (2100)
#define VDDCAL_MIN_MV   (2400)
#define VDDCAL_MAX_MV   (3000)

/* V_bandgap in uV for this part, set by VDDCAL. 0 = not calibrated. RAM only and
 * deliberately so: a stale calibration silently applied to a different board
 * would be worse than none. */
static uint32_t vref_cal_uv = 0;

/* Reads VREFINT and puts BAT_MON back. The first conversion after each channel
 * switch is discarded, being taken while the input is still settling. */
static uint16_t Vref_Read_Raw(void)
{
    uint16_t counts;

    ADC_RegularChannelConfig(ADC1, VREF_CHANNEL, 1, ADC_SampleTime_11Cycles);
    (void)Bat_Mon_Read_Raw();
    counts = Bat_Mon_Read_Counts_Averaged(VREF_SAMPLES);
    ADC_RegularChannelConfig(ADC1, BAT_MON_CHANNEL, 1, ADC_SampleTime_11Cycles);
    (void)Bat_Mon_Read_Raw();
    return counts;
}

static uint8_t Vref_Present(uint16_t counts)
{
    return counts >= VREF_MIN_COUNTS && counts <= VREF_MAX_COUNTS;
}

/* VDD in mV derived from a VREFINT reading; 0 if uncalibrated or absent. */
static uint16_t Vdd_mV(uint16_t counts)
{
    if (!vref_cal_uv || !Vref_Present(counts))
    {
        return 0;
    }
    return (uint16_t)((vref_cal_uv * 4095u / counts + 500u) / 1000u);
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

/* PB3's drive state: push-pull USART output while the bridge is on, a weak
 * pull-up to VDD while it is off.
 *
 * Not high-impedance, and not push-pull all the time either, because of what
 * is on the far side. PB3 is the `UART.Rx` net, which on the beacon panel is
 * ONE BUS SHARED BY ALL TEN TAGS - it reaches ten IN100 `MGPIO4` (UART RX)
 * input pins in parallel, and each of those chips is powered from its own
 * cell, so their VCC rails sit at 1.1-2.7 V rather than at this board's VDD.
 *
 * - Push-pull at VDD therefore sits 0.6-2.2 V above ten chips' rails, forward
 *   biasing each one's upper input clamp with nothing to limit the current.
 * - Floating hands ten CMOS inputs an undefined level, which is the same
 *   mistake PB4 below exists to avoid, except on the far side of the
 *   connector: a floating UART RX on a powered IN100 can oscillate and draw
 *   current out of the cell this board is trying to charge.
 *
 * A pull-up is the compromise: a defined idle-high level, but through the
 * GPIO's own ~30-50 kOhm, so the worst case is tens of microamps for the whole
 * bus rather than milliamps. That also puts PB3 in the same bounded regime
 * PB4's pull-up has always been in. See ../README.md's "UART <-> USB bridge"
 * for what is worth measuring once a board has the 16-way connector fitted -
 * this has NOT been measured, because the board it was written on has no
 * connector for that tail. */
static void Uart_Tx_Pin_Drive(uint8_t driven)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};

    GPIO_InitStructure.GPIO_Pin = GPIO_Pin_3;
    GPIO_InitStructure.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_InitStructure.GPIO_Mode = driven ? GPIO_Mode_AF_PP : GPIO_Mode_IPU;
    GPIO_Init(GPIOB, &GPIO_InitStructure);
}

static void USART3_Init(uint32_t baudrate)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};
    USART_InitTypeDef USART_InitStructure = {0};

    RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART3, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB, ENABLE);

    /* PB3 (UART.Rx net -> USART3 TX): only actually driven while the bridge
     * is on - see Uart_Tx_Pin_Drive(). */
    Uart_Tx_Pin_Drive(0);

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
 * main-loop iteration, same as USB_CDC_Poll().
 *
 * Does nothing but empty the UART's receive ring while the bridge port is
 * switched off (PROG OFF, the default - see Protocol_Cmd_Prog()): the UART
 * keeps listening either way, and anything it hears with no port to carry it
 * to is discarded rather than left to go stale and arrive as a burst of
 * history the moment someone switches the bridge on. */
static void Uart_Bridge_Service(void)
{
    uint8_t chunk[UART_BRIDGE_CHUNK];
    uint16_t n = 0;

    if (USB_CDC_ActiveInstances() <= USB_CDC_UART_BRIDGE_PORT)
    {
        NVIC_DisableIRQ(USART3_IRQn);
        uart_rx_head = uart_rx_tail = uart_rx_count = 0;
        NVIC_EnableIRQ(USART3_IRQn);
        return;
    }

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
 * Host command protocol (USB_CDC_REPORT_PORT): see PROTOCOL.md for the
 * request/response wire format. Protocol_Service() (called every main loop
 * iteration, alongside USB_CDC_Poll()) accumulates incoming bytes into a
 * line buffer and dispatches one full line at a time; every command below
 * is a short, blocking hardware operation, same as the rest of this file's
 * mux/ADC/GPIO helpers.
 * -----------------------------------------------------------------------
 */

/* Set by fw_version.py from git: a semantic version, e.g. "0.1.0", or
 * "0.1.1-dev+fed79c5" between releases (rule in version.py). Reported in the
 * !READY banner and by VERSION, so a host can tell which build a board runs. */
#ifndef FW_VERSION
#define FW_VERSION "unknown"
#endif
/* The banner is "!READY config 10 beacon=ch+1 fw=" (32 characters) plus this,
 * and Protocol_Send_Event() drops a line of 62 or more whole - which would cost
 * hosts the banner they identify this port by, not just the version. 28 leaves
 * one character spare and still fits "10.10.10-dev+fed79c5.dirty" (26). */
_Static_assert(sizeof(FW_VERSION) - 1 <= 28, "FW_VERSION too long for the !READY banner");

#define PROTOCOL_LINE_MAX  (64)
#define PROTOCOL_TAG_MAX   (8) /* documented in PROTOCOL.md; enforced in Protocol_Process_Line() */
#define PROTOCOL_CHARGE_MASK_MAX ((1u << NUM_CHANNELS) - 1) /* 0x3FF: one bit per channel */

static char protocol_line_buf[PROTOCOL_LINE_MAX];
static uint8_t protocol_line_len = 0;

/* Set when a line outruns the buffer. Everything up to the next '\n' is then
 * discarded, because otherwise the TAIL of an over-long line is parsed as if
 * it were a command in its own right. */
static uint8_t protocol_line_overflow = 0;

/* Writes "<tag> <status> <fmt...>\r\n" to the host (fmt/... may be omitted
 * with fmt == NULL for a bare "<tag> <status>"). Used for command
 * responses; see Protocol_Send_Event() for unsolicited "!..." lines. */
static void Protocol_Send(const char *tag, const char *status, const char *fmt, ...)
{
    char line[PROTOCOL_LINE_MAX];
    int len = snprintf(line, sizeof(line), "%s %s", tag, status);

    if (fmt != NULL && len > 0 && (size_t)len < sizeof(line))
    {
        va_list ap;
        line[len++] = ' ';
        va_start(ap, fmt);
        len += vsnprintf(&line[len], sizeof(line) - (size_t)len, fmt, ap);
        va_end(ap);
    }

    if (len > 0 && (size_t)len < (sizeof(line) - 2))
    {
        line[len++] = '\r';
        line[len++] = '\n';
        USB_CDC_Write(USB_CDC_REPORT_PORT, (uint8_t *)line, (uint16_t)len);
    }
    else
    {
        /* A reply that does not fit used to be dropped in silence, which looks
         * from the host exactly like a command that was recognised and then did
         * nothing - a command answering normally in testing and vanishing once
         * its output grew. Say so instead; the tag still lets the host match it
         * to the request. */
        static const char over[] = " ERR LEN reply too long\r\n";
        USB_CDC_Write(USB_CDC_REPORT_PORT, (uint8_t *)tag, (uint16_t)strlen(tag));
        USB_CDC_Write(USB_CDC_REPORT_PORT, (uint8_t *)over, (uint16_t)(sizeof(over) - 1));
    }
}

/* Writes "!<fmt...>\r\n" - an unsolicited event line, not a response to any
 * request (see Run_Channel_Scan()'s "!MEAS"/"!SCAN_DONE" below). */
static void Protocol_Send_Event(const char *fmt, ...)
{
    char line[PROTOCOL_LINE_MAX];
    va_list ap;

    line[0] = '!';
    va_start(ap, fmt);
    int len = 1 + vsnprintf(&line[1], sizeof(line) - 1, fmt, ap);
    va_end(ap);

    if (len > 0 && (size_t)len < (sizeof(line) - 2))
    {
        line[len++] = '\r';
        line[len++] = '\n';
        USB_CDC_Write(USB_CDC_REPORT_PORT, (uint8_t *)line, (uint16_t)len);
    }
}

/* Returns the next space-separated token from *cursor (NULL if none left),
 * null-terminating it in place and advancing *cursor past it. */
static char *Protocol_Next_Token(char **cursor)
{
    char *s = *cursor;

    while (*s == ' ')
    {
        s++;
    }
    if (*s == '\0')
    {
        *cursor = s;
        return NULL;
    }

    char *tok = s;
    while (*s != '\0' && *s != ' ')
    {
        s++;
    }
    if (*s == ' ')
    {
        *s = '\0';
        s++;
    }

    *cursor = s;
    return tok;
}

/* Parses tok as an unsigned integer in the given base, rejecting empty
 * tokens and anything with trailing garbage (a partial number). */
static uint8_t Protocol_Parse_Uint(const char *tok, int base, unsigned long max, unsigned long *out)
{
    if (tok == NULL || *tok == '\0')
    {
        return 0;
    }

    char *end;
    unsigned long v = strtoul(tok, &end, base);
    if (*end != '\0' || v > max)
    {
        return 0;
    }

    *out = v;
    return 1;
}

/* Pulls BAT_MON and one channel's X node to ground together, through the 100k
 * across P1: MUX_X_JUMPER joins Y1 to Y7, and the channel's own X closes onto Y7.
 * Draining the X node alone is not enough - BAT_MON keeps the previous channel's
 * reading and shares it with the node as soon as they connect. The channel must
 * already be off Y0, and it opens only its own crosspoints, so every other
 * channel keeps charging. No-op unless Drain_Probe() found the resistor. */
static void Mux_Drain(uint8_t x)
{
    if (!g_drain_fitted)
    {
        return;
    }
    Ch446q_Write(MUX_X_JUMPER, MUX_Y_BAT_MON, 1);
    Ch446q_Write(MUX_X_JUMPER, MUX_Y_DRAIN, 1);
    Ch446q_Write(x, MUX_Y_DRAIN, 1);
    Delay_Ms(DRAIN_MS);
    Ch446q_Write(x, MUX_Y_DRAIN, 0);
    Ch446q_Write(MUX_X_JUMPER, MUX_Y_DRAIN, 0);
    Ch446q_Write(MUX_X_JUMPER, MUX_Y_BAT_MON, 0);
}

/* Is the 100k fitted across P1? Charge BAT_MON from the rail through
 * MUX_X_JUMPER, let go of the rail, join BAT_MON to Y7 and see whether it
 * collapses. Clears the whole array, so call it before charging is set up. */
/* `charged` and `after`, when not NULL, receive the two raw counts the verdict is made
 * from. The verdict alone cannot distinguish a healthy drain from a marginal one, and a
 * marginal one is the case worth seeing - see Protocol_Cmd_Drain(). */
static uint8_t Drain_Probe(uint16_t *charged_out, uint16_t *after_out)
{
    Ch446q_Reset();
    Delay_Ms(MUX_SETTLE_MS);

    Ch446q_Write(MUX_X_JUMPER, MUX_Y_CHARGER, 1); /* rail -> X0 */
    Ch446q_Write(MUX_X_JUMPER, MUX_Y_BAT_MON, 1); /* X0 -> BAT_MON */
    Delay_Ms(MUX_SETTLE_MS);
    Ch446q_Write(MUX_X_JUMPER, MUX_Y_CHARGER, 0); /* let go of the rail */
    Delay_Ms(1);
    uint16_t charged = Bat_Mon_Read_Counts_Averaged(8);

    Ch446q_Write(MUX_X_JUMPER, MUX_Y_DRAIN, 1); /* BAT_MON -> Y7 -> P1 */
    Delay_Ms(5);
    uint16_t after = Bat_Mon_Read_Counts_Averaged(8);

    Ch446q_Reset();
    PRINT("DRAIN probe: %u -> %u counts\r\n", (unsigned)charged, (unsigned)after);

    if (charged_out != NULL)
    {
        *charged_out = charged;
    }
    if (after_out != NULL)
    {
        *after_out = after;
    }

    return (charged > DRAIN_PROBE_MIN_COUNTS && after < charged / 4) ? 1 : 0;
}

/* Blocking measurement of one channel's voltage: temporarily disconnects
 * just this channel from the charger (Y0) - a channel can't be charging
 * and measured at once, see PROTOCOL.md - connects it to BAT_MON (Y1),
 * settles, samples, disconnects it from BAT_MON again, then reconnects it
 * to the charger only if it's configured to (g_charge_mask). Used by the
 * MEAS command; Scan_Channel()'s own state machine (see README.md's
 * "Channel scan") does the equivalent with a full Ch446q_Reset() sweep of
 * all 10 channels instead, and is left untouched. */
static uint16_t Measure_Channel_mV(uint8_t channel, uint16_t *counts_out)
{
    Ch446q_Write(CHANNEL_X(channel), MUX_Y_CHARGER, 0);

    /* Without this an empty slot, or one behind a bad contact, reports
     * whatever the previous channel left on BAT_MON. A cell that is present
     * drives the node back to its own voltage, so it costs nothing in
     * accuracy. */
    Mux_Drain(CHANNEL_X(channel));

    Ch446q_Write(CHANNEL_X(channel), MUX_Y_BAT_MON, 1);
    Delay_Ms(MUX_SETTLE_MS);

    uint16_t counts = Bat_Mon_Read_Counts_Averaged(CHANNEL_SCAN_SAMPLES);
    uint16_t mv = Bat_Mon_Counts_To_mV(counts);

    if (counts_out != 0)
    {
        *counts_out = counts;
    }

    Ch446q_Write(CHANNEL_X(channel), MUX_Y_BAT_MON, 0);
    if (CHANNEL_CHARGES(channel))
    {
        Ch446q_Write(CHANNEL_X(channel), MUX_Y_CHARGER, 1);
    }

    return mv;
}

static void Protocol_Cmd_Meas(const char *tag, char *cursor)
{
    unsigned long channel;

    if (!Protocol_Parse_Uint(Protocol_Next_Token(&cursor), 10, NUM_CHANNELS - 1, &channel))
    {
        Protocol_Send(tag, "ERR", "RANGE bad channel");
        return;
    }

    if (g_monitor_channel >= 0)
    {
        /* Only one channel at a time can be measured or monitored. */
        Protocol_Send(tag, "ERR", "BUSY channel %d is connected to the external monitor", g_monitor_channel);
        return;
    }

    uint16_t counts = 0;
    uint16_t mv = Measure_Channel_mV((uint8_t)channel, &counts);

    /* Counts as well as millivolts: the ADC's reference is VDD, which is the
     * same 2.7 V rail the cells charge from, so a sagging rail makes readings
     * come out high. Raw counts let a log be reinterpreted once that is
     * characterised; millivolts alone cannot be undone. */
    Protocol_Send(tag, "OK", "%u %u %u beacon=%u", (unsigned)channel, (unsigned)mv,
                  (unsigned)counts, (unsigned)CHANNEL_BEACON(channel));
}

static void Protocol_Cmd_Vref(const char *tag, char *cursor)
{
    (void)cursor;
    uint16_t counts = Vref_Read_Raw();

    Protocol_Send(tag, "OK", "counts=%u present=%u cal_uv=%lu vdd=%u", (unsigned)counts,
                  (unsigned)Vref_Present(counts), (unsigned long)vref_cal_uv,
                  (unsigned)Vdd_mV(counts));
}

/* VDDCAL <mv>: tell the firmware what a meter says VDD is right now. It
 * back-calculates this part's bandgap from the current VREFINT reading, after
 * which VREF can report VDD. Calibrate at one rail voltage and verify at a
 * second - one point cannot tell a good calibration from a lucky one. */
static void Protocol_Cmd_Vddcal(const char *tag, char *cursor)
{
    unsigned long mv;

    if (!Protocol_Parse_Uint(Protocol_Next_Token(&cursor), 10, VDDCAL_MAX_MV, &mv) ||
        mv < VDDCAL_MIN_MV)
    {
        Protocol_Send(tag, "ERR", "ARG expected a measured VDD in mV, %u-%u",
                      (unsigned)VDDCAL_MIN_MV, (unsigned)VDDCAL_MAX_MV);
        return;
    }

    uint16_t counts = Vref_Read_Raw();
    if (!Vref_Present(counts))
    {
        Protocol_Send(tag, "ERR", "VREF no internal reference on this part (counts=%u)",
                      (unsigned)counts);
        return;
    }

    vref_cal_uv = (uint32_t)((mv * 1000u * counts) / 4095u);
    Protocol_Send(tag, "OK", "counts=%u cal_uv=%lu vdd=%u", (unsigned)counts,
                  (unsigned long)vref_cal_uv, (unsigned)Vdd_mV(counts));
}

/* -----------------------------------------------------------------------
 * Boot-section switch
 *
 * The CH32X035 can be told to start in its boot section - WCH's USB ISP
 * bootloader - instead of the user program, which would remove the SW2/SW3
 * button dance from a reflash. FLASH->STATR bit 14 is the switch, armed behind
 * the BOOT_MODEKEYR key sequence, and acted on by the NEXT reset.
 *
 * IT DOES NOT WORK YET. Arming it with the SDK's SystemReset_StartMode() and
 * then resetting brings the board back in the user program every time. The reset
 * itself is fine - NVIC_SystemReset() writes NVIC->CFGR = NVIC_KEY3|(1<<7),
 * which is this core's PFIC system reset, and the board does reboot. What does
 * not happen is the switch.
 *
 * Three candidates, hence the commands below rather than a guess:
 *   - FLASH_Lock() at the end of SystemReset_StartMode() may clear bit 14 again
 *     before the reset ever sees it;
 *   - the boot area may be locked (FLASH_STATR_BOOT_LOCK, 0x8000);
 *   - the bit may only be honoured by a power-on reset, not a software one.
 *
 * BOOTSTAT reads the register so the bit can be watched. BOOTARM arms it two
 * ways - the SDK's function, or the same sequence without re-locking flash - and
 * reports the register afterwards, which separates "does not stick" from "sticks
 * but is ignored". RESET resets without arming anything, so the reset path can
 * be exercised on its own.
 * -----------------------------------------------------------------------
 */

/* Decoded so a reply can be read without the datasheet to hand. */
static void Boot_Report(const char *tag, const char *what, uint32_t statr)
{
    /* Short field names on purpose: PROTOCOL_LINE_MAX is 64 and an over-long
     * reply is dropped rather than truncated. */
    Protocol_Send(tag, "OK", "%s statr=%08lX mode=%u lock=%u ava=%u st=%u",
                  what, (unsigned long)statr,
                  (unsigned)((statr & FLASH_STATR_BOOT_MODE) ? 1 : 0),
                  (unsigned)((statr & FLASH_STATR_BOOT_LOCK) ? 1 : 0),
                  (unsigned)((statr & FLASH_STATR_BOOT_AVA) ? 1 : 0),
                  (unsigned)((statr & FLASH_STATR_BOOT_STATUS) ? 1 : 0));
}

static void Protocol_Cmd_Bootstat(const char *tag, char *cursor)
{
    (void)cursor;
    Boot_Report(tag, "now", FLASH->STATR);
}

/* BOOTARM <0|1>: arm the boot-section switch and report the register after.
 *   0 - the SDK's SystemReset_StartMode(), which re-locks flash at the end
 *   1 - the same key sequence, leaving flash unlocked, to test whether the
 *       re-lock is what clears the bit
 * Does NOT reset: that is RESET, so the register can be read in between. */
static void Protocol_Cmd_Bootarm(const char *tag, char *cursor)
{
    unsigned long how;

    if (!Protocol_Parse_Uint(Protocol_Next_Token(&cursor), 10, 1, &how))
    {
        Protocol_Send(tag, "ERR", "ARG expected 0 (SDK) or 1 (no re-lock)");
        return;
    }

    if (how == 0)
    {
        SystemReset_StartMode(Start_Mode_BOOT);
    }
    else
    {
        FLASH_Unlock();
        FLASH->BOOT_MODEKEYR = BOOT_MODEKEYP_MODEKEYR1;
        FLASH->BOOT_MODEKEYR = BOOT_MODEKEYP_MODEKEYR2;
        FLASH->STATR |= FLASH_STATR_BOOT_MODE;
        /* deliberately not FLASH_Lock() */
    }

    Boot_Report(tag, how ? "armed-nolock" : "armed-sdk", FLASH->STATR);
}

/* RESET: software reset, nothing armed. Stops charging first and flushes the
 * reply, so the host sees an acknowledgement rather than the port vanishing. */
static void Protocol_Cmd_Reset(const char *tag, char *cursor)
{
    (void)cursor;

    g_charge_mask = 0;
    Ch446q_Reset();
    Dummy_Load_Update();

    Protocol_Send(tag, "OK", "resetting, charging stopped");
    USB_CDC_Poll();
    Delay_Ms(50);

    NVIC_SystemReset();
}

/* BOOTLOADER: arm the boot-section switch and reset into WCH's ISP bootloader,
 * so a reflash needs no SW2/SW3 sequence.
 *
 * THE HOST MUST START THE UPLOAD IMMEDIATELY. The bootloader waits only a few
 * seconds and then falls through to the user program - which is what made this
 * look broken at first: the switch worked, the upload simply arrived too late.
 * Arm and flash in one motion rather than as two steps a human sits between.
 *
 * The LEDs are set to an unmistakable pattern first. Nothing refreshes a WS2812
 * once the application stops, so whatever was last written stays lit through the
 * whole ISP session: without this the board looks like it is running normally
 * while it is actually sitting in the bootloader.
 *
 * Self-cleaning: the bootloader clears the mode bit and re-locks the boot area
 * after a flash, so there is no way to get stuck here. */
static void Protocol_Cmd_Bootloader(const char *tag, char *cursor)
{
    (void)cursor;

    g_charge_mask = 0;
    Ch446q_Reset();
    Dummy_Load_Update();

    /* Dim purple across every group: not a colour any normal state uses. */
    for (int i = 0; i < LEDS_NUM; i++)
    {
        leds[i] = (ws2812b_color_t){.g = 0x00, .r = 0x10, .b = 0x18};
    }
    w2812_sync();

    Protocol_Send(tag, "OK", "ISP in ~1s, upload now");
    USB_CDC_Poll();
    Delay_Ms(50);

    SystemReset_StartMode(Start_Mode_BOOT);
    Delay_Ms(10); /* let the flash write settle before pulling the core down */
    NVIC_SystemReset();
}

static void Protocol_Cmd_Enable(const char *tag, char *cursor)
{
    unsigned long channel, state;

    if (!Protocol_Parse_Uint(Protocol_Next_Token(&cursor), 10, NUM_CHANNELS - 1, &channel) ||
        !Protocol_Parse_Uint(Protocol_Next_Token(&cursor), 10, 1, &state))
    {
        Protocol_Send(tag, "ERR", "RANGE bad channel or state");
        return;
    }

    GPIO_WriteBit(channel_enable[channel].port, channel_enable[channel].pin, state ? Bit_SET : Bit_RESET);

    Protocol_Send(tag, "OK", "%u %u", (unsigned)channel, (unsigned)state);
}

static void Protocol_Cmd_Charge(const char *tag, char *cursor)
{
    unsigned long mask, state;

    if (!Protocol_Parse_Uint(Protocol_Next_Token(&cursor), 16, PROTOCOL_CHARGE_MASK_MAX, &mask) ||
        !Protocol_Parse_Uint(Protocol_Next_Token(&cursor), 10, 1, &state))
    {
        Protocol_Send(tag, "ERR", "RANGE bad mask or state");
        return;
    }

    if (state && g_monitor_channel >= 0 && (mask & (1u << g_monitor_channel)))
    {
        /* A channel can't be charging and monitored at once. */
        Protocol_Send(tag, "ERR", "BUSY channel %d is connected to the external monitor", g_monitor_channel);
        return;
    }

    for (uint8_t channel = 0; channel < NUM_CHANNELS; channel++)
    {
        if (mask & (1u << channel))
        {
            if (state)
            {
                g_charge_mask |= (1u << channel);
            }
            else
            {
                g_charge_mask &= (uint16_t)~(1u << channel);
            }
            /* A cut channel stays off the rail even when asked for: it is
             * remembered as selected, and charges again if a later scan or
             * a new panel finds a cell there. */
            Ch446q_Write(CHANNEL_X(channel), MUX_Y_CHARGER, CHANNEL_CHARGES(channel) ? 1 : 0);
        }
    }

    /* The load follows the charge state, so it has to move with it. */
    Dummy_Load_Update();

    Protocol_Send(tag, "OK", "%03X %u", (unsigned)mask, (unsigned)state);
}

static void Protocol_Cmd_Monitor(const char *tag, char *cursor)
{
    unsigned long channel, state;

    if (!Protocol_Parse_Uint(Protocol_Next_Token(&cursor), 10, NUM_CHANNELS - 1, &channel) ||
        !Protocol_Parse_Uint(Protocol_Next_Token(&cursor), 10, 1, &state))
    {
        Protocol_Send(tag, "ERR", "RANGE bad channel or state");
        return;
    }

    if (state)
    {
        /* Only one channel can be connected to EXT_MON (Y7) at a time -
         * switch it over rather than stacking crosspoints. */
        if (g_monitor_channel >= 0 && g_monitor_channel != (int8_t)channel)
        {
            Ch446q_Write(CHANNEL_X(g_monitor_channel), MUX_Y_EXT_MON, 0);
        }
        /* A channel can't be charging and monitored at once. */
        Ch446q_Write(CHANNEL_X(channel), MUX_Y_CHARGER, 0);
        Ch446q_Write(CHANNEL_X(channel), MUX_Y_EXT_MON, 1);
        g_monitor_channel = (int8_t)channel;
    }
    else
    {
        Ch446q_Write(CHANNEL_X(channel), MUX_Y_EXT_MON, 0);
        if (g_monitor_channel == (int8_t)channel)
        {
            g_monitor_channel = -1;
        }
        if (CHANNEL_CHARGES(channel))
        {
            Ch446q_Write(CHANNEL_X(channel), MUX_Y_CHARGER, 1);
        }
    }

    Protocol_Send(tag, "OK", "%u %u", (unsigned)channel, (unsigned)state);
}

/* PROG [ON|OFF]: with no argument, reports whether the UART pass-through port
 * is present; otherwise adds or removes it.
 *
 * The pass-through (USB_CDC_UART_BRIDGE_PORT, "prog") is a transparent bridge
 * to the program connector's UART, for flashing beacons through the flex.
 * It is off by default because a host that only wants to talk to the charger
 * then sees exactly one serial port instead of having to guess which of two is
 * the one that answers - the web UI's port chooser being the case in point.
 *
 * A USB device's interface count is fixed for the life of a connection, so
 * adding or removing a port means leaving the bus and coming back: EVERY port
 * on this device disappears and returns, including this one. A host holding
 * the config port open (a terminal, or the web UI's WebSerial handle) loses it
 * and has to reconnect. The reply therefore goes out first and the switch
 * happens PROG_SWITCH_DELAY_MS later, from the main loop. */
static void Protocol_Cmd_Prog(const char *tag, char *cursor)
{
    char *arg = Protocol_Next_Token(&cursor);
    uint8_t active = USB_CDC_ActiveInstances();
    uint8_t want;

    if (arg == NULL)
    {
        Protocol_Send(tag, "OK", "%s", (active > USB_CDC_UART_BRIDGE_PORT) ? "ON" : "OFF");
        return;
    }

    if (strcmp(arg, "ON") == 0)
    {
        want = USB_CDC_UART_BRIDGE_PORT + 1;
    }
    else if (strcmp(arg, "OFF") == 0)
    {
        want = USB_CDC_UART_BRIDGE_PORT;
    }
    else
    {
        Protocol_Send(tag, "ERR", "ARG expected ON or OFF");
        return;
    }

    if (want == active)
    {
        Protocol_Send(tag, "OK", "%s unchanged", (want > USB_CDC_UART_BRIDGE_PORT) ? "ON" : "OFF");
        return;
    }

    Protocol_Send(tag, "OK", "%s, USB reconnecting", (want > USB_CDC_UART_BRIDGE_PORT) ? "ON" : "OFF");
    prog_switch_to = want;
    prog_switch_in_ms = PROG_SWITCH_DELAY_MS;
}

/* LINESTATE: what the host has done with DTR/RTS on each CDC port.
 *
 * Reports, per instance, the last SET_CONTROL_LINE_STATE wValue and every value
 * ever seen OR'd together (bit 0 DTR, bit 1 RTS), as four hex fields:
 * "<cur0> <seen0> <cur1> <seen1>". The driver acts on none of it.
 *
 * It is here to answer one question by measurement: does a given host assert
 * DTR when it opens a port? If it does, a port can announce itself the moment
 * it is opened, which would let a host tell this device's two CDC functions
 * apart without writing to either - the program port being a bridge to the UART
 * bus shared by all ten tags, writing to it to find out what it is is exactly
 * what one wants to avoid. Read the "seen" fields rather than the current ones:
 * a host that raises DTR on open and drops it on close leaves nothing behind in
 * the current value. */
static void Protocol_Cmd_Linestate(const char *tag, char *cursor)
{
    (void)cursor;

    Protocol_Send(tag, "OK", "%04X %04X %04X %04X", (unsigned)USB_CDC_LineState(0),
                  (unsigned)USB_CDC_LineStateSeen(0), (unsigned)USB_CDC_LineState(1),
                  (unsigned)USB_CDC_LineStateSeen(1));
}

/* SCAN: run a channel sweep now, rather than waiting up to AUTO_SCAN_PERIOD_MS for
 * the next automatic one or needing somebody to press the button.
 *
 * The sweep itself runs from the main loop, so this only queues it: the reply comes
 * back immediately and the usual !MEAS / !PANEL / !SCAN_DONE events follow, which a
 * script waits on exactly as it would for a button scan. Queued quietly - the
 * channel LEDs keep showing charge status rather than switching to the VU meter,
 * because a host asking for numbers is not the same as a person at the board asking
 * to see them. The button remains the path that lights the VU meter. */
static void Protocol_Cmd_Scan(const char *tag, char *cursor)
{
    (void)cursor;

    if (g_monitor_channel >= 0)
    {
        /* A sweep takes the crosspoint away from whatever is on the monitor header,
         * so refuse rather than quietly breaking a measurement in progress. */
        Protocol_Send(tag, "ERR", "BUSY channel %d is on the external monitor", g_monitor_channel);
        return;
    }

    g_scan_quiet = 1;
    g_scan_requested = 1;
    Protocol_Send(tag, "OK", "queued");

    /* Push it now. The sweep runs later in this same main-loop pass and blocks for
     * a few hundred milliseconds, so without this the acknowledgement leaves only
     * on the next pass - arriving in the same breath as the first !MEAS rather than
     * ahead of the work it acknowledges. */
    USB_CDC_Poll();
}

static void Mux_Connect_Charger(void);

/* -----------------------------------------------------------------------
 * Settings kept across power cycles: the last 256-byte flash page
 * -----------------------------------------------------------------------
 *
 * The CH32X035 has no EEPROM. Its code flash is 62K in 256-byte pages, rated for
 * at least 100K erase cycles at 70 C (datasheet Table 3-12), and the firmware uses
 * well under half of it. The last page is kept out of the program by the linker
 * script (FLASH LENGTH is 62K - 256) and holds one record. It is written only when
 * a value actually changes, so wear is not a concern.
 *
 * The record carries a magic word and an inverted copy of the mask: an erased page
 * (all ones), or one left half-written by a power cut, fails the check and reads
 * as "nothing excluded" rather than as "exclude everything". */
#define SETTINGS_ADDR   (FLASH_BASE + 0xF800u - 0x100u)
#define SETTINGS_MAGIC  (0x31584353u) /* "SCX1" */

typedef struct
{
    uint32_t magic;
    uint16_t exclude;
    uint16_t exclude_inv;
    uint32_t pad[62];
} settings_page_t;

_Static_assert(sizeof(settings_page_t) == 256, "the settings record must fill one flash page");

static void Settings_Load(void)
{
    const settings_page_t *p = (const settings_page_t *)SETTINGS_ADDR;

    if (p->magic == SETTINGS_MAGIC && (uint16_t)~p->exclude == p->exclude_inv)
    {
        g_exclude_stored = (uint16_t)(p->exclude & ((1u << NUM_CHANNELS) - 1u));
    }
    else
    {
        g_exclude_stored = 0;
    }
    g_exclude_mask = g_exclude_stored;
}

/* -> 1 when the page now holds `exclude`, 0 when erasing or writing failed. */
static uint8_t Settings_Save_Exclude(uint16_t exclude)
{
    static settings_page_t rec;

    memset(&rec, 0xFF, sizeof(rec));
    rec.magic = SETTINGS_MAGIC;
    rec.exclude = exclude;
    rec.exclude_inv = (uint16_t)~exclude;

    if (FLASH_ROM_ERASE(SETTINGS_ADDR, sizeof(rec)) != FLASH_COMPLETE)
    {
        return 0;
    }
    if (FLASH_ROM_WRITE(SETTINGS_ADDR, (uint32_t *)&rec, sizeof(rec)) != FLASH_COMPLETE)
    {
        return 0;
    }
    return ((const settings_page_t *)SETTINGS_ADDR)->exclude == exclude ? 1 : 0;
}

/* EXCLUDE [<mask>] [SAVE]: report or set the channels never to charge - see
 * g_exclude_mask. A mask alone applies until the next reset; SAVE also stores it,
 * so it comes back at power-up. "EXCLUDE SAVE" stores the mask in force, and
 * "EXCLUDE 000 SAVE" clears the stored one. The charger connections are redone at
 * once, so an excluded channel comes off the rail without waiting for a scan. */
static void Protocol_Cmd_Exclude(const char *tag, char *cursor)
{
    char *arg = Protocol_Next_Token(&cursor);
    uint16_t mask = g_exclude_mask;
    uint8_t save = 0;

    if (arg != NULL && strcmp(arg, "SAVE") != 0)
    {
        char *end = NULL;
        unsigned long m = strtoul(arg, &end, 16);

        if (end == arg || *end != '\0' || m > ((1u << NUM_CHANNELS) - 1u))
        {
            Protocol_Send(tag, "ERR", "ARG expected a hex channel mask 000-3FF");
            return;
        }
        mask = (uint16_t)m;
        arg = Protocol_Next_Token(&cursor);
    }
    if (arg != NULL)
    {
        if (strcmp(arg, "SAVE") != 0)
        {
            Protocol_Send(tag, "ERR", "ARG expected EXCLUDE [<mask>] [SAVE]");
            return;
        }
        save = 1;
    }

    if (save && mask != g_exclude_stored)
    {
        if (!Settings_Save_Exclude(mask))
        {
            Protocol_Send(tag, "ERR", "FLASH could not store the mask; nothing changed");
            return;
        }
        g_exclude_stored = mask;
    }
    if (mask != g_exclude_mask)
    {
        g_exclude_mask = mask;
        if (g_monitor_channel < 0)
        {
            Mux_Connect_Charger();
        }
        Dummy_Load_Update();
    }
    Protocol_Send(tag, "OK", "exclude=%03X stored=%03X", (unsigned)g_exclude_mask, (unsigned)g_exclude_stored);
}

/* AUTOSCAN [0|1]: report, stop or restart the unprompted minute sweeps - see
 * g_autoscan_enabled. Restarting waits a full period before the next sweep. */
static void Protocol_Cmd_Autoscan(const char *tag, char *cursor)
{
    char *arg = Protocol_Next_Token(&cursor);

    if (arg != NULL)
    {
        if (strcmp(arg, "0") == 0)
        {
            g_autoscan_enabled = 0;
        }
        else if (strcmp(arg, "1") == 0)
        {
            g_autoscan_enabled = 1;
            auto_scan_in_ms = AUTO_SCAN_PERIOD_MS;
        }
        else
        {
            Protocol_Send(tag, "ERR", "ARG expected 0 or 1");
            return;
        }
    }
    Protocol_Send(tag, "OK", "autoscan=%u", (unsigned)g_autoscan_enabled);
}

/* POWER: what the board knows about its supply - whether a computer has
 * configured the USB device, and whether the dummy load is on. */
static void Protocol_Cmd_Power(const char *tag, char *cursor)
{
    (void)cursor;
    Protocol_Send(tag, "OK", "host=%u dload=%u", (unsigned)USB_CDC_HostActive(),
                  (unsigned)Dummy_Load_Wanted());
}

/* VERSION: which build this is - see FW_VERSION. */
static void Protocol_Cmd_Version(const char *tag, char *cursor)
{
    (void)cursor;
    Protocol_Send(tag, "OK", "fw=%s", FW_VERSION);
}

/* STATUS: the state a host cannot otherwise ask for.
 *
 * Everything here was already known to the firmware and visible only as LED colours
 * or as a side effect of waiting for the next !PANEL. `drn` is the one that matters
 * most: without the 100k across P1 the node drain is a no-op (see Mux_Drain()), so a
 * test that depends on draining needs to be able to ask whether it will happen, and
 * until now the only answer was a blinking status LED.
 *
 * Masks are in channel numbering, 0 being the first cell used - the same numbering
 * CHARGE takes and MEAS reports. mon is -1 when no channel is on the monitor header. */
static void Protocol_Cmd_Status(const char *tag, char *cursor)
{
    (void)cursor;

    /* This has to fit PROTOCOL_LINE_MAX with the longest tag a host may legally use,
     * which is 8 characters - not merely with the short tags it gets tested with. The
     * first version of this reply was 53 characters of payload and failed with ERR LEN
     * from a 5-character tag upwards. `scn` went: a startup scan always runs, so it was
     * always 1 and told nobody anything. Worst case now is 47 payload characters, which
     * leaves a few bytes spare at 8 characters of tag. */
    Protocol_Send(tag, "OK", "mask=%03X cut=%03X prs=%03X mon=%d drn=%u cc=%u pc=%u",
                  (unsigned)g_charge_mask, (unsigned)g_cut_mask, (unsigned)g_present_mask,
                  (int)g_monitor_channel, (unsigned)g_drain_fitted,
                  (unsigned)Chg_Connected(), (unsigned)Prg_Connected());
}

/* Both live with the scan machinery further down, and both of the commands below need
 * them: a probe or a rail pass leaves the crosspoint cleared, so charging has to be put
 * back afterwards. */
static void Mux_Connect_Charger(void);
static uint16_t Rail_Pass(uint16_t node[NUM_CHANNELS]);

/* DRAIN [0]: re-run the drain probe and report the raw counts, or with "0" force the
 * firmware to believe the resistor is absent.
 *
 * The probe otherwise runs once at boot, so solder the 100k on and the board goes on
 * believing it is not there until someone resets it. Reporting the two counts matters as
 * much as re-running: the verdict is `charged > DRAIN_PROBE_MIN_COUNTS && after <
 * charged / 4`, and a connection that only just passes - or only just fails - looks
 * identical to a solid one through STATUS's single drn bit.
 *
 * "DRAIN 0" exists to test the no-drain paths without desoldering anything: Mux_Drain()
 * becomes a no-op and the scan stops trusting the level test, which is how the board
 * behaves on a unit that never had the resistor. A reset or a plain DRAIN undoes it.
 *
 * The probe clears the whole crosspoint, so charging is restored afterwards. */
static void Protocol_Cmd_Drain(const char *tag, char *cursor)
{
    char *arg = Protocol_Next_Token(&cursor);
    uint16_t charged = 0, after = 0;

    if (g_monitor_channel >= 0)
    {
        Protocol_Send(tag, "ERR", "BUSY channel %d is on the external monitor", g_monitor_channel);
        return;
    }

    if (arg != NULL && strcmp(arg, "0") == 0)
    {
        g_drain_fitted = 0;
        Protocol_Send(tag, "OK", "fitted=0 forced");
        return;
    }
    if (arg != NULL && strcmp(arg, "1") != 0)
    {
        Protocol_Send(tag, "ERR", "ARG expected 0, 1 or nothing");
        return;
    }

    g_drain_fitted = Drain_Probe(&charged, &after);
    Mux_Connect_Charger();

    Protocol_Send(tag, "OK", "fitted=%u probe=%u,%u", (unsigned)g_drain_fitted,
                  (unsigned)charged, (unsigned)after);
}

/* RAIL: the rail pass that presence detection is computed from.
 *
 * Reports the bare rail in ADC counts, the channels that pulled it down by at least
 * PRESENT_PULLDOWN_COUNTS, and that threshold, then one !RAIL event per channel with its
 * own reading and its margin below the rail. That per-channel margin is the number
 * presence detection actually thresholds, and it is available nowhere else: MEAS measures
 * a cell off the rail, which is a different quantity. A channel sitting a few counts
 * either side of the threshold is a presence result about to flip, and until now that
 * looked exactly like a solid one.
 *
 * Disturbs the crosspoint, so charging is restored afterwards. */
static void Protocol_Cmd_Rail(const char *tag, char *cursor)
{
    uint16_t node[NUM_CHANNELS];
    uint16_t rail0;
    uint16_t pulled = 0;

    (void)cursor;

    if (g_monitor_channel >= 0)
    {
        Protocol_Send(tag, "ERR", "BUSY channel %d is on the external monitor", g_monitor_channel);
        return;
    }

    rail0 = Rail_Pass(node);
    Mux_Connect_Charger();

    for (uint8_t ch = 0; ch < NUM_CHANNELS; ch++)
    {
        if (node[ch] + PRESENT_PULLDOWN_COUNTS < rail0)
        {
            pulled |= (uint16_t)(1u << ch);
        }
    }

    Protocol_Send(tag, "OK", "rail=%u pulled=%03X thr=%u", (unsigned)rail0, (unsigned)pulled,
                  (unsigned)PRESENT_PULLDOWN_COUNTS);

    for (uint8_t ch = 0; ch < NUM_CHANNELS; ch++)
    {
        Protocol_Send_Event("RAIL %u %u %d beacon=%u", (unsigned)ch, (unsigned)node[ch],
                            (int)rail0 - (int)node[ch], (unsigned)CHANNEL_BEACON(ch));
    }
}

static void Protocol_Cmd_Ping(const char *tag, char *cursor)
{
    (void)cursor;
    Protocol_Send(tag, "OK", "PONG");
}

static void Protocol_Dispatch(const char *tag, char *cursor)
{
    char *cmd = Protocol_Next_Token(&cursor);

    if (cmd == NULL)
    {
        Protocol_Send(tag, "ERR", "PARSE missing command");
    }
    else if (strcmp(cmd, "MEAS") == 0)
    {
        Protocol_Cmd_Meas(tag, cursor);
    }
    else if (strcmp(cmd, "ENABLE") == 0)
    {
        Protocol_Cmd_Enable(tag, cursor);
    }
    else if (strcmp(cmd, "CHARGE") == 0)
    {
        Protocol_Cmd_Charge(tag, cursor);
    }
    else if (strcmp(cmd, "MONITOR") == 0)
    {
        Protocol_Cmd_Monitor(tag, cursor);
    }
    else if (strcmp(cmd, "BOOTLOADER") == 0)
    {
        Protocol_Cmd_Bootloader(tag, cursor);
    }
    else if (strcmp(cmd, "BOOTSTAT") == 0)
    {
        Protocol_Cmd_Bootstat(tag, cursor);
    }
    else if (strcmp(cmd, "BOOTARM") == 0)
    {
        Protocol_Cmd_Bootarm(tag, cursor);
    }
    else if (strcmp(cmd, "RESET") == 0)
    {
        Protocol_Cmd_Reset(tag, cursor);
    }
    else if (strcmp(cmd, "VREF") == 0)
    {
        Protocol_Cmd_Vref(tag, cursor);
    }
    else if (strcmp(cmd, "VDDCAL") == 0)
    {
        Protocol_Cmd_Vddcal(tag, cursor);
    }
    else if (strcmp(cmd, "DRAIN") == 0)
    {
        Protocol_Cmd_Drain(tag, cursor);
    }
    else if (strcmp(cmd, "RAIL") == 0)
    {
        Protocol_Cmd_Rail(tag, cursor);
    }
    else if (strcmp(cmd, "SCAN") == 0)
    {
        Protocol_Cmd_Scan(tag, cursor);
    }
    else if (strcmp(cmd, "EXCLUDE") == 0)
    {
        Protocol_Cmd_Exclude(tag, cursor);
    }
    else if (strcmp(cmd, "AUTOSCAN") == 0)
    {
        Protocol_Cmd_Autoscan(tag, cursor);
    }
    else if (strcmp(cmd, "POWER") == 0)
    {
        Protocol_Cmd_Power(tag, cursor);
    }
    else if (strcmp(cmd, "VERSION") == 0)
    {
        Protocol_Cmd_Version(tag, cursor);
    }
    else if (strcmp(cmd, "STATUS") == 0)
    {
        Protocol_Cmd_Status(tag, cursor);
    }
    else if (strcmp(cmd, "LINESTATE") == 0)
    {
        Protocol_Cmd_Linestate(tag, cursor);
    }
    else if (strcmp(cmd, "PROG") == 0)
    {
        Protocol_Cmd_Prog(tag, cursor);
    }
    else if (strcmp(cmd, "PING") == 0)
    {
        Protocol_Cmd_Ping(tag, cursor);
    }
    else
    {
        Protocol_Send(tag, "ERR", "CMD unknown command");
    }
}

/* Parses one complete, null-terminated request line (no trailing \r\n) and
 * dispatches it, or ignores it if it's not a ">"-prefixed request (e.g.
 * stray blank lines). */
static void Protocol_Process_Line(char *line)
{
    /* Resynchronise rather than reject. A line that does not begin with '>' may still
     * contain a request: one stray byte ahead of it - which is what a host's port open can
     * produce, between asserting DTR and flushing its terminal settings - used to cost the
     * whole line, silently, because the test was on the first character alone.
     *
     * Measured rather than guessed, and narrower than it first looked: opening the port and
     * sending immediately loses nothing, 0 of 20. What loses a command is the first one
     * after a RESET or re-enumeration - 3 of 4 on the old firmware, 8 of 8 answered on this
     * one, whether sent before the !READY banner or after it. So the stray byte comes with
     * the host's first open of a port that has just come back, not with every open.
     *
     * So skip to the last '>' in the line and parse from there. The last, not the first,
     * because a truncated earlier request should not swallow a complete later one. */
    char *start = NULL;
    for (char *p = line; *p != '\0'; p++)
    {
        if (*p == '>')
        {
            start = p;
        }
    }
    if (start == NULL)
    {
        return;
    }

    char *cursor = start + 1;
    char *tag = Protocol_Next_Token(&cursor);
    if (tag == NULL)
    {
        Protocol_Send("-", "ERR", "PARSE missing tag");
        return;
    }

    /* The documented maximum is 8 characters, and it is worth enforcing rather than
     * tolerating: every reply echoes the tag, so an over-long one eats the line budget
     * and turns an ordinary command into ERR LEN. Reported as an unsolicited event
     * because echoing the offending tag back is what we are refusing to do. */
    if (strlen(tag) > PROTOCOL_TAG_MAX)
    {
        Protocol_Send_Event("ERR PARSE tag longer than %u bytes", (unsigned)PROTOCOL_TAG_MAX);
        return;
    }

    Protocol_Dispatch(tag, cursor);
}

/* Drains USB_CDC_REPORT_PORT's RX ring one byte at a time into
 * protocol_line_buf, dispatching each complete "\n"-terminated line. Call
 * every main-loop iteration, same as USB_CDC_Poll(). Lines longer than
 * PROTOCOL_LINE_MAX-1 are dropped and resynced on the next '\n'. */
/* Tells a host that has just opened the port what the last sweep found, as the
 * same "!..." lines the sweep itself sends.
 *
 * Without this a host sees nothing until the next automatic sweep, up to
 * AUTO_SCAN_PERIOD_MS later - the startup scan's own events are lost because it
 * runs about half a second after reset, long before any host has enumerated, and
 * Run_Channel_Scan() only emits when the port is open. So the board knew the state
 * of every channel all along and the web app sat showing dashes for a minute.
 *
 * These are the cached readings, not a fresh measurement: up to one sweep period
 * old, and said in the same breath as the banner so a host can treat them as the
 * starting point and the next sweep as the first update. Measuring on connect
 * instead would be fresher but would put a hardware operation on the end of every
 * port open, including the ones a host does merely to work out which port it is
 * holding. */
static void Protocol_Report_Cached_State(void)
{
    if (!g_have_scanned)
    {
        return;
    }

    for (uint8_t ch = 0; ch < NUM_CHANNELS; ch++)
    {
        Protocol_Send_Event("MEAS %u %u beacon=%u", (unsigned)ch, (unsigned)channel_mv[ch],
                            (unsigned)CHANNEL_BEACON(ch));
    }
    Protocol_Send_Event("PANEL %u %03X %03X", (unsigned)g_panel_first, (unsigned)g_panel_faults,
                        (unsigned)g_cut_mask);
    Protocol_Send_Event("SCAN_DONE");
}

static void Protocol_Service(void)
{
    uint8_t byte;

    /* Announce ourselves the moment a host opens this port, so it can tell this
     * port from the program port without writing anything to either. That
     * matters because the program port is a transparent bridge to the UART bus
     * shared by all ten tags: probing it to find out what it is would deliver
     * those bytes to every beacon. Only this port announces - a banner on the
     * bridge would corrupt the byte stream it exists to carry.
     *
     * Hosts that do not raise DTR never trigger this, so a client cannot rely on
     * the banner alone; it is an optimisation, not a handshake. Chrome's Web
     * Serial and pyserial both raise it - measured, see LINESTATE. */
    if (USB_CDC_TakeDtrRise(USB_CDC_REPORT_PORT))
    {
        /* The rule, not just the count: a log that contains this line needs nothing
         * external to say which cell a channel number meant. */
        Protocol_Send_Event("READY config %u beacon=ch+1 fw=%s", (unsigned)NUM_CHANNELS,
                            FW_VERSION);
        Protocol_Report_Cached_State();
    }

    while (USB_CDC_Read(USB_CDC_REPORT_PORT, &byte, 1) == 1)
    {
        if (byte == '\n')
        {
            if (protocol_line_overflow)
            {
                /* Say so. A client that gets no answer at all cannot tell a
                 * rejected line from a dead link. */
                Protocol_Send_Event("ERR PARSE line longer than %u bytes, discarded",
                                    (unsigned)(PROTOCOL_LINE_MAX - 1));
                protocol_line_overflow = 0;
                protocol_line_len = 0;
                continue;
            }

            if (protocol_line_len > 0 && protocol_line_buf[protocol_line_len - 1] == '\r')
            {
                protocol_line_len--;
            }
            protocol_line_buf[protocol_line_len] = '\0';
            Protocol_Process_Line(protocol_line_buf);
            protocol_line_len = 0;
        }
        else if (protocol_line_overflow)
        {
            /* Still swallowing an over-long line. */
        }
        else if (protocol_line_len < (PROTOCOL_LINE_MAX - 1))
        {
            protocol_line_buf[protocol_line_len++] = (char)byte;
        }
        else
        {
            protocol_line_overflow = 1;
        }
    }
}

/* -----------------------------------------------------------------------
 * Channel scan: triggered by the user button (see Button_EXTI_Init() and
 * g_scan_requested). Steps mirror the per-channel state machine below.
 * -----------------------------------------------------------------------
 */

typedef enum
{
    SCAN_STATE_MUX_DISABLE = 0, /* 1. disable all CH446Q outputs */
    SCAN_STATE_SETTLE_DISABLE,  /* 2. wait MUX_SETTLE_MS */
    SCAN_STATE_DRAIN,           /* 2b. drain the X node and BAT_MON together - Mux_Drain() */
    SCAN_STATE_MUX_CONNECT,     /* 3+4. connect BAT.CH<n> -> BAT_MON and enable it */
    SCAN_STATE_SETTLE_CONNECT,  /* 5. wait MUX_SETTLE_MS to let it settle */
    SCAN_STATE_SAMPLE,          /* 6+7. average multiple ADC reads */
    SCAN_STATE_REPORT,          /* 8. report over USB-CDC + update the VU meter */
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
                Ch446q_Reset(); /* clears every CH446Q crosspoint */
                state = SCAN_STATE_SETTLE_DISABLE;
                break;

            case SCAN_STATE_SETTLE_DISABLE:
                Delay_Ms(MUX_SETTLE_MS);
                state = SCAN_STATE_DRAIN;
                break;

            case SCAN_STATE_DRAIN:
                /* Same as Measure_Channel_mV(). The charger was on every
                 * channel until the reset above, so without this an empty or
                 * cut channel's node still holds the rail and reads full. */
                Mux_Drain(CHANNEL_X(channel));
                state = SCAN_STATE_MUX_CONNECT;
                break;

            case SCAN_STATE_MUX_CONNECT:
                /* The CH446Q has no separate global output-enable: its STB
                 * pulse both programs and enables the new crosspoint in the
                 * same operation, so "configure" and "enable" collapse into
                 * this one Ch446q_Write() call. */
                Ch446q_Write(CHANNEL_X(channel), MUX_Y_BAT_MON, 1);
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
                // w2812_sync();

                if (USB_CDC_IsOpen(USB_CDC_REPORT_PORT))
                {
                    Protocol_Send_Event("MEAS %u %u beacon=%u", (unsigned)channel, (unsigned)mv,
                                        (unsigned)CHANNEL_BEACON(channel));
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
 * output (Y0) so all connected ITEN cells resume charging between scans.
 * This is an unconditional "charge everything" - the CH446Q reset it starts
 * with also drops any host-protocol MONITOR connection, so it resets
 * g_charge_mask/g_monitor_channel (see PROTOCOL.md) to match. */
/* On while any channel is charging and no computer is connected; off otherwise.
 * The ~53 mA is worth spending only while there is something to protect, and only
 * on a supply that might switch itself off: a computer that has configured the
 * USB device does not. A power bank, a wall charger and the board's own 18650 all
 * look the same from here - VBUS is not wired to any pin - so on the 18650 alone
 * the load still runs, wastefully (DESIGN-REVIEW item 8). Re-asserted every few
 * seconds by TIM3_IRQHandler(), which is also what notices a host coming or going. */
static uint8_t Dummy_Load_Wanted(void)
{
    return (CHARGING_MASK() && !USB_CDC_HostActive()) ? 1 : 0;
}

static void Dummy_Load_Update(void)
{
    GPIO_WriteBit(DUMMY_LOAD_PORT, DUMMY_LOAD_PIN, Dummy_Load_Wanted() ? Bit_SET : Bit_RESET);
}

static void Mux_Connect_Charger(void)
{
    Ch446q_Reset();          /* 1. disable all outputs */
    Delay_Ms(MUX_SETTLE_MS); /* 2. wait 10ms */

    for (uint8_t channel = 0; channel < NUM_CHANNELS; channel++)
    {
        /* 3+4. connect *and* enable BAT.CH<n> -> Y0: as in Scan_Channel(),
         * the CH446Q's STB pulse does both atomically per crosspoint.
         *
         * Only channels the mask selects. This used to reconnect all ten and
         * reset g_charge_mask, which silently undid every CHARGE <mask> 0 on
         * the next scan - and a scan is what the button triggers. A channel is
         * excluded for a reason (a cell that fails on charge, or one being kept
         * for analysis), so the exclusion has to outlive a button press. */
        uint8_t on = CHANNEL_CHARGES(channel) ? 1 : 0;

        Ch446q_Write(CHANNEL_X(channel), MUX_Y_CHARGER, on);
    }

    /* The reset above opened Y7 along with everything else. */
    g_monitor_channel = -1;

    Dummy_Load_Update();
}

/* PRESENCE PASS: returns the bare rail (rail0) and fills node[] with each
 * channel's node read while the rail feeds it - see PRESENT_PULLDOWN_COUNTS.
 * Every channel is off the rail for this, ~110 ms in all; Mux_Connect_Charger()
 * puts charging back once the scan is done. */
static uint16_t Rail_Pass(uint16_t node[NUM_CHANNELS])
{
    Ch446q_Reset();
    Delay_Ms(MUX_SETTLE_MS);

    Ch446q_Write(MUX_X_JUMPER, MUX_Y_CHARGER, 1);
    Ch446q_Write(MUX_X_JUMPER, MUX_Y_BAT_MON, 1);
    Delay_Ms(MUX_SETTLE_MS);
    uint16_t rail0 = Bat_Mon_Read_Counts_Averaged(CHANNEL_SCAN_SAMPLES);
    /* Released before the channels: left on Y1 it would tie BAT_MON to the
     * rail and hide every node. */
    Ch446q_Write(MUX_X_JUMPER, MUX_Y_BAT_MON, 0);
    Ch446q_Write(MUX_X_JUMPER, MUX_Y_CHARGER, 0);

    for (uint8_t channel = 0; channel < NUM_CHANNELS; channel++)
    {
        /* An excluded channel never touches the charge rail, not even for these few
         * milliseconds: on a nearly empty cell each touch shows as a jump of tenths of
         * a volt. It is on the sheet by definition, so it reads as fully pulled down,
         * i.e. present. */
        if (g_exclude_mask & (1u << channel))
        {
            node[channel] = 0;
            continue;
        }
        Ch446q_Write(CHANNEL_X(channel), MUX_Y_CHARGER, 1);
        Ch446q_Write(CHANNEL_X(channel), MUX_Y_BAT_MON, 1);
        Delay_Ms(MUX_SETTLE_MS);
        node[channel] = Bat_Mon_Read_Counts_Averaged(CHANNEL_SCAN_SAMPLES);
        Ch446q_Write(CHANNEL_X(channel), MUX_Y_BAT_MON, 0);
        Ch446q_Write(CHANNEL_X(channel), MUX_Y_CHARGER, 0);
    }

    return rail0;
}

/* Which channels hold a cell: pulled the rail down, or (with the drain fitted)
 * held a real voltage. See PRESENT_PULLDOWN_COUNTS for why it takes both. */
static uint16_t Present_Mask(uint16_t rail0, const uint16_t node[NUM_CHANNELS])
{
    uint16_t present = 0;

    for (uint8_t channel = 0; channel < NUM_CHANNELS; channel++)
    {
        uint8_t pulled = (node[channel] + PRESENT_PULLDOWN_COUNTS < rail0) ? 1 : 0;
        uint8_t holds = (g_drain_fitted && channel_mv[channel] >= CELL_PRESENT_MV) ? 1 : 0;

        if (pulled || holds)
        {
            present |= (uint16_t)(1u << channel);
        }
    }

    return present;
}

/* The lowest channel still on the sheet, or NUM_CHANNELS if none holds a cell.
 *
 * Tags come off the sheet one at a time, channel 0 (beacon 1) first and
 * channel 9 (beacon 10) last, and none can be skipped. So the cells still on the
 * sheet are always channels first..9 with nothing missing in between, and where
 * an absent channel sits says what it means:
 *
 *   - below first: cut;
 *   - at or above first: cannot have been cut, so a bad contact or a cell gone
 *     open-circuit.
 *
 * Presence comes from the pull-down as well as the voltage, so a flat cell
 * still counts as present - it drags the rail down hardest of all. What remains
 * indistinguishable is an open-circuit cell at the bottom of the run from a cut
 * one, and a sheet with every tag cut from no sheet at all.
 *
 * Run_Channel_Scan() takes the channels below first off the charger (g_cut_mask). */
static uint8_t Panel_First_On_Sheet(uint16_t present)
{
    for (uint8_t channel = 0; channel < NUM_CHANNELS; channel++)
    {
        if (present & (1u << channel))
        {
            return channel;
        }
    }

    return NUM_CHANNELS;
}

/* 9. One presence pass, then every channel measured in turn, then charging
 * resumed on the channels g_charge_mask selects that are not cut. */
static void Run_Channel_Scan(void)
{
    uint16_t node[NUM_CHANNELS];
    uint16_t rail0 = Rail_Pass(node);

    for (uint8_t channel = 0; channel < NUM_CHANNELS; channel++)
    {
        Scan_Channel(channel);
    }

    uint16_t present = Present_Mask(rail0, node);
    g_present_mask = present;
    g_have_scanned = 1;
    uint8_t first = Panel_First_On_Sheet(present);
    uint16_t faults = 0;

    for (uint8_t channel = first; channel < NUM_CHANNELS; channel++)
    {
        if (!(present & (1u << channel)))
        {
            faults |= (uint16_t)(1u << channel);
            Set_Channel_Fault(channel);
        }
    }

    /* Stop charging what has been cut - but only when the answer can be
     * trusted. A full cell barely pulls the rail down, so without the drain
     * (and with it the level test) a full cell at the bottom of the run would
     * be taken for cut. And with no cell found anywhere, a sheet of full cells
     * on such a board looks like no sheet at all. Every scan recomputes this,
     * and the rail pass tests every channel whether it is charging or not, so
     * a cell wrongly taken for cut is found again next time. */
    if (g_drain_fitted && first < NUM_CHANNELS)
    {
        g_cut_mask = (uint16_t)((1u << first) - 1u);
    }
    else
    {
        g_cut_mask = 0;
    }

    PRINT("PANEL: first on sheet %u, faults %03X, cut %03X\r\n", (unsigned)first, (unsigned)faults,
          (unsigned)g_cut_mask);

    /* Captured for Protocol_Report_Cached_State(), which replays this sweep to a
     * host that connects later. Keep this next to the event below: if it is ever
     * separated from it again, the replay reports the initial values forever and a
     * connecting host is told there is no sheet. */
    g_panel_first = first;
    g_panel_faults = faults;

    Mux_Connect_Charger();
    if (USB_CDC_IsOpen(USB_CDC_REPORT_PORT))
    {
        Protocol_Send_Event("PANEL %u %03X %03X", (unsigned)first, (unsigned)faults, (unsigned)g_cut_mask);
        Protocol_Send_Event("SCAN_DONE");
    }

    /* Start (or restart) the VU-meter display timeout - see
     * vu_meter_off_in_ms's decrement in the main loop. Skipped for an automatic
     * sweep: nobody is watching for the result of a scan they did not ask for, and
     * the VU meter would hide the charge display most of the time. */
    if (!g_scan_quiet)
    {
        vu_meter_off_in_ms = VU_METER_DISPLAY_S * 1000;
    }

    /* Whatever prompted this one, the next automatic sweep is a full period away. */
    auto_scan_in_ms = AUTO_SCAN_PERIOD_MS;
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

    /* Hold the mux in reset from the first instructions on. The CH446Q's latches
     * have no stated power-up state and clear only on RST (active high), and the
     * debugger window below keeps Ch446q_Init() back for a second - so without
     * this, whatever the latches came up with stays connected for that second,
     * with cells on its X pins (DESIGN-REVIEW item 10). PA1 is not a debug pin, so
     * driving it now costs the debugger nothing; Ch446q_Init() releases it. */
    Ch446q_HoldReset();

    /* 1-second window for the SWD debugger to attach before Ch446q_Init()
     * disables the DIO/DCK debug interface to reclaim PC18/PC19. */
    Delay_Ms(1000);

    USART_Printf_Init(UART_BAUDRATE); /* debug PRINT() output; PB0/UART4 in the "debug" env, see debug.h's DEBUG define */
    USART3_Init(UART_BAUDRATE);
    Digital_IO_Init();
    Dummy_Load_Timer_Init();
    Button_EXTI_Init();
    Ch446q_Init();         /* claims PA1/PA2 (RST/STB) and PC18/PC19 (DAT/CS-CK), see ch446q.h for which backend */
    Bat_Mon_ADC_Init();             /* before the probe, which reads it */
    g_drain_fitted = Drain_Probe(NULL, NULL); /* before charging: it clears the array */
    Settings_Load();                /* before charging, so an excluded channel is never connected */
    Mux_Connect_Charger();          /* charge every connected cell by default until the first scan */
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

    /* Scan once at startup, so the board knows what is in front of it before
     * anyone asks. Without this the charge mask's default of "everything" is all
     * the display has to go on, and every slot looks connected until someone
     * presses the button - including the empty ones. Reuses the button's own
     * path, so the VU meter and the IRQ re-arm behave exactly as for a press. */
    g_scan_requested = 1;

    /* Whether the charge flex was already there when we powered up. Not "0", which
     * would make an already-connected panel look like a fresh insertion. */
    uint8_t chg_was_connected = Chg_Connected();

    while (1)
    {
        USB_CDC_Poll();
        Uart_Bridge_Service();
        Protocol_Service();

        /* Time for an unprompted sweep? Deferred rather than skipped while a host
         * holds a channel on the external monitor, because taking the crosspoint
         * away underneath it would break the measurement someone is in the middle
         * of - it will be due again next pass. */
        if (!g_autoscan_enabled)
        {
            auto_scan_in_ms = AUTO_SCAN_PERIOD_MS;
        }
        else if (auto_scan_in_ms > MAIN_LOOP_PERIOD_MS)
        {
            auto_scan_in_ms -= MAIN_LOOP_PERIOD_MS;
        }
        else if (!g_scan_requested && g_monitor_channel < 0)
        {
            g_scan_quiet = 1;
            g_scan_requested = 1;
        }

        if (g_scan_requested)
        {
            uint8_t was_quiet = g_scan_quiet;

            g_scan_requested = 0;
            Run_Channel_Scan();
            g_scan_quiet = 0;

            if (!was_quiet)
            {
                /* Re-arm the button IRQ: by now the scan (tens of ms per
                 * channel) plus this guard delay have long outlasted any
                 * contact bounce from the press that triggered it. The IRQ is
                 * only masked by a press, so an automatic sweep must not touch
                 * it - doing so would unmask it while a press is still bouncing. */
                Delay_Ms(BUTTON_DEBOUNCE_MS);
                EXTI_ClearITPendingBit(BUTTON_EXTI_LINE);
                NVIC_EnableIRQ(BUTTON_EXTI_IRQ);
            }
        }

        /* After the PROG reply has had PROG_SWITCH_DELAY_MS of USB_CDC_Poll()
         * above to actually reach the host - the switch takes that host's port
         * down with it. Blocks for USB_CDC_REATTACH_MS. */
        if (prog_switch_in_ms > 0)
        {
            prog_switch_in_ms = (prog_switch_in_ms > MAIN_LOOP_PERIOD_MS) ? (prog_switch_in_ms - MAIN_LOOP_PERIOD_MS) : 0;
            if (prog_switch_in_ms == 0)
            {
                uint8_t bridge_on = (prog_switch_to > USB_CDC_UART_BRIDGE_PORT);

                Uart_Tx_Pin_Drive(bridge_on);
                USB_CDC_SetActiveInstances(prog_switch_to);
            }
        }

        if (vu_meter_off_in_ms > 0)
        {
            vu_meter_off_in_ms = (vu_meter_off_in_ms > MAIN_LOOP_PERIOD_MS) ? (vu_meter_off_in_ms - MAIN_LOOP_PERIOD_MS) : 0;
        }
        if (vu_meter_off_in_ms == 0)
        {
            /* Redrawn every pass rather than once, so a CHARGE or MONITOR from
             * the host shows immediately. */
            Set_Channel_Charge_Status();
        }

        /* A panel plugged in is a new sheet until a scan says otherwise, so
         * nothing on it counts as cut yet. Seeded from the actual state before the
         * loop (see chg_was_connected in main()): starting it at 0 made a flex that
         * was already connected at power-up look newly inserted, so the very first
         * pass threw away the startup scan's cut mask and the board then believed
         * nothing was cut until the next sweep, a minute later. */
        uint8_t chg_connected = Chg_Connected();
        if (chg_connected && !chg_was_connected && g_cut_mask)
        {
            g_cut_mask = 0;
            Mux_Connect_Charger();
        }
        chg_was_connected = chg_connected;

        Update_Status_Leds(chg_connected);

        w2812_sync();
        Delay_Ms(MAIN_LOOP_PERIOD_MS);
        status_ms += MAIN_LOOP_PERIOD_MS;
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

        /* Re-assert rather than toggle. This used to blink the load as a demo
         * pattern, which defeats its purpose: see Dummy_Load_Update(). */
        Dummy_Load_Update();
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
