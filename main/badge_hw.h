// Fri3d Camp 2024 badge peripherals other than the display and the inputs (see badge_hw.c).
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define HW_LEDS 5

void hw_init(void);
void hw_status_print(void);                 // "hw" serial command

// RGB LEDs: set the colours, then show them
void hw_led_set(int i, uint8_t r, uint8_t g, uint8_t b);
void hw_led_get(int i, uint8_t *r, uint8_t *g, uint8_t *b);
void hw_led_brightness(int percent);
int  hw_led_get_brightness(void);
void hw_led_show(void);

void hw_status_led(bool on);
bool hw_status_led_get(void);

void hw_beep(int freq_hz, int ms);          // returns at once

typedef struct { int acc_mg[3]; int gyro_dps[3]; int temp_c10; } hw_imu_t;
bool hw_imu_read(hw_imu_t *out);

typedef struct { int raw, mv, percent; bool usb; } hw_battery_t;
bool hw_battery_read(hw_battery_t *out);

uint32_t hw_ir_edges(void);
