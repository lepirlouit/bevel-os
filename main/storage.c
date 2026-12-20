// The drive: a wear-levelled FAT filesystem in the internal flash, mounted at /disk.
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_vfs_fat.h"
#include "wear_levelling.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "esp_partition.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "driver/sdspi_host.h"
#include "sdmmc_cmd.h"
#include "board.h"
#include "vga.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "os.h"

static wl_handle_t s_wl = WL_INVALID_HANDLE;
static bool s_mounted;

static void sd_task(void *arg);
static bool s_new_firmware;   // this firmware has not written its bundled files to the drive yet

static void restore_file(const char *path, const char *data, size_t len, bool if_differs)
{
    struct stat st;
    if (stat(path, &st) == 0 && (!if_differs || ((size_t)st.st_size == len && !s_new_firmware))) return;
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(data, 1, len, f); fclose(f); }
}

// The wear-levelling layer keeps its state in the last sectors of the partition. When the partition
// table changes (the drive moved to make room for Retro-Go), those sectors hold leftovers of the old
// drive, and WL can accept a state that describes a different partition. So the drive's place and
// size are kept in NVS; when they change, the WL state areas are erased and the drive formatted.
static void check_layout(void)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "storage");
    if (!p) return;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) { nvs_flash_erase(); err = nvs_flash_init(); }
    if (err != ESP_OK) return;
    nvs_handle_t h;
    if (nvs_open("bevel", NVS_READWRITE, &h) != ESP_OK) return;
    uint32_t want = p->address ^ (p->size << 4), have = 0;
    if (nvs_get_u32(h, "disk_layout", &have) != ESP_OK || have != want) {
        ESP_LOGW("disk", "drive at 0x%x, %u KB is new here: clearing it", (unsigned)p->address, (unsigned)(p->size >> 10));
        const size_t edge = 128 * 1024;   // WL state and config at the end, FAT boot sector at the start
        esp_partition_erase_range(p, 0, edge);
        esp_partition_erase_range(p, p->size - edge, edge);
        nvs_set_u32(h, "disk_layout", want);
        nvs_commit(h);
    }
    nvs_close(h);
}

