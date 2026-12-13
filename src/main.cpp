// ESP32-S3 USB HID: one C64-style digital joystick + one programmable keyboard
// key (a simple switch, default HID space) over USB, configured via web UI.
//
// HID: a single composite HID interface with two report IDs:
//   report 1 = boot keyboard (modifier, reserved, 6 keycodes) - the key switch
//   report 2 = gamepad (1 button = fire, hat switch = directions, X/Y axes)
//
// Joystick pins are active-low switches to GND (C64 style, internal pull-ups):
//   up=GPIO4 down=GPIO5 left=GPIO6 right=GPIO7 fire=GPIO8, key switch=GPIO9
//
// The key's HID keycode is programmable from the web page ({"cmd":"key","v":code})
// and persisted in NVS. Switch states are broadcast in the ws status JSON.
#include <Arduino.h>
#include <Preferences.h>
#include <Adafruit_TinyUSB.h>
#include "webserver.h"
#include "version.h"

// ---------- pins ----------
static const uint8_t PIN_JOY_UP    = 4;
static const uint8_t PIN_JOY_DOWN  = 5;
static const uint8_t PIN_JOY_LEFT  = 6;
static const uint8_t PIN_JOY_RIGHT = 7;
static const uint8_t PIN_JOY_FIRE  = 8;
static const uint8_t PIN_KEY       = 9;   // programmable key switch (default: space)
// PlayStation (PSX/DualShock) controller, 4-wire clocked serial (ACK not wired):
static const uint8_t PIN_PSX_CLK   = 10;
static const uint8_t PIN_PSX_ATT   = 11;  // chip select, active low
static const uint8_t PIN_PSX_CMD   = 12;  // open-drain, ESP -> pad
static const uint8_t PIN_PSX_DATA  = 13;  // open-drain, pad -> ESP
static const uint8_t PIN_LED       = 48;  // onboard RGB LED (activity)

// ---------- HID descriptors ----------
// instance 0: keyboard (report ID 1) + PSX gamepad (report ID 2)
// instance 1: C64 gamepad (report ID 3) -> the PC sees TWO joysticks
static const uint8_t hid_report_desc[] = {
  // ---- keyboard, report ID 1 ----
  0x05, 0x01,        // Usage Page (Generic Desktop)
  0x09, 0x06,        // Usage (Keyboard)
  0xA1, 0x01,        // Collection (Application)
  0x85, 0x01,        //   Report ID (1)
  0x05, 0x07,        //   Usage Page (Key Codes)
  0x19, 0xE0,        //   Usage Minimum (224)
  0x29, 0xE7,        //   Usage Maximum (231)
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x01,        //   Logical Maximum (1)
  0x75, 0x01,        //   Report Size (1)
  0x95, 0x08,        //   Report Count (8)
  0x81, 0x02,        //   Input (modifier byte)
  0x95, 0x01,        //   Report Count (1)
  0x75, 0x08,        //   Report Size (8)
  0x81, 0x01,        //   Input (Const, reserved)
  0x95, 0x05,        //   Report Count (5)
  0x75, 0x01,        //   Report Size (1)
  0x05, 0x08,        //   Usage Page (LEDs)
  0x19, 0x01,        //   Usage Minimum (1)
  0x29, 0x05,        //   Usage Maximum (5)
  0x91, 0x02,        //   Output (LEDs)
  0x95, 0x01,        //   Report Count (1)
  0x75, 0x03,        //   Report Size (3)
  0x91, 0x01,        //   Output (Const, pad)
  0x95, 0x06,        //   Report Count (6)
  0x75, 0x08,        //   Report Size (8)
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x65,        //   Logical Maximum (101)
  0x05, 0x07,        //   Usage Page (Key Codes)
  0x19, 0x00,        //   Usage Minimum (0)
  0x29, 0x65,        //   Usage Maximum (101)
  0x81, 0x00,        //   Input (Data, Array, keycodes)
  0xC0,              // End Collection
  // ---- gamepad, report ID 2 ----
  0x05, 0x01,        // Usage Page (Generic Desktop)
  0x09, 0x05,        // Usage (Game Pad)
  0xA1, 0x01,        // Collection (Application)
  0x85, 0x02,        //   Report ID (2) - PSX pad on HID instance 0
  0x05, 0x09,        //   Usage Page (Buttons)
  0x19, 0x01,        //   Usage Minimum (Button 1)
  0x29, 0x10,        //   Usage Maximum (16: btn1=fire, btn2..=PSX pad)
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x01,        //   Logical Maximum (1)
  0x75, 0x01,        //   Report Size (1)
  0x95, 0x10,        //   Report Count (16)
  0x81, 0x02,        //   Input (16 buttons, 2 bytes)
  0x05, 0x01,        //   Usage Page (Generic Desktop)
  0x09, 0x39,        //   Usage (Hat switch)
  0x15, 0x01,        //   Logical Minimum (1)
  0x25, 0x08,        //   Logical Maximum (8; 0 = neutral/null)
  0x35, 0x00,        //   Physical Minimum (0 deg)
  0x46, 0x3B, 0x01,  //   Physical Maximum (315 deg)
  0x65, 0x14,        //   Unit (degrees)
  0x75, 0x04,        //   Report Size (4)
  0x95, 0x01,        //   Report Count (1)
  0x81, 0x02,        //   Input (hat, low nibble)
  0x75, 0x04,        //   Report Size (4)
  0x95, 0x01,        //   Report Count (1)
  0x81, 0x01,        //   Input (Const, pad to byte)
  0x09, 0x30,        //   Usage (X)
  0x09, 0x31,        //   Usage (Y)
  0x09, 0x32,        //   Usage (Z)    - PSX right stick X
  0x09, 0x35,        //   Usage (Rz)   - PSX right stick Y
  0x15, 0x81,        //   Logical Minimum (-127)
  0x25, 0x7F,        //   Logical Maximum (127)
  0x75, 0x08,        //   Report Size (8)
  0x95, 0x04,        //   Report Count (4)
  0x81, 0x02,        //   Input (X, Y, Z, Rz)
  0xC0               // End Collection (PSX gamepad)
};

