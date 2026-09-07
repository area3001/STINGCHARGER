#ifndef __USBFS_DEVICE_H
#define __USBFS_DEVICE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <ch32x035_usb.h>
#include <string.h>

#include "usb_cdc_desc.h"

/* Generic CH32X035 USBFS device-mode engine: control-transfer/enumeration
 * state machine and endpoint data-up helper. Adapted from WCH's
 * ch32x035_usbfs_device.c/.h (SimulateCDC example) with the CDC-specific
 * data plane (endpoint 2/3 servicing, line coding) pulled out into
 * usb_cdc.c/.h so this half stays a reusable, class-agnostic USB device
 * core - see ./README.md. */

#ifndef __PACKED
#define __PACKED __attribute__((packed))
#endif

/* end-point number */
#define DEF_UEP_IN  0x80
#define DEF_UEP_OUT 0x00
#define DEF_UEP0    0x00
#define DEF_UEP1    0x01
#define DEF_UEP2    0x02
#define DEF_UEP3    0x03
#define DEF_UEP4    0x04
#define DEF_UEP5    0x05
#define DEF_UEP6    0x06
#define DEF_UEP7    0x07
#define DEF_UEP_NUM 8

#define USBFSD_UEP_RX_EN   0x08
#define USBFSD_UEP_TX_EN   0x04
#define USBFSD_UEP_BUF_MOD 0x01
#define DEF_UEP_DMA_LOAD   0 /* point the endpoint's DMA address directly at pbuf */
#define DEF_UEP_CPY_LOAD   1 /* memcpy pbuf into the endpoint's DMA buffer */

#define pUSBFS_SetupReqPak ((PUSB_SETUP_REQ)USBFS_EP0_4Buf)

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
extern volatile uint8_t USBFS_DevSleepStatus;
extern volatile uint8_t USBFS_DevEnumStatus;

/* Endpoint 0/1 buffers (endpoints 2/3 point straight at usb_cdc.c's ring
 * buffers instead - see USBFS_Device_Endp_Init()). */
extern __attribute__((aligned(4))) uint8_t USBFS_EP0_4Buf[];
extern __attribute__((aligned(4))) uint8_t USBFS_EP1_Buf[];

/* USB IN Endpoint Busy Flag, indexed by endpoint number */
extern volatile uint8_t USBFS_Endp_Busy[];

/* Brings up the USBFS device: GPIO, PHY pull-ups, endpoints, and the
 * enumeration interrupt. Call once at startup; PWR_VDD_SupplyVoltage()
 * tells it whether to bias the D+/D- pull-ups for a 5V or 3.3V PHY. */
void USBFS_Device_Init(FunctionalState sta, PWR_VDD VDD_Voltage);

/* Re-arms endpoints 0-3 to their idle state. Called at init and after a bus
 * reset; also called by usb_cdc.c after processing a bus reset. */
void USBFS_Device_Endp_Init(void);

/* Enables the AFIO/USBFS peripheral clocks. Call before USBFS_Device_Init(). */
void USBFS_RCC_Init(void);

/* Queues len bytes on IN endpoint 1-7 for the host to pull. mod selects
 * DEF_UEP_DMA_LOAD (point the endpoint's DMA straight at pbuf - pbuf must
 * stay valid until the transfer completes) or DEF_UEP_CPY_LOAD (copy pbuf
 * into the endpoint's own buffer now, so pbuf can be reused immediately).
 * Returns 0 on success, 1 if the endpoint is still busy with a prior
 * transfer. */
uint8_t USBFS_Endp_DataUp(uint8_t endp, uint8_t *pbuf, uint16_t len, uint8_t mod);

#ifdef __cplusplus
}
#endif

#endif /* __USBFS_DEVICE_H */
