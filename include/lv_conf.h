#ifndef LV_CONF_H
#define LV_CONF_H
// LVGL 9.6 configuration for platy-aprs. Unlisted options take LVGL defaults.

#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_RGB565

#define LV_USE_STDLIB_MALLOC  LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING  LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB

#define LV_USE_OS LV_OS_NONE
#define LV_DEF_REFR_PERIOD 20

#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF 0

#define LV_USE_ASSERT_NULL 1
#define LV_USE_ASSERT_MALLOC 1

#define LV_FONT_MONTSERRAT_10 1
#define LV_FONT_MONTSERRAT_12 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_18 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_22 1
#define LV_FONT_MONTSERRAT_24 1
// 800x480 landscape panels (CrowPanel 5.0, Tanmatsu) share one large layout.
#if defined(DEVICE_CROWPANEL_50) || defined(DEVICE_TANMATSU)
#define PLATY_BIG_PANEL 1
#endif
#ifdef PLATY_BIG_PANEL   // big panel: +4 px fonts and a tall status bar
#define LV_FONT_MONTSERRAT_26 1
#define LV_FONT_MONTSERRAT_28 1
#endif
#define LV_FONT_DEFAULT &lv_font_montserrat_14

#define LV_USE_THEME_DEFAULT 1
#define LV_THEME_DEFAULT_DARK 1

#define LV_USE_QRCODE 1
#define LV_USE_LODEPNG 1
#ifdef PLATY_SERIAL_KEYS
#define LV_USE_SNAPSHOT 1
#endif   // map tiles (decoded by map_view.cpp)

#endif  // LV_CONF_H