// second HID interface: C64 digital joystick as its own gamepad (report ID 3)
static const uint8_t c64_report_desc[] = {
  0x05, 0x01, 0x09, 0x05, 0xA1, 0x01,
  0x85, 0x03,        //   Report ID (3)
  0x05, 0x09, 0x19, 0x01, 0x29, 0x01, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01,
  0x81, 0x02,        //   Input (fire button)
  0x95, 0x07, 0x75, 0x01, 0x81, 0x01,  // pad
  0x05, 0x01, 0x09, 0x39, 0x15, 0x01, 0x25, 0x08, 0x35, 0x00, 0x46, 0x3B, 0x01, 0x65, 0x14,
  0x75, 0x04, 0x95, 0x01, 0x81, 0x02,
  0x75, 0x04, 0x95, 0x01, 0x81, 0x01,
  0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
  0xC0
};

static Adafruit_USBD_HID usbHid(hid_report_desc, sizeof(hid_report_desc),
                                HID_ITF_PROTOCOL_NONE, 1, false);
static Adafruit_USBD_HID usbHid2(c64_report_desc, sizeof(c64_report_desc),
                                 HID_ITF_PROTOCOL_NONE, 1, false);
static bool hid2Up = false;

// report layouts
struct KbdReport { uint8_t modifier; uint8_t reserved; uint8_t keys[6]; };
struct JoyReport { uint16_t buttons; uint8_t hat; int8_t x; int8_t y; int8_t z; int8_t rz; };  // report 2: PSX
struct C64Report { uint8_t buttons; uint8_t hat; int8_t x; int8_t y; };                          // report 3: C64

// ---------- programmable key (NVS persisted HID keycode) ----------
static Preferences keyPrefs;
static uint8_t keyCode = 0x2C;  // HID_KEY_SPACE

static const char *keyName(uint8_t code) {
  static char buf[8];
  switch (code) {
    case 0x28: return "Enter";   case 0x29: return "Escape";
    case 0x2A: return "Backspace"; case 0x2B: return "Tab";
    case 0x2C: return "Space";   case 0x2D: return "-";
    case 0x2E: return "=";     case 0x2F: return "[";
    case 0x30: return "]";     case 0x33: return ";";
    case 0x34: return "'";      case 0x36: return ",";
    case 0x37: return ".";     case 0x38: return "/";
    case 0x39: return "CapsLock";
    case 0x4F: return "Right"; case 0x50: return "Left";
    case 0x51: return "Down";    case 0x52: return "Up";
    case 0x58: return "Enter(pad)";
  }
  if (code >= 0x04 && code <= 0x1D) { buf[0] = 'A' + (code - 0x04); buf[1] = 0; return buf; }
  if (code >= 0x1E && code <= 0x27) { buf[0] = '1' + (code - 0x1E); buf[1] = 0; return buf; }
  if (code >= 0x59 && code <= 0x62) { snprintf(buf, sizeof buf, "F%d", code - 0x58); return buf; }
  snprintf(buf, sizeof buf, "0x%02X", code);
  return buf;
}

