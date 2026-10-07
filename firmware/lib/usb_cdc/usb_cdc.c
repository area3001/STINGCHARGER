#include "usb_cdc.h"

#include <string.h>

/* Declared (not included) for the same reason usbfs_device.c declares
 * Delay_Us(): so this library doesn't need the consuming project's debug.h on
 * its include path. Used only by USB_CDC_SetActiveInstances(). */
extern void Delay_Ms(uint32_t n);

#define USB_CDC_PACK_SIZE DEF_USBD_DATA_SIZE /* 64 */

/* Physical endpoint layout for each CDC instance - see usb_cdc.h's doc
 * comment on usb_cdc_port_cfg_t. Instance 0 keeps the endpoint numbers the
 * single-instance version of this driver used (EP1/EP2); instance 1 uses
 * EP3/EP5, leaving EP6/EP7 free for a possible third instance later. */
const usb_cdc_port_cfg_t usb_cdc_port_cfg[USB_CDC_NUM_INSTANCES] = {
    {.notif_ep = 1, .data_ep = 2, .comm_itf = 0},
    {.notif_ep = 3, .data_ep = 5, .comm_itf = 2},
};

/* Dummy buffer every instance's (unused) notification endpoint shares as
 * its DMA target - see usb_cdc.h's doc comment. */
__attribute__((aligned(4))) uint8_t USBFS_Notif_Buf[DEF_USBD_NOTIF_SIZE];

/* Each instance's data endpoint's hardware buffer: bulk OUT (host ->
 * device) at [0..63], bulk IN (device -> host) at [64..127] - one physical
 * endpoint number, both directions, per the "1 1 0" buffer mode documented
 * next to USBFS_UEPn_RX_EN/TX_EN in ch32x035_usb.h. Adapted from
 * jobitjoseph's CH32X035_USBSerial (wch_usbcdc_EP2_buffer) - see
 * ./README.md. */
static __attribute__((aligned(4))) uint8_t usb_cdc_ep_buf[USB_CDC_NUM_INSTANCES][2 * USB_CDC_PACK_SIZE];

uint8_t *USB_CDC_PortBuf(uint8_t instance)
{
    return usb_cdc_ep_buf[instance];
}

/* -----------------------------------------------------------------------
 * Per-instance state.
 *
 * Host -> device (data endpoint OUT): each received packet is copied out
 * of the fixed 64-byte hardware buffer above into this larger software
 * ring as soon as it lands (USB_CDC_OnDataOut()), so USB_CDC_Read() just
 * drains a plain circular buffer - no per-packet bookkeeping needed on the
 * way out, unlike this driver's earlier revision (see ./README.md).
 *
 * Device -> host (data endpoint IN): a plain byte circular buffer -
 * USB_CDC_Write() is the only producer, USB_CDC_Poll() the only consumer.
 * -----------------------------------------------------------------------
 */
#define USB_CDC_RX_BUF_LEN 1024
#define USB_CDC_TX_BUF_LEN 1024

typedef struct
{
    uint8_t rx_buf[USB_CDC_RX_BUF_LEN];
    volatile uint16_t rx_head, rx_tail, rx_count;

    uint8_t tx_buf[USB_CDC_TX_BUF_LEN];
    volatile uint16_t tx_head, tx_tail, tx_count;
    volatile uint8_t tx_busy;        /* this instance's data-endpoint IN transfer in flight */
    volatile uint8_t tx_zlp_pending; /* last chunk sent was a full packet - needs a trailing ZLP */

    uint8_t line_coding[7];
    /* Last SET_CONTROL_LINE_STATE wValue from the host (bit 0 = DTR, bit 1 =
     * RTS), and every value ever seen OR'd together. The sticky one exists
     * because a host that asserts DTR on open and clears it on close leaves no
     * trace in the current value - see USB_CDC_LineStateSeen(). */
    uint16_t line_state;
    uint16_t line_state_seen;
    /* Set when DTR goes 0 -> 1, i.e. a host just opened this port; cleared by
     * USB_CDC_TakeDtrRise(). */
    uint8_t dtr_rose;
} usb_cdc_port_t;

static usb_cdc_port_t usb_cdc_ports[USB_CDC_NUM_INSTANCES] = {
    {.line_coding = {0x00, 0xC2, 0x01, 0x00, 0x00, 0x00, 0x08}}, /* 115200 8N1 - cosmetic only, nothing to reconfigure */
    {.line_coding = {0x00, 0xC2, 0x01, 0x00, 0x00, 0x00, 0x08}},
};

