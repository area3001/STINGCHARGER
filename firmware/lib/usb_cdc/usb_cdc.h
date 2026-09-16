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
 * instead of that library's blocking, one-byte-at-a-time CDC_read/write).
 *
 * NOT tested on real hardware yet - see ./README.md before relying on it.
 */

/* -----------------------------------------------------------------------
 * Public API
 * -----------------------------------------------------------------------
 */

/* Brings up the USB device (GPIO, PHY, endpoints, enumeration IRQ). Call
 * once at startup, after Delay_Init(). */
void USB_CDC_Init(void);

/* Call every main-loop iteration: drains the TX ring buffer into the bulk
 * IN endpoint (and sends the trailing zero-length packet CDC needs to
 * terminate a transfer that's an exact multiple of the USB packet size). */
void USB_CDC_Poll(void);

/* Enqueues up to len bytes for transmission to the host. Never blocks;
 * returns the number of bytes actually enqueued, which is less than len if
 * the TX ring buffer is full (the host isn't reading fast enough, or isn't
 * connected). */
uint16_t USB_CDC_Write(const uint8_t *buf, uint16_t len);

/* Copies up to len bytes received from the host into buf. Never blocks;
 * returns the number of bytes actually copied (0 if nothing is queued). */
uint16_t USB_CDC_Read(uint8_t *buf, uint16_t len);

/* Bytes currently queued and available via USB_CDC_Read(). */
uint16_t USB_CDC_Available(void);

/* True once the host has enumerated and configured the device. Doesn't by
 * itself mean a terminal is open on the other end (this driver doesn't
 * track DTR - see README.md), just that the port is usable. */
uint8_t USB_CDC_IsOpen(void);

/* -----------------------------------------------------------------------
 * Internal: called only by usbfs_device.c's USBFS_IRQHandler().
 * -----------------------------------------------------------------------
 */

/* Base address of endpoint 2's 128-byte buffer (bulk, shared both ways):
 * bytes [0..63] are the OUT half (host -> device, hardware DMAs received
 * packets straight there), [64..127] the IN half (device -> host, filled
 * by USB_CDC_Poll() before kicking a transfer). See ./README.md. */
uint8_t *USB_CDC_Ep2Buf(void);

/* Bus reset: re-initializes the RX/TX ring bookkeeping. */
void USB_CDC_OnBusReset(void);

/* Endpoint 2 bulk IN token: the last USB_CDC_Poll()-queued chunk was
 * accepted by the host; safe to queue the next one now. */
void USB_CDC_OnEp2In(void);

/* Endpoint 2 bulk OUT token: a packet from the host just landed in the OUT
 * half of the endpoint 2 buffer; copy it out into the RX ring and re-arm. */
void USB_CDC_OnEp2Out(void);

/* Non-standard (class/vendor) SETUP request. Returns the IN data-stage
 * length to send back (0 for OUT-only or no-data requests), or 0xFF if
 * unsupported (the caller responds STALL). */
uint8_t USB_CDC_ClassControl(void);

/* EP0 OUT-stage completion for a class request that has a host->device
 * data stage (i.e. CDC_SET_LINE_CODING - the 7-byte line-coding structure
 * just landed in USBFS_EP0_Buf). */
void USB_CDC_OnEp0Out(void);

/* 7-byte line-coding buffer, for the CDC_GET_LINE_CODING class request. */
uint8_t *USB_CDC_LineCoding(void);

#ifdef __cplusplus
}
#endif

#endif /* __USB_CDC_H */