// ---------- switch state (active low) ----------
static bool sUp, sDown, sLeft, sRight, sFire, sKey;
static bool rawUp, rawDown, rawLeft, rawRight, rawFire, rawKey;
static unsigned long lastChange = 0;

// ---------- PlayStation controller (PSX) ----------
// Bit-banged clocked serial, LSB first, ~125 kHz. CMD/DATA are open-drain:
// drive low = OUTPUT/LOW, release = INPUT_PULLUP. ACK line not connected.
static bool psxPresent = false;
static bool psxAnalog = false;   // pad in analog mode (0x73) -> sticks valid
static uint16_t psxBtns = 0xFFFF;  // raw, active low
static uint8_t psxLX = 0x80, psxLY = 0x80, psxRX = 0x80, psxRY = 0x80;  // raw 0..255, center 0x80
static bool emuPsxOn = false;
static uint16_t emuPsxBtns = 0xFFFF;
static uint8_t emuPsxLX = 0x80, emuPsxLY = 0x80, emuPsxRX = 0x80, emuPsxRY = 0x80;

// PSX digital button bits (active low) in the 16-bit word:
// lo: 0 select, 1 L3, 2 R3, 3 start, 4 up, 5 right, 6 down, 7 left
// hi: 0 L2, 1 R2, 2 L1, 3 R1, 4 triangle, 5 circle, 6 cross, 7 square
#define PSX_L3       0x0002
#define PSX_R3       0x0004
#define PSX_SELECT   0x0001
#define PSX_START    0x0008
#define PSX_UP       0x0010
#define PSX_RIGHT    0x0020
#define PSX_DOWN     0x0040
#define PSX_LEFT     0x0080
#define PSX_L2       0x0100
#define PSX_R2       0x0200
#define PSX_L1       0x0400
#define PSX_R1       0x0800
#define PSX_TRIANGLE 0x1000
#define PSX_CIRCLE   0x2000
#define PSX_CROSS    0x4000
#define PSX_SQUARE   0x8000

static void psxCmdRelease() { pinMode(PIN_PSX_CMD, INPUT_PULLUP); }
static void psxCmdLow() { pinMode(PIN_PSX_CMD, OUTPUT); digitalWrite(PIN_PSX_CMD, LOW); }

static uint8_t psxTransfer(uint8_t out) {
  uint8_t in = 0;
  for (int b = 0; b < 8; b++) {
    if (out & (1 << b)) psxCmdRelease(); else psxCmdLow();
    digitalWrite(PIN_PSX_CLK, LOW);
    delayMicroseconds(4);
    pinMode(PIN_PSX_DATA, INPUT_PULLUP);
    if (digitalRead(PIN_PSX_DATA) == HIGH) in |= (1 << b);  // active low
    digitalWrite(PIN_PSX_CLK, HIGH);
    delayMicroseconds(4);
  }
  return in;
}

static void psxPoll() {
  pinMode(PIN_PSX_CLK, OUTPUT);
  digitalWrite(PIN_PSX_CLK, HIGH);
  psxCmdRelease();
  pinMode(PIN_PSX_ATT, OUTPUT);
  digitalWrite(PIN_PSX_ATT, LOW);
  delayMicroseconds(20);
  psxTransfer(0x01);          // "hello"
  uint8_t id = psxTransfer(0x42);  // poll
  psxTransfer(0x00);          // mode/rumble
  uint8_t lo = psxTransfer(0x00);
  uint8_t hi = psxTransfer(0x00);
  uint8_t rsx = 0x80, rsy = 0x80, lsx = 0x80, lsy = 0x80;
  if (id == 0x73) {           // analog mode: 4 more bytes = right stick X/Y, left stick X/Y
    rsx = psxTransfer(0x00);
    rsy = psxTransfer(0x00);
    lsx = psxTransfer(0x00);
    lsy = psxTransfer(0x00);
  }
  digitalWrite(PIN_PSX_ATT, HIGH);
  psxCmdRelease();
  if (id == 0xFF) { psxPresent = false; psxAnalog = false; psxBtns = 0xFFFF; return; }
  // first time we see the pad, switch it into analog mode (0x43 0x01)
  static bool psxConfigured = false;
  if (!psxConfigured) {
    psxConfigured = true;
    digitalWrite(PIN_PSX_ATT, LOW);
    delayMicroseconds(20);
    psxTransfer(0x01);
    psxTransfer(0x43);
    psxTransfer(0x01);  // analog mode on
    psxTransfer(0x00);
    psxTransfer(0x00);
    psxTransfer(0x00);
    psxTransfer(0x00);
    digitalWrite(PIN_PSX_ATT, HIGH);
    psxCmdRelease();
  }
  psxPresent = true;
  psxAnalog = (id == 0x73);
  psxBtns = (uint16_t)lo | ((uint16_t)hi << 8);
  psxLX = lsx; psxLY = lsy; psxRX = rsx; psxRY = rsy;
}

