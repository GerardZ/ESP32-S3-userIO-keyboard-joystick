// Vanilla JS frontend for the ESP web UI. Talks to the ESP over WebSocket (/ws)
// and HTTP JSON APIs (/api/status, /api/settings, /api/wifi, /api/scan).
//
// ===== BOILERPLATE: websocket connection manager + firmware-check reload =====
// - auto-reconnect with exponential backoff (1 s .. 5 s cap), single timer
// - heartbeat: sends {"cmd":"ping"} every 1-2 s; if no frame arrived for 6 s the
//   socket is considered dead and re-established; a socket that opened but never
//   delivered a frame within 4 s (half-open) is force-reconnected too
// - if the socket never opens at all, fall back to HTTP polling of /api/status
//   every 2 s so the UI keeps working (commands still go over ws when it recovers)
// - reconnects immediately when the tab becomes visible again
// - any uncaught JS error is shown as a red badge (#jserr) top-right
// - firmware check: every status carries app|version|build; when it changes
//   (device rebooted after an upload), the page reloads ONCE so the freshly
//   embedded assets are loaded
// NOTE: no modern-only syntax (??, optional chaining) - must parse in old browsers
// Firmware side (webserver.cpp, built-in): "ping" -> {"type":"pong"},
// "hello"/"status" -> full status JSON, status pushed on every ws connect and
// broadcast 1x/s; every status JSON has "type":"status".
// App-specific status UI: register webOnStatus(fn) - fn(m) is called per status.
"use strict";
// surface any script error on the page (red badge, top right) so ws problems are visible
window.addEventListener("error", (e) => {
  let b = document.getElementById("jserr");
  if (!b) { b = document.createElement("span"); b.id = "jserr"; b.className = "badge";
    b.style.cssText = "position:fixed;top:4px;right:4px;background:#a00;color:#fff;z-index:99;padding:2px 6px;border-radius:6px;font-size:11px";
    document.body.appendChild(b); }
  b.textContent = "JS: " + (e.message || "error") + " @" + (e.lineno || "?");
});
const $ = (s) => document.querySelector(s);
const setText = (id, v) => { const el = document.getElementById(id); if (el) el.textContent = v; };
let ws = null;
let savedSsid = "";
let seenVer = "";            // "app|version|build" last reported by the device
let reloadedForVer = false;  // reload at most once per page load
let wsTimer = null;          // pending reconnect timer
let wsBackoff = 1000;        // ms; doubles on each failed attempt, reset on open (max 5 s)
let pingTimer = null;        // heartbeat interval
let lastMsgT = 0;            // last time any ws frame arrived
const statusHooks = [];      // app-specific status handlers
function webOnStatus(fn) { statusHooks.push(fn); }

function send(o) { if (ws && ws.readyState === 1) ws.send(JSON.stringify(o)); }

function markWs(on) {
  const d = $("#wsdot");
  if (d) {
    d.className = "dot " + (on ? "on" : "off");
    d.title = on ? "websocket connected" : "websocket down, reconnecting...";
  }
}

function scheduleReconnect() {
  clearTimeout(wsTimer);
  wsTimer = setTimeout(connectWs, wsBackoff);
  wsBackoff = Math.min(wsBackoff * 2, 5000);  // 1s, 2s, 4s, ... capped at 5s
}

let pollTimer = null;
function startPolling() {  // fallback: ws won't connect -> poll /api/status every 2 s
  if (pollTimer) return;
  markWs(false);
  pollTimer = setInterval(async () => {
    try {
      const m = await (await fetch("/api/status", { cache: "no-cache" })).json();
      handleMsg({ type: "status", ...m });
    } catch (e) {}
  }, 2000);
}
function stopPolling() { clearInterval(pollTimer); pollTimer = null; }

function connectWs() {
  try { _connectWs(); } catch (e) { scheduleReconnect(); }
}
function _connectWs() {
  clearTimeout(wsTimer); wsTimer = null;
  if (ws) { try { ws.close(); } catch (e) {} }
  markWs(false);
  ws = new WebSocket((location.protocol === "https:" ? "wss://" : "ws://") + location.host + "/ws");
  let openedAt = 0;
  ws.onopen = () => {
    stopPolling();
    markWs(true);
    wsBackoff = 1000;
    lastMsgT = Date.now();
    openedAt = Date.now();
    send({ cmd: "hello" });  // firmware replies with a full status incl. app/version/build
    clearInterval(pingTimer);
    pingTimer = setInterval(() => {
      send({ cmd: "ping" });                  // heartbeat; device answers "pong"
      if (Date.now() - lastMsgT > 6000)       // no traffic at all -> dead/hung socket
        try { ws.close(); } catch (e) {}      // onclose schedules the reconnect
      // opened but the device never sent a status frame -> half-open socket, force reconnect
      if (openedAt && Date.now() - openedAt > 4000 && Date.now() - lastMsgT > 4000)
        try { ws.close(); } catch (e) {}
    }, 1000);
  };
  ws.onmessage = (e) => { lastMsgT = Date.now(); try { handleMsg(JSON.parse(e.data)); } catch (err) {} };
  ws.onclose = () => { clearInterval(pingTimer); pingTimer = null; markWs(false); scheduleReconnect(); };
  // if the socket never opens (or dies instantly), fall back to HTTP polling after 6 s
  setTimeout(() => { if (!ws || ws.readyState !== 1) startPolling(); }, 6000);
  ws.onerror = () => { try { ws.close(); } catch (e) {} };
}

