#include "webserver.h"
#include "version.h"
#include "generated/web_assets.h"
#include <WiFi.h>
#include <ESPmDNS.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <Update.h>
#include <time.h>
#include <vector>

static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");
static uint32_t wsCurClient = 0;  // client currently being served in onWsEvent
static DNSServer dnsServer;
static Preferences prefs;
static WebSettings settings;
static bool portalMode = false;

static std::vector<std::pair<TickUnit, TickCallback>> tickRegs;
static std::vector<WsClientCallback> wsConnectCbs, wsDisconnectCbs;
static std::vector<WsMessageCallback> wsMessageCbs;
static std::vector<CommandCallback> commandCbs;
static std::vector<StatusCallback> statusCbs;
static std::vector<std::pair<String, std::pair<WebRequestMethodComposite, ArRequestHandlerFunction>>> extraRoutes;

static struct tm prevTm;
static bool havePrevTm = false;
static int prevDst = -1;
static unsigned long lastTickCheck = 0;
static String postBody;

// ---------- settings ----------
static void loadSettings() {
  prefs.begin("web", true);
  settings.hostname = prefs.getString("host", settings.hostname);
  settings.ntp = prefs.getString("ntp", settings.ntp);
  settings.tz = prefs.getString("tz", settings.tz);
  settings.wifiSsid = prefs.getString("ssid", "");
  settings.wifiPass = prefs.getString("pass", "");
  settings.landcode = prefs.getString("land", "");
  settings.city = prefs.getString("city", "");
  settings.lat = prefs.getFloat("lat", 0.0f);
  settings.lon = prefs.getFloat("lon", 0.0f);
  prefs.end();
}

const WebSettings &webSettings() { return settings; }

bool webSaveSettings(const WebSettings &s) {
  if (!prefs.begin("web", false)) return false;
  prefs.putString("host", s.hostname);
  prefs.putString("ntp", s.ntp);
  prefs.putString("tz", s.tz);
  prefs.putString("ssid", s.wifiSsid);
  prefs.putString("pass", s.wifiPass);
  prefs.putString("land", s.landcode);
  prefs.putString("city", s.city);
  prefs.putFloat("lat", s.lat);
  prefs.putFloat("lon", s.lon);
  prefs.end();
  settings = s;
  return true;
}

// ---------- mDNS ----------
// announce http://<hostname>.local/ (rule 15). ESPmDNS is a core library.
// Called from webApplySettings(), which webBegin() runs after startWifi(), so
// this covers STA and portal mode; a hostname change re-announces live.
static String mdnsHost;
static void startMdns() {
  if (mdnsHost == settings.hostname) return;
  if (mdnsHost.length()) MDNS.end();
  if (MDNS.begin(settings.hostname.c_str())) {
    MDNS.addService("http", "tcp", 80);
    mdnsHost = settings.hostname;
    Serial.printf("[MDNS] announced http://%s.local/\n", settings.hostname.c_str());
  } else {
    Serial.printf("[MDNS] begin failed for '%s'\n", settings.hostname.c_str());
  }
}

void webApplySettings() {
  WiFi.setHostname(settings.hostname.c_str());
  startMdns();
  // configTime() first: with zero offsets it resets the TZ env var, so our
  // POSIX TZ (zones.csv) must be applied AFTER it, otherwise time shows UTC
  if (WiFi.status() == WL_CONNECTED && settings.ntp.length())
    configTime(0, 0, settings.ntp.c_str());
  setenv("TZ", settings.tz.c_str(), 1);
  tzset();
}

// ---------- assets ----------
static const WebAsset *findAsset(const String &path) {
  for (int i = 0; i < web_assets_count; i++)
    if (path == web_assets[i].path) return &web_assets[i];
  return nullptr;
}

static void serveAsset(AsyncWebServerRequest *req, const WebAsset *a) {
  AsyncWebServerResponse *res = new AsyncProgmemResponse(200, a->type, a->data, a->len);
  res->addHeader("Content-Encoding", "gzip");
  res->addHeader("Cache-Control", "no-cache");
  req->send(res);
}

