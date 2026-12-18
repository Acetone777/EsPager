#include <WiFi.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <PCF8814.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define PIN_SCE   8
#define PIN_SCLK  10
#define PIN_SDIN  9
#define PIN_RST   7
#define PIN_LED   6

#define BTN_UP    4
#define BTN_DOWN  5
#define BTN_OK    11

PCF8814 lcd(PIN_SCE, PIN_SCLK, PIN_SDIN, PIN_RST);

// ---------- config ----------
static char cfgSsid[64] = "";
static char cfgPass[64] = "";
static char cfgRouter[64] = "192.168.1.1";
static char cfgRouterUser[32] = "root";
static char cfgRouterPass[64] = "";
static char cfgWarpIf[32] = "";
static char cfgVpnIf[32] = "";
static bool cfgShowTs = true;
static bool cfgShowSteer = true;
static bool cfgShowClients = true;
static bool cfgShowWarp = true;
static bool cfgShowVpn = true;
static bool cfgShowCpu = true;
static bool cfgShowMem = true;
static bool cfgShowUptime = false;
static bool cfgShowWan = true;
static int  cfgRefresh = 5;
static bool apMode = false;
static String scanList = "";

static Preferences prefs;

static bool loadConfig() {
  prefs.begin("cfg", true);
  String s = prefs.getString("ssid", "");
  strncpy(cfgSsid, s.c_str(), sizeof(cfgSsid)-1); cfgSsid[sizeof(cfgSsid)-1]=0;
  String p = prefs.getString("pass", "");
  strncpy(cfgPass, p.c_str(), sizeof(cfgPass)-1); cfgPass[sizeof(cfgPass)-1]=0;
  String r = prefs.getString("router", "192.168.1.1");
  strncpy(cfgRouter, r.c_str(), sizeof(cfgRouter)-1); cfgRouter[sizeof(cfgRouter)-1]=0;
  String ru = prefs.getString("ruser", "root");
  strncpy(cfgRouterUser, ru.c_str(), sizeof(cfgRouterUser)-1); cfgRouterUser[sizeof(cfgRouterUser)-1]=0;
  String rp = prefs.getString("rpass", "");
  strncpy(cfgRouterPass, rp.c_str(), sizeof(cfgRouterPass)-1); cfgRouterPass[sizeof(cfgRouterPass)-1]=0;
  String w = prefs.getString("warpif", "");
  strncpy(cfgWarpIf, w.c_str(), sizeof(cfgWarpIf)-1); cfgWarpIf[sizeof(cfgWarpIf)-1]=0;
  String v = prefs.getString("vpnif", "");
  strncpy(cfgVpnIf, v.c_str(), sizeof(cfgVpnIf)-1); cfgVpnIf[sizeof(cfgVpnIf)-1]=0;
  cfgShowTs = prefs.getBool("showts", true);
  cfgShowSteer = prefs.getBool("showsteer", true);
  cfgShowClients = prefs.getBool("showcli", true);
  cfgShowWarp = prefs.getBool("showwarp", true);
  cfgShowVpn = prefs.getBool("showvpn", true);
  cfgShowCpu = prefs.getBool("showcpu", true);
  cfgShowMem = prefs.getBool("showmem", true);
  cfgShowUptime = prefs.getBool("showup", false);
  cfgShowWan = prefs.getBool("showwan", true);
  cfgRefresh = prefs.getInt("refresh", 5);
  if (cfgRefresh < 3) cfgRefresh = 3;
  prefs.end();
  return (strlen(cfgSsid) > 0);
}

static void saveConfig() {
  prefs.begin("cfg", false);
  prefs.putString("ssid", cfgSsid);
  prefs.putString("pass", cfgPass);
  prefs.putString("router", cfgRouter);
  prefs.putString("ruser", cfgRouterUser);
  prefs.putString("rpass", cfgRouterPass);
  prefs.putString("warpif", cfgWarpIf);
  prefs.putString("vpnif", cfgVpnIf);
  prefs.putBool("showts", cfgShowTs);
  prefs.putBool("showsteer", cfgShowSteer);
  prefs.putBool("showcli", cfgShowClients);
  prefs.putBool("showwarp", cfgShowWarp);
  prefs.putBool("showvpn", cfgShowVpn);
  prefs.putBool("showcpu", cfgShowCpu);
  prefs.putBool("showmem", cfgShowMem);
  prefs.putBool("showup", cfgShowUptime);
  prefs.putBool("showwan", cfgShowWan);
  prefs.putInt("refresh", cfgRefresh);
  prefs.end();
}