/* Which instance a SET_LINE_CODING SETUP targeted, for the subsequent EP0
 * OUT data-stage completion (USB_CDC_OnEp0Out()). */
static uint8_t line_coding_target = USB_CDC_NUM_INSTANCES;

/* How many instances are currently on the bus - see
 * USB_CDC_SetActiveInstances(). Everything that walks the instances, here and
 * in usbfs_device.c, stops at this rather than at USB_CDC_NUM_INSTANCES, so
 * an inactive instance's endpoints are never enabled and writes to it are
 * silently dropped instead of queueing bytes no host will ever collect. */
static uint8_t usb_cdc_active = USB_CDC_DEFAULT_INSTANCES;

uint8_t USB_CDC_ActiveInstances(void)
{
    return usb_cdc_active;
}

uint16_t USB_CDC_LineState(uint8_t instance)
{
    return (instance < USB_CDC_NUM_INSTANCES) ? usb_cdc_ports[instance].line_state : 0;
}

uint16_t USB_CDC_LineStateSeen(uint8_t instance)
{
    return (instance < USB_CDC_NUM_INSTANCES) ? usb_cdc_ports[instance].line_state_seen : 0;
}

uint8_t USB_CDC_TakeDtrRise(uint8_t instance)
{
    uint8_t rose;

    if (instance >= USB_CDC_NUM_INSTANCES)
    {
        return 0;
    }

    NVIC_DisableIRQ(USBFS_IRQn);
    rose = usb_cdc_ports[instance].dtr_rose;
    usb_cdc_ports[instance].dtr_rose = 0;
    NVIC_EnableIRQ(USBFS_IRQn);

    return rose;
}

void USB_CDC_OnBusReset(void)
{
    for (uint8_t i = 0; i < USB_CDC_NUM_INSTANCES; i++)
    {
        usb_cdc_port_t *port = &usb_cdc_ports[i];

        port->rx_head = port->rx_tail = port->rx_count = 0;
        port->tx_head = port->tx_tail = port->tx_count = 0;
        port->tx_busy = 0;
        port->tx_zlp_pending = 0;

        /* The host has not told us anything about the control lines yet, so
         * DTR is deasserted by definition until it does.
         *
         * This is not housekeeping - it is what makes USB_CDC_TakeDtrRise()
         * work across a re-enumeration. A host that is holding DTR when the
         * device leaves the bus (which is every host, when the device
         * re-enumerates itself - see USB_CDC_SetActiveInstances()) never gets
         * to deassert it, so without this the stale 1 would swallow the edge
         * from the host's next open and no port would ever announce itself
         * again. line_state_seen is deliberately NOT cleared: it accumulates
         * across resets by design, because its whole purpose is to answer
         * "has this host ever raised DTR" after the fact. */
        port->line_state = 0;
        port->dtr_rose = 0;
    }
}

/* Instance whose Communications interface number is itf, or
 * USB_CDC_NUM_INSTANCES if none matches. */
static uint8_t Usb_Cdc_Port_For_Comm_Itf(uint8_t itf)
{
    for (uint8_t i = 0; i < USB_CDC_NUM_INSTANCES; i++)
    {
        if (usb_cdc_port_cfg[i].comm_itf == itf)
        {
            return i;
        }
    }
    return USB_CDC_NUM_INSTANCES;
}

uint8_t USB_CDC_ClassControl(void)
{
    /* CDC class requests address a specific instance's Communications
     * interface via wIndex. */
    uint8_t instance = Usb_Cdc_Port_For_Comm_Itf((uint8_t)USBFS_SetupReqIndex);

    if (instance >= usb_cdc_active)
    {
        return 0xFF;
    }

    switch (USBFS_SetupReqCode)
    {
        case CDC_GET_LINE_CODING:
            USBFS_EP0_CopyDescr(usb_cdc_ports[instance].line_coding, sizeof(usb_cdc_ports[instance].line_coding));
            return sizeof(usb_cdc_ports[instance].line_coding);

        case CDC_SET_LINE_CODING:
            line_coding_target = instance;
            return 0;

        case CDC_SET_LINE_CTLSTE:
            if ((USBFS_SetupReqValue & 0x0001) && !(usb_cdc_ports[instance].line_state & 0x0001))
            {
                usb_cdc_ports[instance].dtr_rose = 1;
            }
            usb_cdc_ports[instance].line_state = USBFS_SetupReqValue;
            usb_cdc_ports[instance].line_state_seen |= USBFS_SetupReqValue;
            return 0;

        case CDC_SEND_BREAK:
            return 0;

        default:
            return 0xFF;
    }
}

