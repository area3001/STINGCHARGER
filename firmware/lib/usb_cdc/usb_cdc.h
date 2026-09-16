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

/* How many independent CDC-ACM (virtual COM port) functions this composite
 * USB device exposes - see usb_cdc_port_cfg[] below for the endpoint
 * layout. Every public function below takes an `instance` argument, 0..
 * USB_CDC_NUM_INSTANCES-1, identifying which one to act on. */
#define USB_CDC_NUM_INSTANCES 2

/* -----------------------------------------------------------------------
 * Public API
 * -----------------------------------------------------------------------
 */

/* Brings up the USB device (GPIO, PHY, endpoints, enumeration IRQ) with all
 * USB_CDC_NUM_INSTANCES CDC instances. Call once at startup, after
 * Delay_Init(). */
void USB_CDC_Init(void);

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
 * mean a terminal is open on that instance (this driver doesn't track DTR -
 * see README.md), just that the port is usable. `instance` is accepted for
 * API symmetry with the rest of this file, and to leave room for later
 * per-instance DTR tracking. */
uint8_t USB_CDC_IsOpen(uint8_t instance);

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
