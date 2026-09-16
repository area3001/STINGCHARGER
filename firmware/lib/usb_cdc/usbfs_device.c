#include "usbfs_device.h"

#include "usb_cdc.h"

/* Declared (not included) so this library doesn't depend on the consuming
 * project's debug.h being on its include path - only needs this one
 * function, which every project using this SDK's Delay_Init() provides. */
extern void Delay_Us(uint32_t n);

/* Setup Request */
volatile uint8_t USBFS_SetupReqCode;
volatile uint8_t USBFS_SetupReqType;
volatile uint16_t USBFS_SetupReqValue;
volatile uint16_t USBFS_SetupReqIndex;
volatile uint16_t USBFS_SetupReqLen;

/* USB Device Status */
volatile uint8_t USBFS_DevConfig;
volatile uint8_t USBFS_DevAddr;

/* Descriptor currently being served out over endpoint 0, for GET_DESCRIPTOR
 * transfers longer than one EP0 packet. */
static const uint8_t *USBFS_pDescr;

__attribute__((aligned(4))) uint8_t USBFS_EP0_Buf[DEF_USBD_UEP0_SIZE];
__attribute__((aligned(4))) uint8_t USBFS_EP1_Buf[DEF_USBD_ENDP1_SIZE];

void USBFS_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

void USBFS_RCC_Init(void)
{
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_AFIO, ENABLE);
    RCC_AHBPeriphClockCmd(RCC_AHBPeriph_USBFS, ENABLE);
}

void USBFS_EP0_CopyDescr(const uint8_t *src, uint8_t len)
{
    memcpy(USBFS_EP0_Buf, src, len);
}

static void USBFS_Device_Endp_Init(void)
{
    USBFSD->UEP0_DMA = (uint32_t)USBFS_EP0_Buf;
    USBFSD->UEP1_DMA = (uint32_t)USBFS_EP1_Buf;
    USBFSD->UEP2_DMA = (uint32_t)USB_CDC_Ep2Buf();

    /* EP1: interrupt IN only. EP2: bulk both ways, one 128-byte buffer
     * (OUT half at +0, IN half at +64 - see the UEP2_3_MOD comment in
     * ch32x035_usb.h and USB_CDC_Ep2Buf()'s doc comment). */
    USBFSD->UEP4_1_MOD = USBFS_UEP1_TX_EN;
    USBFSD->UEP2_3_MOD = USBFS_UEP2_RX_EN | USBFS_UEP2_TX_EN;

    USBFSD->UEP0_CTRL_H = USBFS_UEP_R_RES_ACK | USBFS_UEP_T_RES_NAK;
    USBFSD->UEP0_TX_LEN = 0;

    /* Hardware auto-toggles DATA0/1 for endpoints 1/2/3 - no manual ^= TOG
     * needed in the ISR for EP1/EP2, unlike EP0's control transfers. */
    USBFSD->UEP1_CTRL_H = USBFS_UEP_T_AUTO_TOG | USBFS_UEP_T_RES_NAK;
    USBFSD->UEP2_CTRL_H = USBFS_UEP_T_AUTO_TOG | USBFS_UEP_R_RES_ACK | USBFS_UEP_T_RES_NAK;
    USBFSD->UEP1_TX_LEN = 0;
    USBFSD->UEP2_TX_LEN = 0;

    USB_CDC_OnBusReset();
}

static void GPIO_USB_Init(void)
{
    GPIO_InitTypeDef GPIO_InitStructure = {0};

    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOC, ENABLE);
    GPIO_InitStructure.GPIO_Pin = GPIO_Pin_16;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(GPIOC, &GPIO_InitStructure);

    GPIO_InitStructure.GPIO_Pin = GPIO_Pin_17;
    GPIO_InitStructure.GPIO_Mode = GPIO_Mode_IPU;
    GPIO_Init(GPIOC, &GPIO_InitStructure);
}

void USBFS_Device_Init(FunctionalState sta, PWR_VDD VDD_Voltage)
{
    if (sta)
    {
        GPIO_USB_Init();
        if (VDD_Voltage == PWR_VDD_5V)
        {
            AFIO->CTLR = (AFIO->CTLR & ~(UDP_PUE_MASK | UDM_PUE_MASK | USB_PHY_V33)) | UDP_PUE_10K | USB_IOEN;
        }
        else
        {
            AFIO->CTLR = (AFIO->CTLR & ~(UDP_PUE_MASK | UDM_PUE_MASK)) | USB_PHY_V33 | UDP_PUE_1K5 | USB_IOEN;
        }
        Delay_Us(10);

        /* Serial number must exist before the pull-up below lets the host
         * start enumerating and asking for it. */
        USB_CDC_GenerateSerialDescriptor();

        USBFSD->BASE_CTRL = 0x00;
        USBFS_Device_Endp_Init();
        USBFSD->DEV_ADDR = 0x00;
        USBFSD->INT_FG = 0xff;
        USBFSD->UDEV_CTRL = USBFS_UD_PD_DIS | USBFS_UD_PORT_EN;
        USBFSD->BASE_CTRL = USBFS_UC_DEV_PU_EN | USBFS_UC_INT_BUSY | USBFS_UC_DMA_EN;
        USBFSD->INT_EN = USBFS_UIE_SUSPEND | USBFS_UIE_BUS_RST | USBFS_UIE_TRANSFER;
        NVIC_EnableIRQ(USBFS_IRQn);
    }
    else
    {
        AFIO->CTLR = AFIO->CTLR & ~(UDP_PUE_MASK | UDM_PUE_MASK | USB_IOEN);
        USBFSD->BASE_CTRL = USBFS_UC_RESET_SIE | USBFS_UC_CLR_ALL;
        Delay_Us(10);
        USBFSD->BASE_CTRL = 0x00;
        NVIC_DisableIRQ(USBFS_IRQn);
    }
}