// ---------- status ----------
String webStatusJson() {
  JsonDocument doc;
  doc["type"] = "status";  // so ws pushes/broadcasts are handled as status by the web UI
  doc["app"] = APP_NAME;
  doc["version"] = APP_VERSION;
  doc["build"] = APP_BUILD;
  doc["hostname"] = settings.hostname;
  doc["mode"] = portalMode ? "portal" : "sta";
  doc["ip"] = WiFi.localIP().toString();
  doc["apIp"] = WiFi.softAPIP().toString();
  doc["ssid"] = WiFi.SSID();
  doc["wifiSsid"] = settings.wifiSsid;  // stored creds, shown in the settings modal
  doc["wifiPass"] = settings.wifiPass;  // NOTE: exposes the PSK on the LAN - fine for a hobby device
  doc["tz"] = settings.tz;
  doc["ntp"] = settings.ntp;
  doc["landcode"] = settings.landcode;
  doc["city"] = settings.city;
  doc["lat"] = (double)settings.lat;
  doc["lon"] = (double)settings.lon;
  doc["uptime"] = millis() / 1000;
  doc["heap"] = ESP.getFreeHeap();
  time_t t = time(nullptr);
  if (t > 100000) {
    struct tm tmv; localtime_r(&t, &tmv);
    char buf[32]; strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &tmv);
    doc["time"] = buf;
    doc["dst"] = tmv.tm_isdst;
  }
  for (auto &cb : statusCbs) cb(doc.as<JsonObject>());
  String out; serializeJson(doc, out);
  return out;
}

// send a text frame to one specific ws client (0 = none); e.g. per-command acks
void webWsSendTo(uint32_t clientId, const String &msg) {
  if (!clientId) return;
  AsyncWebSocketClient *c = ws.client(clientId);
  if (c) c->text(msg);
}
uint32_t webWsCurrentClient() { return wsCurClient; }

void webBroadcast(const String &msg) {
  if (ws.count() > 0) ws.textAll(msg);
}

// ---------- websocket ----------
static void onWsEvent(AsyncWebSocket *s, AsyncWebSocketClient *client, AwsEventType type,
                      void *arg, uint8_t *data, size_t len) {
  if (type == WS_EVT_CONNECT) {
    Serial.printf("[WS] client %u connected (%u total)\n", client->id(), ws.count());
    for (auto &cb : wsConnectCbs) cb(client->id());
    client->text(webStatusJson());
  } else if (type == WS_EVT_DISCONNECT) {
    if (wsCurClient == client->id()) wsCurClient = 0;
    Serial.printf("[WS] client %u disconnected\n", client->id());
    for (auto &cb : wsDisconnectCbs) cb(client->id());
  } else if (type == WS_EVT_DATA) {
    AwsFrameInfo *info = (AwsFrameInfo *)arg;
    // Reassemble text messages that arrive split over several TCP packets
    // (WS_EVT_DATA fires per fragment; info->index>0 for continuations).
    // Needed for larger client->server messages, e.g. chunked file uploads.
    static uint32_t rxClient = 0;
    static String rxBuf;
    if (info->opcode == WS_TEXT || info->opcode == WS_BINARY) {
      if (info->index == 0) { rxClient = client->id(); rxBuf = ""; }
      if (client->id() == rxClient) rxBuf.concat((const char *)data, len);
      if (!info->final) return;
      if (info->opcode != WS_TEXT) return;
      data = (uint8_t *)rxBuf.c_str();
      len = rxBuf.length();
    } else {
      return;
    }
    {
      JsonDocument doc;
      if (deserializeJson(doc, data, len) == DeserializationError::Ok) {
        wsCurClient = client->id();
        for (auto &cb : wsMessageCbs) cb(client->id(), doc.as<JsonObject>());
        if (doc["cmd"].is<const char *>()) {
          String cmd = doc["cmd"].as<String>();
          // built-in commands (boilerplate - every project gets these, no app code needed):
          if (cmd == "ping") {  // heartbeat from the web UI -> pong to the requester
            JsonDocument d; d["type"] = "pong"; d["uptime"] = millis() / 1000;
            String s; serializeJson(d, s);
            client->text(s);
          } else if (cmd == "hello" || cmd == "status") {
            // full status incl. "type":"status" and app/version/build, to the requester
            // (also pushed automatically on every WS_EVT_CONNECT)
            client->text(webStatusJson());
          }
          for (auto &cb : commandCbs) cb(doc.as<JsonObject>());
        }
      }
    }
  }
}

