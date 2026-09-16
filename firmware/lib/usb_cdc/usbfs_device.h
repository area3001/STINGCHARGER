#ifndef __USBFS_DEVICE_H
#define __USBFS_DEVICE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <ch32x035_usb.h>
#include <string.h>

#include "usb_cdc_desc.h"

/* Generic CH32X035 USBFS device-mode engine: control-transfer/enumeration
 * state machine for a single-configuration, multi-endpoint composite
 * device (EP0 control; a notification + shared-bulk endpoint pair per CDC
 * instance - see usb_cdc.h's usb_cdc_port_cfg[]). Adapted from
 * jobitjoseph's CH32X035_USBSerial (github.com/jobitjoseph/CH32X035_USBSerial),
 * itself much smaller than WCH's own SimulateCDC example this driver was
 * originally based on - see ./README.md for what changed and why.
 *
 * This half is class-agnostic (no CDC knowledge); the CDC-specific data
 * plane (endpoint servicing, line coding, per-instance ring buffers) is in
 * usb_cdc.c/.h. */

#define DEF_UEP0 0x00

#define pUSBFS_SetupReqPak ((PUSB_SETUP_REQ)USBFS_EP0_Buf)

#define USB_IOEN     0x00000080
#define USB_PHY_V33  0x00000040
#define UDP_PUE_MASK 0x0000000C
#define UDP_PUE_10K  0x00000008
#define UDP_PUE_1K5  0x0000000C
#define UDM_PUE_MASK 0x00000003

/* Setup Request */
extern volatile uint8_t USBFS_SetupReqCode;
extern volatile uint8_t USBFS_SetupReqType;
extern volatile uint16_t USBFS_SetupReqValue;
extern volatile uint16_t USBFS_SetupReqIndex;
extern volatile uint16_t USBFS_SetupReqLen;

/* USB Device Status */
extern volatile uint8_t USBFS_DevConfig;
extern volatile uint8_t USBFS_DevAddr;

/* Endpoint 0 buffer. Every CDC instance's data endpoint has its own
 * 128-byte buffer, declared in usb_cdc.c - see USB_CDC_PortBuf(); every
 * instance's (unused) notification endpoint shares one small dummy buffer,
 * declared in usb_cdc.c as USBFS_Notif_Buf. */
extern __attribute__((aligned(4))) uint8_t USBFS_EP0_Buf[];

/* Brings up the USBFS device: GPIO, PHY pull-ups, endpoints, and the
 * enumeration interrupt. Call once at startup; PWR_VDD_SupplyVoltage()
 * tells it whether to bias the D+/D- pull-ups for a 5V or 3.3V PHY. */
void USBFS_Device_Init(FunctionalState sta, PWR_VDD VDD_Voltage);

/* Enables the AFIO/USBFS peripheral clocks. Call before USBFS_Device_Init(). */
void USBFS_RCC_Init(void);

/* Copies len bytes from a descriptor/line-coding buffer into USBFS_EP0_Buf,
 * for the control-transfer IN stage. */
void USBFS_EP0_CopyDescr(const uint8_t *src, uint8_t len);

/* -----------------------------------------------------------------------
 * Per-endpoint hardware register access, for endpoints 1/2/3/5 (the ones
 * usb_cdc_port_cfg[] actually uses). The SFR block isn't laid out as a
 * uniform array of identical endpoint register groups - EP0-4 share one
 * layout, EP5-7 a different one further down the struct - so these switch
 * on the endpoint number instead of indexing a register array. Used by
 * both this file (endpoint init) and usb_cdc.c (runtime IN/OUT servicing).
 * -----------------------------------------------------------------------
 */

void USBFS_Ep_Set_Dma(uint8_t ep, void *buf);
void USBFS_Ep_Set_Ctrl_H(uint8_t ep, uint16_t value);
uint16_t USBFS_Ep_Get_Ctrl_H(uint8_t ep);
void USBFS_Ep_Set_Tx_Len(uint8_t ep, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif /* __USBFS_DEVICE_H */