static void USBFS_EP0_Setup(void)
{
    uint8_t len = 0;
    uint8_t errflag = 0;

    USBFS_SetupReqLen = pUSBFS_SetupReqPak->wLength;
    USBFS_SetupReqCode = pUSBFS_SetupReqPak->bRequest;
    USBFS_SetupReqType = pUSBFS_SetupReqPak->bRequestType;
    USBFS_SetupReqValue = pUSBFS_SetupReqPak->wValue;
    USBFS_SetupReqIndex = pUSBFS_SetupReqPak->wIndex;

    if ((USBFS_SetupReqType & USB_REQ_TYP_MASK) == USB_REQ_TYP_STANDARD)
    {
        switch (USBFS_SetupReqCode)
        {
            case USB_GET_DESCRIPTOR:
                switch ((uint8_t)(USBFS_SetupReqValue >> 8))
                {
                    case USB_DESCR_TYP_DEVICE:
                        USBFS_pDescr = MyDevDescr;
                        len = DEF_USBD_DEVICE_DESC_LEN;
                        break;

                    case USB_DESCR_TYP_CONFIG:
                        USBFS_pDescr = MyCfgDescr;
                        len = (uint8_t)DEF_USBD_CONFIG_DESC_LEN;
                        break;

                    case USB_DESCR_TYP_STRING:
                        switch ((uint8_t)(USBFS_SetupReqValue & 0xFF))
                        {
                            case DEF_STRING_DESC_LANG:
                                USBFS_pDescr = MyLangDescr;
                                len = (uint8_t)DEF_USBD_LANG_DESC_LEN;
                                break;

                            case DEF_STRING_DESC_MANU:
                                USBFS_pDescr = MyManuInfo;
                                len = (uint8_t)DEF_USBD_MANU_DESC_LEN;
                                break;

                            case DEF_STRING_DESC_PROD:
                                USBFS_pDescr = MyProdInfo;
                                len = (uint8_t)DEF_USBD_PROD_DESC_LEN;
                                break;

                            case DEF_STRING_DESC_SERN:
                                USBFS_pDescr = MySerNumInfo;
                                len = (uint8_t)DEF_USBD_SN_DESC_LEN;
                                break;

                            case DEF_STRING_DESC_INTF:
                                USBFS_pDescr = MyInterfInfo;
                                len = (uint8_t)DEF_USBD_INTF_DESC_LEN;
                                break;

                            default:
                                errflag = 0xFF;
                                break;
                        }
                        break;

                    default:
                        errflag = 0xFF;
                        break;
                }

                if (errflag != 0xFF)
                {
                    if (USBFS_SetupReqLen > len)
                    {
                        USBFS_SetupReqLen = len;
                    }
                    len = (USBFS_SetupReqLen >= DEF_USBD_UEP0_SIZE) ? DEF_USBD_UEP0_SIZE : (uint8_t)USBFS_SetupReqLen;
                    USBFS_EP0_CopyDescr(USBFS_pDescr, len);
                    USBFS_pDescr += len;
                }
                break;

            case USB_SET_ADDRESS:
                USBFS_DevAddr = (uint8_t)(USBFS_SetupReqValue & 0xFF);
                break;

            case USB_GET_CONFIGURATION:
                USBFS_EP0_Buf[0] = USBFS_DevConfig;
                if (USBFS_SetupReqLen > 1)
                {
                    USBFS_SetupReqLen = 1;
                }
                len = (uint8_t)USBFS_SetupReqLen;
                break;

            case USB_SET_CONFIGURATION:
                USBFS_DevConfig = (uint8_t)(USBFS_SetupReqValue & 0xFF);
                break;

            case USB_GET_STATUS:
                USBFS_EP0_Buf[0] = 0x00;
                USBFS_EP0_Buf[1] = 0x00;
                if (USBFS_SetupReqLen > 2)
                {
                    USBFS_SetupReqLen = 2;
                }
                len = (uint8_t)USBFS_SetupReqLen;
                break;

            default:
                /* GET/SET_INTERFACE, {GET,SET,CLEAR}_FEATURE and anything
                 * else aren't needed for a single-configuration, single
                 * altsetting CDC-ACM device - stall like everything else
                 * this engine doesn't recognize. */
                errflag = 0xFF;
                break;
        }
    }
    else if ((USBFS_SetupReqType & USB_REQ_TYP_MASK) == USB_REQ_TYP_CLASS)
    {
        len = USB_CDC_ClassControl();
        errflag = (len == 0xFF) ? 0xFF : 0;
    }
    else
    {
        errflag = 0xFF;
    }

    if (errflag == 0xFF)
    {
        USBFS_SetupReqCode = 0xFF;
        USBFSD->UEP0_CTRL_H = USBFS_UEP_T_TOG | USBFS_UEP_T_RES_STALL | USBFS_UEP_R_TOG | USBFS_UEP_R_RES_STALL;
    }
    else
    {
        USBFS_SetupReqLen -= len;
        USBFSD->UEP0_TX_LEN = len;
        USBFSD->UEP0_CTRL_H = USBFS_UEP_T_TOG | USBFS_UEP_T_RES_ACK | USBFS_UEP_R_TOG | USBFS_UEP_R_RES_ACK;
    }
}