void webOnWsConnect(WsClientCallback cb) { wsConnectCbs.push_back(cb); }
void webOnWsDisconnect(WsClientCallback cb) { wsDisconnectCbs.push_back(cb); }
void webOnWsMessage(WsMessageCallback cb) { wsMessageCbs.push_back(cb); }
void webOnCommand(CommandCallback cb) { commandCbs.push_back(cb); }
void webOnStatus(StatusCallback cb) { statusCbs.push_back(cb); }

// ---------- ticks ----------
void webOnTick(TickUnit u, TickCallback cb) { tickRegs.push_back({u, cb}); }

static void checkTicks() {
  time_t t = time(nullptr);
  if (t < 100000) return;  // time not synced yet
  struct tm tmv;
  localtime_r(&t, &tmv);
  if (!havePrevTm) { prevTm = tmv; prevDst = tmv.tm_isdst; havePrevTm = true; return; }
  for (auto &r : tickRegs) {
    bool fire = false;
    switch (r.first) {
      case TickUnit::Second: fire = tmv.tm_sec != prevTm.tm_sec; break;
      case TickUnit::Minute: fire = tmv.tm_min != prevTm.tm_min; break;
      case TickUnit::Hour:   fire = tmv.tm_hour != prevTm.tm_hour; break;
      case TickUnit::Day:    fire = tmv.tm_mday != prevTm.tm_mday; break;
      case TickUnit::Week:   fire = tmv.tm_wday != prevTm.tm_wday; break;
      case TickUnit::Month:  fire = tmv.tm_mon != prevTm.tm_mon; break;
      case TickUnit::Year:   fire = tmv.tm_year != prevTm.tm_year; break;
      case TickUnit::DstChange: fire = tmv.tm_isdst != prevDst; break;
    }
    if (fire) r.second(tmv);
  }
  prevTm = tmv;
  prevDst = tmv.tm_isdst;
  havePrevTm = true;
}

// ---------- routes ----------
void webAddRoute(const String &uri, WebRequestMethodComposite method, ArRequestHandlerFunction onRequest) {
  extraRoutes.push_back({uri, {method, onRequest}});
}

// dispatch one {"cmd":...,"v":...} message to all command callbacks
template <typename T>
static void fireCmd(const char *cmd, const T &v) {
  JsonDocument d;
  d["cmd"] = cmd;
  d["v"] = v;
  for (auto &cb : commandCbs) cb(d.as<JsonObject>());
}

static void bodyHandler(AsyncWebServerRequest *req, uint8_t *data, size_t len, size_t index, size_t total) {
  if (index == 0) postBody = "";
  postBody.concat((const char *)data, len);
}

