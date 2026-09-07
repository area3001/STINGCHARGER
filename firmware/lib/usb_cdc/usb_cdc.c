#include "usb_cdc.h"

#include <string.h>

/* -----------------------------------------------------------------------
 * Host -> device (endpoint 2, bulk OUT): a ring of fixed USB_CDC_PACK_SIZE
 * slots. The controller's DMA writes each received packet directly into
 * USB_CDC_RxRing at USBFS_Device_Endp_Init()/USB_CDC_OnEp2Rx()'s current
 * slot - no extra copy on the way in, only on the way out via
 * USB_CDC_Read(). This mirrors WCH's own UART2_Tx_Buf/Uart.Tx_* handling in
 * the SimulateCDC example (see ./README.md), renamed for the direction
 * this driver actually moves data in.
 * -----------------------------------------------------------------------
 */
#define USB_CDC_PACK_SIZE  DEF_USBD_FS_PACK_SIZE
#define USB_CDC_RX_BUF_NUM 16
#define USB_CDC_RX_BUF_LEN (USB_CDC_RX_BUF_NUM * USB_CDC_PACK_SIZE)

static __attribute__((aligned(4))) uint8_t USB_CDC_RxRing[USB_CDC_RX_BUF_LEN];

static struct
{
    uint16_t load_num;                       /* slot the USB engine is currently landing a packet into */
    uint16_t deal_num;                       /* slot the app is currently draining */
    volatile uint16_t remain_num;            /* landed slots not yet fully drained */
    volatile uint16_t pack_len[USB_CDC_RX_BUF_NUM]; /* length landed in each slot */
    uint16_t cur_pack_len;                   /* bytes left to drain in slot deal_num */
    uint16_t cur_pack_ptr;                   /* read offset into USB_CDC_RxRing for slot deal_num */
    volatile uint8_t down_stop_flag;         /* endpoint 2 NAK'd for backpressure */
} rx;

/* -----------------------------------------------------------------------
 * Device -> host (endpoint 3, bulk IN): a plain byte circular buffer -
 * app_Write() is the only producer, USB_CDC_Poll() the only consumer, so
 * unlike the RX side there's no DMA target constraint and no need for the
 * fixed-size-slot trick.
 * -----------------------------------------------------------------------
 */
#define USB_CDC_TX_BUF_LEN 1024

static uint8_t USB_CDC_TxBuf[USB_CDC_TX_BUF_LEN];
static volatile uint16_t tx_head, tx_tail, tx_count;
static volatile uint8_t tx_zlp_pending; /* last chunk sent was a full packet - needs a trailing ZLP */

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

void USB_CDC_OnSetLineCoding(void)
{
    memcpy(line_coding, USBFS_EP0_4Buf, sizeof(line_coding));
}

uint8_t *USB_CDC_RxRingBase(void)
{
    return USB_CDC_RxRing;
}

void USB_CDC_OnBusReset(void)
{
    memset(&rx, 0, sizeof(rx));

    tx_head = 0;
    tx_tail = 0;
    tx_count = 0;
    tx_zlp_pending = 0;
}

void USB_CDC_OnEp2Rx(uint16_t len)
{
    rx.pack_len[rx.load_num] = len;
    rx.load_num++;
    if (rx.load_num >= USB_CDC_RX_BUF_NUM)
    {
        rx.load_num = 0;
    }
    USBFSD->UEP2_DMA = (uint32_t)&USB_CDC_RxRing[rx.load_num * USB_CDC_PACK_SIZE];
    rx.remain_num++;

    if (rx.remain_num >= (USB_CDC_RX_BUF_NUM - 2))
    {
        /* ring is nearly full: stop accepting OUT packets until Read() catches up */
        USBFSD->UEP2_CTRL_H = (USBFSD->UEP2_CTRL_H & ~USBFS_UEP_R_RES_MASK) | USBFS_UEP_R_RES_NAK;
        rx.down_stop_flag = 0x01;
    }
}

