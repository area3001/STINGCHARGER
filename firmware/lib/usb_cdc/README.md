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
  multi-endpoint composite device. Class-agnostic (no CDC knowledge);
  dispatches bulk/class events to hooks implemented in `usb_cdc.c`, routing
  them to the right CDC instance.
- `usb_cdc.c`/`.h` - the CDC data plane: per-instance ring buffers plus the
  public `USB_CDC_Init/Poll/Write/Read/Available/IsOpen()` API. Every
  function except `Init()`/`Poll()` takes an `instance` argument, `0`..
  `USB_CDC_NUM_INSTANCES-1` - see "Multiple CDC instances" below.
- `usb_cdc_desc.c`/`.h` - USB descriptors: one Interface Association
  Descriptor per CDC instance, each grouping a CDC-ACM Communications +
  Data interface pair, VID/PID `0x16C0`/`0x27DD` (see "VID/PID" below),
  strings branded "Sting Charger" ("config" for instance 0, "prog" for
  instance 1). The serial number string is unique per chip, shared by both
  instances (they're one composite device) - see "Per-chip serial number".

## Multiple CDC instances

This driver exposes `USB_CDC_NUM_INSTANCES` (`usb_cdc.h`, currently 2)
independent CDC-ACM functions over the *same* USB connection - the host
sees one composite device that enumerates as multiple virtual COM ports
(e.g. `/dev/ttyACM0` + `/dev/ttyACM1`, or `COM3` + `COM4`), each with its
own pair of ring buffers, line coding, and hardware endpoints. Every
instance is independent: reading/writing one never affects the other, and
either can be idle while the other is in use.

`USB_CDC_IsOpen()` reflects the whole device's enumeration/configuration
state (`SET_CONFIGURATION`), which is the same for every instance - CDC-ACM
doesn't have a per-function "configured" state, only per-function line
coding/control-line state (and this driver doesn't track DTR at all - see
below). It still takes an `instance` argument for API symmetry and to leave
room for that later.

Adding a third instance means: picking two free endpoint numbers (see
"Endpoint layout"), adding a row to `usb_cdc_port_cfg[]` in `usb_cdc.c`,
adding an IAD+2-interfaces+2-endpoints block to `MyCfgDescr` in
`usb_cdc_desc.c` (recomputing `wTotalLength` and `bNumInterfaces`), and a
new interface string. `USB_CDC_NUM_INSTANCES` and everything else in
`usb_cdc.c`/`usbfs_device.c` is already written generically over that count.

## Endpoint layout

7 of the CH32X035 USBFS peripheral's 8 physical endpoints are usable for
this (EP0 is control-only); EP4 is skipped because unlike EP1/2/3/5/6/7 it
has no endpoint-specific DMA address register of its own (its buffer has to
be carved out of EP0's, which this driver doesn't bother with). Each CDC
instance uses 2 of the remaining 6 (EP1/2/3/5/6/7), so up to 3 instances fit
without needing EP4's awkward buffer sharing - see "Multiple CDC instances"
for adding a third.

- **EP0** (control, 64 bytes): enumeration and the CDC class requests
  (`SET`/`GET_LINE_CODING`, `SET_CONTROL_LINE_STATE`), routed to the right
  instance by the SETUP packet's `wIndex` (the target Communications
  interface number - see `usb_cdc_port_cfg[]`'s `comm_itf` field).
- Per instance, a **notification** endpoint (interrupt IN, 8 bytes) -
  required to exist by the CDC-ACM Communications interface descriptor, but
  this driver never sends anything on it (same as the reference this was
  adapted from), so every instance's notification endpoint safely shares
  one small dummy hardware buffer (`USBFS_Notif_Buf`). Instance 0 uses EP1,
  instance 1 EP3.
- Per instance, a **data** endpoint (bulk, 64 bytes each way, *same
  endpoint number for both directions*): host->device (OUT) and
  device->host (IN) share one 128-byte hardware buffer - bytes `[0..63]`
  for OUT, `[64..127]` for IN (the `UEPn_RX_EN`/`UEPn_TX_EN` "1 1 0" buffer
  mode documented in `ch32x035_usb.h`). Enabling `USBFS_UEP_T_AUTO_TOG` lets
  the hardware track the DATA0/1 toggle bit for both directions on its own,
  instead of the ISR flipping `UEP_T_TOG` by hand on every completed
  transfer (which the earlier, WCH-`SimulateCDC`-based revision of this
  driver had to do). Instance 0 uses EP2 (as the single-instance version of
  this driver always did), instance 1 EP5 - EP6/EP7 are free for a third
  instance.

Because EP0-4 and EP5-7 sit in differently-shaped register blocks in the
SFR map (EP5-7 don't have a uniform array layout with EP0-4), per-endpoint
register access (DMA address, `CTRL_H`, `TX_LEN`) goes through small
`USBFS_Ep_*()` switch-on-endpoint-number helper functions in
`usbfs_device.c`/`.h` rather than indexing a register array.

Standard control requests beyond `GET_DESCRIPTOR`/`SET_ADDRESS`/
`GET`+`SET_CONFIGURATION`/`GET_STATUS` (i.e. `GET`/`SET_INTERFACE`,
`{GET,SET,CLEAR}_FEATURE`) aren't handled and get STALLed, matching the
reference - fine for a single-configuration device with single-altsetting
interfaces that doesn't support remote wakeup or endpoint halt/unhalt,
which is all this is.

## Usage

```c
#include "usb_cdc.h"

#define PORT_A 0
#define PORT_B 1

int main(void)
{
    /* ...Delay_Init(), etc... */
    USB_CDC_Init(); /* brings up every instance */

    while (1)
    {
        USB_CDC_Poll(); /* drains every instance's TX ring into the host; call every iteration */

        uint8_t buf[64];
        uint16_t n = USB_CDC_Read(PORT_A, buf, sizeof(buf));
        if (n) {
            USB_CDC_Write(PORT_A, buf, n); /* e.g. echo back what PORT_A's host sent, on PORT_A */
        }
    }
}
```

`USB_CDC_Write()`/`USB_CDC_Read()` never block - `Write()` enqueues into
that instance's own 1KB ring (dropping bytes past that if the host isn't
reading fast enough or isn't connected at all: check `USB_CDC_IsOpen()`
first if that matters), and `Read()` copies out whatever's already arrived
on that instance. `PORT_A`/`PORT_B` above are just illustrative names for
readability at call sites - the API itself only deals in plain `0`..
`USB_CDC_NUM_INSTANCES-1` indices, same as `usb_cdc_port_cfg[]`.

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

`../src/main.c` already does this: `#include "usb_cdc.h"` (PlatformIO's LDF
picks up the library from that alone; it's otherwise not compiled at all),
`USB_CDC_Init()` once at startup, `USB_CDC_Poll()` every main-loop
iteration. `USBFS_IRQHandler` is defined inside the library
(`usbfs_device.c`) - don't define it again in `../src/`.

Both instances are used by this firmware: `USB_CDC_REPORT_PORT` (`main.c`,
currently `0`) reports `Scan_Channel()`'s results - see `../README.md`'s
"Channel scan" - and `USB_CDC_UART_BRIDGE_PORT` (currently `1`) is bridged
transparently to USART3/the program connector - see `../README.md`'s
"UART <-> USB bridge".
