#ifndef __USB_CDC_H
#define __USB_CDC_H

#include <ch32x035.h>

#include "usbfs_device.h"

#ifdef __cplusplus
extern "C" {
#endif

/* USB-CDC (virtual COM port) driver for the CH32X035's native USB FS
 * device (PC16/PC17), adapted from jobitjoseph's CH32X035_USBSerial
 * (github.com/jobitjoseph/CH32X035_USBSerial) - see ./README.md for what
 * changed and why (mainly: non-blocking ring-buffered Read/Write/Poll
 * instead of that library's blocking, one-byte-at-a-time CDC_read/write,
 * and support for more than one CDC instance over the same connection).
 *
 * NOT tested on real hardware yet - see ./README.md before relying on it.
 */

/* USB_CDC_NUM_INSTANCES - how many CDC-ACM functions this composite device's
 * descriptors describe, and so the compiled-in maximum - is defined in
 * usb_cdc_desc.h, where the descriptor table that depends on it lives. See
 * usb_cdc_port_cfg[] below for the endpoint layout. Every public function
 * here takes an `instance` argument, 0..USB_CDC_NUM_INSTANCES-1, identifying
 * which one to act on; one beyond the active count (below) is accepted and
 * does nothing, rather than being an error.
 */

/* -----------------------------------------------------------------------
 * Public API
 * -----------------------------------------------------------------------
 */

/* Brings up the USB device (GPIO, PHY, endpoints, enumeration IRQ) with all
 * USB_CDC_NUM_INSTANCES CDC instances. Call once at startup, after
 * Delay_Init(). */
void USB_CDC_Init(void);

/* How many CDC instances are live on the bus right now: between 1 and
 * USB_CDC_NUM_INSTANCES, USB_CDC_DEFAULT_INSTANCES after a reset. */
uint8_t USB_CDC_ActiveInstances(void);

/* Changes how many CDC instances the host sees. The number of interfaces a
 * USB device has is fixed for the lifetime of a connection - the host reads
 * it once, at enumeration - so this cannot be done in place: the device drops
 * its pull-up, waits long enough for the host to notice the disconnect, and
 * comes back with the shortened (or restored) descriptor. Every port of this
 * device therefore disappears and returns, including the one the request
 * arrived on, so a caller should make sure any reply it owes the host has
 * already gone out (and been read) before calling this - see Protocol_Cmd_Prog()
 * in main.c, which defers it by PROG_SWITCH_DELAY_MS.
 *
 * Blocks for about USB_CDC_REATTACH_MS. Does nothing if `instances` is
 * already the active count; clamps to 1..USB_CDC_NUM_INSTANCES otherwise. */
void USB_CDC_SetActiveInstances(uint8_t instances);

/* How long the device stays off the bus when USB_CDC_SetActiveInstances()
 * re-enumerates. The USB 2.0 spec's disconnect-detect window is 2-2.5 us, so
 * this is hugely conservative; it is sized for the host software stack
 * noticing and tearing the old device down, not for the electrical detection. */
#define USB_CDC_REATTACH_MS 250

/* The host's last SET_CONTROL_LINE_STATE on `instance`: bit 0 is DTR, bit 1
 * RTS. This driver does not act on either - it is recorded so a host can be
 * asked whether it asserts them, which is the one thing that decides whether a
 * port can identify itself without being written to. */
uint16_t USB_CDC_LineState(uint8_t instance);

/* True once, per 0 -> 1 transition of DTR on `instance`: a host has just opened
 * that port. Reading it clears it, so each open is reported exactly once.
 *
 * Measured rather than assumed: Chrome's Web Serial asserts DTR and RTS on
 * open() and clears both on close(), and pyserial asserts both as well. A host
 * that does neither simply never triggers this, so anything built on it needs a
 * fallback - see Protocol_Service() in main.c. */
uint8_t USB_CDC_TakeDtrRise(uint8_t instance);

/* Every SET_CONTROL_LINE_STATE value ever seen on `instance`, OR'd together.
 * A host that raises DTR on open and drops it on close leaves nothing in
 * USB_CDC_LineState() once it has gone, but does leave a bit here. */
uint16_t USB_CDC_LineStateSeen(uint8_t instance);

/* Call every main-loop iteration: drains every instance's TX ring buffer
 * into its bulk IN endpoint (and sends the trailing zero-length packet CDC
 * needs to terminate a transfer that's an exact multiple of the USB packet
 * size). Services all instances in one call - no need to call it per
 * instance. */
void USB_CDC_Poll(void);

/* Enqueues up to len bytes on `instance` for transmission to the host.
 * Never blocks; returns the number of bytes actually enqueued, which is
 * less than len if that instance's TX ring buffer is full (the host isn't
 * reading fast enough, or isn't connected). */
uint16_t USB_CDC_Write(uint8_t instance, const uint8_t *buf, uint16_t len);

/* Copies up to len bytes received from the host on `instance` into buf.
 * Never blocks; returns the number of bytes actually copied (0 if nothing
 * is queued). */
uint16_t USB_CDC_Read(uint8_t instance, uint8_t *buf, uint16_t len);

/* Bytes currently queued and available via USB_CDC_Read() on `instance`. */
uint16_t USB_CDC_Available(uint8_t instance);

/* True once the host has enumerated and configured the device - the same
 * for every instance, since they're all part of one composite device (a
 * single SET_CONFIGURATION, not one per CDC function). Doesn't by itself
 * mean a terminal is open on that instance - for that, see
 * USB_CDC_TakeDtrRise() - just that the port is usable. `instance` is accepted for
 * API symmetry with the rest of this file, and to leave room for later
 * per-instance DTR tracking. */
uint8_t USB_CDC_IsOpen(uint8_t instance);

/* True while a USB host - a computer - has configured the device and the bus is
 * not suspended. A power bank or a wall charger supplies VBUS but never
 * configures anything, so this is false on those, and on the battery alone. */
uint8_t USB_CDC_HostActive(void);

/* -----------------------------------------------------------------------
 * Internal: called only by usbfs_device.c's USBFS_IRQHandler()/init code.
 * -----------------------------------------------------------------------
 */

/* Physical endpoint numbers and Communications-interface number for each
 * CDC instance. The notification (interrupt IN) endpoint is required to
 * exist by the CDC-ACM descriptor but is never actually used to send
 * anything; the data endpoint carries both directions on one endpoint
 * number, the same "1 1 0" hardware buffer-mode trick the single-instance
 * version of this driver used for endpoint 2 - see ./README.md. */
typedef struct
{
    uint8_t notif_ep; /* interrupt IN endpoint number */
    uint8_t data_ep;  /* bulk endpoint number, shared both directions */
    uint8_t comm_itf; /* Communications interface number, for wIndex routing */
} usb_cdc_port_cfg_t;

extern const usb_cdc_port_cfg_t usb_cdc_port_cfg[USB_CDC_NUM_INSTANCES];

/* Dummy buffer every instance's notification endpoint shares as its DMA
 * target - safe because that endpoint is never actually armed to send
 * (see usb_cdc_port_cfg_t's doc comment above). */
extern __attribute__((aligned(4))) uint8_t USBFS_Notif_Buf[DEF_USBD_NOTIF_SIZE];

/* Base address of `instance`'s data endpoint's 128-byte hardware buffer:
 * bytes [0..63] are the OUT half (host -> device), [64..127] the IN half
 * (device -> host, filled by USB_CDC_Poll() before kicking a transfer).
 * See ./README.md. */
uint8_t *USB_CDC_PortBuf(uint8_t instance);

/* Bus reset: re-initializes every instance's RX/TX ring bookkeeping. */
void USB_CDC_OnBusReset(void);

/* `instance`'s data endpoint bulk IN token: the last USB_CDC_Poll()-queued
 * chunk was accepted by the host; safe to queue the next one now. */
void USB_CDC_OnDataIn(uint8_t instance);

/* `instance`'s data endpoint bulk OUT token: a packet from the host just
 * landed in the OUT half of that instance's data endpoint buffer; copy it
 * out into the RX ring and re-arm. */
void USB_CDC_OnDataOut(uint8_t instance);

/* Non-standard (class/vendor) SETUP request; routes to the right instance
 * via USBFS_SetupReqIndex (wIndex = target Communications interface).
 * Returns the IN data-stage length to send back (0 for OUT-only or
 * no-data requests), or 0xFF if unsupported (the caller responds STALL). */
uint8_t USB_CDC_ClassControl(void);

/* EP0 OUT-stage completion for a class request that has a host->device
 * data stage (i.e. CDC_SET_LINE_CODING - the 7-byte line-coding structure
 * just landed in USBFS_EP0_Buf, for the instance USB_CDC_ClassControl()
 * routed to). */
void USB_CDC_OnEp0Out(void);

#ifdef __cplusplus
}
#endif

#endif /* __USB_CDC_H */