// if the tab was hidden and the socket died meanwhile, reconnect right away on return
document.addEventListener("visibilitychange", () => {
  if (document.visibilityState === "visible" && (!ws || ws.readyState !== 1)) connectWs();
});

function handleMsg(m) {
  if (m.type === "status" || m.build !== undefined) {  // accept ws pushes even without explicit type
    // firmware check: reload once when app|version|build changes (device rebooted after upload)
    const ver = (m.app || "") + "|" + (m.version || "") + "|" + (m.build !== undefined ? m.build : "?");
    if (seenVer && ver !== seenVer && !reloadedForVer) {
      reloadedForVer = true;
      location.reload();
      return;
    }
    seenVer = ver;
    setText("appname", m.app || "ESP32");
    setText("ver", (m.version || "") + " build " + (m.build !== undefined ? m.build : "?"));
    setText("st-time", m.time || "-");
    setText("st-mode", (m.mode || "-") + (m.ssid ? " (" + m.ssid + ")" : ""));
    setText("st-ip", m.ip || "-");
    setText("st-ssid", m.ssid || "-");
    setText("st-host", m.hostname || "-");
    setText("st-fps", m.fps);
    setText("st-temp", m.temp !== undefined ? m.temp + " C" : "-");
    setText("st-heap", m.heap);
    setText("st-uptime", m.uptime !== undefined ? m.uptime + " s" : "-");
    setText("st-tz", m.tz || "-");
    setText("st-ntp", m.ntp || "-");
    setText("st-loc", locText(m));
    if (m.wifiSsid) savedSsid = m.wifiSsid;
    for (const fn of statusHooks) fn(m);
  }
}

function locText(m) {
  const city = m.city || "", land = m.landcode || "";
  let s = (city || land) ? (city + (land ? ", " + land : "")) : "-";
  if (typeof m.lat === "number" && typeof m.lon === "number" && (m.lat || m.lon))
    s += "  " + m.lat.toFixed(3) + "," + m.lon.toFixed(3);
  return s;
}

// ---- location: landcode + city, optional explicit coordinates ----
// html/cities.csv ("land","city",lat,lon) resolves city(+country) to coordinates
// when lat/lon are left empty (used e.g. for sunrise/sunset and later weather).
let cities = null;
let tzNames = {};  // POSIX TZ string -> zone name (e.g. "Europe/Amsterdam"), from zones.csv
async function loadCities() {
  if (cities) return cities;
  cities = [];
  try {
    const csv = await (await fetch("/cities.csv", { cache: "no-cache" })).text();
    for (const line of csv.split(/\r?\n/).slice(1)) {
      const m = line.match(/^"([^"]*)","([^"]*)",(-?[\d.]+),(-?[\d.]+)/);
      if (m) cities.push({ land: m[1], city: m[2], lat: +m[3], lon: +m[4] });
    }
  } catch (e) { /* no cities.csv -> coordinates stay manual */ }
  return cities;
}
function findCity(land, city) {
  if (!cities || !city) return null;
  const c = city.toLowerCase();
  return cities.find(e => e.city.toLowerCase() === c && (!land || e.land === land.toUpperCase()))
      || cities.find(e => e.city.toLowerCase() === c)
      || null;
}
function resolveLocation() {
  // fill lat/lon from cities.csv when they are empty; hint shows what was resolved
  const lat = parseFloat($("#set-lat").value), lon = parseFloat($("#set-lon").value);
  const hit = findCity($("#set-land").value.trim(), $("#set-city").value.trim());
  if (hit) {
    if (!isFinite(lat)) $("#set-lat").value = hit.lat;
    if (!isFinite(lon)) $("#set-lon").value = hit.lon;
    $("#set-loc").textContent = hit.city + ", " + hit.land;
  } else {
    $("#set-loc").textContent = (isFinite(lat) && isFinite(lon)) ? "manual coords" : "unknown city";
  }
}
function tzCityName() {  // "Europe/Amsterdam" (zones.csv col 1) -> "Amsterdam"
  const posix = $("#set-tz").value;
  const name = tzNames[posix] || "";
  return name.split("/").pop().replace(/_/g, " ");
}

