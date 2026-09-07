# usb_cdc

A USB-CDC (virtual COM port) driver for the CH32X035's native USB FS device
(J1, PC16/PC17 - already wired for this on Sting Charger, see
`../README.md`). Adapted from WCH's `SimulateCDC` example (see
`~/development/personal/fri3d/ch32x035/EVT/EXAM/USB/USBFS/DEVICE/SimulateCDC/`),
but reworked so it isn't a USB-to-real-UART bridge: the application reads
and writes the CDC port's data directly through ring buffers, instead of
those bytes being shuttled to/from a physical USART.

**Not yet run on real hardware or tested against a host CDC-ACM driver** -
this was hand-adapted from the vendor example and the CH32X035 USB SFR/ISR
mechanics documented in it, not verified end-to-end. Try it with a logic
analyzer or at least a serial terminal before relying on it.

## Files

- `usbfs_device.c`/`.h` - the generic USB device engine: enumeration,
  control-transfer/descriptor state machine, endpoint data-up helper. This
  half is class-agnostic (no CDC knowledge) and is where WCH's own SFR-level
  logic (endpoint DMA buffer offsets, toggle bits, etc.) was kept as close
  to the original as possible, since that's the part most sensitive to
  subtle mistakes.
- `usb_cdc.c`/`.h` - the CDC data plane: ring buffers plus the public
  `USB_CDC_Init/Poll/Write/Read/Available/IsOpen()` API. This is the part
  that replaces WCH's UART-bridging `UART.c` - see "How it differs" below.
- `usb_cdc_desc.c`/`.h` - USB descriptors: one CDC-ACM interface pair
  (Communications + Data), VID/PID `0x1A86`/`0xFE0C` (WCH's own generic demo
  IDs, also used by the example this is based on - fine for prototyping,
  but get your own PID before shipping this as a real product), strings
  branded "Sting Charger".

## Usage

```c
#include "usb_cdc.h"

int main(void)
{
    /* ...Delay_Init(), etc... */
    USB_CDC_Init();

    while (1)
    {
        USB_CDC_Poll(); /* drains the TX ring into the host; call every iteration */

        uint8_t buf[64];
        uint16_t n = USB_CDC_Read(buf, sizeof(buf));
        if (n) {
            USB_CDC_Write(buf, n); /* e.g. echo back what the host sent */
        }
    }
}
```

`USB_CDC_Write()`/`USB_CDC_Read()` never block - `Write()` enqueues into a
1KB ring (dropping bytes past that if the host isn't reading fast enough
or isn't connected at all: check `USB_CDC_IsOpen()` first if that matters),
and `Read()` copies out whatever's already arrived.

## How it differs from WCH's SimulateCDC example

WCH's example bridges the CDC port to a real USART2 (PA2/PA3) via DMA, with
a 100us timer (TIM3) deciding when to flush a short/partial UART receive up
to USB. This driver has no physical UART to bridge to, so:

- **Host -> device (endpoint 2, bulk OUT)** still uses WCH's "point the
  endpoint's DMA straight at a ring buffer" trick (`USB_CDC_RxRing` in
  `usb_cdc.c`), so received packets land with zero extra copying - only
  `USB_CDC_Read()` copies (out, to the caller's buffer). The `Uart.Tx_*`
  bookkeeping in the original became `rx.*` here, renamed for the direction
  this driver actually moves data (the original named it "Tx" for "to be
  transmitted out the UART").
- **Device -> host (endpoint 3, bulk IN)** is a plain byte circular buffer,
  not a "packet slot" ring - since `USB_CDC_Write()` is a normal synchronous
  producer (unlike an async UART peripheral), there's no need for the
  original's `Tx_PackLen[]`/DMA-position-polling machinery.
- **No TIM3, no receive timeout.** The original needed a timer because it
  couldn't know when a UART "message" was complete versus still trickling
  in. Here, the application defines the boundary itself (each
  `USB_CDC_Write()` call), so a short final chunk can be sent immediately;
  the trailing zero-length packet (needed to terminate a transfer that's an
  exact multiple of 64 bytes) is queued reactively in `USB_CDC_Poll()`
  instead of after a timeout.
- **CDC line coding (baud/stop/parity) is accepted but inert** - same as
  the original's spirit, `CDC_SET_LINE_CODING` is stored just so
  `CDC_GET_LINE_CODING` can echo it back; there's no real UART to
  reconfigure. `CDC_SET_LINE_CTLSTE` (DTR/RTS) is a no-op, also matching
  the original.

## Integrating

Nothing in `../src/` references this yet - add `#include "usb_cdc.h"` from
`main.c` (PlatformIO's LDF will then pull the library into the build; it's
otherwise not compiled at all) and call `USB_CDC_Init()`/`USB_CDC_Poll()` as
shown above. `USBFS_IRQHandler` is defined inside the library
(`usbfs_device.c`) - don't define it again in `../src/`.
