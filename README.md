# ESP32-S3 USB C64 joystick + programmable key

ESP32-S3 that enumerates over USB as a composite HID device:

- **Two gamepads** (the PC sees `/dev/input/js0` and `js1`):
  - js0 = PSX pad (report ID 2, own HID interface): 16 buttons, hat from the
    d-pad, 4 axes (left stick X/Y, right stick Z/Rz)
  - js1 = C64 stick (report ID 3, second HID interface): hat, 1 fire button,
    X/Y axes mirror left/right
- **Keyboard** (report ID 1): one programmable key, a plain switch to GND.
  Default HID keycode is **Space** (0x2C). The key switch is also mirrored as
  gamepad button 15 (index 14, "KEY") so the monitor can show it.

Configuration (WiFi, hostname, timezone, key assignment, OTA) via web page at
`http://c64io.local/` (or the portal AP `c64io` at 192.168.4.1 when no WiFi is
configured). The page shows live switch states for all 5 joystick directions,
fire, and the key. Key is set with WS `{"cmd":"key","v":<hid keycode>}` from the
page, or `key <code>` over serial; persisted in NVS.

## Wiring — where the switches go

All switches are simple **connect-to-GND** (internal pull-ups, active low):


| Signal         | GPIO | Notes                              |
| -------------- | ---- | ---------------------------------- |
| Joystick up    | 4    |                                    |
| Joystick down  | 5    |                                    |
| Joystick left  | 6    |                                    |
| Joystick right | 7    |                                    |
| Joystick fire  | 8    | button 1 on the gamepad            |
| Key switch     | 9    | programmable key (Space)           |
| PSX CLK        | 10   | PlayStation pad clock (ESP -> pad) |
| PSX ATT/CS     | 11   | PlayStation pad chip select, active low |
| PSX CMD        | 12   | open-drain, ESP -> pad (release = INPUT_PULLUP) |
| PSX DATA       | 13   | open-drain, pad -> ESP (ACK line not wired) |
| Onboard LED    | 48   | lights while any switch is pressed |




![](assets/20261212_140120_C64_Joyystick_III.jpeg)


### PlayStation controller (PSX/DualShock) on GPIO 10-13

4-wire clocked serial (not SPI: separate bidirectional CMD/DATA, LSB first,
~125 kHz, bit-banged; pull-ups via INPUT_PULLUP). The pad is a **3.3 V** device
— power it from the devkit's 3.3V pin, never 5V (ESP32-S3 GPIOs are 3.3V only).
PS2 plug pinout (looking at the plug):

| PS2 plug pin | Signal | ESP32-S3 |
| --- | --- | --- |
| 1 | DATA | GPIO 13 |
| 2 | CMD | GPIO 12 |
| 3 | (7.5V on PS1, unused on PS2) | — |
| 4 | GND | GND |
| 5 | 3.3V (VCC) | 3.3V out |
| 6 | ATT / CS | GPIO 11 |
| 7 | CLK | GPIO 10 |
| 8 | — | — |
| 9 | ACK | not wired |

Knockoff pads labeled with SPI-style names map 1:1: **SCLK**=CLK (GPIO 10),
**CSN**=ATT (GPIO 11), **MOSI**=CMD (GPIO 12, ESP -> pad), **MISO**=DATA
(GPIO 13, pad -> ESP).

The pad is detected by the 0x42 poll response (0xFF = absent). Polled at ~50 Hz and merged into the
its own gamepad js0 (report ID 2, 16 buttons + 4 axes): btn1=cross, btn2=circle,
btn3=square, btn4=triangle, btn5=L1, btn6=R1, btn7=L2, btn8=R2, btn9=select,
btn10=start, btn11=ANALOG light, btn12=L3, btn13=R3, btn14=key switch.
The C64 stick is js1 (report ID 3 on a second HID interface).
The pad is switched into **analog mode** (config 0x43 0x01
on first detect); axes X/Y = PSX left stick (C64 digital when no pad), Z/Rz =
PSX right stick. Emulate sticks too: `/api/emu?psx=65535&lx=0&ly=128&rx=128&ry=255`
(raw 0..255, center 128).
The web page shows a PSX card with live pad state. Emulate without hardware:
`GET /api/emu?psx=<16-bit active-low mask>` (cross = 0xBFFF).

Knockoff/"DS2" pads: same protocol, digital mode (poll ID 0x41; 0x73 = analog
mode still returns the same first two button bytes, which is all we read).
ACK is ignored, which is what knockoffs usually need anyway. If the pad is not
detected (`psx.present` stays false on the web page), check 3.3V/GND and the
DATA/CMD lines first; if it still fails, slow the clock (raise the
`delayMicroseconds(4)` in `psxTransfer()` to 10) and the ATT delay to 50 us.

USB: device enumerates on the PC as CDC serial + HID; serial port is
`/dev/ttyACM2` on this machine.

## PlatformIO functions

```bash
pio run                 # build firmware (bumps APP_BUILD, embeds+gzips html/)
pio run -t upload         # NOT usable over USB with this firmware (no ROM
                          # download mode on the TinyUSB port) — use OTA below
pio device monitor        # serial console on /dev/ttyACM2 (ports set in platformio.ini)
```

Flash/update the running device via the web OTA endpoint instead:

```bash
curl -X POST -H 'Content-Type: application/octet-stream' \
     --data-binary @.pio/build/esp32-s3/firmware.bin http://c64io.local/api/ota
```

(The curl exits with a connection reset — the device reboots immediately after
accepting the upload. Verify with `curl http://c64io.local/api/status`.)

## Serial console (ttyACM2, 115200)

```
wifi                    # show stored SSID
wifi "<ssid>" "<pass>"  # store creds, reboot into station mode
wifi clear              # erase creds, reboot into portal AP mode
key <code>              # set key HID code, e.g. "key 44" or "key 0x2C"
```

## Web API


| Endpoint             | Purpose                                                                     |
| -------------------- | --------------------------------------------------------------------------- |
| `GET /`              | web UI (gzipped embedded assets)                                            |
| `GET /api/status`    | JSON status incl. `joy:{...}`, `key:{pressed,code,name}`, `psx:{present,up,...,raw}` |
| `GET /api/emu?...`   | emulate switches: `?up=1&fire=1&psx=<mask>&hat=<0..8>`; `?clear=1` back to physical pins |
| `POST /api/settings` | hostname/ntp/tz/location                                                    |
| `POST /api/wifi`     | `{"ssid","pass"}` then reboot                                               |
| `GET /api/scan`      | wifi scan                                                                   |
| `POST /api/ota`      | raw firmware .bin, reboots into it                                          |
| WS`/ws`              | JSON frames;`{"cmd":"key","v":44}` programs the key; status broadcast 1x/s  |

## Layout

```
platformio.ini     env esp32-s3 (4MB flash, default.csv partitions, TinyUSB flags)
src/main.cpp       HID composite descriptor, GPIO polling/debounce, WS+status
src/webserver.*    esp-web stack (webserver, NVS settings, portal, NTP, mDNS, OTA)
src/version.h      APP_NAME/VERSION/BUILD (BUILD auto-bumped per build)
html/              web UI (index.html, app.js, app.css, zones.csv, cities.csv)
tools/embed_assets.py  pre-build: gzip assets into src/generated/web_assets.h
```