void USB_CDC_OnEp0Out(void)
{
    if (USBFS_SetupReqCode == CDC_SET_LINE_CODING && line_coding_target < USB_CDC_NUM_INSTANCES)
    {
        uint8_t *dst = usb_cdc_ports[line_coding_target].line_coding;
        uint8_t len = (uint8_t)USBFSD->RX_LEN;
        if (len > sizeof(usb_cdc_ports[line_coding_target].line_coding))
        {
            len = sizeof(usb_cdc_ports[line_coding_target].line_coding);
        }
        memcpy(dst, USBFS_EP0_Buf, len);
    }
    USBFSD->UEP0_CTRL_H = USBFS_UEP_T_TOG | USBFS_UEP_T_RES_ACK | USBFS_UEP_R_RES_ACK;
}

void USB_CDC_OnDataIn(uint8_t instance)
{
    uint8_t ep = usb_cdc_port_cfg[instance].data_ep;

    usb_cdc_ports[instance].tx_busy = 0;
    USBFS_Ep_Set_Ctrl_H(ep, (USBFS_Ep_Get_Ctrl_H(ep) & ~USBFS_UEP_T_RES_MASK) | USBFS_UEP_T_RES_NAK);
}

void USB_CDC_OnDataOut(uint8_t instance)
{
    usb_cdc_port_t *port = &usb_cdc_ports[instance];
    uint8_t ep = usb_cdc_port_cfg[instance].data_ep;
    uint8_t *ep_buf = USB_CDC_PortBuf(instance);
    uint16_t len = (uint16_t)USBFSD->RX_LEN;

    USBFS_Ep_Set_Ctrl_H(ep, (USBFS_Ep_Get_Ctrl_H(ep) & ~USBFS_UEP_R_RES_MASK) | USBFS_UEP_R_RES_NAK);

    /* Room for this packet is guaranteed by the "only ACK if there's space
     * for one more max-size packet" check the last time we re-armed - see
     * below. */
    for (uint16_t i = 0; i < len; i++)
    {
        port->rx_buf[port->rx_head] = ep_buf[i];
        port->rx_head = (uint16_t)((port->rx_head + 1) % USB_CDC_RX_BUF_LEN);
    }
    port->rx_count = (uint16_t)(port->rx_count + len);

    if ((uint16_t)(port->rx_count + USB_CDC_PACK_SIZE) <= USB_CDC_RX_BUF_LEN)
    {
        USBFS_Ep_Set_Ctrl_H(ep, (USBFS_Ep_Get_Ctrl_H(ep) & ~USBFS_UEP_R_RES_MASK) | USBFS_UEP_R_RES_ACK);
    }
    /* else leave NAK'd - USB_CDC_Read() re-arms once there's room again */
}

void USB_CDC_Init(void)
{
    USB_CDC_OnBusReset();

    /* Before the pull-up below lets the host start reading descriptors. */
    USB_CDC_Desc_SetInstances(usb_cdc_active);

    USBFS_RCC_Init();
    USBFS_Device_Init(ENABLE, PWR_VDD_SupplyVoltage());
}

void USB_CDC_SetActiveInstances(uint8_t instances)
{
    if (instances < 1)
    {
        instances = 1;
    }
    if (instances > USB_CDC_NUM_INSTANCES)
    {
        instances = USB_CDC_NUM_INSTANCES;
    }
    if (instances == usb_cdc_active)
    {
        return;
    }

    /* Off the bus: drops the pull-up and clears USBFS_DevConfig, so nothing
     * here or in the caller mistakes the gap for a configured host. */
    USBFS_Device_Init(DISABLE, PWR_VDD_SupplyVoltage());

    usb_cdc_active = instances;
    USB_CDC_Desc_SetInstances(instances);
    USB_CDC_OnBusReset(); /* drop whatever was mid-flight on the old connection */

    Delay_Ms(USB_CDC_REATTACH_MS);

    USBFS_Device_Init(ENABLE, PWR_VDD_SupplyVoltage());
}

uint8_t USB_CDC_IsOpen(uint8_t instance)
{
    (void)instance; /* device-level, not per-instance - see the doc comment in usb_cdc.h */
    return USBFS_DevConfig != 0;
}

uint8_t USB_CDC_HostActive(void)
{
    return (USBFS_DevConfig != 0 && !(USBFSD->MIS_ST & USBFS_UMS_SUSPEND)) ? 1 : 0;
}

