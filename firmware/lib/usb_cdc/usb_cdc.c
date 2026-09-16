#include "usb_cdc.h"

#include <string.h>

#define USB_CDC_PACK_SIZE DEF_USBD_ENDP2_SIZE /* 64 */

/* Endpoint 2's hardware buffer: bulk OUT (host -> device) at [0..63], bulk
 * IN (device -> host) at [64..127] - one physical endpoint number, both
 * directions, per the "1 1 0" buffer mode documented next to
 * USBFS_UEP2_RX_EN/TX_EN in ch32x035_usb.h. Adapted from jobitjoseph's
 * CH32X035_USBSerial (wch_usbcdc_EP2_buffer) - see ./README.md. */
static __attribute__((aligned(4))) uint8_t USB_CDC_Ep2Buffer[2 * USB_CDC_PACK_SIZE];

uint8_t *USB_CDC_Ep2Buf(void)
{
    return USB_CDC_Ep2Buffer;
}

/* -----------------------------------------------------------------------
 * Host -> device (endpoint 2 OUT): each received packet is copied out of
 * the fixed 64-byte hardware buffer above into this larger software ring
 * as soon as it lands (USB_CDC_OnEp2Out()), so USB_CDC_Read() just drains
 * a plain circular buffer - no per-packet bookkeeping needed on the way
 * out, unlike this driver's earlier revision (see ./README.md).
 * -----------------------------------------------------------------------
 */
#define USB_CDC_RX_BUF_LEN 1024

static uint8_t USB_CDC_RxBuf[USB_CDC_RX_BUF_LEN];
static volatile uint16_t rx_head, rx_tail, rx_count;

/* -----------------------------------------------------------------------
 * Device -> host (endpoint 2 IN): a plain byte circular buffer -
 * USB_CDC_Write() is the only producer, USB_CDC_Poll() the only consumer.
 * -----------------------------------------------------------------------
 */
#define USB_CDC_TX_BUF_LEN 1024

static uint8_t USB_CDC_TxBuf[USB_CDC_TX_BUF_LEN];
static volatile uint16_t tx_head, tx_tail, tx_count;
static volatile uint8_t tx_busy;         /* endpoint 2 IN transfer in flight */
static volatile uint8_t tx_zlp_pending;  /* last chunk sent was a full packet - needs a trailing ZLP */

static uint8_t line_coding[7] = {
    0x00, 0xC2, 0x01, 0x00, /* 115200 baud, little-endian - cosmetic only, nothing to reconfigure */
    0x00,                   /* 1 stop bit */
    0x00,                   /* no parity */
    0x08,                   /* 8 data bits */
};

uint8_t *USB_CDC_LineCoding(void)
{
    return line_coding;
}

void USB_CDC_OnBusReset(void)
{
    rx_head = rx_tail = rx_count = 0;
    tx_head = tx_tail = tx_count = 0;
    tx_busy = 0;
    tx_zlp_pending = 0;
}

uint8_t USB_CDC_ClassControl(void)
{
    switch (USBFS_SetupReqCode)
    {
        case CDC_GET_LINE_CODING:
            USBFS_EP0_CopyDescr(line_coding, sizeof(line_coding));
            return sizeof(line_coding);

        case CDC_SET_LINE_CODING:
        case CDC_SET_LINE_CTLSTE:
        case CDC_SEND_BREAK:
            return 0;

        default:
            return 0xFF;
    }
}

void USB_CDC_OnEp0Out(void)
{
    if (USBFS_SetupReqCode == CDC_SET_LINE_CODING)
    {
        uint8_t len = (uint8_t)USBFSD->RX_LEN;
        if (len > sizeof(line_coding))
        {
            len = sizeof(line_coding);
        }
        memcpy(line_coding, USBFS_EP0_Buf, len);
    }
    USBFSD->UEP0_CTRL_H = USBFS_UEP_T_TOG | USBFS_UEP_T_RES_ACK | USBFS_UEP_R_RES_ACK;
}

void USB_CDC_OnEp2In(void)
{
    tx_busy = 0;
    USBFSD->UEP2_CTRL_H = (USBFSD->UEP2_CTRL_H & ~USBFS_UEP_T_RES_MASK) | USBFS_UEP_T_RES_NAK;
}