static void clearConfig() {
  prefs.begin("cfg", false);
  prefs.clear();
  prefs.end();
}

static String statusUrl() {
  String u = String("http://") + cfgRouter + "/cgi-bin/status.sh";
  if (strlen(cfgWarpIf) > 0 || strlen(cfgVpnIf) > 0) {
    u += "?";
    if (strlen(cfgWarpIf) > 0) u += "wif=" + String(cfgWarpIf);
    if (strlen(cfgVpnIf) > 0) { if (strlen(cfgWarpIf)>0) u += "&"; u += "vif=" + String(cfgVpnIf); }
  }
  return u;
}
static String actionUrl() { return String("http://") + cfgRouter + "/cgi-bin/action.sh"; }

// ---------- data ----------
static int tsTotal = 0, tsOnline = 0, steerWarn = 0, steerFail = 0, clients = 0;
static bool steerStopped = false;
static bool warpUp = false, vpnUp = false;
static float warpRx = 0, warpTx = 0, vpnRx = 0, vpnTx = 0;
static char warpIp[16] = "", vpnIp[16] = "";
static char warpIf[16] = "", vpnIf[16] = "";
static char loadStr[24] = "", uptimeStr[16] = "", wanIp[16] = "";
static int memTotal = 0, memFree = 0;
static bool ok = false;
static volatile bool dataDirty = false;

// ---------- buttons ----------
struct Button { int pin; bool lastRaw; bool stable; unsigned long lastChange; bool pressed; };
static Button btns[3];

static void initButtons() {
  int pins[3] = { BTN_UP, BTN_DOWN, BTN_OK };
  for (int i = 0; i < 3; i++) {
    btns[i].pin = pins[i];
    pinMode(pins[i], INPUT_PULLUP);
    btns[i].lastRaw = HIGH;
    btns[i].stable = HIGH;
    btns[i].lastChange = millis();
    btns[i].pressed = false;
  }
}

static void updateButtons() {
  for (int i = 0; i < 3; i++) {
    bool raw = (digitalRead(btns[i].pin) == LOW);
    if (raw != btns[i].lastRaw) {
      btns[i].lastRaw = raw;
      btns[i].lastChange = millis();
    }
    if (millis() - btns[i].lastChange > 50) {
      if (raw != btns[i].stable) {
        btns[i].stable = raw;
        if (raw) btns[i].pressed = true;
      }
    }
  }
}

static bool consume(int idx) {
  if (btns[idx].pressed) { btns[idx].pressed = false; return true; }
  return false;
}

// ---------- menu state ----------
enum Screen { SCR_MAIN, SCR_MENU, SCR_DETAIL, SCR_CONFIRM };
static Screen screen = SCR_MAIN;
static int menuSel = 0;
static int detailScroll = 0;
static int pending = 0;

static const char* menuItems[] = { "Details", "Steer OFF", "Steer ON", "Reboot", "Reset WiFi", "Back" };
static const int menuCount = 6;

static void drawCurrent();

// ---------- reset hold ----------
static unsigned long bothPressedSince = 0;
static bool resetTriggered = false;

static void checkResetHold() {
  bool up = (digitalRead(BTN_UP) == LOW);
  bool down = (digitalRead(BTN_DOWN) == LOW);
  if (up && down) {
    if (bothPressedSince == 0) bothPressedSince = millis();
    if (!resetTriggered && millis() - bothPressedSince >= 10000) {
      resetTriggered = true;
      clearConfig();
      lcd.clearDisplay();
      lcd.setCursor(0, 0);
      lcd.setTextSize(1);
      lcd.setTextColor(BLACK);
      lcd.println("WiFi reset");
      lcd.println("Rebooting...");
      lcd.display();
      delay(1500);
      ESP.restart();
    }
  } else {
    bothPressedSince = 0;
    resetTriggered = false;
  }
}

