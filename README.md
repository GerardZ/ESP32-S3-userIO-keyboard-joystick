# ESP32-S3 USB C64 joystick + programmable key

ESP32-S3 that enumerates over USB as a composite HID device:

- **Gamepad** (report ID 2): C64-style digital joystick — hat switch for
  up/down/left/right (+diagonals), 1 button for fire, X/Y axes mirror left/right.
- **Keyboard** (report ID 1): one programmable key, a plain switch to GND.
  Default HID keycode is **Space** (0x2C).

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
| Onboard LED    | 48   | lights while any switch is pressed |



![](assets/20261212_133941_C64_Joyystick_II.png)

![](assets/20261212_140120_C64_Joyystick_III.jpeg)


![](assets/20261212_133941_C64_Joyystick_I.jpeg)


One joystick only for now (enough free pins, but one is enough per the C64 port
in use). USB: device enumerates on the PC as CDC serial + HID; serial port is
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
| `GET /api/status`    | JSON status incl.`joy:{up,down,left,right,fire}`, `key:{pressed,code,name}` |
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
