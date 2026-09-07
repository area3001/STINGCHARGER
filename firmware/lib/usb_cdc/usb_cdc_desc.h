#ifndef __USB_CDC_DESC_H
#define __USB_CDC_DESC_H

#include <ch32x035.h>

#ifdef __cplusplus
extern "C" {
#endif

/* USB device info. These are WCH's own generic demo VID/PID (also used by
 * their SimulateCDC example this driver is based on) - fine to prototype
 * with, but get your own PID before shipping this as a real product. */
#define DEF_USB_VID 0x1A86
#define DEF_USB_PID 0xFE0C
#define DEF_IC_PRG_VER 0x01 /* bcdDevice */

/* Endpoint sizes (full-speed) */
#define DEF_USBD_UEP0_SIZE 64
#define DEF_USBD_FS_PACK_SIZE 64
#define DEF_USBD_ENDP1_SIZE DEF_USBD_FS_PACK_SIZE /* interrupt IN (notifications, unused) */
#define DEF_USBD_ENDP2_SIZE DEF_USBD_FS_PACK_SIZE /* bulk OUT (host -> device) */
#define DEF_USBD_ENDP3_SIZE DEF_USBD_FS_PACK_SIZE /* bulk IN  (device -> host) */

#define DEF_USBD_DEVICE_DESC_LEN ((uint8_t)MyDevDescr[0])
#define DEF_USBD_CONFIG_DESC_LEN ((uint16_t)MyCfgDescr[2] + (uint16_t)(MyCfgDescr[3] << 8))
#define DEF_USBD_LANG_DESC_LEN   ((uint16_t)MyLangDescr[0])
#define DEF_USBD_MANU_DESC_LEN   ((uint16_t)MyManuInfo[0])
#define DEF_USBD_PROD_DESC_LEN   ((uint16_t)MyProdInfo[0])
#define DEF_USBD_SN_DESC_LEN     ((uint16_t)MySerNumInfo[0])

extern const uint8_t MyDevDescr[];
extern const uint8_t MyCfgDescr[];
extern const uint8_t MyLangDescr[];
extern const uint8_t MyManuInfo[];
extern const uint8_t MyProdInfo[];
extern const uint8_t MySerNumInfo[];

#ifdef __cplusplus
}
#endif

#endif /* __USB_CDC_DESC_H */