uint16_t USB_CDC_Write(uint8_t instance, const uint8_t *buf, uint16_t len)
{
    usb_cdc_port_t *port = &usb_cdc_ports[instance];
    uint16_t n = 0;

    if (instance >= usb_cdc_active)
    {
        return 0; /* no such port on the bus right now - drop, don't queue */
    }

    NVIC_DisableIRQ(USBFS_IRQn);
    while (n < len && port->tx_count < USB_CDC_TX_BUF_LEN)
    {
        port->tx_buf[port->tx_head] = buf[n++];
        port->tx_head = (uint16_t)((port->tx_head + 1) % USB_CDC_TX_BUF_LEN);
        port->tx_count++;
    }
    NVIC_EnableIRQ(USBFS_IRQn);

    return n;
}

static void Usb_Cdc_Port_Poll(uint8_t instance)
{
    usb_cdc_port_t *port = &usb_cdc_ports[instance];
    uint8_t ep = usb_cdc_port_cfg[instance].data_ep;

    if (port->tx_busy)
    {
        return;
    }

    if (port->tx_count > 0)
    {
        uint16_t chunk = (port->tx_count < USB_CDC_PACK_SIZE) ? port->tx_count : USB_CDC_PACK_SIZE;
        uint8_t *dst = &USB_CDC_PortBuf(instance)[USB_CDC_PACK_SIZE]; /* IN half */

        for (uint16_t i = 0; i < chunk; i++)
        {
            dst[i] = port->tx_buf[port->tx_tail];
            port->tx_tail = (uint16_t)((port->tx_tail + 1) % USB_CDC_TX_BUF_LEN);
        }

        NVIC_DisableIRQ(USBFS_IRQn);
        port->tx_count -= chunk;
        NVIC_EnableIRQ(USBFS_IRQn);

        port->tx_zlp_pending = (chunk == USB_CDC_PACK_SIZE) ? 1 : 0;
        port->tx_busy = 1;
        USBFS_Ep_Set_Tx_Len(ep, chunk);
        USBFS_Ep_Set_Ctrl_H(ep, (USBFS_Ep_Get_Ctrl_H(ep) & ~USBFS_UEP_T_RES_MASK) | USBFS_UEP_T_RES_ACK);
    }
    else if (port->tx_zlp_pending)
    {
        /* terminate a transfer that was an exact multiple of the packet size */
        port->tx_zlp_pending = 0;
        port->tx_busy = 1;
        USBFS_Ep_Set_Tx_Len(ep, 0);
        USBFS_Ep_Set_Ctrl_H(ep, (USBFS_Ep_Get_Ctrl_H(ep) & ~USBFS_UEP_T_RES_MASK) | USBFS_UEP_T_RES_ACK);
    }
}

void USB_CDC_Poll(void)
{
    if (!USB_CDC_IsOpen(0))
    {
        return;
    }

    for (uint8_t i = 0; i < usb_cdc_active; i++)
    {
        Usb_Cdc_Port_Poll(i);
    }
}

uint16_t USB_CDC_Read(uint8_t instance, uint8_t *buf, uint16_t len)
{
    usb_cdc_port_t *port = &usb_cdc_ports[instance];
    uint8_t ep = usb_cdc_port_cfg[instance].data_ep;
    uint16_t n = 0;

    if (instance >= usb_cdc_active)
    {
        return 0;
    }

    while (n < len && port->rx_count > 0)
    {
        buf[n++] = port->rx_buf[port->rx_tail];
        port->rx_tail = (uint16_t)((port->rx_tail + 1) % USB_CDC_RX_BUF_LEN);
        NVIC_DisableIRQ(USBFS_IRQn);
        port->rx_count--;
        NVIC_EnableIRQ(USBFS_IRQn);
    }

    /* release this instance's data-endpoint OUT backpressure once there's room again */
    if ((USBFS_Ep_Get_Ctrl_H(ep) & USBFS_UEP_R_RES_MASK) == USBFS_UEP_R_RES_NAK &&
        (uint16_t)(port->rx_count + USB_CDC_PACK_SIZE) <= USB_CDC_RX_BUF_LEN)
    {
        USBFS_Ep_Set_Ctrl_H(ep, (USBFS_Ep_Get_Ctrl_H(ep) & ~USBFS_UEP_R_RES_MASK) | USBFS_UEP_R_RES_ACK);
    }

    return n;
}

uint16_t USB_CDC_Available(uint8_t instance)
{
    return (instance < usb_cdc_active) ? usb_cdc_ports[instance].rx_count : 0;
}