// ---------- drawing ----------
static void drawMain() {
  lcd.clearDisplay();
  lcd.setCursor(0, 0);
  lcd.setTextSize(1);
  lcd.setTextColor(BLACK);

  lcd.println("OpenWrt Status");
  if (!ok) {
    lcd.println("HTTP error");
    lcd.display();
    return;
  }

  if (cfgShowTs) {
    lcd.print("TS:"); lcd.print(tsOnline); lcd.print("/"); lcd.print(tsTotal);
    if (cfgShowClients) { lcd.print(" C:"); lcd.print(clients); }
    lcd.println();
  } else if (cfgShowClients) {
    lcd.print("Clients:"); lcd.println(clients);
  }

  if (cfgShowSteer) {
    lcd.print("Steer "); lcd.print(steerStopped ? "OFF" : "ON");
    lcd.print(" W"); lcd.print(steerWarn);
    lcd.print(" F"); lcd.println(steerFail);
  }

  if (cfgShowWarp) {
    lcd.print("Warp "); lcd.println(warpUp ? "UP" : "DN");
    lcd.print("R"); lcd.print(warpRx, 2); lcd.print(" T"); lcd.print(warpTx, 2);
    lcd.println(" MB/s");
  }

  if (cfgShowVpn) {
    lcd.print("VPN "); lcd.println(vpnUp ? "UP" : "DN");
    lcd.print("R"); lcd.print(vpnRx, 2); lcd.print(" T"); lcd.print(vpnTx, 2);
    lcd.println(" MB/s");
  }

  if (cfgShowCpu && strlen(loadStr) > 0) {
    lcd.print("Load "); lcd.println(loadStr);
  }
  if (cfgShowMem && memTotal > 0) {
    lcd.print("Mem "); lcd.print(memFree); lcd.print("/"); lcd.println(memTotal);
  }
  if (cfgShowWan && strlen(wanIp) > 0) {
    lcd.print("WAN "); lcd.println(wanIp);
  }
  if (cfgShowUptime && strlen(uptimeStr) > 0) {
    lcd.print("Up "); lcd.println(uptimeStr);
  }

  lcd.display();
}

static void drawMenu() {
  lcd.clearDisplay();
  lcd.setCursor(0, 0);
  lcd.setTextSize(1);
  lcd.setTextColor(BLACK);
  lcd.println("Menu:");
  for (int i = 0; i < menuCount; i++) {
    if (i == menuSel) lcd.print(">"); else lcd.print(" ");
    lcd.println(menuItems[i]);
  }
  lcd.display();
}

static void drawDetail() {
  String lines[24];
  int n = 0;
  lines[n++] = "Details";
  // Details always shows all info, even items hidden on main screen
  lines[n++] = "TS " + String(tsOnline) + "/" + String(tsTotal);
  lines[n++] = "Steer " + String(steerStopped ? "OFF" : "ON") + " W" + String(steerWarn) + " F" + String(steerFail);
  lines[n++] = "Clients " + String(clients);
  lines[n++] = String("Warp ") + (warpUp ? "UP" : "DN") + " " + String(warpIf);
  lines[n++] = String(" ") + warpIp;
  lines[n++] = String(" R") + String(warpRx, 2) + " T" + String(warpTx, 2) + " MB/s";
  lines[n++] = String("VPN ") + (vpnUp ? "UP" : "DN") + " " + String(vpnIf);
  lines[n++] = String(" ") + vpnIp;
  lines[n++] = String(" R") + String(vpnRx, 2) + " T" + String(vpnTx, 2) + " MB/s";
  lines[n++] = String("Load ") + (strlen(loadStr)>0 ? loadStr : "n/a");
  lines[n++] = String("Mem ") + (memTotal>0 ? (String(memFree)+"/"+String(memTotal)) : "n/a");
  lines[n++] = String("WAN ") + (strlen(wanIp)>0 ? wanIp : "n/a");
  lines[n++] = String("Up ") + (strlen(uptimeStr)>0 ? uptimeStr : "n/a");
  lines[n++] = "OK=back";

  int maxScroll = n - 8;
  if (maxScroll < 0) maxScroll = 0;
  if (detailScroll > maxScroll) detailScroll = maxScroll;
  if (detailScroll < 0) detailScroll = 0;

  lcd.clearDisplay();
  lcd.setCursor(0, 0);
  lcd.setTextSize(1);
  lcd.setTextColor(BLACK);
  for (int i = 0; i < 8 && (detailScroll + i) < n; i++) {
    lcd.println(lines[detailScroll + i]);
  }
  lcd.display();
}

