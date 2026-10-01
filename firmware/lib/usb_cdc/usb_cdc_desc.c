#include "usb_cdc_desc.h"

/* USB descriptors for USB_CDC_NUM_INSTANCES CDC-ACM (virtual COM port)
 * functions sharing one composite device: each is an Interface Association
 * Descriptor grouping one Communications interface (with an interrupt IN
 * notification endpoint, unused by this driver) and one Data interface
 * (bulk OUT + bulk IN sharing one endpoint number - see
 * usb_cdc.h's usb_cdc_port_cfg[] for which physical endpoint numbers each
 * instance uses, and ./README.md's "Endpoint layout"). Adapted from
 * jobitjoseph's CH32X035_USBSerial single-CDC descriptor layout, extended
 * to multiple CDC functions with the strings customized for this project.
 *
 * How many of those functions are actually offered to the host is a runtime
 * choice, not a compile-time one: USB_CDC_Desc_SetInstances() shortens the
 * configuration descriptor to hide the trailing ones. See
 * USB_CDC_SetActiveInstances() in usb_cdc.c. */

/* Device Descriptor */
const uint8_t MyDevDescr[] = {
    0x12,                                               // bLength
    0x01,                                               // bDescriptorType (Device)
    0x00, 0x02,                                         // bcdUSB 2.00 (required for the IADs below)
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

/* Configuration Descriptor: 1 config, up to 2 CDC-ACM functions (IAD + CDC
 * Comm + CDC Data each), 4 interfaces, 6 endpoints total as written here -
 * wTotalLength and bNumInterfaces below are the two-instance values, and are
 * patched down to the one-instance ones (0x4B, 2) whenever only the first
 * instance is active.
 *
 * Instance 0 (interfaces 0-1): notification on EP1 IN (0x81), data on EP2
 * (OUT 0x02 / IN 0x82) - unchanged from the single-instance layout.
 * Instance 1 (interfaces 2-3): notification on EP3 IN (0x83), data on EP5
 * (OUT 0x05 / IN 0x85).
 */
uint8_t MyCfgDescr[] = {
    /* Configuration descriptor */
    0x09, 0x02, 0x8D, 0x00, 0x04, 0x01, 0x00, 0x80, 0x32,

    /* ---- Instance 0: interfaces 0 (Comm) / 1 (Data) ---- */

    /* Interface Association Descriptor: groups interfaces 0-1 */
    0x08, 0x0B, 0x00, 0x02, 0x02, 0x02, 0x01, DEF_STRING_DESC_INTF0,

    /* Interface 0 (CDC Communications) descriptor */
    0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x01, DEF_STRING_DESC_INTF0,

    /* CDC functional descriptors: Header, Call Management, ACM, Union */
    0x05, 0x24, 0x00, 0x10, 0x01,
    0x05, 0x24, 0x01, 0x00, 0x01, /* bDataInterface = 1 */
    0x04, 0x24, 0x02, 0x02,
    0x05, 0x24, 0x06, 0x00, 0x01, /* bMasterInterface = 0, bSlaveInterface0 = 1 */

    /* Endpoint 1: interrupt IN (notifications, not used by this driver) */
    0x07, 0x05, 0x81, 0x03, (uint8_t)DEF_USBD_NOTIF_SIZE, (uint8_t)(DEF_USBD_NOTIF_SIZE >> 8), 0x01,

    /* Interface 1 (CDC Data) descriptor */
    0x09, 0x04, 0x01, 0x00, 0x02, 0x0A, 0x00, 0x00, DEF_STRING_DESC_INTF0,

    /* Endpoint 2: bulk OUT (host -> device) */
    0x07, 0x05, 0x02, 0x02, (uint8_t)DEF_USBD_DATA_SIZE, (uint8_t)(DEF_USBD_DATA_SIZE >> 8), 0x00,

    /* Endpoint 2: bulk IN (device -> host) - same endpoint number, opposite direction */
    0x07, 0x05, 0x82, 0x02, (uint8_t)DEF_USBD_DATA_SIZE, (uint8_t)(DEF_USBD_DATA_SIZE >> 8), 0x00,

    /* ---- Instance 1: interfaces 2 (Comm) / 3 (Data) ---- */

    /* Interface Association Descriptor: groups interfaces 2-3 */
    0x08, 0x0B, 0x02, 0x02, 0x02, 0x02, 0x01, DEF_STRING_DESC_INTF1,

    /* Interface 2 (CDC Communications) descriptor */
    0x09, 0x04, 0x02, 0x00, 0x01, 0x02, 0x02, 0x01, DEF_STRING_DESC_INTF1,

    /* CDC functional descriptors: Header, Call Management, ACM, Union */
    0x05, 0x24, 0x00, 0x10, 0x01,
    0x05, 0x24, 0x01, 0x00, 0x03, /* bDataInterface = 3 */
    0x04, 0x24, 0x02, 0x02,
    0x05, 0x24, 0x06, 0x02, 0x03, /* bMasterInterface = 2, bSlaveInterface0 = 3 */

    /* Endpoint 3: interrupt IN (notifications, not used by this driver) */
    0x07, 0x05, 0x83, 0x03, (uint8_t)DEF_USBD_NOTIF_SIZE, (uint8_t)(DEF_USBD_NOTIF_SIZE >> 8), 0x01,

    /* Interface 3 (CDC Data) descriptor */
    0x09, 0x04, 0x03, 0x00, 0x02, 0x0A, 0x00, 0x00, DEF_STRING_DESC_INTF1,

    /* Endpoint 5: bulk OUT (host -> device) */
    0x07, 0x05, 0x05, 0x02, (uint8_t)DEF_USBD_DATA_SIZE, (uint8_t)(DEF_USBD_DATA_SIZE >> 8), 0x00,

    /* Endpoint 5: bulk IN (device -> host) - same endpoint number, opposite direction */
    0x07, 0x05, 0x85, 0x02, (uint8_t)DEF_USBD_DATA_SIZE, (uint8_t)(DEF_USBD_DATA_SIZE >> 8), 0x00,
};

_Static_assert(sizeof(MyCfgDescr) ==
                   USB_CDC_CFG_DESC_HEAD_LEN + USB_CDC_NUM_INSTANCES * USB_CDC_CFG_DESC_INST_LEN,
               "MyCfgDescr is not HEAD_LEN + NUM_INSTANCES * INST_LEN bytes - "
               "USB_CDC_Desc_SetInstances() patches wTotalLength from those two constants");

void USB_CDC_Desc_SetInstances(uint8_t instances)
{
    uint16_t total = (uint16_t)(USB_CDC_CFG_DESC_HEAD_LEN + instances * USB_CDC_CFG_DESC_INST_LEN);

    MyCfgDescr[2] = (uint8_t)total;        /* wTotalLength, low byte */
    MyCfgDescr[3] = (uint8_t)(total >> 8); /* wTotalLength, high byte */
    MyCfgDescr[4] = (uint8_t)(instances * USB_CDC_CFG_DESC_ITF_PER_INST); /* bNumInterfaces */
}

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

/* Interface string, instance 0 (index 4, used by its IAD and both
 * interfaces): "config" - the host command protocol, see PROTOCOL.md */
const uint8_t MyInterfInfo0[] = {
    0x0E, 0x03,
    'c', 0, 'o', 0, 'n', 0, 'f', 0, 'i', 0, 'g', 0,
};

/* Interface string, instance 1 (index 5, used by its IAD and both
 * interfaces): "prog" - the transparent bridge to the program connector's
 * UART */
const uint8_t MyInterfInfo1[] = {
    0x0A, 0x03,
    'p', 0, 'r', 0, 'o', 0, 'g', 0,
};

/* Serial number string: "SC" + the chip's 96-bit unique ID, as hex - filled
 * in by USB_CDC_GenerateSerialDescriptor(), not at compile time (each chip
 * has a different ID). Zero-initialized here only so bLength/bDescriptorType
 * have sane values before that runs. Shared by both CDC instances, same as
 * the manufacturer/product strings - they're one composite device, not two
 * independent ones. */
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