static void setupRoutes() {
  // assets (gzipped PROGMEM); in portal mode unknown paths redirect to /
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *req) {
    const WebAsset *a = findAsset("/");
    if (a) serveAsset(req, a); else req->send(404);
  });
  // note: /zones.csv, /cities.csv and any other file dropped into html/ are served
  // by the onNotFound asset fallback below (gzipped from PROGMEM)

  server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest *req) {
    req->send(200, "application/json", webStatusJson());
  });

  server.on("/api/settings", HTTP_POST, [](AsyncWebServerRequest *req) {
    JsonDocument doc;
    if (deserializeJson(doc, postBody) != DeserializationError::Ok) {
      req->send(400, "application/json", "{\"ok\":false,\"err\":\"bad json\"}");
      return;
    }
    WebSettings s = settings;
    if (doc["hostname"].is<const char *>()) s.hostname = doc["hostname"].as<String>();
    if (doc["ntp"].is<const char *>()) s.ntp = doc["ntp"].as<String>();
    if (doc["tz"].is<const char *>()) s.tz = doc["tz"].as<String>();
    if (doc["landcode"].is<const char *>()) s.landcode = doc["landcode"].as<String>();
    if (doc["city"].is<const char *>()) s.city = doc["city"].as<String>();
    if (doc["lat"].is<double>()) s.lat = doc["lat"].as<float>();
    if (doc["lon"].is<double>()) s.lon = doc["lon"].as<float>();
    bool ok = webSaveSettings(s);
    webApplySettings();
    req->send(ok ? 200 : 500, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
  }, NULL, bodyHandler);

  server.on("/api/wifi", HTTP_POST, [](AsyncWebServerRequest *req) {
    JsonDocument doc;
    if (deserializeJson(doc, postBody) == DeserializationError::Ok) {
      WebSettings s = settings;
      String ssid = doc["ssid"] | "";
      String pass = doc["pass"] | "";
      if (ssid.length()) s.wifiSsid = ssid;  // empty field = keep current
      if (pass.length()) s.wifiPass = pass;
      webSaveSettings(s);
      req->send(200, "application/json", "{\"ok\":true}");
      delay(300);
      ESP.restart();
      return;
    }
    req->send(400, "application/json", "{\"ok\":false}");
  }, NULL, bodyHandler);

  server.on("/api/scan", HTTP_GET, [](AsyncWebServerRequest *req) {
    int n = WiFi.scanNetworks(true, true);
    // async scan: poll briefly
    unsigned long start = millis();
    while (n == WIFI_SCAN_RUNNING && millis() - start < 4000) { delay(50); n = WiFi.scanComplete(); }
    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    if (n > 0) {
      for (int i = 0; i < n && i < 20; i++) {
        JsonObject o = arr.add<JsonObject>();
        o["ssid"] = WiFi.SSID(i);
        o["rssi"] = WiFi.RSSI(i);
        o["open"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
      }
    }
    String out; serializeJson(doc, out);
    req->send(200, "application/json", out);
  });

  // OTA firmware update: POST /api/ota with the raw firmware .bin as body.
  // Streams into the next OTA partition via the Update lib, then reboots into it.
  server.on("/api/ota", HTTP_POST, [](AsyncWebServerRequest *req) {
    if (!Update.hasError() && Update.isFinished()) {
      req->send(200, "application/json", "{\"ok\":true}");
      Serial.println("[OTA] update complete, rebooting");
      delay(500);
      ESP.restart();
    } else {
      String msg = Update.hasError() ? String("{\"ok\":false,\"err\":\"") + Update.errorString() + "\"}"
                                    : "{\"ok\":false,\"err\":\"incomplete\"}";
      req->send(500, "application/json", msg);
    }
  }, NULL, [](AsyncWebServerRequest *req, uint8_t *data, size_t len, size_t index, size_t total) {
    if (index == 0) {
      Serial.printf("[OTA] receiving %u bytes\n", (unsigned)total);
      if (!Update.begin(total ? (int)total : UPDATE_SIZE_UNKNOWN, U_FLASH))
        Serial.printf("[OTA] begin failed: %s\n", Update.errorString());
    }
    if (!Update.hasError() && Update.write(data, len) != len)
      Serial.printf("[OTA] write failed: %s\n", Update.errorString());
    if (index + len == total) {
      if (Update.end(true)) Serial.printf("[OTA] flashed %u bytes OK\n", (unsigned)total);
      else Serial.printf("[OTA] end failed: %s\n", Update.errorString());
    }
  });

  // convenience HTTP control of the demo display: /api/display?scene=3&lock=1&bright=200&text=hi
  // (each present param is dispatched as its own command, so they can be combined)
  server.on("/api/display", HTTP_GET, [](AsyncWebServerRequest *req) {
    if (req->hasParam("scene")) fireCmd("scene", req->getParam("scene")->value().toInt());
    if (req->hasParam("lock")) fireCmd("lock", req->getParam("lock")->value().toInt());
    if (req->hasParam("bright")) fireCmd("bright", req->getParam("bright")->value().toInt());
    if (req->hasParam("text")) fireCmd("text", req->getParam("text")->value());
    req->send(200, "application/json", webStatusJson());
  });

  for (auto &r : extraRoutes) server.on(r.first.c_str(), r.second.first, r.second.second);

  ws.onEvent(onWsEvent);
  server.addHandler(&ws);

  if (portalMode) {
    dnsServer.start(53, "*", WiFi.softAPIP());
    Serial.printf("[WEB] captive portal on http://%s/\n", WiFi.softAPIP().toString().c_str());
  }
  // serve any asset from html/ (zones.csv, cities.csv, bitmaps, ...) gzipped from
  // PROGMEM; in portal mode unknown paths redirect to / (captive portal)
  server.onNotFound([](AsyncWebServerRequest *req) {
    if (req->method() == HTTP_GET) {
      const WebAsset *a = findAsset(req->url().c_str());
      if (a) { serveAsset(req, a); return; }
    }
    if (portalMode) {
      AsyncWebServerResponse *res = req->beginResponse(302, "text/plain", "");
      res->addHeader("Location", "http://" + WiFi.softAPIP().toString() + "/");
      req->send(res);
      return;
    }
    req->send(404, "text/plain", "Not found");
  });

  server.begin();
  Serial.println("[WEB] HTTP server started on :80, ws on /ws");
}

// ---------- wifi / portal ----------
static void startWifi() {
  if (settings.wifiSsid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.setHostname(settings.hostname.c_str());
    WiFi.begin(settings.wifiSsid.c_str(), settings.wifiPass.c_str());
    Serial.printf("[WIFI] connecting to %s", settings.wifiSsid.c_str());
    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 10000) { delay(200); Serial.print("."); }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      portalMode = false;
      Serial.printf("[WIFI] connected, IP %s\n", WiFi.localIP().toString().c_str());
      return;
    }
    Serial.println("[WIFI] connect failed -> portal mode");
  }
  portalMode = true;
  WiFi.mode(WIFI_AP);
  String apName = settings.hostname.length() ? settings.hostname : String("ESP32-") + String((uint32_t)ESP.getEfuseMac(), HEX);
  WiFi.softAP(apName.c_str());
  WiFi.setHostname(settings.hostname.c_str());
  Serial.printf("[WIFI] AP %s started\n", apName.c_str());
}