static void drawConfirm() {
  lcd.clearDisplay();
  lcd.setCursor(0, 0);
  lcd.setTextSize(1);
  lcd.setTextColor(BLACK);
  if (pending == 0) lcd.println("Turn off steer?");
  else if (pending == 1) lcd.println("Turn on steer?");
  else if (pending == 2) lcd.println("Reboot router?");
  else lcd.println("Reset WiFi?");
  lcd.println("");
  lcd.println("OK = Yes");
  lcd.println("UP = Cancel");
  lcd.display();
}

static void drawAP() {
  lcd.clearDisplay();
  lcd.setCursor(0, 0);
  lcd.setTextSize(1);
  lcd.setTextColor(BLACK);
  lcd.println("AP mode");
  lcd.println("SSID: ESP32-Setup");
  lcd.println("Pass: 12345678");
  lcd.println("Open:");
  if (apMode && WiFi.getMode() == WIFI_AP) lcd.println(WiFi.softAPIP());
  else lcd.println(WiFi.localIP());
  lcd.display();
}

static void drawCurrent() {
  switch (screen) {
    case SCR_MAIN: drawMain(); break;
    case SCR_MENU: drawMenu(); break;
    case SCR_DETAIL: drawDetail(); break;
    case SCR_CONFIRM: drawConfirm(); break;
  }
}

// ---------- http ----------
static void fetchStatus(bool redraw) {
  if (WiFi.status() != WL_CONNECTED) { ok = false; if (redraw) drawCurrent(); return; }
  HTTPClient http;
  http.begin(statusUrl());
  if (strlen(cfgRouterUser) > 0) http.setAuthorization(cfgRouterUser, cfgRouterPass);
  int code = http.GET();
  if (code == 200) {
    String payload = http.getString();
    StaticJsonDocument<1024> doc;
    DeserializationError err = deserializeJson(doc, payload);
    if (err) { Serial.print("JSON err: "); Serial.println(err.c_str()); }
    if (!err) {
      tsTotal = doc["ts_total"] | 0;
      tsOnline = doc["ts_online"] | 0;
      steerWarn = doc["steer_warn"] | 0;
      steerFail = doc["steer_fail"] | 0;
      steerStopped = ((doc["steer_stopped"] | 0) == 1);
      clients = doc["clients"] | 0;
      warpUp = ((doc["warp_up"] | 0) == 1);
      warpRx = doc["warp_rx"] | 0.0f;
      warpTx = doc["warp_tx"] | 0.0f;
      vpnUp = ((doc["vpn_up"] | 0) == 1);
      vpnRx = doc["vpn_rx"] | 0.0f;
      vpnTx = doc["vpn_tx"] | 0.0f;
      const char* wip = doc["warp_ip"] | "";
      strncpy(warpIp, wip, sizeof(warpIp) - 1); warpIp[sizeof(warpIp)-1] = 0;
            const char* vip = doc["vpn_ip"] | "";
      strncpy(vpnIp, vip, sizeof(vpnIp) - 1); vpnIp[sizeof(vpnIp) - 1] = 0;
      const char* wif = doc["warp_if"] | "";
      strncpy(warpIf, wif, sizeof(warpIf) - 1); warpIf[sizeof(warpIf)-1] = 0;
      const char* vif = doc["vpn_if"] | "";
      strncpy(vpnIf, vif, sizeof(vpnIf) - 1); vpnIf[sizeof(vpnIf)-1] = 0;
      const char* ls = doc["load"] | "";
      strncpy(loadStr, ls, sizeof(loadStr)-1); loadStr[sizeof(loadStr)-1]=0;
      memTotal = doc["mem_total"] | 0;
      memFree = doc["mem_free"] | 0;
      const char* us = doc["uptime"] | "";
      strncpy(uptimeStr, us, sizeof(uptimeStr)-1); uptimeStr[sizeof(uptimeStr)-1]=0;
      const char* wip2 = doc["wan_ip"] | "";
      strncpy(wanIp, wip2, sizeof(wanIp)-1); wanIp[sizeof(wanIp)-1]=0;
      ok = true;
    } else {
      ok = false;
    }
  } else {
    ok = false;
    Serial.print("HTTP code: ");
    Serial.println(code);
  }
  http.end();
  if (redraw) drawCurrent();
}

