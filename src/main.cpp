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
static bool apMode = false;

static Preferences prefs;

static bool loadConfig() {
  prefs.begin("wifi", true);
  String s = prefs.getString("ssid", "");
  if (s.length() == 0) { prefs.end(); return false; }
  strncpy(cfgSsid, s.c_str(), sizeof(cfgSsid) - 1); cfgSsid[sizeof(cfgSsid)-1] = 0;
  String p = prefs.getString("pass", "");
  strncpy(cfgPass, p.c_str(), sizeof(cfgPass) - 1); cfgPass[sizeof(cfgPass)-1] = 0;
  String r = prefs.getString("router", "192.168.1.1");
  strncpy(cfgRouter, r.c_str(), sizeof(cfgRouter) - 1); cfgRouter[sizeof(cfgRouter)-1] = 0;
  prefs.end();
  return true;
}

static void saveConfig(const char* ssid, const char* pass, const char* router) {
  prefs.begin("wifi", false);
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.putString("router", router);
  prefs.end();
}

static void clearConfig() {
  prefs.begin("wifi", false);
  prefs.clear();
  prefs.end();
}

static String statusUrl() { return String("http://") + cfgRouter + "/cgi-bin/status.sh"; }
static String actionUrl() { return String("http://") + cfgRouter + "/cgi-bin/action.sh"; }

// ---------- data ----------
static int tsTotal = 0, tsOnline = 0, steerWarn = 0, steerFail = 0, clients = 0;
static bool steerStopped = false;
static bool warpUp = false, vpnUp = false;
static float warpRx = 0, warpTx = 0, vpnRx = 0, vpnTx = 0;
static char warpIp[16] = "", vpnIp[16] = "";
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

  lcd.print("TS:"); lcd.print(tsOnline); lcd.print("/"); lcd.print(tsTotal);
  lcd.print(" C:"); lcd.println(clients);

  lcd.print("Steer "); lcd.print(steerStopped ? "OFF" : "ON");
  lcd.print(" W"); lcd.print(steerWarn);
  lcd.print(" F"); lcd.println(steerFail);

  lcd.print("Warp "); lcd.println(warpUp ? "UP" : "DN");
  lcd.print("R"); lcd.print(warpRx, 2); lcd.print(" T"); lcd.print(warpTx, 2);
  lcd.println(" MB/s");

  lcd.print("VPN "); lcd.println(vpnUp ? "UP" : "DN");
  lcd.print("R"); lcd.print(vpnRx, 2); lcd.print(" T"); lcd.print(vpnTx, 2);
  lcd.println(" MB/s");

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
  String lines[16];
  int n = 0;
  lines[n++] = "Details";
  lines[n++] = "TS " + String(tsOnline) + "/" + String(tsTotal);
  lines[n++] = "Steer " + String(steerStopped ? "OFF" : "ON") + " W" + String(steerWarn) + " F" + String(steerFail);
  lines[n++] = "Clients " + String(clients);
  lines[n++] = String("Warp ") + (warpUp ? "UP" : "DN");
  lines[n++] = String(" ") + warpIp;
  lines[n++] = String(" R") + String(warpRx, 2) + " MB/s";
  lines[n++] = String(" T") + String(warpTx, 2) + " MB/s";
  lines[n++] = String("VPN ") + (vpnUp ? "UP" : "DN");
  lines[n++] = String(" ") + vpnIp;
  lines[n++] = String(" R") + String(vpnRx, 2) + " MB/s";
  lines[n++] = String(" T") + String(vpnTx, 2) + " MB/s";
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
  lcd.println("192.168.4.1");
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
  int code = http.GET();
  if (code == 200) {
    String payload = http.getString();
    StaticJsonDocument<512> doc;
    DeserializationError err = deserializeJson(doc, payload);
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
      strncpy(warpIp, wip, sizeof(warpIp) - 1); warpIp[sizeof(warpIp) - 1] = 0;
      const char* vip = doc["vpn_ip"] | "";
      strncpy(vpnIp, vip, sizeof(vpnIp) - 1); vpnIp[sizeof(vpnIp) - 1] = 0;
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
  lcd.clearDisplay();
  lcd.setCursor(0, 0);
  lcd.setTextSize(1);
  lcd.setTextColor(BLACK);
  lcd.println("Sending...");
  lcd.display();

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

  HTTPClient http;
  String cmd = (which == 0) ? "steer_off" : (which == 1 ? "steer_on" : "reboot");
  String url = actionUrl() + "?cmd=" + cmd;
  http.begin(url);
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
    vTaskDelay(pdMS_TO_TICKS(5000));
  }
}

// ---------- web server (AP setup) ----------
static WebServer server(80);

static const char* SETUP_HTML = R"rawliteral(
<!DOCTYPE html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32 Setup</title>
<style>body{font-family:sans-serif;max-width:420px;margin:40px auto;padding:0 16px}
input{width:100%;padding:8px;margin:6px 0;box-sizing:border-box}
button{padding:10px 16px;margin-top:8px}</style></head>
<body>
<h2>ESP32 Wi-Fi Setup</h2>
<form method="POST" action="/save">
<label>Wi-Fi SSID</label><input name="ssid" required>
<label>Password</label><input name="pass" type="password">
<label>Router IP</label><input name="router" value="192.168.1.1" required>
<button type="submit">Save &amp; Reboot</button>
</form>
</body></html>
)rawliteral";

static void handleRoot() { server.send(200, "text/html", SETUP_HTML); }

static void handleSave() {
  String ssid = server.arg("ssid");
  String pass = server.arg("pass");
  String router = server.arg("router");
  if (router.length() == 0) router = "192.168.1.1";
  saveConfig(ssid.c_str(), pass.c_str(), router.c_str());
  server.send(200, "text/html", "<h2>Saved. Rebooting...</h2>");
  delay(1000);
  ESP.restart();
}

static void startAP() {
  apMode = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP("ESP32-Setup", "12345678");
  IPAddress ip = WiFi.softAPIP();
  Serial.print("AP IP: "); Serial.println(ip);
  server.on("/", handleRoot);
  server.on("/save", HTTP_POST, handleSave);
  server.begin();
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

  // boot-time reset: hold both buttons 2s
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