void USB_CDC_OnEp2Out(void)
{
    uint16_t len = (uint16_t)USBFSD->RX_LEN;

    USBFSD->UEP2_CTRL_H = (USBFSD->UEP2_CTRL_H & ~USBFS_UEP_R_RES_MASK) | USBFS_UEP_R_RES_NAK;

    /* Room for this packet is guaranteed by the "only ACK if there's space
     * for one more max-size packet" check the last time we re-armed - see
     * below. */
    for (uint16_t i = 0; i < len; i++)
    {
        USB_CDC_RxBuf[rx_head] = USB_CDC_Ep2Buffer[i];
        rx_head = (uint16_t)((rx_head + 1) % USB_CDC_RX_BUF_LEN);
    }
    rx_count = (uint16_t)(rx_count + len);

    if ((uint16_t)(rx_count + USB_CDC_PACK_SIZE) <= USB_CDC_RX_BUF_LEN)
    {
        USBFSD->UEP2_CTRL_H = (USBFSD->UEP2_CTRL_H & ~USBFS_UEP_R_RES_MASK) | USBFS_UEP_R_RES_ACK;
    }
    /* else leave NAK'd - USB_CDC_Read() re-arms once there's room again */
}

void USB_CDC_Init(void)
{
    USB_CDC_OnBusReset();

    USBFS_RCC_Init();
    USBFS_Device_Init(ENABLE, PWR_VDD_SupplyVoltage());
}

uint8_t USB_CDC_IsOpen(void)
{
    return USBFS_DevConfig != 0;
}

uint16_t USB_CDC_Write(const uint8_t *buf, uint16_t len)
{
    uint16_t n = 0;

    NVIC_DisableIRQ(USBFS_IRQn);
    while (n < len && tx_count < USB_CDC_TX_BUF_LEN)
    {
        USB_CDC_TxBuf[tx_head] = buf[n++];
        tx_head = (uint16_t)((tx_head + 1) % USB_CDC_TX_BUF_LEN);
        tx_count++;
    }
    NVIC_EnableIRQ(USBFS_IRQn);

    return n;
}

void USB_CDC_Poll(void)
{
    if (!USB_CDC_IsOpen() || tx_busy)
    {
        return;
    }

    if (tx_count > 0)
    {
        uint16_t chunk = (tx_count < USB_CDC_PACK_SIZE) ? tx_count : USB_CDC_PACK_SIZE;
        uint8_t *dst = &USB_CDC_Ep2Buffer[USB_CDC_PACK_SIZE]; /* IN half */

        for (uint16_t i = 0; i < chunk; i++)
        {
            dst[i] = USB_CDC_TxBuf[tx_tail];
            tx_tail = (uint16_t)((tx_tail + 1) % USB_CDC_TX_BUF_LEN);
        }

        NVIC_DisableIRQ(USBFS_IRQn);
        tx_count -= chunk;
        NVIC_EnableIRQ(USBFS_IRQn);

        tx_zlp_pending = (chunk == USB_CDC_PACK_SIZE) ? 1 : 0;
        tx_busy = 1;
        USBFSD->UEP2_TX_LEN = chunk;
        USBFSD->UEP2_CTRL_H = (USBFSD->UEP2_CTRL_H & ~USBFS_UEP_T_RES_MASK) | USBFS_UEP_T_RES_ACK;
    }
    else if (tx_zlp_pending)
    {
        /* terminate a transfer that was an exact multiple of the packet size */
        tx_zlp_pending = 0;
        tx_busy = 1;
        USBFSD->UEP2_TX_LEN = 0;
        USBFSD->UEP2_CTRL_H = (USBFSD->UEP2_CTRL_H & ~USBFS_UEP_T_RES_MASK) | USBFS_UEP_T_RES_ACK;
    }
}

uint16_t USB_CDC_Read(uint8_t *buf, uint16_t len)
{
    uint16_t n = 0;

    while (n < len && rx_count > 0)
    {
        buf[n++] = USB_CDC_RxBuf[rx_tail];
        rx_tail = (uint16_t)((rx_tail + 1) % USB_CDC_RX_BUF_LEN);
        NVIC_DisableIRQ(USBFS_IRQn);
        rx_count--;
        NVIC_EnableIRQ(USBFS_IRQn);
    }

    /* release endpoint 2 OUT backpressure once there's room again */
    if ((USBFSD->UEP2_CTRL_H & USBFS_UEP_R_RES_MASK) == USBFS_UEP_R_RES_NAK &&
        (uint16_t)(rx_count + USB_CDC_PACK_SIZE) <= USB_CDC_RX_BUF_LEN)
    {
        USBFSD->UEP2_CTRL_H = (USBFSD->UEP2_CTRL_H & ~USBFS_UEP_R_RES_MASK) | USBFS_UEP_R_RES_ACK;
    }

    return n;
}

uint16_t USB_CDC_Available(void)
{
    return rx_count;
}