// ---------- serial wifi credentials ----------
// extract one token starting at pos (skips leading spaces; honors "quoted" tokens)
static String nextToken(const String &s, size_t &pos) {
  while (pos < s.length() && (s[pos] == ' ' || s[pos] == '\t')) pos++;
  String tok;
  if (pos < s.length() && s[pos] == '"') {
    pos++;
    while (pos < s.length() && s[pos] != '"') tok += s[pos++];
    if (pos < s.length()) pos++;  // skip closing quote
  } else {
    while (pos < s.length() && s[pos] != ' ' && s[pos] != '\t') tok += s[pos++];
  }
  return tok;
}

bool webSerialCommand(const String &line) {
  String l = line;
  l.trim();
  if (!l.startsWith("wifi")) return false;
  if (l.length() > 4 && l[4] != ' ' && l[4] != '\t') return false;  // not the wifi command
  size_t pos = 4;
  String ssid = nextToken(l, pos);
  if (ssid.length() == 0) {
    Serial.printf("[WIFI] stored ssid='%s' mode=%s\n",
                  settings.wifiSsid.length() ? settings.wifiSsid.c_str() : "(none)",
                  portalMode ? "portal" : "sta");
    Serial.println("[WIFI] usage: wifi \"<ssid>\" \"<pass>\"  |  wifi clear");
    return true;
  }
  if (ssid == "clear") {
    WebSettings s = settings;
    s.wifiSsid = "";
    s.wifiPass = "";
    webSaveSettings(s);
    Serial.println("[WIFI] credentials cleared, rebooting into portal mode");
    delay(300);
    ESP.restart();
    return true;
  }
  String pass = nextToken(l, pos);
  WebSettings s = settings;
  s.wifiSsid = ssid;
  s.wifiPass = pass;
  webSaveSettings(s);
  Serial.printf("[WIFI] credentials saved for '%s', rebooting to connect\n", ssid.c_str());
  delay(300);
  ESP.restart();
  return true;
}

// ---------- begin / loop ----------
void webBegin() {
  loadSettings();
  startWifi();
  webApplySettings();
  setupRoutes();
  // broadcast status every second (driven by the Second tick)
  webOnTick(TickUnit::Second, [](const struct tm &) {
    static unsigned long lastBcast = 0;
    if (millis() - lastBcast >= 1000) { lastBcast = millis(); webBroadcast(webStatusJson()); }
  });
}

void webLoop() {
  ws.cleanupClients();
  unsigned long now = millis();
  if (now - lastTickCheck >= 200) { lastTickCheck = now; checkTicks(); }
}

bool webIsPortalMode() { return portalMode; }
