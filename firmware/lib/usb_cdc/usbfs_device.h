#ifndef __USBFS_DEVICE_H
#define __USBFS_DEVICE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <ch32x035_usb.h>
#include <string.h>

#include "usb_cdc_desc.h"

/* Generic CH32X035 USBFS device-mode engine: control-transfer/enumeration
 * state machine for a single-configuration, 3-physical-endpoint device
 * (EP0 control, EP1 interrupt IN, EP2 bulk shared both ways). Adapted from
 * jobitjoseph's CH32X035_USBSerial (github.com/jobitjoseph/CH32X035_USBSerial),
 * itself much smaller than WCH's own SimulateCDC example this driver was
 * originally based on - see ./README.md for what changed and why.
 *
 * This half is class-agnostic (no CDC knowledge); the CDC-specific data
 * plane (endpoint 2 servicing, line coding) is in usb_cdc.c/.h. */

#define DEF_UEP0 0x00
#define DEF_UEP1 0x01
#define DEF_UEP2 0x02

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

/* Endpoint 0/1 buffers. Endpoint 2 (bulk, both directions) has its own
 * 128-byte buffer declared in usb_cdc.c: bytes [0..63] for OUT (host ->
 * device), [64..127] for IN (device -> host) - see ./README.md. */
extern __attribute__((aligned(4))) uint8_t USBFS_EP0_Buf[];
extern __attribute__((aligned(4))) uint8_t USBFS_EP1_Buf[];

/* Brings up the USBFS device: GPIO, PHY pull-ups, endpoints, and the
 * enumeration interrupt. Call once at startup; PWR_VDD_SupplyVoltage()
 * tells it whether to bias the D+/D- pull-ups for a 5V or 3.3V PHY. */
void USBFS_Device_Init(FunctionalState sta, PWR_VDD VDD_Voltage);

/* Enables the AFIO/USBFS peripheral clocks. Call before USBFS_Device_Init(). */
void USBFS_RCC_Init(void);

/* Copies len bytes from USB_CDC_LineCoding()-style descriptor pointers (or
 * any const buffer) into USBFS_EP0_Buf, for the control-transfer IN stage. */
void USBFS_EP0_CopyDescr(const uint8_t *src, uint8_t len);

#ifdef __cplusplus
}
#endif

#endif /* __USBFS_DEVICE_H */