// PSX button (active-high) or 0
static bool psxDown(uint16_t mask) {
  uint16_t raw = emuPsxOn ? emuPsxBtns : psxBtns;
  return (raw & mask) == 0;  // active low
}

// ---------- emulation override (for debugging without hardware) ----------
// WS {"cmd":"emu","v":{"up":true,"fire":true,...}} or GET /api/emu?fire=1&up=1
// GET /api/emu?clear=1 (or {"cmd":"emu","v":"clear"}) returns to physical pins.
static bool emuOn = false;
static bool emuUp, emuDown, emuLeft, emuRight, emuFire, emuKey;
static bool emuHatOn = false;
static uint8_t emuHat = 0;  // raw hat override 0..8 (0 = neutral)

static void emuReset() { emuUp = emuDown = emuLeft = emuRight = emuFire = emuKey = false; emuHatOn = false; emuPsxOn = false; emuPsxBtns = 0xFFFF; emuPsxLX = emuPsxLY = emuPsxRX = emuPsxRY = 0x80; }

static void applyEmu(const String &k, bool v) {
  if (k == "up") emuUp = v; else if (k == "down") emuDown = v;
  else if (k == "left") emuLeft = v; else if (k == "right") emuRight = v;
  else if (k == "fire") emuFire = v; else if (k == "key") emuKey = v;
}

static bool readPin(uint8_t p) { return digitalRead(p) == LOW; }  // pressed = low

static uint8_t hatValue() {
  if (emuHatOn) return emuHat;
  // hat (HID convention, 1-based): 1=up 2=up-right 3=right 4=down-right 5=down
  // 6=down-left 7=left 8=up-left, 0=neutral
  if (sUp && sLeft) return 8;
  if (sUp && sRight) return 2;
  if (sDown && sLeft) return 6;
  if (sDown && sRight) return 4;
  if (sUp) return 1;
  if (sRight) return 3;
  if (sDown) return 5;
  if (sLeft) return 7;
  return 0;
}

// Reports are queued and sent one per loop pass: the interrupt-IN endpoint
// stays busy right after a send, so back-to-back sendReport() calls would
// silently drop the second report.
static KbdReport pendK = { 0, 0, { 0, 0, 0, 0, 0, 0 } };
static JoyReport pendJ = { 0, 0, 0, 0, 0, 0 };
static C64Report pendC = { 0, 0, 0, 0 };
static bool pendKSet = false, pendJSet = false, pendCSet = false;

