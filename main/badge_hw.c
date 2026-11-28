// The rest of the Fri3d Camp 2024 badge's hardware: the five RGB LEDs (WS2812 on GPIO12, driven
// by the RMT peripheral), the status LED (GPIO21), the buzzer (GPIO46, LEDC PWM), the WSEN-ISDS
// accelerometer and gyroscope (I2C 0x6B, shared bus with the Communicator), the battery monitor
// (GPIO13, ADC2 channel 2, through a 1:2 divider) and the IR receiver (GPIO11, edges counted).
// Used by the Badge program (app_badge.c) and the "hw" serial command.
#include <string.h>
#include "badge_hw.h"
#include "board.h"
#include "os.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/i2c_master.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "led_strip.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "hw";

i2c_master_bus_handle_t badge_i2c_bus(void);   // badge_input.c

// ---------------------------------------------------------------- RGB LEDs

static led_strip_handle_t s_strip;
static uint8_t s_led[HW_LEDS][3];
static int s_brightness = 40;   // percent; the LEDs are very bright at full power

static void leds_init(void)
{
    led_strip_config_t cfg = {
        .strip_gpio_num = PIN_WS2812,
        .max_leds = HW_LEDS,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
    };
    // 5 LEDs x 24 bits = 120 symbols. With the default 48-symbol block the RMT driver refills the
    // block from an interrupt mid-frame; a late refill cuts the frame and the following LEDs show
    // wrong colours. Four blocks (192 symbols) hold the whole frame.
    led_strip_rmt_config_t rmt = {.clk_src = RMT_CLK_SRC_DEFAULT, .resolution_hz = 10 * 1000 * 1000,
                                  .mem_block_symbols = 192};
    if (led_strip_new_rmt_device(&cfg, &rmt, &s_strip) != ESP_OK) { s_strip = NULL; ESP_LOGW(TAG, "no LED strip"); return; }
    led_strip_clear(s_strip);
}

void hw_led_set(int i, uint8_t r, uint8_t g, uint8_t b)
{
    if (i < 0 || i >= HW_LEDS) return;
    s_led[i][0] = r; s_led[i][1] = g; s_led[i][2] = b;
}

void hw_led_get(int i, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (i < 0 || i >= HW_LEDS) { *r = *g = *b = 0; return; }
    *r = s_led[i][0]; *g = s_led[i][1]; *b = s_led[i][2];
}

void hw_led_brightness(int percent) { s_brightness = percent < 0 ? 0 : percent > 100 ? 100 : percent; }
int hw_led_get_brightness(void) { return s_brightness; }

void hw_led_show(void)
{
    if (!s_strip) return;
    for (int i = 0; i < HW_LEDS; i++)
        led_strip_set_pixel(s_strip, i, s_led[i][0] * s_brightness / 100, s_led[i][1] * s_brightness / 100,
                            s_led[i][2] * s_brightness / 100);
    led_strip_refresh(s_strip);
}

// ---------------------------------------------------------------- status LED

static bool s_status;
void hw_status_led(bool on) { s_status = on; gpio_set_level(PIN_LED_STATUS, on); }
bool hw_status_led_get(void) { return s_status; }

// ---------------------------------------------------------------- buzzer

static esp_timer_handle_t s_beep_timer;

static void beep_off(void *arg)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static void buzzer_init(void)
{
    ledc_timer_config_t t = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
                             .timer_num = LEDC_TIMER_0, .freq_hz = 2000, .clk_cfg = LEDC_AUTO_CLK};
    ledc_timer_config(&t);
    ledc_channel_config_t c = {.gpio_num = PIN_BUZZER, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
                               .timer_sel = LEDC_TIMER_0, .duty = 0};
    ledc_channel_config(&c);
    esp_timer_create_args_t a = {.callback = beep_off, .name = "beep"};
    esp_timer_create(&a, &s_beep_timer);
}

void hw_beep(int freq_hz, int ms)
{
    if (freq_hz < 50 || ms <= 0) { beep_off(NULL); return; }
    ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_0, freq_hz);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 512);   // 50 %: loudest square wave
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    esp_timer_stop(s_beep_timer);
    esp_timer_start_once(s_beep_timer, (uint64_t)ms * 1000);
}

// ---------------------------------------------------------------- IMU (WSEN-ISDS)

#define ISDS_ADDR      0x6B
#define ISDS_WHO_AM_I  0x0F     // reads 0x6A
#define ISDS_CTRL1     0x10     // accelerometer: ODR and full scale
#define ISDS_CTRL2     0x11     // gyroscope: ODR and full scale
#define ISDS_CTRL3     0x12     // BDU, auto-increment
#define ISDS_OUT_TEMP  0x20     // temperature, then gyro X/Y/Z, then accel X/Y/Z, all 16-bit LE

static i2c_master_dev_handle_t s_imu;
static bool s_imu_ok;

static bool imu_write(uint8_t reg, uint8_t v)
{
    uint8_t b[2] = {reg, v};
    return i2c_master_transmit(s_imu, b, 2, 50) == ESP_OK;
}

