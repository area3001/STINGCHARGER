# usb_cdc

A USB-CDC (virtual COM port) driver for the CH32X035's native USB FS device
(J1, PC16/PC17 - already wired for this on Sting Charger, see
`../README.md`). Adapted from
[jobitjoseph/CH32X035_USBSerial](https://github.com/jobitjoseph/CH32X035_USBSerial)
(an Arduino library), reworked to plain C with a non-blocking, ring-buffered
API instead of that library's blocking, one-byte-at-a-time `Stream`
interface - see "How it differs" below.

**Not yet run on real hardware or tested against a host CDC-ACM driver** -
this was hand-adapted from the reference and the CH32X035 USB SFR/ISR
mechanics it documents, not verified end-to-end. Try it with a logic
analyzer or at least a serial terminal before relying on it.

## Files

- `usbfs_device.c`/`.h` - the generic USB device engine: enumeration and
  the EP0 control-transfer state machine for a single-configuration,
  3-physical-endpoint device. Class-agnostic (no CDC knowledge); dispatches
  bulk/class events to hooks implemented in `usb_cdc.c`.
- `usb_cdc.c`/`.h` - the CDC data plane: ring buffers plus the public
  `USB_CDC_Init/Poll/Write/Read/Available/IsOpen()` API.
- `usb_cdc_desc.c`/`.h` - USB descriptors: an Interface Association
  Descriptor grouping one CDC-ACM Communications + Data interface pair,
  VID/PID `0x16C0`/`0x27DD` (see "VID/PID" below), strings branded
  "Sting Charger". The serial number string is unique per chip - see
  "Per-chip serial number".

## Endpoint layout

Only 3 physical endpoints, matching the reference this is adapted from
(WCH's own official `SimulateCDC` example - which this driver was
originally based on, before this rebase - uses 4):

- **EP0** (control, 64 bytes): enumeration and the CDC class requests
  (`SET`/`GET_LINE_CODING`, `SET_CONTROL_LINE_STATE`).
- **EP1** (interrupt IN, 8 bytes): required to exist by the CDC-ACM
  Communications interface descriptor, but this driver never sends
  notifications on it (same as the reference).
- **EP2** (bulk, 64 bytes each way, *same endpoint number for both
  directions*): host->device (OUT) and device->host (IN) share one 128-byte
  hardware buffer - bytes `[0..63]` for OUT, `[64..127]` for IN (the
  `UEP2_3_MOD` "1 1 0" buffer mode documented in `ch32x035_usb.h`, right
  next to `USBFS_UEP2_RX_EN`/`USBFS_UEP2_TX_EN`). Enabling
  `USBFS_UEP_T_AUTO_TOG` lets the hardware track the DATA0/1 toggle bit for
  both directions on its own, instead of the ISR flipping `UEP_T_TOG` by
  hand on every completed transfer (which the earlier, WCH-`SimulateCDC`-
  based revision of this driver had to do for its EP1/EP3).

Standard control requests beyond `GET_DESCRIPTOR`/`SET_ADDRESS`/
`GET`+`SET_CONFIGURATION`/`GET_STATUS` (i.e. `GET`/`SET_INTERFACE`,
`{GET,SET,CLEAR}_FEATURE`) aren't handled and get STALLed, matching the
reference - fine for a single-configuration, single-altsetting device that
doesn't support remote wakeup or endpoint halt/unhalt, which is all this is.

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

## How it differs from jobitjoseph/CH32X035_USBSerial

- **Non-blocking, ring-buffered API**, not `Stream`-style blocking
  single-byte I/O. The reference's `CDC_write()` busy-waits on the previous
  byte's transfer finishing and flushes (sends a USB packet!) after every
  single byte - fine for an Arduino sketch calling `Serial.print()`
  occasionally, but unworkable for this project's main loop, which also
  has to service the battery mux/ADC/LEDs and can't stall waiting on a USB
  host. `USB_CDC_Write()` just appends to a 1KB software ring; `USB_CDC_Poll()`
  (called once per main-loop iteration, alongside everything else) drains
  it into the hardware endpoint in up-to-64-byte chunks. Likewise, the
  reference's `CDC_read()` busy-waits until a byte arrives; `USB_CDC_Read()`
  copies out whatever's already queued and returns immediately, 0 if
  nothing has arrived yet.
- **C, not C++/Arduino.** The reference is an Arduino library
  (`Stream`-derived `USBSerialCH32` class in `CH32X035_USBSerial.cpp`) built
  on top of internal C driver files; this project only took the internal
  C driver's approach (the actual register-level engine), not the Arduino
  wrapper, since this firmware isn't Arduino-based.
- **VID/PID kept as-is from the reference**: `0x16C0`/`0x27DD`, the VOTI
  (obdev.at) shared ID space reserved for open-source hobbyist projects
  (the same convention V-USB and many other projects use) - a more
  appropriate choice for a small non-commercial project than squatting on
  a real vendor's own demo ID (which the earlier WCH-`SimulateCDC`-based
  revision of this driver did, using WCH's `0x1A86`/`0xFE0C`). Get your own
  USB-IF VID before shipping this as a real product either way.
- **Per-chip serial number kept as-is** - see below; the technique and
  register addresses are identical between this reference and `dj_2026`'s
  USB-MIDI firmware (`~/development/personal/fri3d/dj_2026/Firmware/lib/CH32X035_USB_MIDI/`),
  which is where this driver's serial-number generation was first ported
  from, before this rebase.

## Per-chip serial number

`MySerNumInfo` is generated at `USB_CDC_Init()` time (by
`USB_CDC_GenerateSerialDescriptor()` in `usb_cdc_desc.c`), not a compile-time
constant like the other strings: it's `"SC"` followed by the CH32X035's
96-bit factory-programmed unique ID (`ESIG_UNIID1..3`, at fixed addresses
`0x1FFFF7E8`/`EC`/`F0` - not exposed by the SDK's own headers, hence defined
directly in `usb_cdc_desc.c`) written out as 24 hex characters, e.g.
`SC1A2B3C4D...`. It matters because without a per-chip serial, a host that
sees two Sting Chargers enumerate with the same VID/PID/serial can get
confused about which port is which (Windows in particular keys COM port
assignment off this).

Must run before `USBFS_Device_Init()` enables the D+ pull-up (i.e. before
the host can start enumerating and ask for this string) - `USBFS_Device_Init()`
already does this in the right order, so nothing else to wire up.

## Integrating

Nothing in `../src/` references this yet - add `#include "usb_cdc.h"` from
`main.c` (PlatformIO's LDF will then pull the library into the build; it's
otherwise not compiled at all) and call `USB_CDC_Init()`/`USB_CDC_Poll()` as
shown above. `USBFS_IRQHandler` is defined inside the library
(`usbfs_device.c`) - don't define it again in `../src/`.