static void doAction(int which) {
  if (which == 3) {
    clearConfig();
    lcd.clearDisplay();
    lcd.setCursor(0, 0);
    lcd.setTextSize(1);
    lcd.setTextColor(BLACK);
    lcd.println("WiFi reset");
    lcd.println("Rebooting...");
    lcd.display();
    delay(1500);
    ESP.restart();
    return;
  }

  lcd.clearDisplay();
  lcd.setCursor(0, 0);
  lcd.setTextSize(1);
  lcd.setTextColor(BLACK);
  lcd.println("Sending...");
  lcd.display();

  HTTPClient http;
  String cmd = (which == 0) ? "steer_off" : (which == 1 ? "steer_on" : "reboot");
  String url = actionUrl() + "?cmd=" + cmd;
  http.begin(url);
  if (strlen(cfgRouterUser) > 0) http.setAuthorization(cfgRouterUser, cfgRouterPass);
  int code = http.GET();
  http.end();

  lcd.clearDisplay();
  lcd.setCursor(0, 0);
  lcd.setTextSize(1);
  lcd.setTextColor(BLACK);
  if (code == 200) lcd.println("OK");
  else { lcd.println("HTTP err"); lcd.println(code); }
  lcd.display();
  delay(1500);
}

static void fetchTask(void* pv) {
  for (;;) {
    fetchStatus(false);
    dataDirty = true;
    vTaskDelay(pdMS_TO_TICKS(cfgRefresh * 1000));
  }
}

// ---------- web server ----------
static WebServer server(80);

static String htmlEscape(const String& s) {
  String r = s;
  r.replace("&", "&amp;");
  r.replace("<", "&lt;");
  r.replace(">", "&gt;");
  r.replace("\"", "&quot;");
  return r;
}

static String chk(bool v) { return v ? "checked" : ""; }

static String scanOptions() {
  String opts = "";
  int start = 0;
  for (int i = 0; i <= (int)scanList.length(); i++) {
    if (i == (int)scanList.length() || scanList.charAt(i) == ',') {
      String ssid = scanList.substring(start, i);
      if (ssid.length() > 0) {
        opts += "<option value='" + htmlEscape(ssid) + "'>" + htmlEscape(ssid) + "</option>";
      }
      start = i + 1;
    }
  }
  return opts;
}

static void handleReset() {
  clearConfig();
  server.send(200, "text/html", "<h2>Full reset. Rebooting...</h2>");
  delay(1000);
  ESP.restart();
}

static void handleScan() {
  int n = WiFi.scanNetworks();
  scanList = "";
  for (int i = 0; i < n; i++) {
    if (i > 0) scanList += ",";
    scanList += WiFi.SSID(i);
  }
  server.sendHeader("Location", "/");
  server.send(303);
}