static void USBFS_EP0_In(void)
{
    uint8_t len;

    if ((USBFS_SetupReqType & USB_REQ_TYP_MASK) == USB_REQ_TYP_CLASS)
    {
        /* class IN data stage already fully queued at SETUP time */
        return;
    }

    switch (USBFS_SetupReqCode)
    {
        case USB_GET_DESCRIPTOR:
            len = (USBFS_SetupReqLen >= DEF_USBD_UEP0_SIZE) ? DEF_USBD_UEP0_SIZE : (uint8_t)USBFS_SetupReqLen;
            USBFS_EP0_CopyDescr(USBFS_pDescr, len);
            USBFS_pDescr += len;
            USBFS_SetupReqLen -= len;
            USBFSD->UEP0_TX_LEN = len;
            USBFSD->UEP0_CTRL_H ^= USBFS_UEP_T_TOG;
            break;

        case USB_SET_ADDRESS:
            USBFSD->DEV_ADDR = (USBFSD->DEV_ADDR & USBFS_UDA_GP_BIT) | USBFS_DevAddr;
            USBFSD->UEP0_CTRL_H = USBFS_UEP_T_RES_NAK | USBFS_UEP_R_TOG | USBFS_UEP_R_RES_ACK;
            break;

        default:
            USBFSD->UEP0_CTRL_H = USBFS_UEP_T_RES_NAK | USBFS_UEP_R_TOG | USBFS_UEP_R_RES_ACK;
            break;
    }
}

static void USBFS_EP0_Out(void)
{
    if ((USBFS_SetupReqType & USB_REQ_TYP_MASK) == USB_REQ_TYP_CLASS)
    {
        USB_CDC_OnEp0Out();
        return;
    }
    USBFSD->UEP0_CTRL_H = USBFS_UEP_T_TOG | USBFS_UEP_T_RES_ACK | USBFS_UEP_R_RES_ACK;
}

void USBFS_IRQHandler(void)
{
    uint8_t intflag = USBFSD->INT_FG;
    uint8_t intst = USBFSD->INT_ST;

    if (intflag & USBFS_UIF_TRANSFER)
    {
        uint8_t endp = intst & USBFS_UIS_ENDP_MASK;

        switch (intst & USBFS_UIS_TOKEN_MASK)
        {
            case USBFS_UIS_TOKEN_SETUP:
                USBFS_EP0_Setup();
                break;

            case USBFS_UIS_TOKEN_IN:
                if (endp == DEF_UEP0)
                {
                    USBFS_EP0_In();
                }
                else if (endp == DEF_UEP2)
                {
                    USB_CDC_OnEp2In();
                }
                break;

            case USBFS_UIS_TOKEN_OUT:
                if (endp == DEF_UEP0)
                {
                    USBFS_EP0_Out();
                }
                else if (endp == DEF_UEP2)
                {
                    USB_CDC_OnEp2Out();
                }
                break;

            default:
                break;
        }
        USBFSD->INT_FG = USBFS_UIF_TRANSFER;
    }
    else if (intflag & USBFS_UIF_BUS_RST)
    {
        USBFS_DevConfig = 0;
        USBFS_DevAddr = 0;
        USBFSD->DEV_ADDR = 0;
        USBFS_Device_Endp_Init();
        USBFSD->INT_FG = USBFS_UIF_BUS_RST;
    }
    else if (intflag & USBFS_UIF_SUSPEND)
    {
        USBFSD->INT_FG = USBFS_UIF_SUSPEND;
    }
    else
    {
        USBFSD->INT_FG = intflag;
    }
}
