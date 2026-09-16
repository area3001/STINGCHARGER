#include "usb_cdc_desc.h"

/* USB descriptors for a single CDC-ACM (virtual COM port) function: an
 * Interface Association Descriptor grouping one Communications interface
 * (0, with an interrupt IN notification endpoint, unused by this driver)
 * and one Data interface (1, bulk OUT + bulk IN sharing endpoint number 2 -
 * see ./README.md's "Endpoint layout"). Adapted from jobitjoseph's
 * CH32X035_USBSerial descriptor layout, with the strings customized for
 * this project. */

/* Device Descriptor */
const uint8_t MyDevDescr[] = {
    0x12,                                               // bLength
    0x01,                                               // bDescriptorType (Device)
    0x00, 0x02,                                         // bcdUSB 2.00 (required for the IAD below)
    0x00,                                               // bDeviceClass (0: defined at interface level)
    0x00,                                               // bDeviceSubClass
    0x00,                                               // bDeviceProtocol
    DEF_USBD_UEP0_SIZE,                                 // bMaxPacketSize0
    (uint8_t)DEF_USB_VID, (uint8_t)(DEF_USB_VID >> 8),  // idVendor
    (uint8_t)DEF_USB_PID, (uint8_t)(DEF_USB_PID >> 8),  // idProduct
    DEF_IC_PRG_VER, 0x00,                                // bcdDevice
    0x01,                                               // iManufacturer
    0x02,                                               // iProduct
    0x03,                                               // iSerialNumber
    0x01,                                               // bNumConfigurations
};

/* Configuration Descriptor: 1 config, IAD + 2 interfaces (CDC Comm + CDC Data), 3 endpoints */
const uint8_t MyCfgDescr[] = {
    /* Configuration descriptor */
    0x09, 0x02, 0x4B, 0x00, 0x02, 0x01, 0x00, 0x80, 0x32,

    /* Interface Association Descriptor: groups interfaces 0-1 as one CDC-ACM function */
    0x08, 0x0B, 0x00, 0x02, 0x02, 0x02, 0x01, DEF_STRING_DESC_INTF,

    /* Interface 0 (CDC Communications) descriptor */
    0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x01, DEF_STRING_DESC_INTF,

    /* CDC functional descriptors */
    0x05, 0x24, 0x00, 0x10, 0x01,
    0x05, 0x24, 0x01, 0x00, 0x00,
    0x04, 0x24, 0x02, 0x02,
    0x05, 0x24, 0x06, 0x00, 0x01,

    /* Endpoint 1: interrupt IN (notifications, not used by this driver) */
    0x07, 0x05, 0x81, 0x03, (uint8_t)DEF_USBD_ENDP1_SIZE, (uint8_t)(DEF_USBD_ENDP1_SIZE >> 8), 0x01,

    /* Interface 1 (CDC Data) descriptor */
    0x09, 0x04, 0x01, 0x00, 0x02, 0x0A, 0x00, 0x00, DEF_STRING_DESC_INTF,

    /* Endpoint 2: bulk OUT (host -> device) */
    0x07, 0x05, 0x02, 0x02, (uint8_t)DEF_USBD_ENDP2_SIZE, (uint8_t)(DEF_USBD_ENDP2_SIZE >> 8), 0x00,

    /* Endpoint 2: bulk IN (device -> host) - same endpoint number, opposite direction */
    0x07, 0x05, 0x82, 0x02, (uint8_t)DEF_USBD_ENDP2_SIZE, (uint8_t)(DEF_USBD_ENDP2_SIZE >> 8), 0x00,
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

/* Interface string (index 4, used by the IAD and both interfaces): "CDC Serial" */
const uint8_t MyInterfInfo[] = {
    0x16, 0x03,
    'C', 0, 'D', 0, 'C', 0, ' ', 0, 'S', 0, 'e', 0, 'r', 0, 'i', 0, 'a', 0, 'l', 0,
};

/* Serial number string: "SC" + the chip's 96-bit unique ID, as hex - filled
 * in by USB_CDC_GenerateSerialDescriptor(), not at compile time (each chip
 * has a different ID). Zero-initialized here only so bLength/bDescriptorType
 * have sane values before that runs. */
uint8_t MySerNumInfo[2 + 2 * USB_CDC_SERIAL_CHARS] = {
    (uint8_t)(2 + 2 * USB_CDC_SERIAL_CHARS),
    0x03,
};

/* CH32X035 Electronic Signature (ESIG) unique ID registers: 96 bits total,
 * factory-programmed and different for every chip. Not exposed by the SDK's
 * headers, so declared here directly (same addresses WCH uses in their own
 * per-chip-serial USB examples, and the same ones jobitjoseph's
 * CH32X035_USBSerial and Fri3d's dj_2026 USB-MIDI firmware use). */
#define ESIG_UNIID1 (*(volatile uint32_t *)0x1FFFF7E8)
#define ESIG_UNIID2 (*(volatile uint32_t *)0x1FFFF7EC)
#define ESIG_UNIID3 (*(volatile uint32_t *)0x1FFFF7F0)

static void uint32_to_hex(uint32_t value, uint8_t *utf16_bytes)
{
    static const char hex_chars[] = "0123456789ABCDEF";

    for (int i = 7; i >= 0; i--)
    {
        *utf16_bytes++ = (uint8_t)hex_chars[(value >> (i * 4)) & 0xF];
        *utf16_bytes++ = 0;
    }
}

void USB_CDC_GenerateSerialDescriptor(void)
{
    uint8_t *p = &MySerNumInfo[2];

    for (uint32_t i = 0; i < USB_CDC_SERIAL_PREFIX_LEN; i++)
    {
        *p++ = (uint8_t)USB_CDC_SERIAL_PREFIX[i];
        *p++ = 0;
    }

    uint32_to_hex(ESIG_UNIID3, p);
    p += 16;
    uint32_to_hex(ESIG_UNIID2, p);
    p += 16;
    uint32_to_hex(ESIG_UNIID1, p);
}
