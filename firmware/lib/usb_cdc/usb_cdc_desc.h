#ifndef __USB_CDC_DESC_H
#define __USB_CDC_DESC_H

#include <ch32x035.h>

#ifdef __cplusplus
extern "C" {
#endif

/* USB device info. 0x16C0 (VOTI) is the shared VID/PID space obdev.at
 * reserves for open-source hobbyist projects (used the same way by e.g.
 * V-USB); this exact CDC ACM PID within it is also what jobitjoseph's
 * CH32X035_USBSerial library (github.com/jobitjoseph/CH32X035_USBSerial)
 * uses, which this driver's USB engine is adapted from - see ./README.md.
 * Get your own USB-IF VID before shipping this as a real product. */
#define DEF_USB_VID 0x16C0
#define DEF_USB_PID 0x27DD
#define DEF_IC_PRG_VER 0x01 /* bcdDevice */

/* Endpoint sizes (full-speed), shared by every CDC instance (see
 * usb_cdc_port_cfg[] in usb_cdc.h for which physical endpoint number each
 * instance's notification/data endpoints are). */
#define DEF_USBD_UEP0_SIZE  64
#define DEF_USBD_NOTIF_SIZE 8  /* interrupt IN (unused by this driver, but required to exist by the CDC-ACM Communications interface descriptor) */
#define DEF_USBD_DATA_SIZE  64 /* bulk OUT and bulk IN, both directions, shared endpoint number per instance */

#define DEF_USBD_DEVICE_DESC_LEN ((uint8_t)MyDevDescr[0])
#define DEF_USBD_CONFIG_DESC_LEN ((uint16_t)MyCfgDescr[2] + (uint16_t)(MyCfgDescr[3] << 8))
#define DEF_USBD_LANG_DESC_LEN   ((uint16_t)MyLangDescr[0])
#define DEF_USBD_MANU_DESC_LEN   ((uint16_t)MyManuInfo[0])
#define DEF_USBD_PROD_DESC_LEN   ((uint16_t)MyProdInfo[0])
#define DEF_USBD_SN_DESC_LEN     ((uint16_t)MySerNumInfo[0])
#define DEF_USBD_INTF0_DESC_LEN  ((uint16_t)MyInterfInfo0[0])
#define DEF_USBD_INTF1_DESC_LEN  ((uint16_t)MyInterfInfo1[0])

/* String descriptor indices 4/5: one per CDC instance, shared by that
 * instance's Communications interface, Data interface, and IAD iFunction
 * (see usb_cdc_desc.c) - not among the standard 3 the generic USB device
 * engine already special-cases. */
#define DEF_STRING_DESC_INTF0 0x04
#define DEF_STRING_DESC_INTF1 0x05

/* Serial number: "SC" + the chip's 96-bit factory-programmed unique ID
 * (ESIG_UNIID1..3), as hex - see USB_CDC_GenerateSerialDescriptor(). */
#define USB_CDC_SERIAL_PREFIX     "SC"
#define USB_CDC_SERIAL_PREFIX_LEN (sizeof(USB_CDC_SERIAL_PREFIX) - 1)
#define USB_CDC_UID_HEX_CHARS     24 /* 3 x 32-bit words, 8 hex chars each */
#define USB_CDC_SERIAL_CHARS      (USB_CDC_SERIAL_PREFIX_LEN + USB_CDC_UID_HEX_CHARS)

extern const uint8_t MyDevDescr[];
extern const uint8_t MyCfgDescr[];
extern const uint8_t MyLangDescr[];
extern const uint8_t MyManuInfo[];
extern const uint8_t MyProdInfo[];
extern const uint8_t MyInterfInfo0[];
extern const uint8_t MyInterfInfo1[];
extern uint8_t MySerNumInfo[2 + 2 * USB_CDC_SERIAL_CHARS]; /* filled in at Init() - see usb_cdc.c */

/* Fills in MySerNumInfo from the CH32X035's factory-programmed unique ID
 * (ESIG_UNIID1..3). Call once, before USBFS_Device_Init() enables the
 * pull-up (i.e. before the host can start enumerating). */
void USB_CDC_GenerateSerialDescriptor(void);

#ifdef __cplusplus
}
#endif

#endif /* __USB_CDC_DESC_H */