static void sendReports(bool force) {
  KbdReport k = { 0, 0, { 0, 0, 0, 0, 0, 0 } };
  if (sKey) k.keys[0] = keyCode;
  // buttons: bit0 = C64 fire, bits 1..10 = PSX pad
  uint16_t btns = sFire ? 1 : 0;
  if (psxDown(PSX_CROSS))    btns |= 1 << 1;
  if (psxDown(PSX_CIRCLE))   btns |= 1 << 2;
  if (psxDown(PSX_SQUARE))   btns |= 1 << 3;
  if (psxDown(PSX_TRIANGLE)) btns |= 1 << 4;
  if (psxDown(PSX_L1))       btns |= 1 << 5;
  if (psxDown(PSX_R1))       btns |= 1 << 6;
  if (psxDown(PSX_L2))       btns |= 1 << 7;
  if (psxDown(PSX_R2))       btns |= 1 << 8;
  if (psxDown(PSX_SELECT))   btns |= 1 << 9;
  if (psxDown(PSX_START))    btns |= 1 << 10;
  if (psxDown(PSX_L3))       btns |= 1 << 12;
  if (psxDown(PSX_R3))       btns |= 1 << 13;
  if (emuPsxOn || psxAnalog)  btns |= 1 << 11;  // "analog" light/state
  if (sKey)                  btns |= 1 << 14;    // key switch mirrored, so the
                                                  // monitor (gamepad-only) sees it too
  // PSX hat from the d-pad (1-based, 0=neutral)
  uint8_t phat = 0;
  {
    bool u = psxDown(PSX_UP), d = psxDown(PSX_DOWN),
         l = psxDown(PSX_LEFT), r = psxDown(PSX_RIGHT);
    if (u && l) phat = 8; else if (u && r) phat = 2; else if (d && l) phat = 6;
    else if (d && r) phat = 4; else if (u) phat = 1; else if (r) phat = 3;
    else if (d) phat = 5; else if (l) phat = 7;
  }
  // X/Y = PSX left stick when the pad is in analog mode; Z/Rz = right stick
  int8_t ax = 0, ay = 0, az = 0, arz = 0;
  if (emuPsxOn || (psxPresent && psxAnalog)) {
    ax = (int8_t)((emuPsxOn ? emuPsxLX : psxLX) - 128);
    ay = (int8_t)((emuPsxOn ? emuPsxLY : psxLY) - 128);
    az = (int8_t)((emuPsxOn ? emuPsxRX : psxRX) - 128);
    arz = (int8_t)((emuPsxOn ? emuPsxRY : psxRY) - 128);
  }
  JoyReport j = { btns, phat, ax, ay, az, arz };
  // C64 stick on its own gamepad (report 3)
  C64Report c = { (uint8_t)(sFire ? 1 : 0), hatValue(),
                 (int8_t)(sLeft ? -127 : (sRight ? 127 : 0)),
                 (int8_t)(sUp ? -127 : (sDown ? 127 : 0)) };
  static KbdReport lastK; static JoyReport lastJ; static C64Report lastC; static bool first = true;
  if (force || first || memcmp(&k, &lastK, sizeof k) != 0) { pendK = k; pendKSet = true; }
  if (force || first || memcmp(&j, &lastJ, sizeof j) != 0) { pendJ = j; pendJSet = true; }
  if (force || first || memcmp(&c, &lastC, sizeof c) != 0) { pendC = c; pendCSet = true; }
  first = false; lastK = k; lastJ = j; lastC = c;
}

static void pumpReports() {
  if (usbHid.ready()) {  // interface 0: report 1 = keyboard, 2 = PSX gamepad
    if (pendKSet && usbHid.sendReport(1, &pendK, sizeof pendK)) pendKSet = false;
    else if (pendJSet && usbHid.sendReport(2, &pendJ, sizeof pendJ)) pendJSet = false;
  }
  if (hid2Up && usbHid2.ready() && pendCSet && usbHid2.sendReport(3, &pendC, sizeof pendC))
    pendCSet = false;
}

static void pollSwitches() {
  bool rUp = emuOn ? emuUp : readPin(PIN_JOY_UP),
       rDown = emuOn ? emuDown : readPin(PIN_JOY_DOWN),
       rLeft = emuOn ? emuLeft : readPin(PIN_JOY_LEFT),
       rRight = emuOn ? emuRight : readPin(PIN_JOY_RIGHT),
       rFire = emuOn ? emuFire : readPin(PIN_JOY_FIRE),
       rKey = emuOn ? emuKey : readPin(PIN_KEY);
  if (rUp != rawUp || rDown != rawDown || rLeft != rawLeft ||
      rRight != rawRight || rFire != rawFire || rKey != rawKey) {
    rawUp = rUp; rawDown = rDown; rawLeft = rLeft;
    rawRight = rRight; rawFire = rFire; rawKey = rKey;
    lastChange = millis();  // (re)start debounce window
  }
  if (millis() - lastChange >= 10) {  // stable for 10 ms -> accept
    if (rUp != sUp || rDown != sDown || rLeft != sLeft ||
        rRight != sRight || rFire != sFire || rKey != sKey) {
      sUp = rUp; sDown = rDown; sLeft = rLeft;
      sRight = rRight; sFire = rFire; sKey = rKey;
      sendReports(false);
      digitalWrite(PIN_LED, (sFire || sKey || sUp || sDown || sLeft || sRight) ? HIGH : LOW);
    }
  }
}

