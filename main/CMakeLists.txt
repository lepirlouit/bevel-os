set(ASSET_DIR "assets")
idf_component_register(SRCS "main.c" "lcd.c" "pie.S" "gfx.c" "comp.c" "input.c" "serial.c" "perf.c"
                            "wm.c" "ui.c" "menu.c" "shell.c" "dlg.c" "apps.c" "apps_basic.c"
                            "storage.c" "app_loader.c" "app_files.c" "app_editor.c" "app_misc.c" "net.c" "app_net.c" "app_browser.c"
                            "badge_input.c" "badge_hw.c" "app_badge.c" "wallpaper.c" "png.c" "usb_drive.c" "audio.c" "app_sound.c" "app_ir.c" "launchers.c" "app_simon.c" "app_ssh.c" "app_radio.c" "term_font.c" "${ASSET_DIR}/assets_gen.c"
                       INCLUDE_DIRS "." "${ASSET_DIR}"
                       REQUIRES esp_lcd esp_driver_spi esp_driver_gpio esp_driver_i2c esp_driver_ledc esp_driver_i2s esp_driver_rmt esp_driver_sdspi sdmmc app_update esp_partition esp_driver_usb_serial_jtag esp_adc esp_psram spi_flash
                                esp_timer esp_hw_support fatfs wear_levelling vfs xtensa mbedtls esp_app_format esp_wifi esp_netif esp_event nvs_flash esp_http_client esp-tls skuodi__libssh2_esp espressif__esp_audio_codec
                       EMBED_FILES "../disk/Documents/Welcome.txt" "../disk/Pictures/Bevel.bmp"
                                   "../disk/Apps/Snake.elf" "../disk/Apps/Hello.elf" "../disk/Apps/CrashTest.elf" "../disk/Apps/Doom.elf"
                                   "../disk/Apps/Solitaire.elf" "../disk/Apps/Mines.elf" "../disk/Apps/Demo3D.elf" "../disk/Apps/Pinball.elf")
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)