// ---- OTA firmware update: POST /api/ota with the .bin; device reboots into it,
// and the ws reconnect + version check above reloads this page afterwards ----
$("#btn-ota").addEventListener("click", async () => {
  const f = $("#ota-file").files[0];
  const st = $("#ota-status");
  if (!f) { st.textContent = "choose a .bin first"; return; }
  st.textContent = "uploading " + f.size + " bytes...";
  try {
    const r = await fetch("/api/ota", { method: "POST", headers: { "Content-Type": "application/octet-stream" }, body: f });
    const j = await r.json().catch(() => ({}));
    st.textContent = r.ok ? "flashed OK, rebooting..." : ("failed: " + (j.err || r.status));
  } catch (e) { st.textContent = "upload error: " + e.message; }
});

// ---- settings modal ----
const modal = $("#modal");
function closeSettings() { modal.classList.add("hidden"); }
$("#btn-settings").addEventListener("click", openSettings);
$("#btn-close").addEventListener("click", closeSettings);
modal.addEventListener("click", (e) => { if (e.target === modal) closeSettings(); });  // backdrop
document.addEventListener("keydown", (e) => { if (e.key === "Escape") closeSettings(); });
async function openSettings() {
  modal.classList.remove("hidden");
  const st = await (await fetch("/api/status", { cache: "no-cache" })).json();
  $("#set-host").value = st.hostname || "";
  $("#set-ntp").value = st.ntp || "pool.ntp.org";
  $("#set-tz").value = st.tz || "";
  if (!$("#set-tz").options.length) loadZones(st.tz);
  // location: prefill from stored settings; if no city yet, take it from the tz name
  $("#set-land").value = st.landcode || "";
  $("#set-city").value = st.city || tzCityName();
  $("#set-lat").value = (st.lat && st.lon) ? st.lat : "";
  $("#set-lon").value = (st.lat && st.lon) ? st.lon : "";
  await loadCities();
  resolveLocation();
  // pre-load stored wifi creds
  if (st.wifiSsid) savedSsid = st.wifiSsid;
  const wsel = $("#wifi-ssid");
  wsel.innerHTML = "";
  if (savedSsid) {
    const o = document.createElement("option");
    o.value = savedSsid;
    o.textContent = savedSsid + " (saved)";
    wsel.appendChild(o);
  }
  $("#wifi-pass").value = st.wifiPass || "";
}
async function loadZones(current) {
  try {
    const csv = await (await fetch("/zones.csv")).text();
    const sel = $("#set-tz");
    sel.innerHTML = "";
    for (const line of csv.split(/\r?\n/).slice(1)) {
      const m = line.match(/^"([^"]+)","([^"]*)"/);
      if (!m) continue;
      tzNames[m[2]] = m[1];
      const o = document.createElement("option");
      o.value = m[2]; o.textContent = m[1] + (m[2] ? "  (" + m[2] + ")" : "");
      sel.appendChild(o);
    }
    if (current) sel.value = current;
  } catch (e) { $("#set-status").textContent = "zones.csv load failed"; }
}
$("#set-land").addEventListener("input", resolveLocation);
$("#set-city").addEventListener("input", resolveLocation);
$("#set-tz").addEventListener("change", () => { if (!$("#set-city").value.trim()) $("#set-city").value = tzCityName(); resolveLocation(); });
$("#btn-savesettings").addEventListener("click", async () => {
  $("#set-status").textContent = "saving...";
  resolveLocation();
  const lat = parseFloat($("#set-lat").value), lon = parseFloat($("#set-lon").value);
  const r = await fetch("/api/settings", {
    method: "POST", headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ hostname: $("#set-host").value.trim(),
                           ntp: $("#set-ntp").value.trim(),
                           tz: $("#set-tz").value,
                           landcode: $("#set-land").value.trim().toUpperCase(),
                           city: $("#set-city").value.trim(),
                           lat: isFinite(lat) ? lat : 0,
                           lon: isFinite(lon) ? lon : 0 })
  });
  $("#set-status").textContent = r.ok ? "saved" : "error " + r.status;
});