// ---------- serial: wifi credentials + app commands ----------
static String serialLine;
static void handleSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (serialLine.length()) {
        String line = serialLine;
        serialLine = "";
        if (!webSerialCommand(line)) {
          // app commands: "key <hidcode>" e.g. "key 44" or "key 0x2C"
          if (line.startsWith("key")) {
            String v = line.substring(3); v.trim();
            if (v.length()) {
              long code = v.startsWith("0x") || v.startsWith("0X")
                          ? strtol(v.c_str(), nullptr, 16) : v.toInt();
              if (code > 0 && code <= 0xFF) {
                keyCode = (uint8_t)code;
                keyPrefs.putUInt("code", keyCode);
                Serial.printf("[KEY] keycode set to 0x%02X (%s)\n", keyCode, keyName(keyCode));
                sendReports(true);
              }
            }
          }
        }
      }
    } else if (serialLine.length() < 160) serialLine += c;
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_JOY_UP, INPUT_PULLUP);
  pinMode(PIN_JOY_DOWN, INPUT_PULLUP);
  pinMode(PIN_JOY_LEFT, INPUT_PULLUP);
  pinMode(PIN_JOY_RIGHT, INPUT_PULLUP);
  pinMode(PIN_JOY_FIRE, INPUT_PULLUP);
  pinMode(PIN_KEY, INPUT_PULLUP);
  pinMode(PIN_PSX_CLK, OUTPUT); digitalWrite(PIN_PSX_CLK, HIGH);
  pinMode(PIN_PSX_ATT, OUTPUT); digitalWrite(PIN_PSX_ATT, HIGH);
  psxCmdRelease();
  pinMode(PIN_PSX_DATA, INPUT_PULLUP);
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);

  keyPrefs.begin("joykey", false);
  keyCode = (uint8_t)keyPrefs.getUInt("code", 0x2C);

  TinyUSBDevice.begin();
  usbHid.begin();   // keyboard + PSX gamepad (report 2)
  hid2Up = usbHid2.begin();  // C64 gamepad (report 3) on its own interface
  Serial.printf("[HID] main=%d second=%d\n", usbHid.isValid(), hid2Up);
  Serial.printf("[HID] composite keyboard+gamepad up, key=0x%02X (%s)\n",
                keyCode, keyName(keyCode));

  // same over HTTP for curl: GET /api/emu?fire=1&up=1 ... or /api/emu?clear=1
  // (extra routes must be registered BEFORE webBegin(), which wires them up)
  webAddRoute("/api/emu", HTTP_GET, [](AsyncWebServerRequest *req) {
    if (req->hasParam("clear")) {
      emuOn = false;
      emuReset();  // also drop any emulated PSX buttons/sticks, else they stick
    } else {
      emuOn = true;
      emuReset();  // each request sets the full emulated state
      const char *ks[] = { "up", "down", "left", "right", "fire", "key" };
      for (auto k : ks)
        if (req->hasParam(k)) applyEmu(k, req->getParam(k)->value() == "1");
      if (req->hasParam("hat")) { emuHatOn = true; emuHat = req->getParam("hat")->value().toInt() & 0xF; }
      if (req->hasParam("psx")) { emuPsxOn = true; emuPsxBtns = req->getParam("psx")->value().toInt() & 0xFFFF; }
      if (req->hasParam("lx")) { emuPsxOn = true; emuPsxLX = req->getParam("lx")->value().toInt() & 0xFF; }
      if (req->hasParam("ly")) { emuPsxOn = true; emuPsxLY = req->getParam("ly")->value().toInt() & 0xFF; }
      if (req->hasParam("rx")) { emuPsxOn = true; emuPsxRX = req->getParam("rx")->value().toInt() & 0xFF; }
      if (req->hasParam("ry")) { emuPsxOn = true; emuPsxRY = req->getParam("ry")->value().toInt() & 0xFF; }
    }
    sendReports(true);
    req->send(200, "application/json", webStatusJson());
  });

  webBegin();

  // emulate switches via websocket: {"cmd":"emu","v":{"fire":true,"up":true}} or "clear"
  webOnCommand([](JsonObject cmd) {
    String c = cmd["cmd"] | "";
    if (c == "emu") {
      JsonVariant v = cmd["v"];
      if (v.is<const char *>() && String(v.as<const char *>()) == "clear") {
        emuOn = false;
        emuReset();  // also drop any emulated PSX buttons/sticks, else they stick
      } else if (v.is<JsonObject>()) {
        emuOn = true;
        emuReset();  // each command sets the full emulated state
        JsonObject o = v.as<JsonObject>();
        for (JsonPair kv : o) {
          String key = kv.key().c_str();
          if (key == "hat") { emuHatOn = true; emuHat = kv.value().as<int>() & 0xF; }
          else if (key == "psx") { emuPsxOn = true; emuPsxBtns = kv.value().as<int>() & 0xFFFF; }
          else if (key == "lx") { emuPsxOn = true; emuPsxLX = kv.value().as<int>() & 0xFF; }
          else if (key == "ly") { emuPsxOn = true; emuPsxLY = kv.value().as<int>() & 0xFF; }
          else if (key == "rx") { emuPsxOn = true; emuPsxRX = kv.value().as<int>() & 0xFF; }
          else if (key == "ry") { emuPsxOn = true; emuPsxRY = kv.value().as<int>() & 0xFF; }
          else applyEmu(key, kv.value().as<bool>());
        }
      }
      sendReports(true);
    }
  });

  // programmable key via websocket: {"cmd":"key","v":<hid keycode>}
  webOnCommand([](JsonObject cmd) {
    String c = cmd["cmd"] | "";
    if (c == "key" && cmd["v"].is<int>()) {
      int v = cmd["v"].as<int>();
      if (v > 0 && v <= 0xFF) {
        keyCode = (uint8_t)v;
        keyPrefs.putUInt("code", keyCode);
        sendReports(true);
        JsonDocument d;
        d["type"] = "ack"; d["cmd"] = "key"; d["code"] = keyCode; d["name"] = keyName(keyCode);
        String s; serializeJson(d, s);
        webWsSendTo(webWsCurrentClient(), s);
        Serial.printf("[KEY] keycode set to 0x%02X (%s)\n", keyCode, keyName(keyCode));
      }
    }
  });

  // switch states in every status broadcast / /api/status
  webOnStatus([](JsonObject o) {
    JsonObject joy = o["joy"].to<JsonObject>();
    joy["up"] = sUp; joy["down"] = sDown; joy["left"] = sLeft;
    joy["right"] = sRight; joy["fire"] = sFire;
    joy["emu"] = emuOn;
    JsonObject key = o["key"].to<JsonObject>();
    key["pressed"] = sKey;
    key["code"] = keyCode;
    key["name"] = keyName(keyCode);
    o["keycode"] = keyCode;
    JsonObject psx = o["psx"].to<JsonObject>();
    psx["present"] = emuPsxOn || psxPresent;
    psx["up"] = psxDown(PSX_UP); psx["down"] = psxDown(PSX_DOWN);
    psx["left"] = psxDown(PSX_LEFT); psx["right"] = psxDown(PSX_RIGHT);
    psx["cross"] = psxDown(PSX_CROSS); psx["circle"] = psxDown(PSX_CIRCLE);
    psx["square"] = psxDown(PSX_SQUARE); psx["triangle"] = psxDown(PSX_TRIANGLE);
    psx["l1"] = psxDown(PSX_L1); psx["r1"] = psxDown(PSX_R1);
    psx["l2"] = psxDown(PSX_L2); psx["r2"] = psxDown(PSX_R2);
    psx["select"] = psxDown(PSX_SELECT); psx["start"] = psxDown(PSX_START);
    psx["raw"] = emuPsxOn ? emuPsxBtns : psxBtns;
    psx["analog"] = emuPsxOn || psxAnalog;
    psx["lx"] = emuPsxOn ? emuPsxLX : psxLX;
    psx["ly"] = emuPsxOn ? emuPsxLY : psxLY;
    psx["rx"] = emuPsxOn ? emuPsxRX : psxRX;
    psx["ry"] = emuPsxOn ? emuPsxRY : psxRY;
  });
}

void loop() {
  webLoop();
  handleSerial();
  pollSwitches();
  pumpReports();
  // poll the PSX pad at ~50 Hz (each poll blocks ~1 ms while bit-banging)
  static unsigned long lastPsx = 0;
  if (!emuPsxOn && millis() - lastPsx >= 20) {
    lastPsx = millis();
    psxPoll();
    sendReports(false);
  }
  // re-send reports every second so a host that enumerated after boot gets state
  static unsigned long lastResend = 0;
  if (millis() - lastResend >= 1000) {
    lastResend = millis();
    sendReports(true);
  }
}