void USB_CDC_OnEp3TxDone(void)
{
    /* USB_CDC_Poll() checks USBFS_Endp_Busy[DEF_UEP3] itself before queuing
     * the next chunk - nothing else to do here. */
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
    static uint8_t chunk_buf[USB_CDC_PACK_SIZE];

    if (!USB_CDC_IsOpen() || USBFS_Endp_Busy[DEF_UEP3])
    {
        return;
    }

    if (tx_count > 0)
    {
        uint16_t chunk = (tx_count < USB_CDC_PACK_SIZE) ? tx_count : USB_CDC_PACK_SIZE;

        for (uint16_t i = 0; i < chunk; i++)
        {
            chunk_buf[i] = USB_CDC_TxBuf[tx_tail];
            tx_tail = (uint16_t)((tx_tail + 1) % USB_CDC_TX_BUF_LEN);
        }

        NVIC_DisableIRQ(USBFS_IRQn);
        tx_count -= chunk;
        NVIC_EnableIRQ(USBFS_IRQn);

        tx_zlp_pending = (chunk == USB_CDC_PACK_SIZE) ? 1 : 0;
        USBFS_Endp_DataUp(DEF_UEP3, chunk_buf, chunk, DEF_UEP_CPY_LOAD);
    }
    else if (tx_zlp_pending)
    {
        /* terminate a transfer that was an exact multiple of the packet size */
        tx_zlp_pending = 0;
        USBFS_Endp_DataUp(DEF_UEP3, chunk_buf, 0, DEF_UEP_CPY_LOAD);
    }
}

uint16_t USB_CDC_Read(uint8_t *buf, uint16_t len)
{
    uint16_t n = 0;

    while (n < len)
    {
        if (rx.cur_pack_len == 0)
        {
            if (rx.remain_num == 0)
            {
                break;
            }
            rx.cur_pack_len = rx.pack_len[rx.deal_num];
            rx.cur_pack_ptr = (uint16_t)(rx.deal_num * USB_CDC_PACK_SIZE);

            if (rx.cur_pack_len == 0)
            {
                /* zero-length OUT packet: retire the empty slot and keep looking */
                rx.deal_num++;
                if (rx.deal_num >= USB_CDC_RX_BUF_NUM)
                {
                    rx.deal_num = 0;
                }
                NVIC_DisableIRQ(USBFS_IRQn);
                rx.remain_num--;
                NVIC_EnableIRQ(USBFS_IRQn);
                continue;
            }
        }

        uint16_t chunk = (uint16_t)(len - n);
        if (chunk > rx.cur_pack_len)
        {
            chunk = rx.cur_pack_len;
        }
        memcpy(&buf[n], &USB_CDC_RxRing[rx.cur_pack_ptr], chunk);
        n = (uint16_t)(n + chunk);
        rx.cur_pack_ptr = (uint16_t)(rx.cur_pack_ptr + chunk);
        rx.cur_pack_len = (uint16_t)(rx.cur_pack_len - chunk);

        if (rx.cur_pack_len == 0)
        {
            rx.deal_num++;
            if (rx.deal_num >= USB_CDC_RX_BUF_NUM)
            {
                rx.deal_num = 0;
            }
            NVIC_DisableIRQ(USBFS_IRQn);
            rx.remain_num--;
            NVIC_EnableIRQ(USBFS_IRQn);
        }
    }

    if (rx.down_stop_flag && rx.remain_num < 2)
    {
        USBFSD->UEP2_CTRL_H = (USBFSD->UEP2_CTRL_H & ~USBFS_UEP_R_RES_MASK) | USBFS_UEP_R_RES_ACK;
        rx.down_stop_flag = 0;
    }

    return n;
}

uint16_t USB_CDC_Available(void)
{
    uint16_t total = rx.cur_pack_len;
    uint16_t start = (rx.cur_pack_len > 0) ? 1 : 0;

    for (uint16_t i = start; i < rx.remain_num; i++)
    {
        uint16_t idx = (uint16_t)(rx.deal_num + i);
        if (idx >= USB_CDC_RX_BUF_NUM)
        {
            idx = (uint16_t)(idx - USB_CDC_RX_BUF_NUM);
        }
        total = (uint16_t)(total + rx.pack_len[idx]);
    }

    return total;
}
