#ifndef __USB_CDC_H
#define __USB_CDC_H

#include <ch32x035.h>

#include "usbfs_device.h"

#ifdef __cplusplus
extern "C" {
#endif

/* USB-CDC (virtual COM port) driver for the CH32X035's native USB FS
 * device (PC16/PC17), adapted from WCH's SimulateCDC example (see
 * ./README.md). Unlike that example, this doesn't bridge to a real UART -
 * USB_CDC_Write()/Read() move bytes directly between the application and
 * the host, through ring buffers serviced by USB_CDC_Poll().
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

/* Base address of the host->device ring buffer, so USBFS_Device_Endp_Init()
 * can point endpoint 2's DMA at it directly (received packets land there
 * with no extra copy - that's the whole point of the ring). */
uint8_t *USB_CDC_RxRingBase(void);

/* Bus reset: re-initializes the RX/TX ring bookkeeping. */
void USB_CDC_OnBusReset(void);

/* Endpoint 2 (bulk OUT) token: a len-byte packet from the host just landed
 * in the RX ring at the slot USB_CDC_OnEp2Rx() itself will advance past. */
void USB_CDC_OnEp2Rx(uint16_t len);

/* Endpoint 3 (bulk IN) token: the last USB_CDC_Poll()-queued chunk was
 * accepted by the host; safe to queue the next one now. */
void USB_CDC_OnEp3TxDone(void);

/* CDC_SET_LINE_CODING class request: the 7-byte line-coding structure just
 * landed in USBFS_EP0_4Buf[0..6] (baud rate, stop bits, parity, data bits -
 * see the USB CDC spec). Stored so CDC_GET_LINE_CODING can echo it back;
 * there's no real UART behind this port to reconfigure. */
void USB_CDC_OnSetLineCoding(void);

/* 7-byte line-coding buffer, for the CDC_GET_LINE_CODING class request. */
uint8_t *USB_CDC_LineCoding(void);

#ifdef __cplusplus
}
#endif

#endif /* __USB_CDC_H */
