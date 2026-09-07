#include "usb_cdc_desc.h"

/* USB descriptors for a single CDC-ACM (virtual COM port) function: one
 * Communications interface (0, with an interrupt IN notification endpoint,
 * unused) and one Data interface (1, bulk OUT + bulk IN). Byte-for-byte the
 * same shape as WCH's SimulateCDC example this driver is based on, with the
 * strings customized for this project - see ../../pioc/README.md-style
 * caveats in ./README.md. */

/* Device Descriptor */
const uint8_t MyDevDescr[] = {
    0x12,                                               // bLength
    0x01,                                               // bDescriptorType (Device)
    0x10, 0x01,                                          // bcdUSB 1.10
    0x02,                                               // bDeviceClass (CDC)
    0x00,                                               // bDeviceSubClass
    0x00,                                               // bDeviceProtocol
    DEF_USBD_UEP0_SIZE,                                 // bMaxPacketSize0
    (uint8_t)DEF_USB_VID, (uint8_t)(DEF_USB_VID >> 8),  // idVendor
    (uint8_t)DEF_USB_PID, (uint8_t)(DEF_USB_PID >> 8),  // idProduct
    DEF_IC_PRG_VER, 0x00,                                // bcdDevice
    0x01,                                               // iManufacturer
    0x02,                                               // iProduct
    0x00,                                               // iSerialNumber
    0x01,                                               // bNumConfigurations
};

/* Configuration Descriptor: 1 config, 2 interfaces (CDC Comm + CDC Data), 3 endpoints */
const uint8_t MyCfgDescr[] = {
    /* Configuration descriptor */
    0x09, 0x02, 0x43, 0x00, 0x02, 0x01, 0x00, 0x80, 0x32,

    /* Interface 0 (CDC Communications) descriptor */
    0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x01, 0x00,

    /* CDC functional descriptors */
    0x05, 0x24, 0x00, 0x10, 0x01,
    0x05, 0x24, 0x01, 0x00, 0x01,
    0x04, 0x24, 0x02, 0x02,
    0x05, 0x24, 0x06, 0x00, 0x01,

    /* Endpoint 1: interrupt IN (notifications, not used by this driver) */
    0x07, 0x05, 0x81, 0x03, (uint8_t)DEF_USBD_ENDP1_SIZE, (uint8_t)(DEF_USBD_ENDP1_SIZE >> 8), 0x01,

    /* Interface 1 (CDC Data) descriptor */
    0x09, 0x04, 0x01, 0x00, 0x02, 0x0A, 0x00, 0x00, 0x00,

    /* Endpoint 2: bulk OUT (host -> device) */
    0x07, 0x05, 0x02, 0x02, (uint8_t)DEF_USBD_ENDP2_SIZE, (uint8_t)(DEF_USBD_ENDP2_SIZE >> 8), 0x00,

    /* Endpoint 3: bulk IN (device -> host) */
    0x07, 0x05, 0x83, 0x02, (uint8_t)DEF_USBD_ENDP3_SIZE, (uint8_t)(DEF_USBD_ENDP3_SIZE >> 8), 0x00,
};

/* Language Descriptor: US English */
const uint8_t MyLangDescr[] = {0x04, 0x03, 0x09, 0x04};

/* Manufacturer string: "Sting Charger" */
const uint8_t MyManuInfo[] = {
    0x1C, 0x03,
    'S', 0, 't', 0, 'i', 0, 'n', 0, 'g', 0, ' ', 0,
    'C', 0, 'h', 0, 'a', 0, 'r', 0, 'g', 0, 'e', 0, 'r', 0,
};

/* Product string: "Sting Charger CDC" */
const uint8_t MyProdInfo[] = {
    0x24, 0x03,
    'S', 0, 't', 0, 'i', 0, 'n', 0, 'g', 0, ' ', 0,
    'C', 0, 'h', 0, 'a', 0, 'r', 0, 'g', 0, 'e', 0, 'r', 0, ' ', 0,
    'C', 0, 'D', 0, 'C', 0,
};

/* Serial number string: placeholder - not unique per device */
const uint8_t MySerNumInfo[] = {
    0x16, 0x03,
    '0', 0, '1', 0, '2', 0, '3', 0, '4', 0, '5', 0, '6', 0, '7', 0, '8', 0, '9', 0,
};
