/* LVGL 9.2.2 configuration for the Internet Archive app: only what differs from LVGL's
 * defaults (lv_conf_template.h / lv_conf_internal.h); everything else keeps its default. */
#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_MEM_SIZE (256 * 1024U)     /* LVGL's own heap: the Archive lists are long */
#define LV_DEF_REFR_PERIOD 16         /* ms between refreshes (default 33) */

#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_28 1

#endif /* LV_CONF_H */