static void handleRoot() {
  String ip = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  String page = "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>ESP32 Setup</title>"
    "<style>body{font-family:sans-serif;max-width:520px;margin:20px auto;padding:0 16px}input,select{width:100%;padding:8px;margin:6px 0;box-sizing:border-box}button{padding:10px 16px;margin-top:8px}label{font-weight:bold;margin-top:10px;display:block}fieldset{margin-top:12px}</style></head><body>"
    "<h2>ESP32 Settings</h2>"
    "<p>Device IP: " + ip + "</p>"
    "<form method='POST' action='/save'>"
    "<label>Wi-Fi SSID</label><input name='ssid' value='" + htmlEscape(cfgSsid) + "' required>"
    "<label>Password</label><input name='pass' type='password' value='" + htmlEscape(cfgPass) + "'>"
    "<label>Router IP</label><input name='router' value='" + htmlEscape(cfgRouter) + "' required>"
    "<label>Router user</label><input name='ruser' value='" + htmlEscape(cfgRouterUser) + "'>"
    "<label>Router password</label><input name='rpass' type='password' value='" + htmlEscape(cfgRouterPass) + "'>"
    "<p><a href='/scan'>Scan Wi-Fi networks</a></p>"
    "<label>Wi-Fi network</label><select name='ssid_select' onchange=\"document.getElementsByName('ssid')[0].value=this.value\">"
    "<option value=''>-- choose scanned --</option>" + scanOptions() +
    "</select>"
    "<label>Warp interface (empty = auto)</label><input name='warpif' value='" + htmlEscape(cfgWarpIf) + "'>"
    "<label>VPN interface (empty = auto)</label><input name='vpnif' value='" + htmlEscape(cfgVpnIf) + "'>"
    "<p>Detected: Warp=" + String(warpIf) + " VPN=" + String(vpnIf) + "</p>"
    "<label>Refresh (sec)</label><input name='refresh' type='number' min='3' value='" + String(cfgRefresh) + "'>"
    "<fieldset><legend>Show on display</legend>"
    "<label><input type='checkbox' name='showts' " + chk(cfgShowTs) + "> Tailscale</label>"
    "<label><input type='checkbox' name='showsteer' " + chk(cfgShowSteer) + "> Steer</label>"
    "<label><input type='checkbox' name='showcli' " + chk(cfgShowClients) + "> Clients</label>"
    "<label><input type='checkbox' name='showwarp' " + chk(cfgShowWarp) + "> Warp</label>"
    "<label><input type='checkbox' name='showvpn' " + chk(cfgShowVpn) + "> VPN</label>"
    "<label><input type='checkbox' name='showcpu' " + chk(cfgShowCpu) + "> CPU load</label>"
    "<label><input type='checkbox' name='showmem' " + chk(cfgShowMem) + "> Memory</label>"
    "<label><input type='checkbox' name='showwan' " + chk(cfgShowWan) + "> WAN IP</label>"
    "<label><input type='checkbox' name='showup' " + chk(cfgShowUptime) + "> Uptime</label>"
    "</fieldset>"
    "<button type='submit'>Save</button>"
    "</form>"
    "<form method='POST' action='/reset' style='margin-top:16px'>"
    "<button type='submit' onclick=\"return confirm('Full reset?')\">Full reset</button>"
    "</form></body></html>";
  server.send(200, "text/html", page);
}

static void handleSave() {
  String ssid = server.arg("ssid");
  String pass = server.arg("pass");
  String router = server.arg("router");
  String ruser = server.arg("ruser");
  String rpass = server.arg("rpass");
  String warpif = server.arg("warpif");
  String vpnif = server.arg("vpnif");
  String refresh = server.arg("refresh");
  if (router.length() == 0) router = "192.168.1.1";
  if (ruser.length() == 0) ruser = "root";
  if (warpif.length() == 0) warpif = "zmwarp";
  if (vpnif.length() == 0) vpnif = "zm_vpn2";
  int r = refresh.toInt();
  if (r < 3) r = 3;

  bool wifiChanged = (ssid != String(cfgSsid)) || (pass != String(cfgPass)) || (router != String(cfgRouter));

  strncpy(cfgSsid, ssid.c_str(), sizeof(cfgSsid)-1); cfgSsid[sizeof(cfgSsid)-1]=0;
  strncpy(cfgPass, pass.c_str(), sizeof(cfgPass)-1); cfgPass[sizeof(cfgPass)-1]=0;
  strncpy(cfgRouter, router.c_str(), sizeof(cfgRouter)-1); cfgRouter[sizeof(cfgRouter)-1]=0;
  strncpy(cfgRouterUser, ruser.c_str(), sizeof(cfgRouterUser)-1); cfgRouterUser[sizeof(cfgRouterUser)-1]=0;
  strncpy(cfgRouterPass, rpass.c_str(), sizeof(cfgRouterPass)-1); cfgRouterPass[sizeof(cfgRouterPass)-1]=0;
  strncpy(cfgWarpIf, warpif.c_str(), sizeof(cfgWarpIf)-1); cfgWarpIf[sizeof(cfgWarpIf)-1]=0;
  strncpy(cfgVpnIf, vpnif.c_str(), sizeof(cfgVpnIf)-1); cfgVpnIf[sizeof(cfgVpnIf)-1]=0;
  cfgShowTs = server.hasArg("showts");
  cfgShowSteer = server.hasArg("showsteer");
  cfgShowClients = server.hasArg("showcli");
  cfgShowWarp = server.hasArg("showwarp");
  cfgShowVpn = server.hasArg("showvpn");
  cfgShowCpu = server.hasArg("showcpu");
  cfgShowMem = server.hasArg("showmem");
  cfgShowWan = server.hasArg("showwan");
  cfgShowUptime = server.hasArg("showup");
  cfgRefresh = r;

  saveConfig();

  if (wifiChanged) {
    server.send(200, "text/html", "<h2>Saved. Rebooting...</h2>");
    delay(1000);
    ESP.restart();
  } else {
    server.sendHeader("Location", "/");
    server.send(303);
  }
}

