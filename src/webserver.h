// Reusable ESP web stack: AsyncWebServer + WebSockets, NVS settings,
// NTP + POSIX timezone, captive portal, time "tick" callbacks, mDNS
// (http://<hostname>.local/, see SKILL.md rule 15).
// Canonical copy lives in .vibe/skills/esp-web/snippets/esp32-s3/ - copy from there.
#pragma once
#include <Arduino.h>
#include <functional>
#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>

// time tick units; register with webOnTick()
enum class TickUnit { Second, Minute, Hour, Day, Week, Month, Year, DstChange };
using TickCallback = std::function<void(const struct tm &now)>;

using WsClientCallback = std::function<void(uint32_t clientNum)>;
using WsMessageCallback = std::function<void(uint32_t clientNum, JsonObject msg)>;
using CommandCallback = std::function<void(JsonObject cmd)>;          // {"cmd":"scene","v":2}
using StatusCallback = std::function<void(JsonObject status)>;        // add app-specific fields

struct WebSettings {
  String hostname = "c64io";
  String ntp = "pool.ntp.org";
  String tz = "UTC0";  // POSIX TZ string, see zones.csv
  String wifiSsid = "";
  String wifiPass = "";
  String landcode = "";  // ISO-3166 alpha-2/3 country code, e.g. "NL" (location / future weather)
  String city = "";      // city name, e.g. "Amsterdam"
  float lat = 0.0f;      // optional explicit coordinates; 0,0 = unset (resolve from city via html/cities.csv)
  float lon = 0.0f;
};

void webBegin();                       // load settings, connect WiFi (or start portal), start server/ws/ntp/ticks
void webLoop();                        // call from loop(): ws cleanup + tick processing

const WebSettings &webSettings();
bool webSaveSettings(const WebSettings &s);   // persist to NVS (Preferences)
void webApplySettings();                      // hostname, TZ, NTP
bool webIsPortalMode();                       // true when running as AP captive portal
String webStatusJson();                       // JSON status incl. app name/version/build

void webBroadcast(const String &msg);         // send text to all ws clients
void webWsSendTo(uint32_t clientId, const String &msg);  // send text frame to one ws client
uint32_t webWsCurrentClient();                // ws client currently handled (0 = none)
void webOnTick(TickUnit u, TickCallback cb);
void webOnWsConnect(WsClientCallback cb);
void webOnWsDisconnect(WsClientCallback cb);
void webOnWsMessage(WsMessageCallback cb);
void webOnCommand(CommandCallback cb);        // handle {"cmd":...} ws messages
void webOnStatus(StatusCallback cb);          // extend /api/status + ws status broadcast

// Built-in ws commands handled by webserver.cpp itself (used by the html/app.js
// boilerplate, no app code needed):
//   {"cmd":"ping"}                    -> {"type":"pong","uptime":...} to the requesting client
//   {"cmd":"hello"} / {"cmd":"status"} -> full status JSON (with "type":"status" and
//                                         app/version/build) to the requesting client
// A status JSON is also pushed to every client on WS connect and broadcast once per
// second. The web UI reloads the page once when app|version|build changes (firmware
// update + reboot), so it always serves the freshly embedded assets.

// expansion point: register extra HTTP routes without touching webserver.cpp
void webAddRoute(const String &uri, WebRequestMethodComposite method, ArRequestHandlerFunction onRequest);

// Included endpoints besides /, /api/* and /ws:
//   GET  /<any file in html/>   -> gzipped from PROGMEM (zones.csv, cities.csv, ...)
//   POST /api/ota               -> OTA firmware upload (raw .bin body), reboots on success

// serial wifi credentials: call once per received serial line (from the app's
// serial handler). Handles:
//   wifi                      -> show stored SSID + usage
//   wifi "<ssid>" "<pass>"    -> store creds in NVS and reboot into STA mode
//   wifi clear                -> erase creds and reboot into portal mode
// Returns true when the line was consumed.
bool webSerialCommand(const String &line);
