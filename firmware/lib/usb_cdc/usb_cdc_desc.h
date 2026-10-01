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

/* How many independent CDC-ACM (virtual COM port) functions this composite
 * USB device's descriptors describe - the compiled-in maximum. How many of
 * them are actually offered to the host is a runtime choice between 1 and
 * this: see USB_CDC_SetActiveInstances() in usb_cdc.h. Lives here rather
 * than in usb_cdc.h because the descriptor table's own size depends on it
 * (see the _Static_assert in usb_cdc_desc.c). */
#define USB_CDC_NUM_INSTANCES 2

/* How many are active out of a cold start. One: the second CDC is the UART
 * pass-through to the program connector, which is of no use to a host that
 * only wants to talk to the charger and only makes the port chooser
 * ambiguous - so it is opt-in, per PROTOCOL.md's PROG command. */
#define USB_CDC_DEFAULT_INSTANCES 1

/* Configuration-descriptor geometry, for USB_CDC_Desc_SetInstances(): the
 * fixed 9-byte configuration descriptor, followed by one 66-byte block per
 * CDC-ACM function (IAD 8 + Communications interface 9 + the four CDC
 * functional descriptors 19 + notification endpoint 7 + Data interface 9 +
 * two data endpoints 14). Both are checked against sizeof(MyCfgDescr) by a
 * _Static_assert in usb_cdc_desc.c. */
#define USB_CDC_CFG_DESC_HEAD_LEN     9
#define USB_CDC_CFG_DESC_INST_LEN     66
#define USB_CDC_CFG_DESC_ITF_PER_INST 2 /* Communications + Data */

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
extern uint8_t MyCfgDescr[]; /* not const: wTotalLength/bNumInterfaces are patched - see USB_CDC_Desc_SetInstances() */
extern const uint8_t MyLangDescr[];
extern const uint8_t MyManuInfo[];
extern const uint8_t MyProdInfo[];
extern const uint8_t MyInterfInfo0[];
extern const uint8_t MyInterfInfo1[];
extern uint8_t MySerNumInfo[2 + 2 * USB_CDC_SERIAL_CHARS]; /* filled in at Init() - see usb_cdc.c */

/* Shortens (or restores) the configuration descriptor to expose only the
 * first `instances` CDC-ACM functions, by patching its wTotalLength and
 * bNumInterfaces. The host reads wTotalLength and then asks for exactly that
 * many bytes, so the trailing instances' descriptors are simply never sent -
 * no second copy of the table needed. Takes effect at the next enumeration,
 * so it is only ever called while the device is off the bus (see
 * USB_CDC_SetActiveInstances() in usb_cdc.c). */
void USB_CDC_Desc_SetInstances(uint8_t instances);

/* Fills in MySerNumInfo from the CH32X035's factory-programmed unique ID
 * (ESIG_UNIID1..3). Call once, before USBFS_Device_Init() enables the
 * pull-up (i.e. before the host can start enumerating). */
void USB_CDC_GenerateSerialDescriptor(void);

#ifdef __cplusplus
}
#endif

#endif /* __USB_CDC_DESC_H */
