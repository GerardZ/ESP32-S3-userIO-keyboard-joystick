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
static const uint8_t PIN_LED       = 48;  // onboard RGB LED (activity)

// ---------- HID composite descriptor: keyboard (report 1) + gamepad (report 2) ----------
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
  0x85, 0x02,        //   Report ID (2)
  0x05, 0x09,        //   Usage Page (Buttons)
  0x19, 0x01,        //   Usage Minimum (Button 1 = fire)
  0x29, 0x01,        //   Usage Maximum (1)
  0x15, 0x00,        //   Logical Minimum (0)
  0x25, 0x01,        //   Logical Maximum (1)
  0x75, 0x01,        //   Report Size (1)
  0x95, 0x01,        //   Report Count (1)
  0x81, 0x02,        //   Input (fire button)
  0x95, 0x07,        //   Report Count (7)
  0x75, 0x01,        //   Report Size (1)
  0x81, 0x01,        //   Input (Const, pad to byte)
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
  0x15, 0x81,        //   Logical Minimum (-127)
  0x25, 0x7F,        //   Logical Maximum (127)
  0x75, 0x08,        //   Report Size (8)
  0x95, 0x02,        //   Report Count (2)
  0x81, 0x02,        //   Input (X, Y)
  0xC0               // End Collection
};

static Adafruit_USBD_HID usbHid(hid_report_desc, sizeof(hid_report_desc),
                                HID_ITF_PROTOCOL_NONE, 1, false);

// report layouts
struct KbdReport { uint8_t modifier; uint8_t reserved; uint8_t keys[6]; };
struct JoyReport { uint8_t buttons; uint8_t hat; int8_t x; int8_t y; };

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

// ---------- emulation override (for debugging without hardware) ----------
// WS {"cmd":"emu","v":{"up":true,"fire":true,...}} or GET /api/emu?fire=1&up=1
// GET /api/emu?clear=1 (or {"cmd":"emu","v":"clear"}) returns to physical pins.
static bool emuOn = false;
static bool emuUp, emuDown, emuLeft, emuRight, emuFire, emuKey;
static bool emuHatOn = false;
static uint8_t emuHat = 0;  // raw hat override 0..8 (0 = neutral)

static void emuReset() { emuUp = emuDown = emuLeft = emuRight = emuFire = emuKey = false; emuHatOn = false; }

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
static JoyReport pendJ = { 0, 0, 0, 0 };
static bool pendKSet = false, pendJSet = false;

static void sendReports(bool force) {
  KbdReport k = { 0, 0, { 0, 0, 0, 0, 0, 0 } };
  if (sKey) k.keys[0] = keyCode;
  JoyReport j = { (uint8_t)(sFire ? 1 : 0), hatValue(),
                  (int8_t)(sLeft ? -127 : (sRight ? 127 : 0)),
                  (int8_t)(sUp ? -127 : (sDown ? 127 : 0)) };
  static KbdReport lastK; static JoyReport lastJ; static bool first = true;
  if (force || first || memcmp(&k, &lastK, sizeof k) != 0) { pendK = k; pendKSet = true; }
  if (force || first || memcmp(&j, &lastJ, sizeof j) != 0) { pendJ = j; pendJSet = true; }
  first = false; lastK = k; lastJ = j;
}

static void pumpReports() {
  if (!usbHid.ready()) return;
  if (pendKSet && usbHid.sendReport(1, &pendK, sizeof pendK)) pendKSet = false;
  if (pendJSet && usbHid.sendReport(2, &pendJ, sizeof pendJ)) pendJSet = false;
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
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);

  keyPrefs.begin("joykey", false);
  keyCode = (uint8_t)keyPrefs.getUInt("code", 0x2C);

  TinyUSBDevice.begin();
  usbHid.begin();
  Serial.printf("[HID] composite keyboard+gamepad up, key=0x%02X (%s)\n",
                keyCode, keyName(keyCode));

  // same over HTTP for curl: GET /api/emu?fire=1&up=1 ... or /api/emu?clear=1
  // (extra routes must be registered BEFORE webBegin(), which wires them up)
  webAddRoute("/api/emu", HTTP_GET, [](AsyncWebServerRequest *req) {
    if (req->hasParam("clear")) {
      emuOn = false;
    } else {
      emuOn = true;
      emuReset();  // each request sets the full emulated state
      const char *ks[] = { "up", "down", "left", "right", "fire", "key" };
      for (auto k : ks)
        if (req->hasParam(k)) applyEmu(k, req->getParam(k)->value() == "1");
      if (req->hasParam("hat")) { emuHatOn = true; emuHat = req->getParam("hat")->value().toInt() & 0xF; }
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
      } else if (v.is<JsonObject>()) {
        emuOn = true;
        emuReset();  // each command sets the full emulated state
        JsonObject o = v.as<JsonObject>();
        for (JsonPair kv : o) {
          if (String(kv.key().c_str()) == "hat") { emuHatOn = true; emuHat = kv.value().as<int>() & 0xF; }
          else applyEmu(kv.key().c_str(), kv.value().as<bool>());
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
  });
}

void loop() {
  webLoop();
  handleSerial();
  pollSwitches();
  pumpReports();
  // re-send reports every second so a host that enumerated after boot gets state
  static unsigned long lastResend = 0;
  if (millis() - lastResend >= 1000) {
    lastResend = millis();
    sendReports(true);
  }
}
