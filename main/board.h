// Fri3d Camp 2024 badge: pin map and fixed hardware facts.
//
// Sources: github.com/Fri3dCamp/badge_2024 (docs/esphome), badge_2024_micropython
// (fri3d/badge/hardware/badge_2024/*.py), badge_2024_arduino (Fri3dBadge_pins.h) and the
// retro-go fri3d-2024 target. The badge is an ESP32-S3-WROOM-1 N16R8 (16 MB flash, 8 MB octal
// PSRAM); its USB-C port is the chip's own USB (USB-Serial-JTAG on GPIO19/20).
#pragma once

#define BOARD_NAME "Fri3d Camp 2024 badge"

// ---- display: 296x240 ST7789-compatible TFT on SPI2, landscape (swap_xy), BGR, no inversion
#define LCD_W 296
#define LCD_H 240
#define LCD_SPI_HOST SPI2_HOST
#define PIN_SPI_MOSI 6
#define PIN_SPI_MISO 8
#define PIN_SPI_SCLK 7
#define PIN_LCD_CS   5
#define PIN_LCD_DC   4
#define PIN_LCD_RST  48
// The badge's own firmwares use 20 MHz (LVGL), 40 MHz (retro-go) and 80 MHz (Arduino/ESPHome).
// 40 MHz is the safe middle: a full screen takes 28 ms.
#define LCD_PCLK_HZ  (40 * 1000 * 1000)

// ---- SD card slot (same SPI bus as the display); not used by the OS yet
#define PIN_SD_CS    14

// ---- inputs
// Joystick: two potentiometers. GPIO1 = ADC1 channel 0 (X, high = right),
// GPIO3 = ADC1 channel 2 (Y, high = up).
#define PIN_JOY_X 1
#define PIN_JOY_Y 3
// Buttons, active low. START is GPIO0 (the boot strap) and has an external pull-up.
#define PIN_BTN_A     39
#define PIN_BTN_B     40
#define PIN_BTN_X     38
#define PIN_BTN_Y     41
#define PIN_BTN_MENU  45
#define PIN_BTN_START 0

// ---- I2C (accelerometer, Communicator add-on keyboard at 0x38)
#define PIN_I2C_SDA 9
#define PIN_I2C_SCL 18
#define COMMUNICATOR_ADDR 0x38

// ---- other parts, unused by the OS for now
#define PIN_LED_STATUS 21
#define PIN_WS2812     12   // 5 RGB LEDs
#define PIN_BUZZER     46
#define PIN_IR_RX      11
#define PIN_BATTERY    13
#define PIN_AUX_PWR    42
