// USB Drive: lend the badge's drive to a computer as a USB stick, to copy programs (.elf) and
// files onto it without flashing.
//
// Normally the USB-C port is the chip's USB-Serial-JTAG (console, serial tool, flashing). For a
// session the drive is unmounted, the port is switched to the USB OTG controller with TinyUSB as a
// mass-storage device (the drive's wear-levelled flash partition, sector by sector), and the
// computer owns the FAT. A FAT cannot safely be written by two sides at once, so the badge does
// not touch the drive meanwhile; "Done" restarts the badge, which brings back the serial port and
// mounts the drive with the new files.
#include <string.h>
#include "apps.h"
#include "os.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_partition.h"
#include "wear_levelling.h"
#include "tinyusb.h"
#include "tusb_msc_storage.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "usbdrive";
bool settings_save(void);

static void done_btn(widget_t *w, int code) { wm_end_modal(w->win, ID_OK); }

static void restart_now(void)
{
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
}

void app_usbdrive(const char *arg)
{
    if (msgbox(NULL, "USB Drive",
               "Lend the drive to a computer as a USB stick? Programs and windows lose the drive until "
               "you press Done, which restarts the badge.",
               MB_ASK, MB_YESNO) != ID_YES) return;

    settings_save();
    storage_unmount();                       // the card and the drive, from Bevel OS's side

    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "storage");
    wl_handle_t wl = WL_INVALID_HANDLE;
    if (!p || wl_mount(p, &wl) != ESP_OK) {
        msgbox(NULL, "USB Drive", "The drive could not be opened. The badge restarts.", MB_ERROR, MB_OK);
        restart_now();
    }
    const tinyusb_msc_spiflash_config_t msc = {.wl_handle = wl};
    esp_err_t err = tinyusb_msc_storage_init_spiflash(&msc);
    if (err == ESP_OK) {
        // descriptors from Kconfig (sdkconfig.defaults); this switches the port from serial to USB OTG
        const tinyusb_config_t cfg = {0};
        err = tinyusb_driver_install(&cfg);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB mass storage: %s", esp_err_to_name(err));
        msgbox(NULL, "USB Drive", "The USB drive could not be started. The badge restarts.", MB_ERROR, MB_OK);
        restart_now();
    }

    window_t *d = wm_create("USB Drive", 270, 124, WIN_DIALOG | WIN_NO_CLOSE);
    d->icon = &icon16_drive;
    ui_icon(d, 10, 10, &icon32_drive);
    ui_label(d, 52, 8, 210, 80,
             "The drive is now a USB stick on the computer. Copy programs (.elf) into Apps.\n\n"
             "Eject it on the computer first, then press Done: the badge restarts.");
    widget_t *b = ui_button(d, 190, 96, 72, 22, "Done", done_btn);
    d->def_btn = b; d->focus = b;
    wm_run_modal(d);
    restart_now();
}
