# Bevel OS for the Fri3d Camp 2024 badge

> **This is a port of [Bevel OS](https://github.com/andrisgauracs/bevel-os) to the
> [Fri3d Camp 2024 badge](https://github.com/Fri3dCamp/badge_2024).** The OS itself (window
> manager, toolkit, apps, drive, Wi-Fi, browser, ELF loader) is unchanged; only the hardware
> layer was replaced: the 296x240 SPI screen instead of VGA, the joystick, buttons and the
> Communicator keyboard instead of USB host input, and the USB-C port for the serial channel.
> See [The Fri3d badge port](#the-fri3d-badge-port). The rest of this README describes the
> original VGA build where it says so.


![Bevel OS desktop: the System window, the keyboard shortcut list and the Alt+Tab switcher](docs/img/cover.png)

A small graphical desktop operating system for one ESP32-S3 board, drawing a 640x480 VGA picture
in 64 colours through six resistors. It has overlapping windows, a taskbar, a file manager, a text
editor, a picture viewer, a terminal, Wi-Fi with a text web browser, and apps loaded from its own
drive as separate ELF files, including Snake and Doom.

The OS was written by an AI model, **Claude Fable 5.2**, working as a coding agent in Claude
Code. The hardware bring-up before it (colour test, USB input, the 3D-printed box, and the brief
for the OS) was also done with Claude in an earlier session. A human did the physical work
(wiring, plugging cables, 3D printing) and made a few decisions; every one of those actions is
logged in [INTERVENTIONS.md](INTERVENTIONS.md) and summarised [below](#what-the-human-did).

## The Fri3d badge port

### What changed

| | VGA original | Fri3d Camp 2024 badge |
|---|---|---|
| Display | 640x480 VGA from a resistor DAC (`vga.c`, RGB LCD peripheral) | 296x240 ST7789 TFT on SPI2 at 40 MHz (`main/lcd.c`) |
| Pointer and keys | USB host HID on GPIO19/20 (`usb_input.c`) | joystick, 6 buttons, Communicator keyboard over I2C (`main/badge_input.c`) |
| Serial tool and logs | UART0 at 2 Mbaud via a CH343 | the badge's USB-C port (USB-Serial-JTAG) |
| Pins | `vga.c` | `main/board.h` |
| Resolution | 640x480 | 296x240 (`VGA_W`/`VGA_H` in `main/vga.h`) |
| Doom | 640x400 | 288x180, so the whole window fits the screen |
| Snake | 336x250 | 280x182 |
| Desktop | teal | "Hill", an original landscape computed at boot (`main/wallpaper.c`); colours still in Settings |
| New programs | | **Badge** (LEDs, buzzer, motion sensor, battery, IR), **Mines**, **Solitaire**, **Demo3D**, **Campfire Pinball** |

The desktop is the size of the screen, **296x240**, with a 24-pixel taskbar. The windows were
laid out for 640x480, so:

- Resizable windows (Files, Editor, Browser, Terminal, Help, Benchmark, Picture Viewer) are cut to
  the screen when they open (`wm_show()` in `main/wm.c`) and lay themselves out again.
- The fixed dialogs (System, Tasks, Settings, Network, Widget Gallery, the file dialog, message
  and input boxes, Shut Down) were laid out again for a client area of at most 288x188.
- Menus are a little tighter (18-pixel items); Network and Tasks moved under Programs so the Bevel
  menu fits; the Terminal is 35x11 characters; the desktop has a 4x3 icon grid.
- Only changed areas are sent to the screen. The pointer is drawn on the way to the panel, as on
  VGA, so moving it sends two 16x20 patches and never touches the framebuffer.

### Controls

| Button | Pointer mode (default) | Keys mode |
|---|---|---|
| Joystick | moves the pointer | arrow keys |
| A | left click | Ctrl (Doom: fire) |
| B | right click | Space (Doom: use) |
| X | Esc | Esc |
| Y | Enter | Enter |
| START | switch to keys mode | switch to pointer mode |
| MENU | Bevel menu (Ctrl+Esc) | same |
| MENU+A | Alt+Tab (hold MENU, press A again for the next window) | same |
| MENU+B | Alt+F4 | same |
| MENU+START | show the desktop | same |

A short message on the screen confirms each mode change. The joystick centre is measured at
boot, so do not touch the stick while the badge starts.

The **Communicator** add-on (I2C address 0x38) works as a full keyboard, with every shortcut from
the Help window. It can be attached while the OS runs; both the current firmware (key report at
register 3) and the first one (report on any read) are handled. It needs the Communicator
firmware v1.0.1 or later ([communicator_2024 releases](https://github.com/Fri3dCamp/communicator_2024/releases)):
the 2024 firmware (USB name "Lana") has no I2C slave and holds SCL low, which also silences the
motion sensor. Update it over the Communicator's own USB port, unplugged from the badge: hold BOOT
while plugging it in, then `wchisp flash firmware.bin` (it then shows up as "comm2024"). The OS
reads the firmware version (register 0x00) when the Communicator is found and says, once per start,
when it needs an update: older than v1.0.1 (`COMM_FW_MIN` in `main/badge_input.c`), the first
firmware, or the 2024 one (nothing answers and SCL stays low for 3 s). The Communicator window
(Settings) shows the version. The serial
command `i2c` prints the SDA/SCL levels and reads each device on the bus; `aux 0|1` switches the
3V3_AUX rail (GPIO42), which also feeds the I2C pull-ups.

### SD card, Retro-Go and the clock

- **SD card**: mounted inside the drive at `/disk/SD`, so Files shows it as a folder **SD** at the
  top of the drive and every program (Terminal, Open/Save dialogs, copy and paste) reaches it. The
  card shares the display's SPI bus; the two take turns through one mutex (`lcd_bus_lock()`),
  because ESP-IDF's own bus lock let a card command start while display data was still being sent.
- **Retro-Go**: the badge's emulator collection is installed beside Bevel OS
  (`tools/flash_retrogo.sh`, the Fri3d `badge_retro-go` release v1.42-4+fri3d). The **Retro-Go**
  desktop icon restarts into it; its **Boot Fri3d App** (START+MENU) comes back to Bevel OS, which
  is the `ota_0` partition it returns to. Games and Retro-Go's settings are on the SD card.
  If the badge keeps coming back to Retro-Go, Bevel OS in `ota_0` is damaged (an interrupted flash:
  the boot log says "OTA app partition slot 0 is not bootable") and the bootloader falls back to
  Retro-Go. Flash it again (`idf.py app-flash`), and select it if needed with
  `otatool.py switch_ota_partition --slot 0`. Only one program may use the badge's port at a time.
- **USB Drive**: the desktop icon lends the drive to a computer as a USB stick ("Bevel OS drive"),
  so programs (`.elf` into `Apps`) and files can be copied without flashing. The drive is unmounted,
  the USB-C port switches from the serial console to the USB OTG controller (TinyUSB mass storage
  over the drive's wear-levelled partition), and **Done** restarts the badge, which brings the
  serial port back and mounts the drive. Eject the stick on the computer before pressing Done.
  Without it, `python3 tools/bv.py put file /disk/Apps/file` copies a file over the serial port.
- **Clock**: once Wi-Fi is connected the time is set over the network (SNTP, Belgian time with
  summer time) and the taskbar shows it; until then it shows the uptime.

### Badge programs

- **Badge** (desktop and Bevel menu): a bubble level and live readings from the WSEN-ISDS motion
  sensor (I2C 0x6B), battery voltage, infrared activity; the five RGB LEDs (click one, or keys
  1-5, to change its colour; Rainbow; brightness), the status LED and the buzzer. Driver:
  `main/badge_hw.c`.
- **Mines** (`apps/Mines.c`): A opens a square, B flags it; click the level name to change size.
- **Solitaire** (`apps/Solitaire.c`): Klondike, one card at a time; click a card then where it
  goes (or drag), B sends it to its foundation.
- **Demo3D** (`apps/Demo3D.c`): a lit, spinning torus, cube and gem in software, about 85 fps.
- **Campfire Pinball** (`apps/Pinball.c`): an original table (fire bumpers, slingshots, three
  lanes for the bonus multiplier, three tent targets, plunger), 60 fps physics with flippers that
  hand their speed to the ball. B (left button) and A (right button) are the left and right flippers in either joystick mode, Y the plunger
  (hold to charge); the best score is kept on the drive.

In keys mode (START) the games play with the joystick, B (Space) and A (Ctrl).

- **Sound Recorder** (desktop): records up to 30 s from the Communicator's I2S microphone
  (ICS43434: BCLK 17, WS 47, data 15), shows the waveform and level, plays it back through its
  I2S amplifier (MAX98357A: BCLK 2, WS 47, data 16) with a volume slider, and saves WAV files
  (on the SD card in `Sounds` when there is one, else in `Documents`). Files opens `.wav` files
  with it (PCM 8/16-bit, mono or stereo, any rate). The two share the word-select pin, so only one
  direction runs at a time. Needs the Communicator add-on.
- **Web Radio** (Programs, `main/app_radio.c`): internet radio through the Communicator's
  speaker. Belgian stations built in (NRJ Belgique, Radio Contact, Fun Radio, Qmusic, MNM, Musiq3,
  La Premiere, Classic 21, Tipik, Bel RTL, Nostalgie, Studio Brussel, Radio 1, Joe, Klara); more
  as `Name|URL` lines in `/System/Radios.txt` (the More... button opens it in the Editor). MP3 and
  AAC / HE-AAC streams over HTTP or HTTPS, decoded by Espressif's `esp_audio_codec` component
  (binary, Espressif licence: for Espressif chips only) and mixed to mono. A network task (stack
  in PSRAM) fills a 192 KB ring buffer in PSRAM and takes out the ICY metadata (the title now
  playing); the decoder task starts after about 2 s of sound and buffers again if the network
  falls behind; a dropped stream is reconnected. The serial command `run Web Radio|MNM` (or a
  stream's URL) opens it playing. Not `xStreamBufferCreateWithCaps`: its delete in IDF 5.5.3
  frees the buffer twice.
- **IR Remote** (Programs): what the infrared receiver (GPIO11) picks up, timed by the RMT
  peripheral and decoded as NEC, Samsung or Sony SIRC (anything else as raw pulses), with a
  history; the first RGB LED blinks for each frame.
- **SSH Client** (Programs, `main/app_ssh.c`): a terminal to another computer over Wi-Fi. libssh2
  on mbedTLS (component `skuodi/libssh2_esp`), an xterm-style screen (`TERM=xterm-256color`: 256
  colours, UTF-8, line drawing, the alternate screen of vi, less, htop) and 300 lines of
  scrollback (Shift+PgUp/PgDn, the wheel). Three text sizes from the public-domain X11 misc-fixed
  fonts (4x6: 78 columns, 5x8, 6x10; `tools/pcf2c.py` makes `main/term_font.c`). Logs in with a
  key file (`/System/ssh/id_ecdsa` or `id_rsa`, without passphrase; no ed25519 with mbedTLS), a
  password or keyboard-interactive. Server keys are kept in `/System/known_hosts` (OpenSSH
  format): a new one is shown (SHA256) and asked about, a changed one refuses the connection. The
  last host, user, port and text size are in `/System/ssh.ini`. Right-click or the Menu key:
  paste (also Ctrl+Shift+V), text size, full screen (also Alt+Enter: 80x40 in the small text),
  connect, disconnect; Enter connects again after the end.
  A tap of the Communicator's ANY key (the GUI key) is Esc in this window (windows with
  `WIN_GUI_ESC`); Ctrl+Esc still opens the Bevel menu.
- **Simon** (desktop, Games): repeat the growing sequence of colours, in the classic four colours
  (green, red, blue, yellow) or six (plus orange and purple). Each pad has its tone on the buzzer
  and lights the badge's five LEDs and the Communicator's LED. Played without the Communicator:
  the joystick is switched to arrow keys while the game is open (up green, right red, down blue,
  left yellow), A is orange and B purple; between games A switches four/six colours. Also the
  pointer, arrows/WASD plus Q and E, and the Communicator's colour buttons. Best scores in
  `/System/simon.dat`.
- **Colour buttons**: the Communicator's six colour buttons (F1 red ... F6 purple) open a program
  each (Help, Files, Editor, Terminal, Browser, Sound Recorder by default), unless the window in
  front uses that key itself (F2 renames in Files, F5 refreshes). The LANA LED and the badge's
  LEDs take the button's colour for a moment. Chosen in Settings > Communicator (saved as
  `button1=`...`button6=` in `settings.ini`), which also sets the keyboard backlight (register 0x0c,
  `comm_backlight=`, written again whenever the Communicator is found; Fn+Space still steps it).
  The Communicator's green LED D8 (register 0x11) shows Caps Lock (Fn + right Shift), at the
  brightness set in the same window (`comm_caps_led=0..255`).
- **Bevel menu**: Programs, Games, System and Settings submenus (`.elf` programs from the drive and
  the card go under Programs or Games), then Files and Help. The desktop keeps six icons.

### Badge pins used

| Function | GPIO |
|---|---|
| Display SPI MOSI / MISO / SCLK | 6 / 8 / 7 |
| Display CS / DC / RST | 5 / 4 / 48 |
| Joystick X / Y (ADC1 ch 0 / ch 2) | 1 / 3 |
| Buttons A / B / X / Y / MENU / START | 39 / 40 / 38 / 41 / 45 / 0 |
| I2C SDA / SCL (Communicator) | 9 / 18 |
| USB-C (console, serial tool, flashing) | 19 / 20 |

| RGB LEDs (WS2812, RMT) / status LED / buzzer (LEDC) | 12 / 21 / 46 |
| Battery (ADC2 ch 2, 1:2 divider) / IR receiver | 13 / 11 |

| SD card (SPI2, shared with the display) | CS 14 |

Not used yet: the Communicator's speaker and microphone. The battery cannot be read while Wi-Fi is on (ADC2). Pin sources: the badge's [ESPHome page](https://github.com/Fri3dCamp/badge_2024/blob/main/docs/esphome/index.en.md),
the MicroPython firmware's `fri3d/badge/hardware/badge_2024/` and the retro-go `fri3d-2024` target.

### Building and flashing the badge

> **Flashing replaces the badge's own firmware** (the Fri3d menu, MicroPython, retro-go) and its
> partition table. To go back, use the [reset instructions](https://github.com/Fri3dCamp/badge_2024/blob/main/docs/reset.en.md)
> or the badge flash station.

```sh
. $IDF_PATH/export.sh                  # ESP-IDF v5.5.3
idf.py build                           # sdkconfig is generated from sdkconfig.defaults
idf.py -p /dev/ttyACM0 flash           # the badge's USB-C port
python3 tools/bv.py daemon &           # serial tool on the same port (BV_PORT=/dev/ttyACM0)
python3 tools/bv.py cmd badge          # raw joystick and button state, Communicator present?
```

If the port does not show up, hold **START** (GPIO0) while pressing reset to enter the
download mode.

On some laptops (seen on an AMD xHCI controller) the badge dropping off USB during a reset makes
the computer's USB controller give up ("HC died" in the kernel log). To flash without the USB
reset dance, send the serial command `bootloader` (the firmware restarts into the ROM download
mode by itself), then `esptool --before no_reset --after watchdog_reset write_flash 0x10000
build/vga_os.bin`. Also note that opening the port can itself reset the badge into download mode. `tools/build_apps.sh` and `tools/build_doom.sh` are now bash and take the
toolchain from the `PATH` or from `$IDF_PATH`; run them after changing `apps/`.

### Status of the port

Runs on a real badge: display, joystick (with the dead zone and re-centring tuned on it),
buttons, Wi-Fi-free boot to the desktop in about 0.6 s, the programs above, the motion sensor,
battery and LEDs, the Communicator keyboard (firmware v1.0.2). Not yet tried on hardware: Doom.

Two problems found on the way, both fixed: elf_loader 2.1.0 rounds `.text` up to 4 bytes and
can then relocate a following 1-byte-aligned `.rodata` as code (strings in an app read back as
zeros or fault), so `apps/crt.c` keeps a 4-byte constant in every app's `.rodata`; and
`tools/build_apps.sh` now runs `tools/elf_fix.py` on every app, not only Doom.

## Screenshots

<table>
<tr>
<td width="33%"><img src="docs/img/apps.png" alt="Files and the text editor"></td>
<td width="33%"><img src="docs/img/doom.png" alt="Doom running in a window"></td>
<td width="33%"><img src="docs/img/browser.png" alt="The web browser showing FrogFind search results"></td>
</tr>
<tr>
<td>Files and the Text Editor</td>
<td>Doom (shareware E1M1) as a loadable app</td>
<td>The browser: FrogFind search results over Wi-Fi</td>
</tr>
</table>

These are pixel-exact framebuffer dumps taken over the serial port (`tools/bv.py dump`), shown
at 2x, not photos. More in [captures/](captures/), all from the real board.

## Contents

- [The Fri3d badge port](#the-fri3d-badge-port)
- [Screenshots](#screenshots)
- [What it does](#what-it-does)
- [Hardware](#hardware)
- [How it works](#how-it-works)
- [Building and flashing](#building-and-flashing)
- [Apps and files](#apps-and-files)
- [Doom](#doom)
- [Limitations](#limitations)
- [What the human did](#what-the-human-did)
- [Repository layout](#repository-layout)
- [Licence](#licence)

## What it does

- Boots to the desktop in 0.7 s.
- Windows move, resize, minimise, maximise and close; menus, dialogs, Alt+Tab, a task list
  (Ctrl+Alt+Del). Everything works with the mouse alone and with the keyboard alone (F1 lists
  every shortcut).
- Built-in programs: Files, Text Editor, Picture Viewer (BMP, dithered to 64 colours), Terminal,
  Settings, System Information, Tasks, Help, Benchmark, Widget Gallery, Network (Wi-Fi) and
  Browser.
- Loadable programs: ELF files in `/disk/Apps`, run in their own task through a 24-function API
  (`apps/bevel.h`). Included: Snake (4.8 KB), Hello, CrashTest and Doom.
- A crash in an app's own code becomes an error dialog and the desktop keeps running; a hung app
  is marked "not responding" and can be ended.
- Original look in the mid-90s style: own bitmap fonts, icons and cursors (drawn as ASCII art in
  `tools/assets/src/`), no copied artwork.

Measured on the board (details in [docs/PERF.md](docs/PERF.md)):

| | |
|---|---|
| Boot to desktop | 0.7 s |
| Mouse pointer | 60 FPS, zero framebuffer writes per move |
| Window drag, full contents, tear-free | 68 FPS (488x357 window) |
| Full-screen redraw, tear-free | 76 FPS |
| Doom (E1M1) | about 32 FPS |
| Scan-out cost | 5.6% of one core, 0 late fills in every benchmark |
| Keyboard-only test (`tools/kbtest.py`) | 34 of 34 steps |
| Reset during a file write (`tools/powercut.py`) | 12 of 12 boots with the drive intact |

## Hardware

This section describes the original VGA build; for the badge see
[The Fri3d badge port](#the-fri3d-badge-port).

### Parts

- **ESP32-S3 board with 16 MB flash and 8 MB octal PSRAM (N16R8)**, chip revision v0.2. The board
  used has two USB-C ports: **COM** (a WCH CH343 USB-serial chip; used for flashing, logs, the
  serial tool and power) and **AUX** (the chip's native USB on GPIO19/20, which must stay
  unplugged because the firmware uses those pins as a USB host).
- **Resistors for the DAC:** three 1 kΩ, and three 440 Ω made from two 220 Ω in series each.
- **A VGA cable**, cut open, wired to the resistors and sync pins.
- **Two 4-pad USB-C female breakouts** (pads V, G, D−, D+): one for the keyboard/mouse, one as
  a 5 V power input.
- **A 5 V USB charger** for the power-input breakout.
- **A VGA monitor.** Optional: a VGA-to-HDMI adapter (one that takes a VGA *source*, with its own
  USB power) and a VGA female-female gender changer, to view the screen through HDMI capture
  or a network KVM. During development the screen was viewed through a JetKVM.
- **A USB keyboard and mouse**, or a combined keyboard-and-mouse receiver (see
  [Limitations](#limitations) about hubs).
- Optional: the 3D-printed box in [enclosure/](enclosure/) (Blender scripts and STLs).

<img src="enclosure/out/preview_exploded.png" width="480" alt="Render of the 3D-printed enclosure">

### VGA wiring (resistor DAC)

Each colour channel uses two GPIOs joined after their resistors, a 2-bit DAC into the monitor's
75 Ω input: about 0, 0.2, 0.45 and 0.65 V. Three channels of two bits give 64 colours (RGB222).

| ESP32-S3 GPIO | Signal | Resistor | VGA pin |
|---|---|---|---|
| 4 | Red, high bit | 440 Ω (2 x 220 Ω) | 1 |
| 5 | Red, low bit | 1 kΩ | 1 |
| 6 | Green, high bit | 440 Ω | 2 |
| 7 | Green, low bit | 1 kΩ | 2 |
| 15 | Blue, high bit | 440 Ω | 3 |
| 16 | Blue, low bit | 1 kΩ | 3 |
| 17 | H-sync | none | 13 |
| 18 | V-sync | none | 14 |
| GND | Ground | | 5, 10, cable braid |

The pin numbers are in `main/vga.c`. The LCD peripheral's 8-bit bus maps D0-D5 to GPIO 5, 4, 7,
6, 16, 15, so one byte is one pixel: `(B << 4) | (G << 2) | R`, each 0-3.

**Video timing** (`main/vga.c`): 640x480 at 59.9 Hz, pixel clock 26.67 MHz (160 MHz / 6),
horizontal 640 + 36 front porch + 102 sync + 70 back porch = 848, vertical 480 + 10 + 2 + 33 =
525, both syncs negative; 31.45 kHz line rate. The standard 25.175 MHz clock needs the LCD
peripheral's fractional divider, and the test monitor refused that signal, so only
integer-divided clocks are used.

The board in this build also has a wire from its 5V pin to VGA pin 9, but that pin of the board
is input-only and carries no 5 V, so a VGA-to-HDMI adapter needs its own USB power.

### USB input wiring

| USB-C breakout pad | Connected to |
|---|---|
| D− | GPIO 19 |
| D+ | GPIO 20 |
| G | GND |
| V | the board's 5V pin |

The board's 5V pin is input-only (it sits behind a diode and measured 0.7 V when the board ran
from USB), so on its own it gives the breakout no power. A second breakout is wired as a power
input (V to the same 5V node, G to GND) and a USB charger is plugged into it. The breakouts have
no CC resistors, so a USB-C-to-USB-C cable from a computer will not talk to them.

More detail: [docs/HANDOFF.md](docs/HANDOFF.md), [docs/HANDOFF-AMENDMENT-USB.md](docs/HANDOFF-AMENDMENT-USB.md),
[docs/NOTES.md](docs/NOTES.md), [enclosure/README.md](enclosure/README.md).

## How it works

Bevel OS runs on ESP-IDF 5.5.3 and FreeRTOS, which provide the boot chain, USB host stack, FAT,
Wi-Fi/TLS and the scheduler. Everything visible is written from scratch (about 11 000 lines of
C and a little assembly). The full description is in [docs/OS-REPORT.md](docs/OS-REPORT.md).

- **VGA scan-out** (`main/vga.c`, `main/pie.S`): the RGB LCD peripheral runs in no-framebuffer
  mode with two 10-line bounce buffers in internal RAM. Its interrupt calls a fill routine that
  copies the next lines from the 300 KB framebuffer in PSRAM (a 128-bit SIMD loop when the buffer
  is aligned), preloads the following lines into the cache, draws the mouse pointer on top as a
  sprite, and records where the beam is. The pointer never touches the framebuffer.
- **Compositor** (`main/comp.c`, `main/gfx.c`): nothing draws straight into PSRAM, which is the
  bottleneck (about 35 MB/s writes, shared with the display). Damage is tracked as rectangles,
  painted strip by strip in a 20 KB internal-RAM buffer, then copied to PSRAM once, just behind
  the beam. That gives tear-free updates with a single framebuffer; it also turned out cheaper
  than not waiting, because the scan-out has just pulled those rows into the cache.
- **Window manager and toolkit** (`main/wm.c`, `main/ui.c`, `main/menu.c`, `main/dlg.c`,
  `main/shell.c`): z-order, focus, keyboard navigation, buttons, lists, text fields, sliders,
  menus, dialogs, the taskbar and desktop. No LVGL.
- **Cores:** the scan-out interrupt and the GUI task share core 1 (moving the interrupt to the
  other core broke beam racing; see [docs/PERF.md](docs/PERF.md)). USB, the drive, the serial
  channel and loaded apps run on core 0.
- **Input** (`main/usb_input.c`, `main/input.c`): USB host HID on GPIO19/20 with a report
  descriptor parser, so boot keyboards, relative mice and absolute pointers all work. Hub support
  is enabled in the USB host stack, and a watchdog revives the port after a failed enumeration.
- **Storage** (`main/storage.c`, `partitions.csv`): there is **no SD card**. The drive is a
  12 MB wear-levelled FAT partition in the board's own flash, mounted at `/disk`. It is formatted
  automatically if it cannot be mounted. The bundled apps and sample files are also embedded in the
  firmware and are written back to the drive when they are missing or when the firmware changes
  (`/disk/System/firmware.id`). Settings live in `/disk/System/settings.ini`.
- **Apps** (`main/app_loader.c`, `apps/`): position-independent ELF files loaded with Espressif's
  `elf_loader` into PSRAM, each in its own task with a private canvas. Apps see only the function
  table in `apps/bevel.h` plus a small C-library table; their memory and open files are tracked
  and released when they exit or are ended.
- **Wi-Fi and browser** (`main/net.c`, `main/app_net.c`, `main/app_browser.c`): the radio starts
  only when the Network panel or browser is opened or a network is saved. The browser does HTTP and
  HTTPS GET, follows redirects, and lays out HTML as text: headings, lists, links, preformatted
  text and simple search forms, pages up to 2 MB. No images, scripts or style sheets.
- **Serial channel** (`main/serial.c`, `tools/bv.py`): a 2 Mbaud command line on the COM port
  for framebuffer dumps (a PNG in 0.4 s), key and mouse injection, benchmarks and file upload.
  This is how the agent saw and tested the screen.

### Flash layout (`partitions.csv`)

On the Fri3d badge:

| Name | Type | Offset | Size | |
|---|---|---|---|---|
| otadata | data/ota | 0x9000 | 8 KB | which app boots |
| nvs | data/nvs | 0xB000 | 20 KB | |
| ota_0 | app | 0x10000 | 3 MB | Bevel OS |
| ota_1, ota_2 | app | 0x310000 | 64 KB each | empty; keep the OTA numbering without gaps |
| launcher, retro-core, prboom-go | app (ota_3-5) | 0x330000 | 1 MB, 640 KB, 896 KB | Retro-Go |
| storage | data/fat | 0x5B0000 | 9.3 MB | the drive, `/disk` |
| vfs | data/fat | 0xF00000 | 1 MB | Retro-Go's own files when there is no SD card |

The bootloader picks `ota[(seq - 1) % number of OTA partitions]`, so the OTA subtypes must be
numbered without gaps or Retro-Go could not start its emulators. When the drive moves (a new
partition table), Bevel OS notices (its place is kept in NVS), clears the old wear-levelling
state and formats it.

## Building and flashing

Requirements: [ESP-IDF **v5.5.3**](https://docs.espressif.com/projects/esp-idf/en/v5.5.3/esp32s3/get-started/)
(the version in `dependencies.lock`), target `esp32s3`. The checked-in `sdkconfig` and
`sdkconfig.defaults` already select the target, 16 MB flash, octal PSRAM, the custom partition
table and the 2 Mbaud console.

```sh
git clone https://github.com/andrisgauracs/bevel-os
cd bevel-os
. $HOME/esp/esp-idf/export.sh          # or wherever ESP-IDF v5.5.3 is installed
idf.py build                            # downloads elf_loader and usb_host_hid on the first run
idf.py -p PORT -b 921600 flash          # PORT = the board's COM port, e.g. /dev/cu.usbmodem... or /dev/ttyACM0
```

Do not run `idf.py set-target`; it would regenerate `sdkconfig`. `idf.py flash` writes the
bootloader, the partition table and the app. The `storage` partition is not flashed: the
firmware formats it on first boot and fills it with the bundled files. A drive without a
`System` folder counts as a first boot too and is formatted: after the badge's own firmware, that
flash can hold a FAT that mounts but is not ours (seen: "0 bytes free", no folders, settings not
saved). To start again by hand: `esptool.py erase_region 0x5b0000 0x950000`.

The prebuilt apps in `disk/Apps/*.elf` are embedded into the firmware, so the build works without
building them first.

### The serial tool

Opening the COM port can reset the board, so `tools/bv.py` runs a small daemon that holds the
port, logs to `build/serial.log` and serves commands on localhost. It needs `pyserial` (the
ESP-IDF Python environment has it). The port comes from `BV_PORT`, otherwise the first
`/dev/cu.usbmodem*`, `/dev/ttyACM*` or `/dev/ttyUSB*` is used.

```sh
python3 tools/bv.py daemon &                         # hold the port
python3 tools/bv.py dump screen.png                  # pixel-exact screenshot
python3 tools/bv.py cmd "key ctrl+esc"               # inject a key (commands: handle_line() in main/serial.c)
python3 tools/bv.py cmd "run Web Radio|MNM"         # open a built-in app, with an argument
python3 tools/bv.py put local.txt /disk/Documents/local.txt   # copy a file to the drive
python3 tools/bv.py quit                             # release the port before flashing
```

The helper scripts `tools/flash.sh`, `tools/build.sh` and the test scripts are zsh scripts
written for the development Mac (they source ESP-IDF from `~/esp/esp-idf`).
`tools/build_apps.sh` and `tools/build_doom.sh` are portable bash.

## Apps and files

An app is one C file that includes `apps/bevel.h` and exports
`int app_main(const bevel_api_t *os, const char *arg)`. See `apps/Hello.c` and `apps/Snake.c`.

```sh
tools/build_apps.sh                                  # apps/*.c -> disk/Apps/*.elf
python3 tools/bv.py put disk/Apps/Snake.elf /disk/Apps/Snake.elf
```

Or rebuild and flash the firmware, which embeds `disk/Apps/*.elf` and writes them to the drive on
the next boot. Run an app from Files, the Bevel menu (Programs), or the Terminal (`run Snake`).

Version 2 of the interface (`os->version >= 2`) adds the local time (`time_get`, which also says
whether the clock was set over the network), the Wi-Fi state (`net_state`), an HTTP(S) GET
(`http_get`, blocking; the app is not marked "not responding" while it waits) and the badge's
joystick mode (`joystick_keys`: arrow keys or pointer, put back when the app ends).

Version 3 adds `fullscreen(on)`: the window covers the whole screen (296 x 240), without frame;
the taskbar hides while it is the top window and comes back when another one is in front. The
canvas is replaced by one of the new size: call `canvas()` again, then draw.

## Doom

Doom is a loadable app built from [doomgeneric](https://github.com/ozkl/doomgeneric) (GPL v2,
included in `third_party/doomgeneric/`) and the platform layer `apps/doom/doom_bevel.c`. It
renders 320x200 in 256 colours and is shown at 640x400, using each game pixel's four screen
pixels for a 2x2 dither into the 64-colour palette. Keyboard only, no sound (the board has no
audio output).

`Doom.elf` is already in `disk/Apps/` and in the firmware. The game data is not in this
repository. `tools/fetch_doom.sh` downloads the shareware `doom1.wad` v1.9 from a third-party
GitHub mirror,
[github.com/Akbar30Bill/DOOM_wads](https://github.com/Akbar30Bill/DOOM_wads), and checks its MD5
(`f0cefca49926d00903cf57551d901abe`). Any shareware v1.9 `doom1.wad` with that checksum works;
put it at `third_party/wad/doom1.wad` and the script skips the download. Then copy it to the
drive (4.2 MB, about two minutes over the serial port):

```sh
tools/fetch_doom.sh                                  # downloads third_party/wad/doom1.wad, checks the MD5
python3 tools/bv.py put third_party/wad/doom1.wad /disk/Apps/doom1.wad
```

To rebuild `Doom.elf` from source: `tools/build_doom.sh`.

## Limitations

- **Two USB devices at once has not worked.** A single keyboard, a single mouse, or a combined
  keyboard-and-mouse receiver works. Hub support is enabled but was never seen working: the
  "splitter" tried was a Y-cable, not a hub, and two USB-C multiport dongles failed (one is not
  detected at all, the other fails the first USB request).
- **The browser is text only:** no images, JavaScript, style sheets or form POSTs. Google search
  needs JavaScript and fails; typing words in the address bar searches FrogFind instead.
- **The Wi-Fi password is stored in plain text** on the drive (`/disk/System/wifi.ini`).
- **Loadable apps** get a canvas, events, files and a message box, but cannot create toolkit
  widgets. An app that faults inside an OS call (for example, a bad pointer passed to a file call)
  still restarts the system; faults in the app's own code are caught.
- **doom1.wad is not restored** if the drive is reformatted (it is too big to keep a copy in the
  firmware). Doom's saved games were not tested. Doom and the browser together were not tested;
  with Wi-Fi on, free internal RAM drops from about 240 KB to about 125 KB.
- **Tearing** was checked with the scan-out counters, not by eye.
- **No real-time clock:** the taskbar shows uptime.
- **The picture is 640 pixels on a line timed for 678**, so capture devices show narrow black
  bars at the sides; a VGA monitor's auto-adjust removes them.
- **Power loss:** the 12-of-12 test used resets during a file write. A real unplug was tested once
  (the OS came back, but the JetKVM's USB input did not until a port watchdog was added; that fix
  was not re-tested with the JetKVM).
- PSRAM runs at 80 MHz. 120 MHz measured about 58% faster but is experimental in ESP-IDF, so it
  is off.

## What the human did

The full log, with times and reasons, is [INTERVENTIONS.md](INTERVENTIONS.md) (rows 0-38).
In short:

- **Before the software started (row 0):** wired the resistor DAC, the VGA cable and the converter.
- **Hardware bring-up (rows 1-26):**
  - plugged and moved cables;
  - three rewirings, each approved first: 5 V to VGA pin 9, the USB-C breakout on GPIO19/20, and
    the second breakout as a 5 V input;
  - multimeter checks;
  - described what the VGA monitor showed, before the agent could see the screen through a
    JetKVM;
  - allowed Chrome in a macOS privacy setting and typed a keyboard test;
  - bought a replacement for a VGA converter that turned out to be the wrong direction;
  - 3D-printed and fitted the enclosure.
- **OS session (rows 27-38):**
  - the JetKVM's USB cabling was already in place;
  - decided not to use an SD card (so storage moved to internal flash);
  - approved downloading doomgeneric and the shareware WAD;
  - did an unplug/replug power test;
  - tried USB splitters and dongles to get two input devices working;
  - typed the Wi-Fi password on the board's keyboard and tried the browser.

While the OS itself was built (renderer through Snake, tests and benchmarks), the human pressed
no reset button, did no rewiring and plugged nothing in.

How the work went, including what failed and what the agent got wrong:
[docs/BRINGUP-SESSION-SUMMARY.md](docs/BRINGUP-SESSION-SUMMARY.md) (hardware bring-up and
enclosure) and [docs/SESSION-SUMMARY.md](docs/SESSION-SUMMARY.md) (the OS). The brief the agent
was given is [docs/OS-BUILD-PROMPT.md](docs/OS-BUILD-PROMPT.md).

## Repository layout

```
main/            the OS: video, compositor, window manager, toolkit, shell, apps, storage,
                 USB input, Wi-Fi, browser, serial channel
main/assets/     fonts, icons and cursors as C arrays (generated by tools/assets/gen_assets.py)
apps/            loadable apps and the app API header (bevel.h); apps/doom/ is the Doom port
disk/            files the firmware embeds and writes to the drive (Apps/*.elf, Welcome.txt, Bevel.bmp)
tools/           bv.py serial tool, build/flash scripts, tests (kbtest.py, powercut.py), asset sources
third_party/     doomgeneric (GPL v2); the Doom WAD is fetched, not committed
enclosure/       Blender scripts, STLs and renders for the 3D-printed box
captures/        framebuffer screenshots from the real board
docs/            design notes, performance log, hardware notes, the build brief, session summaries
INTERVENTIONS.md every manual action by the human
partitions.csv   flash layout
sdkconfig.defaults, sdkconfig   ESP-IDF configuration
```

Deep dives: [docs/OS-REPORT.md](docs/OS-REPORT.md) (what was built),
[docs/PERF.md](docs/PERF.md) (every measurement and the experiments behind each decision),
[docs/NOTES.md](docs/NOTES.md) (hardware and bring-up notes).

## Licence

Bevel OS is released under the [MIT licence](LICENSE).

Doom is the exception: `third_party/doomgeneric/` is GPL v2, so `apps/doom/` and the built
`disk/Apps/Doom.elf` are distributed under the GPL v2 as well. `Doom.elf` is a separate program
that the OS loads from the drive; the firmware also carries a copy of it so it can be restored to
the drive. If you distribute firmware images that include `Doom.elf`, the GPL's source
requirement applies to that part, and all of that source is in this repository. To build without
Doom, remove `Doom.elf` from `EMBED_FILES` in `main/CMakeLists.txt` and the `BUNDLED(Doom, ...)`
line in `main/storage.c`.

The Doom shareware data file (`doom1.wad`, id Software) is not included. The ESP-IDF component
`elf_loader` (Apache-2.0) is downloaded by the component manager at build time (the VGA original also used `usb_host_hid`).
