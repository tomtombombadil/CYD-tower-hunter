/* The Cheap Yellow Display boards this port knows. CMake passes one CYD_BOARD_*
 * flag (see firmware/cyd-boards.json); only this file and cyd_hw.h test them.
 * Pins and panel settings are the ones confirmed in CYD-GoldBoxGameEngine. */
#pragma once

#define PIN_BOOT 0
#define PANEL_TURNED 0          /* 1: the panel is mounted upside down */

#if defined(CYD_BOARD_28_ILI9341) || defined(CYD_BOARD_28_ST7789) || defined(CYD_BOARD_32_ST7789) || \
    defined(CYD_BOARD_35_40_ST7796)
/* ---- Original ESP32: display on HSPI, reset tied to EN, resistive touch ---- */
#define PIN_LCD_SCLK 14
#define PIN_LCD_MOSI 13
#define PIN_LCD_CS 15
#define PIN_LCD_DC 2
#define LCD_HZ (40 * 1000 * 1000)
#define PIN_TP_CS 33
#define PIN_TP_IRQ 36
#define PIN_SPEAKER 26
/* 2.8": red LED (low = on). ESP32-32E: amplifier enable (low = on). Both off. */
#define PIN_LED_OR_AMP 4

#if defined(CYD_BOARD_28_ILI9341) || defined(CYD_BOARD_28_ST7789)
/* ESP32-2432S028: touch has pins of its own, read in software. */
#ifdef CYD_BOARD_28_ILI9341
#define PANEL_ILI9341
#else
#define PANEL_ST7789
#endif
#define TOUCH_XPT2046_SOFT
#define PIN_TP_SCLK 25
#define PIN_TP_MOSI 32
#define PIN_TP_MISO 39
#define PIN_LCD_MISO -1
#define PIN_LCD_BL 21
#define PANEL_INVERT 0
#define PANEL_BGR 1
#else
/* ESP32-32E: touch shares the display's bus. */
#define TOUCH_XPT2046_SHARED
#define PIN_LCD_MISO 12
#define PIN_LCD_BL 27
#ifdef CYD_BOARD_32_ST7789
#define PANEL_ST7789P3          /* IPS */
#define PANEL_INVERT 1
#define PANEL_BGR 0
#else
#define PANEL_ST7796
#define PANEL_INVERT 0
#define PANEL_BGR 1
#endif
#endif

#elif defined(CYD_BOARD_40_ST7796_S3)
/* ---- 4.0" ESP32-S3 (FNK0104, ST7796 model) ---- */
#define PANEL_ST7796
#define PIN_LCD_SCLK 12
#define PIN_LCD_MOSI 11
#define PIN_LCD_MISO -1
#define PIN_LCD_CS 10
#define PIN_LCD_DC 46
#define LCD_HZ (80 * 1000 * 1000)
#define PIN_LCD_BL 45
#define PANEL_INVERT 1
#define PANEL_BGR 1
#define TOUCH_FT6336
#define PIN_TP_SDA 16
#define PIN_TP_SCL 15
#define PIN_TP_RST 18
#define PIN_LED_OR_AMP 1        /* amplifier enable, low = on */
#define PIN_SPEAKER -1

#elif defined(CYD_BOARD_50_RGB_S3)
/* ---- 5.0" 800x480 ESP32-S3 (FNK0115Q, Hosyond): pins in cyd_lcd.c ---- */
#define PANEL_RGB
#undef PANEL_TURNED
#define PANEL_TURNED 1          /* the USB port the right way */
#define PIN_LCD_BL 2
#define TOUCH_GT911
#define PIN_TP_SDA 19           /* the S3's USB pins: serial is on UART0 */
#define PIN_TP_SCL 20
#define PIN_TP_RST 38
#define PIN_TP_IRQ 18
#define PIN_LED_OR_AMP -1
#define PIN_SPEAKER -1

#else
#error "No CYD_BOARD_* flag. Build with -DCYD_BOARD=<build> from cyd-boards.json"
#endif
