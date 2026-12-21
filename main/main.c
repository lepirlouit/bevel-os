// Bevel OS: boot and the GUI task.
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_heap_caps.h"
#include "esp_ipc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "os.h"
#include "vga.h"
#include "comp.h"
#include "input.h"
#include "wm.h"
#include "apps.h"
#include "fsutil.h"
#include "net.h"

static const char *TAG = "os";

void badge_input_start(void);
void badge_input_status(void);
#include "badge_hw.h"
#include "soc/spi_reg.h"
void settings_load(void);
void app_loader_start(void);

static void run_perf(void *arg) { perf_run(arg); }

// State dump for scripted tests: every window, its flags and focused control.
static void dump_windows(void *arg)
{
    window_t *a = wm_active();
    serial_printf("active: %s | shell focus: %d | menu: %d\n", a ? a->title : "(none)", shell_has_focus(), menu_is_open());
    for (window_t *w = wm_top(); w; w = w->prev) {
        widget_t *f = w->focus;
        serial_printf("win \"%s\" %d,%d %dx%d flags %04x focus %s \"%s\"\n", w->title, w->r.x, w->r.y, w->r.w, w->r.h,
                      w->flags, f ? f->cls->name : "-", f && f->text ? f->text : "");
    }
}

// "launch <name> [argument]", e.g. "launch Viewer /disk/Pictures/a.png"
static void launch_cmd(void *arg)
{
    // names may contain spaces ("USB Drive"): the whole line first, then name + argument
    for (int i = 0; i < os_app_count; i++)
        if (!strcmp(os_apps[i].name, (char *)arg)) { os_apps[i].launch(NULL); return; }
    char *sp = strchr((char *)arg, ' ');
    if (sp) *sp++ = 0;
    app_launch_name(arg, sp);
}

static void hwgui_test(void *arg)
{
    const char *what = arg;
    hw_imu_t m; hw_battery_t b;
    if (!strcmp(what, "imu")) hw_imu_read(&m);
    else if (!strcmp(what, "bat")) hw_battery_read(&b);
    else if (!strcmp(what, "led")) { static int k; hw_led_set(k++ % HW_LEDS, 255, 0, 255); hw_led_show(); }
    else if (!strcmp(what, "status")) hw_status_led(!hw_status_led_get());
}

static void run_app(void *p)
{
    char *name = p, *bar = strchr(name, '|');
    if (bar) *bar++ = 0;
    app_launch_name(name, bar ? bar : "");
}