bool storage_init(void)
{
    check_layout();
    const esp_vfs_fat_mount_config_t cfg = {
        .max_files = 8,
        .format_if_mount_failed = true,
        .allocation_unit_size = 4096,
    };
    esp_err_t err = esp_vfs_fat_spiflash_mount_rw_wl(DISK_ROOT, "storage", &cfg, &s_wl);
    s_mounted = err == ESP_OK;
    struct stat sys;
    if (s_mounted && stat(DISK_ROOT "/System", &sys) != 0) {
        // Every Bevel OS drive has a System folder. Without one this is the first installation,
        // or what another firmware left there: the mount can then succeed on a FAT that is not
        // ours (found full, with no folders, so nothing could be saved). Start from an empty drive.
        ESP_LOGW("disk", "no System folder: formatting the drive");
        vga_toast("Preparing the drive...");
        err = esp_vfs_fat_spiflash_format_rw_wl(DISK_ROOT, "storage");
        if (err != ESP_OK) ESP_LOGE("disk", "format failed: %s", esp_err_to_name(err));
    }
    if (!s_mounted) ESP_LOGE("disk", "mount failed: %s", esp_err_to_name(err));
    else {
        // A blank drive (first boot, or reformatted after a power cut damaged it) gets its
        // folders and the welcome file back, so the OS always comes up usable.
        extern const char welcome_start[] asm("_binary_Welcome_txt_start");
        extern const char welcome_end[] asm("_binary_Welcome_txt_end");
        struct stat st;
        // Each firmware build stamps the drive; a different stamp means the bundled programs
        // on the drive may be older than the ones in this firmware.
        char stamp[65] = "", have[65] = "";
        esp_app_get_elf_sha256(stamp, sizeof(stamp));
        FILE *sf = fopen(DISK_ROOT "/System/firmware.id", "rb");
        if (sf) { size_t k = fread(have, 1, 64, sf); have[k] = 0; fclose(sf); }
        s_new_firmware = strcmp(stamp, have) != 0;
        // "blank" = the sample files of this firmware were never installed on this drive
        bool blank = stat(DISK_ROOT "/System/samples-1", &st) != 0;
        mkdir(DISK_ROOT "/Documents", 0777);
        if (blank) {
            restore_file(DISK_ROOT "/Documents/Welcome.txt", welcome_start, welcome_end - welcome_start, false);
        }
        mkdir(DISK_ROOT "/Pictures", 0777);
        mkdir(DISK_ROOT "/Apps", 0777);
        mkdir(DISK_ROOT "/System", 0777);
        // The bundled programs are kept in the firmware too and put back if missing or outdated.
        #define BUNDLED(sym, file) do { \
            extern const char sym##_start[] asm("_binary_" #sym "_elf_start"); \
            extern const char sym##_end[] asm("_binary_" #sym "_elf_end"); \
            restore_file(DISK_ROOT "/Apps/" file, sym##_start, sym##_end - sym##_start, true); } while (0)
        BUNDLED(Snake, "Snake.elf");
        BUNDLED(Hello, "Hello.elf");
        BUNDLED(CrashTest, "CrashTest.elf");
        BUNDLED(Doom, "Doom.elf");
        BUNDLED(Solitaire, "Solitaire.elf");
        BUNDLED(Mines, "Mines.elf");
        BUNDLED(Demo3D, "Demo3D.elf");
        BUNDLED(Pinball, "Pinball.elf");
        extern const char pic_start[] asm("_binary_Bevel_bmp_start");
        extern const char pic_end[] asm("_binary_Bevel_bmp_end");
        if (s_new_firmware) {
            sf = fopen(DISK_ROOT "/System/firmware.id", "wb");
            if (sf) { fwrite(stamp, 1, strlen(stamp), sf); fclose(sf); }
        }
        if (blank) {
            restore_file(DISK_ROOT "/Pictures/Bevel.bmp", pic_start, pic_end - pic_start, false);
            FILE *m = fopen(DISK_ROOT "/System/samples-1", "wb");
            if (m) fclose(m);
        }
    }
    if (s_mounted) {
        // Looking for a card takes up to a second when there is none: do it beside the boot.
        xTaskCreatePinnedToCore(sd_task, "sd", 4096, NULL, 2, NULL, 0);
    }
    return s_mounted;
}

static void sd_task(void *arg)
{
    storage_sd_mount();
    vTaskDelete(NULL);
}

bool storage_ok(void) { return s_mounted; }

// ---- SD card: SPI mode on the display's bus (SPI2, CS GPIO14). The bus is set up by the display
// driver (lcd.c) before this runs.
static sdmmc_card_t *s_card;

// every card command takes the shared SPI bus from the display (see lcd_bus_lock in lcd.c)
static esp_err_t sd_do_transaction(int slot, sdmmc_command_t *cmd)
{
    lcd_bus_lock();
    esp_err_t err = sdspi_host_do_transaction(slot, cmd);
    lcd_bus_unlock();
    return err;
}

bool storage_sd_mount(void)
{
    if (s_card) return true;
    if (!s_mounted) return false;          // the mount point lives inside the drive's path space
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = LCD_SPI_HOST;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    host.do_transaction = sd_do_transaction;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = PIN_SD_CS;
    slot.host_id = LCD_SPI_HOST;
    const esp_vfs_fat_mount_config_t cfg = {.max_files = 6, .format_if_mount_failed = false, .allocation_unit_size = 16 * 1024};
    esp_err_t err = esp_vfs_fat_sdspi_mount(SD_ROOT, &host, &slot, &cfg, &s_card);
    if (err != ESP_OK) {
        s_card = NULL;
        ESP_LOGI("disk", "no SD card (%s)", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI("disk", "SD card: %s, %u MB", s_card->cid.name, (unsigned)((uint64_t)s_card->csd.capacity * s_card->csd.sector_size >> 20));
    return true;
}

bool storage_sd_ok(void) { return s_card != NULL; }

bool storage_df_for(const char *path, uint64_t *total, uint64_t *free_bytes)
{
    if (s_card && !strncmp(path, SD_ROOT, strlen(SD_ROOT)) && (path[strlen(SD_ROOT)] == 0 || path[strlen(SD_ROOT)] == '/'))
        return esp_vfs_fat_info(SD_ROOT, total, free_bytes) == ESP_OK;
    return storage_df(total, free_bytes);
}

bool storage_df(uint64_t *total, uint64_t *free_bytes)
{
    if (!s_mounted) return false;
    return esp_vfs_fat_info(DISK_ROOT, total, free_bytes) == ESP_OK;
}

void os_shutdown_prepare(void)
{
    extern bool settings_save(void);
    settings_save();
}

void storage_unmount(void)
{
    if (!s_mounted) return;
    if (s_card) { esp_vfs_fat_sdcard_unmount(SD_ROOT, s_card); s_card = NULL; }
    esp_vfs_fat_spiflash_unmount_rw_wl(DISK_ROOT, s_wl);
    s_mounted = false;
}

void os_fmt_size(char *buf, int n, uint64_t bytes)
{
    if (bytes < 1024) snprintf(buf, n, "%u bytes", (unsigned)bytes);
    else if (bytes < 1024 * 1024) snprintf(buf, n, "%u.%u KB", (unsigned)(bytes / 1024), (unsigned)(bytes % 1024 * 10 / 1024));
    else snprintf(buf, n, "%u.%u MB", (unsigned)(bytes >> 20), (unsigned)((bytes & 0xFFFFF) * 10 >> 20));
}

void os_sd_summary(char *buf, int n)
{
    uint64_t t, f;
    if (!storage_df(&t, &f)) { snprintf(buf, n, "not mounted"); return; }
    char a[20], b[20];
    os_fmt_size(a, sizeof(a), f);
    os_fmt_size(b, sizeof(b), t);
    snprintf(buf, n, "%s free of %s (flash)", a, b);
    if (s_card && esp_vfs_fat_info(SD_ROOT, &t, &f) == ESP_OK) {
        os_fmt_size(a, sizeof(a), f);
        snprintf(buf + strlen(buf), n - strlen(buf), " + SD %s free", a);
    }
}

void *os_grow(void *old, size_t old_bytes, size_t new_bytes)
{
    void *n = heap_caps_malloc(new_bytes, MALLOC_CAP_SPIRAM);
    if (!n) return NULL;
    if (old) {
        // copy in slices so this task can be preempted and the bus is shared fairly
        for (size_t off = 0; off < old_bytes; off += 16384) {
            size_t k = old_bytes - off < 16384 ? old_bytes - off : 16384;
            memcpy((char *)n + off, (char *)old + off, k);
        }
        free(old);
    }
    return n;
}