// ---- wifi (portal) ----
$("#btn-scan").addEventListener("click", async () => {
  $("#wifi-status").textContent = "scanning...";
  const list = await (await fetch("/api/scan")).json();
  const sel = $("#wifi-ssid");
  sel.innerHTML = "";
  for (const n of list) {
    const o = document.createElement("option");
    o.value = n.ssid; o.textContent = n.ssid + " (" + n.rssi + " dBm" + (n.open ? ", open" : "") + ")";
    sel.appendChild(o);
  }
  // keep the saved ssid selectable even if not seen in the scan
  if (savedSsid && !Array.from(sel.options).some(o => o.value === savedSsid)) {
    const o = document.createElement("option");
    o.value = savedSsid; o.textContent = savedSsid + " (saved, not seen)";
    sel.insertBefore(o, sel.firstChild);
  }
  $("#wifi-status").textContent = list.length + " networks";
});
$("#btn-savewifi").addEventListener("click", async () => {
  $("#wifi-status").textContent = "saving...";
  const r = await fetch("/api/wifi", {
    method: "POST", headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ ssid: $("#wifi-ssid").value, pass: $("#wifi-pass").value })
  });
  $("#wifi-status").textContent = r.ok ? "saved, rebooting..." : "error " + r.status;
});

connectWs();
fetch("/api/status", { cache: "no-cache" }).then(r => r.json()).then(m => handleMsg({ type: "status", ...m })).catch(() => {});
if (location.hash === "#settings") openSettings();  // deep-link: http://<ip>/#settings

// ===== app: joystick + programmable key switch state =====
function setSw(id, on) {
  const el = document.getElementById(id);
  if (el) el.className = el.className.replace(/\bon\b|\boff\b/g, "").trim() + " " + (on ? "on" : "off");
}
webOnStatus(function (m) {
  if (m.joy) {
    setSw("sw-up", m.joy.up); setSw("sw-down", m.joy.down);
    setSw("sw-left", m.joy.left); setSw("sw-right", m.joy.right);
    setSw("sw-fire", m.joy.fire);
  }
  if (m.key) {
    setSw("sw-key", m.key.pressed);
    setText("key-pressed", m.key.pressed ? "YES" : "no");
    setText("key-name", m.key.name || "-");
    setText("key-code", "0x" + ("0" + (m.key.code || 0).toString(16)).slice(-2).toUpperCase());
  }
  if (m.psx) {
    setText("psx-present", m.psx.present ? "YES" : "no");
    setText("psx-analog", m.psx.analog ? "YES" : "no");
    setText("psx-raw", "0x" + ("000" + (m.psx.raw || 0).toString(16)).slice(-4).toUpperCase());
    setText("psx-lx", m.psx.lx); setText("psx-ly", m.psx.ly);
    setText("psx-rx", m.psx.rx); setText("psx-ry", m.psx.ry);
    const names = ["up", "down", "left", "right", "cross", "circle", "square",
                   "triangle", "l1", "r1", "l2", "r2", "select", "start"];
    for (const n of names) setSw("psx-" + n, !!m.psx[n]);
  }
});

// key programmer: common HID keycodes + custom numeric code
const KEY_LIST = [
  [0x28, "Enter"], [0x29, "Escape"], [0x2A, "Backspace"], [0x2B, "Tab"], [0x2C, "Space"],
  [0x2D, "- _"], [0x2E, "= +"], [0x2F, "[ {"], [0x30, "] }"], [0x33, "; :"], [0x34, "' \""],
  [0x36, ", <"], [0x37, ". >"], [0x38, "/ ?"], [0x39, "Caps Lock"],
  [0x4F, "Right arrow"], [0x50, "Left arrow"], [0x51, "Down arrow"], [0x52, "Up arrow"],
  [0x58, "Keypad Enter"]
];
for (let c = 0x04; c <= 0x1D; c++) KEY_LIST.push([c, "Letter " + String.fromCharCode(65 + c - 0x04)]);
for (let c = 0x1E; c <= 0x27; c++) KEY_LIST.push([c, "Digit " + (c - 0x1D)]);
for (let c = 0x59; c <= 0x62; c++) KEY_LIST.push([c, "F" + (c - 0x58)]);
(function fillKeySelect() {
  const sel = $("#key-select");
  for (const [code, name] of KEY_LIST) {
    const o = document.createElement("option");
    o.value = code;
    o.textContent = name + " (0x" + ("0" + code.toString(16)).slice(-2).toUpperCase() + ")";
    sel.appendChild(o);
  }
})();
$("#btn-setkey").addEventListener("click", () => {
  const custom = parseInt($("#key-custom").value, 10);
  const v = isFinite(custom) && custom >= 1 && custom <= 255 ? custom : parseInt($("#key-select").value, 10);
  if (!isFinite(v)) { $("#key-status").textContent = "pick a key"; return; }
  $("#key-status").textContent = "sending...";
  send({ cmd: "key", v: v });
  setTimeout(() => { $("#key-status").textContent = ""; }, 1500);
});