bool os_serial_command(const char *cmd, char *arg)
{
    if (!strcmp(cmd, "perf")) { ev_call_sync(run_perf, arg); ev_call_sync(NULL, NULL); return true; }
    if (!strcmp(cmd, "wins")) { ev_call_sync(dump_windows, NULL); return true; }
    if (!strcmp(cmd, "cat")) {
        int n = 0;
        char *t = fs_read_all(arg, &n);
        if (!t) { serial_printf("(no such file)\n"); return true; }
        serial_printf("@@FILE %d\n", n);
        for (int i = 0; i < n; i += 200) serial_printf("%.200s", t + i);
        serial_printf("\n");
        free(t);
        return true;
    }
    if (!strcmp(cmd, "write")) {
        // write <path> <text>: repeats the text to 64 KB, for power-cut tests
        char *sp = strchr(arg, ' ');
        if (!sp) return false;
        *sp++ = 0;
        FILE *f = fopen(arg, "wb");
        if (!f) { serial_printf("failed\n"); return true; }
        int n = strlen(sp);
        for (int i = 0; i < 65536; i += n) fwrite(sp, 1, n, f);
        fclose(f);
        serial_printf("written\n");
        return true;
    }
    if (!strcmp(cmd, "vstat")) {
        // display timing only: touches no heap, so it cannot disturb what it measures
        vga_stats_t v;
        vga_get_stats(&v, true);
        extern volatile int lcd_stage; extern volatile int64_t lcd_stage_since;
        serial_printf("lcd: updates %u chunks %u convert_max %u us | stage %d for %d ms\n", (unsigned)v.frames, (unsigned)v.fills,
                      (unsigned)v.isr_max_us, lcd_stage, (int)((esp_timer_get_time() - lcd_stage_since) / 1000));
        serial_printf("spi2: cmd %08x (usr %d) dma_int_raw %08x\n", (unsigned)REG_READ(SPI_CMD_REG(2)),
                      (int)((REG_READ(SPI_CMD_REG(2)) & SPI_USR) != 0), (unsigned)REG_READ(SPI_DMA_INT_RAW_REG(2)));
        return true;
    }
    if (!strcmp(cmd, "wifi")) {
        // wifi <ssid>|<password>: connect and save, like the Network window (the password is not echoed)
        char *bar = strrchr(arg, '|');
        if (!bar) return false;
        *bar = 0;
        net_start();
        net_connect(arg, bar + 1, true);
        serial_printf("connecting to \"%s\"\n", arg);
        return true;
    }
    if (!strcmp(cmd, "scan")) {
        static net_ap_t aps[24];
        net_start();
        int n = net_scan(aps, 24);
        for (int i = 0; i < n; i++) serial_printf("ap \"%s\" rssi %d %s\n", aps[i].ssid, aps[i].rssi, aps[i].secure ? "secure" : "open");
        serial_printf("%d networks\n", n < 0 ? 0 : n);
        return true;
    }
    if (!strcmp(cmd, "net")) {
        net_status_t st;
        net_status(&st);
        serial_printf("net: state %d ssid \"%s\" ip %s rssi %d\n", st.state, st.ssid, st.ip, st.rssi);
        return true;
    }
    if (!strcmp(cmd, "run")) {
        // run <app name>[|<argument>]: open a built-in app, like the Bevel menu
        static char buf[600];
        strlcpy(buf, arg, sizeof(buf));
        ev_call(run_app, buf);
        vTaskDelay(pdMS_TO_TICKS(300));
        ev_call_sync(NULL, NULL);
        return true;
    }
    if (!strcmp(cmd, "browse")) { ev_call((void (*)(void *))app_browser, strdup(arg)); vTaskDelay(pdMS_TO_TICKS(300)); ev_call_sync(NULL, NULL); return true; }
    if (!strcmp(cmd, "badge")) { badge_input_status(); return true; }
    if (!strcmp(cmd, "hw")) { hw_status_print(); return true; }
    if (!strcmp(cmd, "kbdlog")) { extern void badge_kbd_log(int on); badge_kbd_log(atoi(arg)); return true; }
    if (!strcmp(cmd, "commled")) {   // commled R G B (0-255): the Communicator's LANA LED
        extern void badge_comm_led(uint8_t r, uint8_t g, uint8_t b);
        int r = 0, g = 0, b = 0;
        sscanf(arg, "%d %d %d", &r, &g, &b);
        badge_comm_led(r, g, b);
        serial_printf("commled %d %d %d\n", r, g, b);
        return true;
    }
    if (!strcmp(cmd, "aux")) { extern void badge_aux_set(int on); badge_aux_set(atoi(arg)); return true; }
    if (!strcmp(cmd, "i2c")) { extern void badge_i2c_diag(void); badge_i2c_diag(); return true; }
    if (!strcmp(cmd, "joytrace")) { extern void badge_joy_trace(int n); badge_joy_trace(atoi(arg)); return true; }
    // hardware tests in the GUI task (as the Badge window does them): imu, bat, led, status
    if (!strcmp(cmd, "hwgui")) { ev_call_sync(hwgui_test, arg); return true; }
    if (!strcmp(cmd, "exists")) { serial_printf("%s\n", fs_is_dir(arg) ? "dir" : fs_exists(arg) ? "file" : "none"); return true; }
    if (!strcmp(cmd, "rm")) { serial_printf("%s\n", fs_delete(arg) ? "deleted" : "failed"); return true; }
    if (!strcmp(cmd, "launch")) { ev_call(launch_cmd, arg); vTaskDelay(pdMS_TO_TICKS(150)); ev_call_sync(NULL, NULL); return true; }
    return false;
}

static void gui_task(void *unused)
{
    ESP_ERROR_CHECK(vga_init());
    storage_init();
    settings_load();
    wm_init();
    app_loader_start();
    net_boot();
    vga_cursor_show(true);
    wm_pump(0);
    ESP_LOGI(TAG, "desktop up at %u ms", (unsigned)os_uptime_ms());
    wm_run();
}

void app_main(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    ESP_LOGI(TAG, OS_NAME " " OS_VERSION ": ESP32-S3 rev v%d.%d, %d cores, PSRAM %u KB, free internal %u KB",
             chip.revision / 100, chip.revision % 100, chip.cores, (unsigned)(esp_psram_get_size() >> 10),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >> 10));
    input_init();
    serial_start();
    xTaskCreatePinnedToCore(gui_task, "gui", 8192, NULL, 5, NULL, GUI_CORE);
    badge_input_start();
    hw_init();   // after badge_input_start: shares its I2C bus
}
