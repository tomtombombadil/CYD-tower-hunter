/* The Cheap Yellow Display boards this port knows. CMake passes one CYD_BOARD_*
 * flag (see firmware/cyd-boards.json); nothing else tests those flags.
 *
 * All of them are an original ESP32 with the display on HSPI (SCLK 14, MOSI 13,
 * CS 15, DC 2, reset tied to EN), an XPT2046 resistive touch chip (CS 33,
 * IRQ 36) and the BOOT button on GPIO 0. They differ in panel, backlight pin,
 * and whether the touch chip shares the display's SPI bus. */
#pragma once

#define PIN_LCD_SCLK 14
#define PIN_LCD_MOSI 13
#define PIN_LCD_MISO 12
#define PIN_LCD_CS 15
#define PIN_LCD_DC 2
#define PIN_TP_CS 33
#define PIN_TP_IRQ 36
#define PIN_BOOT 0
#define PIN_SPEAKER 26
/* 2.8": red LED (low = on). ESP32-32E: amplifier enable (low = on). Both off. */
#define PIN_LED_OR_AMP 4

#if defined(CYD_BOARD_28_ILI9341)
#define PANEL_ILI9341
#elif defined(CYD_BOARD_28_ST7789)
#define PANEL_ST7789
#elif defined(CYD_BOARD_32_ST7789)
#define PANEL_ST7789P3
#elif defined(CYD_BOARD_35_40_ST7796)
#define PANEL_ST7796
#else
#error "No CYD_BOARD_* flag. Build with -DCYD_BOARD=<build> from cyd-boards.json"
#endif

#if defined(PANEL_ILI9341) || defined(PANEL_ST7789)
/* ESP32-2432S028: touch has pins of its own, read in software. */
#define TP_SOFT_SPI 1
#define PIN_TP_SCLK 25
#define PIN_TP_MOSI 32
#define PIN_TP_MISO 39
#define PIN_LCD_BL 21
#define PANEL_INVERT 0
#define PANEL_BGR 1
#elif defined(PANEL_ST7789P3)
/* 3.2" ESP32-32E (IPS): touch shares the display's bus. */
#define TP_SOFT_SPI 0
#define PIN_LCD_BL 27
#define PANEL_INVERT 1
#define PANEL_BGR 0
#else
/* 3.5" and 4.0" ESP32-32E */
#define TP_SOFT_SPI 0
#define PIN_LCD_BL 27
#define PANEL_INVERT 0
#define PANEL_BGR 1
#endif