static void imu_init(void)
{
    i2c_master_bus_handle_t bus = badge_i2c_bus();
    if (!bus) return;
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = ISDS_ADDR, .scl_speed_hz = 400000};
    if (i2c_master_bus_add_device(bus, &dc, &s_imu) != ESP_OK) return;
    uint8_t reg = ISDS_WHO_AM_I, id = 0;
    if (i2c_master_transmit_receive(s_imu, &reg, 1, &id, 1, 50) != ESP_OK) { ESP_LOGW(TAG, "no IMU at 0x%02x", ISDS_ADDR); return; }
    // 52 Hz, +-2 g (0.061 mg/LSB); 52 Hz, 250 dps (8.75 mdps/LSB); block data update + auto-increment
    s_imu_ok = imu_write(ISDS_CTRL3, 0x44) && imu_write(ISDS_CTRL1, 0x30) && imu_write(ISDS_CTRL2, 0x30);
    ESP_LOGI(TAG, "IMU id 0x%02x %s", id, s_imu_ok ? "ready" : "failed");
}

bool hw_imu_read(hw_imu_t *o)
{
    if (!s_imu_ok) return false;
    uint8_t reg = ISDS_OUT_TEMP, b[14];
    if (i2c_master_transmit_receive(s_imu, &reg, 1, b, sizeof(b), 50) != ESP_OK) return false;
    int16_t v[7];
    for (int i = 0; i < 7; i++) v[i] = (int16_t)(b[2 * i] | b[2 * i + 1] << 8);
    o->temp_c10 = 250 + v[0] * 10 / 256;
    for (int i = 0; i < 3; i++) {
        o->gyro_dps[i] = v[1 + i] * 875 / 100000;           // 8.75 mdps per LSB
        o->acc_mg[i] = v[4 + i] * 61 / 1000;                // 0.061 mg per LSB
    }
    return true;
}

// ---------------------------------------------------------------- battery

static adc_oneshot_unit_handle_t s_adc2;
static adc_cali_handle_t s_cali;

static void battery_init(void)
{
    adc_oneshot_unit_init_cfg_t u = {.unit_id = ADC_UNIT_2};
    if (adc_oneshot_new_unit(&u, &s_adc2) != ESP_OK) { s_adc2 = NULL; return; }
    adc_oneshot_chan_cfg_t c = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    adc_oneshot_config_channel(s_adc2, ADC_CHANNEL_2, &c);   // GPIO13
    adc_cali_curve_fitting_config_t cc = {.unit_id = ADC_UNIT_2, .chan = ADC_CHANNEL_2, .atten = ADC_ATTEN_DB_12,
                                          .bitwidth = ADC_BITWIDTH_12};
    if (adc_cali_create_scheme_curve_fitting(&cc, &s_cali) != ESP_OK) s_cali = NULL;
}

bool hw_battery_read(hw_battery_t *o)
{
    if (!s_adc2) return false;
    int raw = 0, best = 0;
    // the badge's own firmware keeps the highest of five readings (noise only lowers it)
    for (int i = 0; i < 5; i++) {
        if (adc_oneshot_read(s_adc2, ADC_CHANNEL_2, &raw) != ESP_OK) return false;   // ADC2 busy (Wi-Fi)
        if (raw > best) best = raw;
    }
    int mv = 0;
    if (s_cali) adc_cali_raw_to_voltage(s_cali, best, &mv); else mv = best * 3100 / 4095;
    o->raw = best;
    o->mv = mv * 2;                                          // 1:2 divider on the board
    // 3.15 V empty .. 4.15 V full (as retro-go's fri3d-2024 target)
    int pct = (o->mv - 3150) / 10;
    o->percent = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    o->usb = o->mv > 4250 || o->mv < 2500;                   // charging or no battery fitted
    return true;
}

// ---------------------------------------------------------------- IR receiver

static volatile uint32_t s_ir_edges;
static void IRAM_ATTR ir_isr(void *arg) { s_ir_edges++; }
uint32_t hw_ir_edges(void) { return s_ir_edges; }

static void ir_init(void)
{
    gpio_config_t c = {.pin_bit_mask = 1ULL << PIN_IR_RX, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE,
                       .intr_type = GPIO_INTR_ANYEDGE};
    gpio_config(&c);
    gpio_install_isr_service(0);   // may already be installed: fine
    gpio_isr_handler_add(PIN_IR_RX, ir_isr, NULL);
}

// ---------------------------------------------------------------- init

void hw_init(void)
{
    gpio_config_t c = {.pin_bit_mask = 1ULL << PIN_LED_STATUS, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&c);
    hw_status_led(false);
    leds_init();
    buzzer_init();
    imu_init();
    battery_init();
    ir_init();
}

void hw_status_print(void)
{
    hw_imu_t m;
    hw_battery_t b;
    if (hw_imu_read(&m))
        serial_printf("imu: acc %d %d %d mg, gyro %d %d %d dps, %d.%d C\n", m.acc_mg[0], m.acc_mg[1], m.acc_mg[2],
                      m.gyro_dps[0], m.gyro_dps[1], m.gyro_dps[2], m.temp_c10 / 10, m.temp_c10 % 10);
    else serial_printf("imu: not found\n");
    if (hw_battery_read(&b)) serial_printf("battery: raw %d, %d mV, %d%%\n", b.raw, b.mv, b.percent);
    else serial_printf("battery: ADC2 busy\n");
    serial_printf("ir: %u edges | leds: %s | status led: %d\n", (unsigned)hw_ir_edges(), s_strip ? "ok" : "none", s_status);
}