static void startServer() {
  server.on("/", handleRoot);
  server.on("/scan", handleScan);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/reset", HTTP_POST, handleReset);
  server.begin();
}

static void startAP() {
  apMode = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP("ESP32-Setup", "12345678");
  Serial.print("AP IP: "); Serial.println(WiFi.softAPIP());
  startServer();
}

void setup() {
  Serial.begin(115200);

  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, HIGH);

  initButtons();

  lcd.begin();
  lcd.clearDisplay();
  lcd.display();

  lcd.setCursor(0, 0);
  lcd.setTextSize(1);
  lcd.setTextColor(BLACK);
  lcd.println("Booting...");
  lcd.display();

  if (digitalRead(BTN_UP) == LOW && digitalRead(BTN_DOWN) == LOW) {
    unsigned long s = millis();
    while (digitalRead(BTN_UP) == LOW && digitalRead(BTN_DOWN) == LOW && millis() - s < 2000) delay(10);
    if (millis() - s >= 2000) clearConfig();
  }

  if (!loadConfig()) {
    startAP();
    drawAP();
    return;
  }

  WiFi.mode(WIFI_STA);
  WiFi.begin(cfgSsid, cfgPass);

  uint8_t tries = 0;
  while (WiFi.status() != WL_CONNECTED && tries < 30) {
    delay(500);
    tries++;
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() != WL_CONNECTED) {
    startAP();
    drawAP();
    return;
  }

  Serial.print("IP: "); Serial.println(WiFi.localIP());

  startServer();

  fetchStatus(true);

  xTaskCreate(fetchTask, "fetch", 8192, NULL, 1, NULL);
}

void loop() {
  checkResetHold();

  if (apMode) {
    server.handleClient();
    delay(10);
    return;
  }

  server.handleClient();

  updateButtons();

  if (screen == SCR_MAIN) {
    if (consume(2)) { screen = SCR_MENU; menuSel = 0; drawMenu(); }
  } else if (screen == SCR_MENU) {
    if (consume(0)) { menuSel = (menuSel + menuCount - 1) % menuCount; drawMenu(); }
    if (consume(1)) { menuSel = (menuSel + 1) % menuCount; drawMenu(); }
    if (consume(2)) {
      if (menuSel == 0) { screen = SCR_DETAIL; detailScroll = 0; drawDetail(); }
      else if (menuSel == 1) { pending = 0; screen = SCR_CONFIRM; drawConfirm(); }
      else if (menuSel == 2) { pending = 1; screen = SCR_CONFIRM; drawConfirm(); }
      else if (menuSel == 3) { pending = 2; screen = SCR_CONFIRM; drawConfirm(); }
      else if (menuSel == 4) { pending = 3; screen = SCR_CONFIRM; drawConfirm(); }
      else { screen = SCR_MAIN; drawMain(); }
    }
  } else if (screen == SCR_DETAIL) {
    if (consume(0)) { if (detailScroll > 0) { detailScroll--; drawDetail(); } }
    if (consume(1)) { detailScroll++; drawDetail(); }
    if (consume(2)) { screen = SCR_MENU; drawMenu(); }
  } else if (screen == SCR_CONFIRM) {
    if (consume(2)) { doAction(pending); screen = SCR_MAIN; drawMain(); }
    if (consume(0)) { screen = SCR_MENU; drawMenu(); }
  }

  if (dataDirty) {
    dataDirty = false;
    if (screen == SCR_MAIN) drawMain();
    else if (screen == SCR_DETAIL) drawDetail();
  }

  delay(10);
}