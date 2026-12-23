#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiUdp.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <PCF8814.h>
#include <HijelHID_BLEKeyboard.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "driver/rtc_io.h"
#include "esp_sleep.h"
#include "nvs_flash.h"

#define PIN_SCE   8
#define PIN_SCLK  10
#define PIN_SDIN  9
#define PIN_RST   7
#define PIN_LED   6

#define BTN_UP    4
#define BTN_DOWN  5
#define BTN_OK    11
#define PIN_BUZZ  12
#define PIN_BAT   1   // ADC1_CH0, battery divider B+ -> 100k -> GPIO1 -> 100k -> GND
#define PIN_CHRG  3   // TP4054 CHRG: open drain, LOW while charging (10k pull-up to 3V3)

// arduino-esp32 3.3.7+ workaround: keep BLE controller memory for NimBLE.
// NimBLE already defines bleInUse(); overriding btInUse() is enough.
extern "C" {
bool btInUse(void) { return true; }
}

PCF8814 lcd(PIN_SCE, PIN_SCLK, PIN_SDIN, PIN_RST);
static HijelHID_BLEKeyboard keyboard("EsPager");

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
static bool cfgShowBat = true;
static bool cfgShowVpn = true;
static bool cfgShowCpu = true;
static bool cfgShowMem = true;
static bool cfgShowUptime = false;
static bool cfgShowWan = true;
static bool cfgShowPcTemp = true;
static bool cfgShowIphoneBatt = true;
static int  cfgRefresh = 5;
static char cfgPcHost[64] = "";
static int  cfgPcPort = 8765;
static char cfgPcMac[24] = "";
static char cfgPcTargets[160] = "";
static char cfgTgToken[96] = "";
static char cfgTgChat[32] = "";
static bool cfgBle = true;
static bool cfgBeep = true;
static bool apMode = false;
static String scanList = "";
static volatile bool pcOnline = false;
static Preferences prefs;
#define PC_DISCOVER_PORT 8766
#define PC_ANNOUNCE_PORT 8767
static portMUX_TYPE pcCfgMux = portMUX_INITIALIZER_UNLOCKED;

static void getPcHost(char* out, size_t n) {
  portENTER_CRITICAL(&pcCfgMux);
  strncpy(out, cfgPcHost, n - 1);
  out[n - 1] = 0;
  portEXIT_CRITICAL(&pcCfgMux);
}

static void getPcMac(char* out, size_t n) {
  portENTER_CRITICAL(&pcCfgMux);
  strncpy(out, cfgPcMac, n - 1);
  out[n - 1] = 0;
  portEXIT_CRITICAL(&pcCfgMux);
}

static void setPcConfig(const char* host, const char* mac) {
  portENTER_CRITICAL(&pcCfgMux);
  strncpy(cfgPcHost, host ? host : "", sizeof(cfgPcHost) - 1);
  cfgPcHost[sizeof(cfgPcHost) - 1] = 0;
  if (mac && mac[0]) {
    strncpy(cfgPcMac, mac, sizeof(cfgPcMac) - 1);
    cfgPcMac[sizeof(cfgPcMac) - 1] = 0;
  }
  portEXIT_CRITICAL(&pcCfgMux);
}

static void savePcConfig(const char* host, const char* mac) {
  prefs.begin("cfg", false);
  prefs.putString("pchost", host ? host : "");
  if (mac && mac[0]) prefs.putString("pcmac", mac);
  prefs.end();
}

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
  cfgShowBat = prefs.getBool("showbat", true);
  cfgShowVpn = prefs.getBool("showvpn", true);
  cfgShowCpu = prefs.getBool("showcpu", true);
  cfgShowMem = prefs.getBool("showmem", true);
  cfgShowUptime = prefs.getBool("showup", false);
  cfgShowWan = prefs.getBool("showwan", true);
  cfgShowPcTemp = prefs.getBool("showpct", true);
  cfgShowIphoneBatt = prefs.getBool("showipb", true);
  cfgRefresh = prefs.getInt("refresh", 5);
  if (cfgRefresh < 3) cfgRefresh = 3;
  String ph = prefs.getString("pchost", "");
  strncpy(cfgPcHost, ph.c_str(), sizeof(cfgPcHost)-1); cfgPcHost[sizeof(cfgPcHost)-1]=0;
  cfgPcPort = prefs.getInt("pcport", 8765);
  if (cfgPcPort < 1 || cfgPcPort > 65535) cfgPcPort = 8765;
  String pm = prefs.getString("pcmac", "");
  strncpy(cfgPcMac, pm.c_str(), sizeof(cfgPcMac)-1); cfgPcMac[sizeof(cfgPcMac)-1]=0;
  String pt = prefs.getString("pctargets", "");
  strncpy(cfgPcTargets, pt.c_str(), sizeof(cfgPcTargets)-1); cfgPcTargets[sizeof(cfgPcTargets)-1]=0;
  String tt = prefs.getString("tgtoken", "");
  strncpy(cfgTgToken, tt.c_str(), sizeof(cfgTgToken)-1); cfgTgToken[sizeof(cfgTgToken)-1]=0;
  String tc = prefs.getString("tgchat", "");
  strncpy(cfgTgChat, tc.c_str(), sizeof(cfgTgChat)-1); cfgTgChat[sizeof(cfgTgChat)-1]=0;
  cfgBle = prefs.getBool("ble", true);
  cfgBeep = prefs.getBool("beep", true);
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
  prefs.putBool("showbat", cfgShowBat);
  prefs.putBool("showvpn", cfgShowVpn);
  prefs.putBool("showcpu", cfgShowCpu);
  prefs.putBool("showmem", cfgShowMem);
  prefs.putBool("showup", cfgShowUptime);
  prefs.putBool("showwan", cfgShowWan);
  prefs.putBool("showpct", cfgShowPcTemp);
  prefs.putBool("showipb", cfgShowIphoneBatt);
  prefs.putInt("refresh", cfgRefresh);
  prefs.putString("pchost", cfgPcHost);
  prefs.putInt("pcport", cfgPcPort);
  prefs.putString("pcmac", cfgPcMac);
  prefs.putString("pctargets", cfgPcTargets);
  prefs.putString("tgtoken", cfgTgToken);
  prefs.putString("tgchat", cfgTgChat);
  prefs.putBool("ble", cfgBle);
  prefs.putBool("beep", cfgBeep);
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
static int batPct = -1;
static float batVolt = 0;
static bool batCharging = false;

// Li-ion discharge curve for this device under its own load (about 100 mA).
// Calibrated by the user: 3.65 V = 0% (empty), 4.15 V = 100% (full).
static const float kBv[] = {3.65f, 3.70f, 3.75f, 3.80f, 3.85f, 3.90f, 3.95f, 4.00f, 4.05f, 4.09f, 4.12f, 4.15f};
static const int   kBp[] = {   0,      8,     16,    25,    34,    43,    52,    62,    72,    83,    92,   100};

static int pctFromVolt(float v) {
  if (v <= kBv[0]) return 0;
  if (v >= kBv[11]) return 100;
  for (int i = 1; i < 12; i++) {
    if (v <= kBv[i]) {
      float k = (v - kBv[i - 1]) / (kBv[i] - kBv[i - 1]);
      return (int)(kBp[i - 1] + k * (kBp[i] - kBp[i - 1]) + 0.5f);
    }
  }
  return 100;
}

// Charging is detected by a voltage step: the charger pushes the cell up by
// about 0.1 V, and removing it drops the voltage the same way. The unloaded
// level (batBaseV) is kept in NVS so a boot with the charger already plugged in
// still sees the step. The CHRG pin is used as an extra signal when wired.
static float batBaseV = -1;          // cell voltage without the charger
static unsigned long batBaseSavedAt = 0;

static void saveBatBase() {
  prefs.begin("cfg", false);
  prefs.putFloat("batbase2", batBaseV);
  prefs.end();
  batBaseSavedAt = millis();
}
static void loadBatBase() {
  prefs.begin("cfg", true);
  // Two keys: take the lower one, the unloaded level is never the higher value.
  float a = prefs.getFloat("batbase2", 0.0f);
  float b = prefs.getFloat("batbase", 0.0f);
  if (a > 0 && b > 0) batBaseV = a < b ? a : b;
  else batBaseV = a > 0 ? a : b;
  prefs.end();
  if (batBaseV < 2.5f || batBaseV > 4.4f) batBaseV = -1;
  // Save the first unloaded sample right away, then every 5 minutes.
  batBaseSavedAt = millis() - 300000UL;
}

static float batChgMax = 0;   // highest voltage seen while the charger is on
static bool batFullLatch = false;  // stays at 100% for a while after a full charge
static unsigned long batChgMaxAt = 0;  // when that peak was seen
static int batChgPct = -1;    // percent at the moment charging started
static unsigned long batChgStart = 0;
static void detectCharging() {
  // Voltage only: the CHRG pin can stay low and would latch "charging"
  // after the cable is removed.
  if (!batCharging) {
    if (batBaseV > 0 && batVolt - batBaseV >= 0.06f) {
      batCharging = true;          // voltage jumped up: charger on
      batChgMax = batVolt;
      batChgMaxAt = millis();
    } else {
      // Track the unloaded voltage while the charger is off.
      if (batBaseV <= 0 || batVolt < batBaseV) batBaseV = batVolt;
      else batBaseV += (batVolt - batBaseV) * 0.1f;
      if (millis() - batBaseSavedAt >= 300000UL) saveBatBase();
    }
  } else {
    if (batVolt > batChgMax + 0.005f) { batChgMax = batVolt; batChgMaxAt = millis(); }
    // Clear on a small drop too, and also if the voltage has not risen for 20 s
    // (the charger stopped pushing).
    bool off = (batVolt <= batChgMax - 0.03f) ||
               (millis() - batChgMaxAt >= 20000UL && batVolt < batChgMax);
    if (off) {
      batCharging = false;         // voltage dropped: charger off
      batBaseV = batVolt;
    }
  }
}

// Battery voltage from the B+ pad through a 1:2 divider (100k + 100k).
static void readBattery() {
  // Median of 9 samples: the divider has high impedance, single reads are noisy.
  uint32_t v[9];
  for (int i = 0; i < 9; i++) v[i] = analogReadMilliVolts(PIN_BAT);
  for (int i = 1; i < 9; i++) {
    uint32_t x = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
    v[j + 1] = x;
  }
  float mv = v[4] * 2.0f;
  if (mv < 2500 || mv > 4600) { batPct = -1; batVolt = 0; batCharging = false; return; }
  bool wasCharging = batCharging;
  batVolt = mv / 1000.0f;
  detectCharging();
  static float lastPctV = 0;
  if (batCharging) {
    // While charging the cell voltage says little about the real charge: the
    // charger pushes it to 4.0 V and more within minutes. So hold the value
    // from before charging and add 1% every 3 minutes: the number climbs
    // slowly and stays close to the truth. After unplugging it is measured.
    if (!wasCharging || batChgPct < 0) {
      batChgPct = batPct >= 0 ? batPct : pctFromVolt(batVolt - 0.10f);
      batChgStart = millis();
      batChgMax = batVolt;
      batChgMaxAt = millis();
    }
    if (batVolt >= 4.14f) batFullLatch = true;
    int p = batChgPct + (int)((millis() - batChgStart) / 180000UL);
    batPct = p > 100 ? 100 : p;
    if (batFullLatch) batPct = 100;
  } else {
    // After a full charge the cell voltage sags under load and would read low.
    // Keep 100% until it has really dropped, then follow the voltage curve.
    if (batFullLatch) {
      if (batVolt >= 3.95f) { batPct = 100; lastPctV = batVolt; }
      else batFullLatch = false;
    }
    if (!batFullLatch) {
      // 10 mV hysteresis: keeps the shown percent from flickering on ADC noise.
      if (batPct < 0 || fabsf(batVolt - lastPctV) >= 0.010f) {
        batPct = pctFromVolt(batVolt);
        lastPctV = batVolt;
      }
    }
  }
}
static float warpRx = 0, warpTx = 0, vpnRx = 0, vpnTx = 0;
static char warpIp[16] = "", vpnIp[16] = "";
static char warpIf[16] = "", vpnIf[16] = "";
static char uptimeStr[16] = "", wanIp[16] = "";
static int cpuPct = 0, memPct = 0;
static volatile int pcCpuTemp = -1, pcGpuTemp = -1;
static volatile int iphoneBatt = -1;
static bool ok = false;
static volatile bool dataDirty = false;

// ---------- buttons ----------
struct Button {
  int pin;
  bool lastRaw;
  bool stable;
  unsigned long lastChange;
  bool pressed;
  bool longFired;
  bool longPressed;
  unsigned long pressStart;
};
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
    btns[i].longFired = false;
    btns[i].longPressed = false;
    btns[i].pressStart = 0;
  }
}

static void updateButtons() {
  unsigned long now = millis();
  for (int i = 0; i < 3; i++) {
    bool raw = (digitalRead(btns[i].pin) == LOW);
    if (raw != btns[i].lastRaw) {
      btns[i].lastRaw = raw;
      btns[i].lastChange = now;
    }
    if (now - btns[i].lastChange > 25) {
      if (raw != btns[i].stable) {
        btns[i].stable = raw;
        if (raw) {
          if (i == 2) {
            btns[i].pressStart = now;
            btns[i].longFired = false;
          } else {
            btns[i].pressed = true;
          }
        } else {
          if (i == 2 && !btns[i].longFired) btns[i].pressed = true;
        }
      }
    }
    // Physical OK: hold 0.7 s to exit / go back.
    if (i == 2 && btns[i].stable && !btns[i].longFired && now - btns[i].pressStart >= 700) {
      btns[i].longFired = true;
      btns[i].longPressed = true;
    }
  }
}

static bool consume(int idx) {
  if (btns[idx].pressed) { btns[idx].pressed = false; return true; }
  return false;
}

static bool consumeLong(int idx) {
  if (btns[idx].longPressed) { btns[idx].longPressed = false; return true; }
  return false;
}

// ---------- menu state ----------
enum Screen { SCR_MAIN, SCR_MENU, SCR_SUBMENU, SCR_CONFIRM, SCR_DETAIL, SCR_NOTIF };
static Screen screen = SCR_MAIN;
static int mainSel = 0;
static int cat = 0;
static int subSel = 0;
static int subTop = 0;
static int detailScroll = 0;
static int pendingAct = 0;
static int notifSel = 0;
static bool notifPendingOpen = false;
static bool notifDirty = false;
static unsigned long notifAutoClose = 0;
static Screen notifBackScreen = SCR_MAIN;
static volatile bool uiDirty = false;
static volatile bool pcFinding = false;
static String pcStatus = "";
static unsigned long pcStatusUntil = 0;
static String bleStatus = "";
static unsigned long bleStatusUntil = 0;
static bool ancsReady = false;

enum MenuAction {
  ACT_DETAILS, ACT_NOTIFS,
  ACT_STEER_TOGGLE, ACT_ROUTER_REBOOT, ACT_RESET_WIFI,
  ACT_PC_SHUTDOWN, ACT_PC_REBOOT, ACT_PC_SLEEP, ACT_PC_LOCK,
  ACT_PC_PLAYPAUSE, ACT_PC_NEXT, ACT_PC_PREV, ACT_PC_VOLUP, ACT_PC_VOLDOWN, ACT_PC_WAKE, ACT_PC_FIND,
  ACT_BLE_PLAYPAUSE, ACT_BLE_NEXT, ACT_BLE_PREV, ACT_BLE_SHUTTER, ACT_BLE_VOLDOWN, ACT_BLE_MUTE,
  ACT_SLEEP, ACT_FULL_RESET
};

struct SubItem { const char* label; int act; bool confirm; };
enum Category { CAT_OPENWRT, CAT_PC, CAT_IPHONE, CAT_SYSTEM };
static const SubItem owItems[] = {
  {"Детали", ACT_DETAILS, false},
  {"Steer вкл/выкл", ACT_STEER_TOGGLE, false},
  {"Перезагр. роутер", ACT_ROUTER_REBOOT, true},
};
static const SubItem pcItems[] = {
  {"Выключить", ACT_PC_SHUTDOWN, true},
  {"Перезагрузить", ACT_PC_REBOOT, true},
  {"Сон", ACT_PC_SLEEP, false},
  {"Блокировка", ACT_PC_LOCK, false},
  {"Play/Pause", ACT_PC_PLAYPAUSE, false},
  {"Следующий", ACT_PC_NEXT, false},
  {"Предыдущий", ACT_PC_PREV, false},
  {"Громкость +", ACT_PC_VOLUP, false},
  {"Громкость -", ACT_PC_VOLDOWN, false},
  {"Включить WOL", ACT_PC_WAKE, false},
  {"Найти ПК", ACT_PC_FIND, false},
};
static const SubItem ipItems[] = {
  {"Play/Pause", ACT_BLE_PLAYPAUSE, false},
  {"Следующий", ACT_BLE_NEXT, false},
  {"Предыдущий", ACT_BLE_PREV, false},
  {"Затвор камеры", ACT_BLE_SHUTTER, false},
  {"Громкость -", ACT_BLE_VOLDOWN, false},
  {"Без звука", ACT_BLE_MUTE, false},
};
static const SubItem sysItems[] = {
  {"Детали", ACT_DETAILS, false},
  {"Выключить", ACT_SLEEP, true},
  {"Сброс Wi-Fi", ACT_RESET_WIFI, true},
  {"Полный сброс", ACT_FULL_RESET, true},
};
struct CatDef { const char* title; const SubItem* items; int count; int statusLines; };
static const CatDef cats[] = {
  {"OpenWrt", owItems, (int)(sizeof(owItems) / sizeof(owItems[0])), 3},
  {"ПК (Windows)", pcItems, (int)(sizeof(pcItems) / sizeof(pcItems[0])), 1},
  {"iPhone (BLE)", ipItems, (int)(sizeof(ipItems) / sizeof(ipItems[0])), 1},
  {"Система", sysItems, (int)(sizeof(sysItems) / sizeof(sysItems[0])), 0},
};
struct MainEntry { const char* label; int target; };
static const MainEntry mainItems[] = {
  {"OpenWrt", CAT_OPENWRT},
  {"ПК (Windows)", CAT_PC},
  {"iPhone (BLE)", CAT_IPHONE},
  {"Уведомления", -1},
  {"Система", CAT_SYSTEM},
};
static const int mainCount = sizeof(mainItems) / sizeof(mainItems[0]);
#define TEXT_COLS 16

// ---------- notifications ----------
struct Notif { char src[24]; char title[64]; char msg[160]; uint32_t uid; bool fromPhone; };
#define NOTIF_MAX 6
static Notif notifs[NOTIF_MAX];
static int notifCount = 0;
static void drawNotif();
static String pcMainLine();

// 5x7 Cyrillic glyphs, 7 rows of 5 pixels (left to right).
// Lowercase letters use the same glyphs (all caps style on the small LCD).
static const uint8_t cyrFont[33][7] = {
  {0b01110,0b10001,0b10001,0b11111,0b10001,0b10001,0b10001}, // A
  {0b11111,0b10000,0b10000,0b11110,0b10001,0b10001,0b11110}, // B
  {0b11110,0b10001,0b10001,0b11110,0b10001,0b10001,0b11110}, // V
  {0b11111,0b10000,0b10000,0b10000,0b10000,0b10000,0b10000}, // G
  {0b01110,0b01010,0b01010,0b01010,0b01010,0b11111,0b10001}, // D
  {0b11111,0b10000,0b10000,0b11110,0b10000,0b10000,0b11111}, // E
  {0b10101,0b10101,0b01110,0b00100,0b01110,0b10101,0b10101}, // Zh
  {0b11110,0b00001,0b00001,0b01110,0b00001,0b00001,0b11110}, // Z
  {0b10001,0b10001,0b10011,0b10101,0b11001,0b10001,0b10001}, // I
  {0b01010,0b10001,0b10011,0b10101,0b11001,0b10001,0b10001}, // Y
  {0b10001,0b10010,0b10100,0b11000,0b10100,0b10010,0b10001}, // K
  {0b00111,0b01001,0b01001,0b01001,0b01001,0b01001,0b11001}, // L
  {0b10001,0b11011,0b10101,0b10101,0b10001,0b10001,0b10001}, // M
  {0b10001,0b10001,0b10001,0b11111,0b10001,0b10001,0b10001}, // N
  {0b01110,0b10001,0b10001,0b10001,0b10001,0b10001,0b01110}, // O
  {0b11111,0b10001,0b10001,0b10001,0b10001,0b10001,0b10001}, // P
  {0b11110,0b10001,0b10001,0b11110,0b10000,0b10000,0b10000}, // R
  {0b01110,0b10001,0b10000,0b10000,0b10000,0b10001,0b01110}, // S
  {0b11111,0b00100,0b00100,0b00100,0b00100,0b00100,0b00100}, // T
  {0b10001,0b10001,0b10001,0b01110,0b00100,0b00100,0b01000}, // U
  {0b00100,0b01110,0b10101,0b10101,0b10101,0b01110,0b00100}, // F
  {0b10001,0b10001,0b01010,0b00100,0b01010,0b10001,0b10001}, // H
  {0b10010,0b10010,0b10010,0b10010,0b10010,0b11111,0b00001}, // C (ts)
  {0b10001,0b10001,0b10001,0b01111,0b00001,0b00001,0b00001}, // Ch
  {0b10101,0b10101,0b10101,0b10101,0b10101,0b10101,0b11111}, // Sh
  {0b10101,0b10101,0b10101,0b10101,0b10101,0b11111,0b00001}, // Shch
  {0b11100,0b00100,0b00100,0b00111,0b00101,0b00101,0b00111}, // hard sign
  {0b10001,0b10001,0b10001,0b11101,0b10101,0b10101,0b11101}, // Yeri
  {0b10000,0b10000,0b10000,0b11110,0b10010,0b10010,0b11110}, // soft sign
  {0b01111,0b10000,0b10000,0b01110,0b10000,0b10000,0b01111}, // E rev
  {0b10111,0b10101,0b10101,0b11101,0b10101,0b10101,0b10111}, // Yu
  {0b01111,0b10001,0b10001,0b01111,0b00101,0b01001,0b10001}, // Ya
  {0b01010,0b11111,0b10000,0b11110,0b10000,0b10000,0b11111}, // Yo
};

// Lowercase Cyrillic glyphs (rows 2-6 = x-height, rows 0-1 for ascenders/dots).
static const uint8_t cyrLowerFont[33][7] = {
  {0b00000,0b00000,0b01110,0b00001,0b01111,0b10001,0b01111}, // a
  {0b00110,0b01000,0b01110,0b10001,0b10001,0b10001,0b01110}, // b
  {0b00000,0b00000,0b11110,0b10001,0b11110,0b10001,0b11110}, // v
  {0b00000,0b00000,0b11111,0b10000,0b10000,0b10000,0b10000}, // g
  {0b00000,0b00000,0b01111,0b01010,0b01010,0b01010,0b11111}, // d
  {0b00000,0b00000,0b01110,0b10001,0b11111,0b10000,0b01110}, // e
  {0b00000,0b00000,0b10101,0b10101,0b01110,0b10101,0b10101}, // zh
  {0b00000,0b00000,0b01110,0b00001,0b00110,0b00001,0b01110}, // z
  {0b00000,0b00000,0b10001,0b10011,0b10101,0b11001,0b10001}, // i
  {0b01110,0b00000,0b10001,0b10011,0b10101,0b11001,0b10001}, // y
  {0b00000,0b00000,0b10001,0b10010,0b11100,0b10010,0b10001}, // k
  {0b00000,0b00000,0b00111,0b01001,0b01001,0b01001,0b10001}, // l
  {0b00000,0b00000,0b10001,0b11011,0b10101,0b10001,0b10001}, // m
  {0b00000,0b00000,0b10001,0b10001,0b11111,0b10001,0b10001}, // n
  {0b00000,0b00000,0b01110,0b10001,0b10001,0b10001,0b01110}, // o
  {0b00000,0b00000,0b11111,0b10001,0b10001,0b10001,0b10001}, // p
  {0b00000,0b00000,0b11110,0b10001,0b11110,0b10000,0b10000}, // r
  {0b00000,0b00000,0b01110,0b10001,0b10000,0b10001,0b01110}, // s
  {0b00000,0b00000,0b11111,0b00100,0b00100,0b00100,0b00100}, // t
  {0b00000,0b00000,0b10001,0b10001,0b01111,0b00010,0b01100}, // u
  {0b00100,0b11111,0b10101,0b10101,0b10101,0b10101,0b01110}, // f
  {0b00000,0b00000,0b10001,0b01010,0b00100,0b01010,0b10001}, // h
  {0b00000,0b00000,0b10010,0b10010,0b10010,0b10010,0b11111}, // c
  {0b00000,0b00000,0b10001,0b10001,0b01111,0b00001,0b00001}, // ch
  {0b00000,0b00000,0b10101,0b10101,0b10101,0b10101,0b11111}, // sh
  {0b00000,0b10101,0b10101,0b10101,0b10101,0b11111,0b00001}, // shch
  {0b00000,0b11100,0b01000,0b01110,0b01001,0b01001,0b01110}, // hard sign
  {0b00000,0b10001,0b10001,0b11101,0b10101,0b10101,0b11101}, // yeri
  {0b00000,0b10000,0b10000,0b11110,0b10001,0b10001,0b11110}, // soft sign
  {0b00000,0b00000,0b01110,0b00001,0b00111,0b00001,0b01110}, // e rev
  {0b00000,0b00000,0b10110,0b10101,0b11101,0b10101,0b10110}, // yu
  {0b00000,0b00000,0b01111,0b10001,0b01111,0b00101,0b01001}, // ya
  {0b01010,0b00000,0b01110,0b10001,0b11111,0b10000,0b01110}, // yo
};

static uint32_t nextUtf8(const unsigned char*& p) {
  uint8_t c = *p;
  if (c < 0x80) { p++; return c; }
  if ((c & 0xE0) == 0xC0 && p[1]) {
    uint32_t cp = ((uint32_t)(c & 0x1F) << 6) | (p[1] & 0x3F);
    p += 2;
    return cp;
  }
  if ((c & 0xF0) == 0xE0 && p[1] && p[2]) {
    uint32_t cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    p += 3;
    return cp;
  }
  if ((c & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
    uint32_t cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
    p += 4;
    return cp;
  }
  p++;
  return '?';
}

static int cyrIndex(uint32_t cp) {
  if (cp >= 0x0410 && cp <= 0x042F) return (int)(cp - 0x0410);
  if (cp >= 0x0430 && cp <= 0x044F) return (int)(cp - 0x0430);
  if (cp == 0x0401 || cp == 0x0451) return 32;
  return -1;
}

static char asciiForCp(uint32_t cp) {
  if (cp >= 0x20 && cp <= 0x7E) return (char)cp;
  switch (cp) {
    case 0x00A0: case 0x2009: case 0x202F: return ' ';
    case 0x00AB: case 0x00BB: case 0x201C: case 0x201D: case 0x201E: return '"';
    case 0x2018: case 0x2019: return '\'';
    case 0x2013: case 0x2014: case 0x2212: return '-';
    case 0x2026: return '.';
    case 0x2116: return '#';
    case 0x0009: case 0x000A: case 0x000D: return ' ';
    default: return 0;
  }
}

static int cpCell(uint32_t cp) {
  if (cyrIndex(cp) >= 0) return 1;
  if (asciiForCp(cp)) return 1;
  return 0; // emoji and unknown symbols are skipped
}

static bool cyrIsLower(uint32_t cp) {
  return (cp >= 0x0430 && cp <= 0x044F) || cp == 0x0451;
}

static void drawCyrGlyph(int x, int y, int idx, uint16_t fg, uint16_t bg, bool lower) {
  lcd.fillRect(x, y, 6, 8, bg);
  const uint8_t* glyph = lower ? cyrLowerFont[idx] : cyrFont[idx];
  for (int r = 0; r < 7; r++) {
    uint8_t row = glyph[r];
    for (int c = 0; c < 5; c++) {
      if (row & (0x10 >> c)) lcd.drawPixel(x + c, y + r, fg);
    }
  }
}

static void uiText(int x, int y, const String& text, uint16_t fg, uint16_t bg, int maxCols) {
  const unsigned char* p = (const unsigned char*)text.c_str();
  int col = 0;
  while (*p && col < maxCols) {
    uint32_t cp = nextUtf8(p);
    int ci = cyrIndex(cp);
    char ac = asciiForCp(cp);
    if (ci >= 0) {
      drawCyrGlyph(x + col * 6, y, ci, fg, bg, cyrIsLower(cp));
      col++;
    } else if (ac) {
      lcd.fillRect(x + col * 6, y, 6, 8, bg);
      lcd.drawChar(x + col * 6, y, (unsigned char)ac, fg, bg, 1);
      col++;
    }
  }
}

static void uiLine(int row, const String& text, bool invert = false) {
  if (row < 0 || row > 7) return;
  int y = row * 8;
  if (invert) lcd.fillRect(0, y, PCF8814_WIDTH, 8, BLACK);
  uiText(0, y, text, invert ? WHITE : BLACK, invert ? BLACK : WHITE, TEXT_COLS);
}

static void wrapUtf8(const String& text, String* lines, int& n, int maxLines, int cols = TEXT_COLS) {
  const unsigned char* p = (const unsigned char*)text.c_str();
  String cur = "";
  int col = 0;
  while (*p && n < maxLines) {
    const unsigned char* start = p;
    uint32_t cp = nextUtf8(p);
    if (cp == '\n' || cp == '\r') {
      lines[n++] = cur;
      cur = "";
      col = 0;
      continue;
    }
    int w = cpCell(cp);
    if (w == 0) continue;
    if (col + w > cols) {
      lines[n++] = cur;
      cur = "";
      col = 0;
      if (n >= maxLines) break;
    }
    cur.concat((const char*)start, (int)(p - start));
    col += w;
  }
  if (n < maxLines && cur.length() > 0) lines[n++] = cur;
}

static void copyUtf8(char* dst, size_t n, const char* src) {
  if (!dst || n == 0) return;
  const char* s = src ? src : "";
  size_t len = strlen(s);
  size_t maxLen = n - 1;
  if (len > maxLen) {
    len = maxLen;
    while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80) len--;
  }
  memcpy(dst, s, len);
  dst[len] = 0;
}

// Piezo buzzer / small speaker for new notifications (two short beeps,
// non-blocking, tone generated by the LEDC PWM on the pin).
static bool beepActive = false;
static unsigned long beepStart = 0;
static int beepStep = 0;
static int beepKind = 0;  // 1 = notification (3 beeps), 2 = short Telegram beep
static volatile bool tgBeepReq = false;

// Louder pattern: frequencies near the resonance of common piezo buzzers,
// longer pulses and three beeps: 2093 Hz, 2794 Hz, 2093 Hz.
#define BEEP_F1 2093
#define BEEP_F2 2794

// Use the LEDC PWM directly instead of tone()/noTone(), which re-attach and
// detach the channel on every call and can stutter while other tasks run.
static void beepTone(uint32_t freq) {
  ledcChangeFrequency(PIN_BUZZ, freq, 8);
  ledcWrite(PIN_BUZZ, 128);
}

static void beepSilence() {
  ledcWrite(PIN_BUZZ, 0);
}

static void beepNotify() {
  if (!cfgBeep || beepActive) return;
  beepActive = true;
  beepKind = 1;
  beepStep = 0;
  beepStart = millis();
  beepTone(BEEP_F1);
}

// One short high pip for a command from Telegram (different from the
// three-beep notification pattern).
static void beepShort() {
  if (!cfgBeep) return;
  beepActive = true;
  beepKind = 2;
  beepStep = 0;
  beepStart = millis();
  beepTone(3136);
}

static void updateBeep() {
  if (!beepActive) return;
  unsigned long t = millis() - beepStart;
  if (beepKind == 2) {
    if (t >= 60) {
      beepSilence();
      beepActive = false;
    }
    return;
  }
  if (beepStep == 0 && t >= 150) {
    beepSilence();
    beepStep = 1;
  } else if (beepStep == 1 && t >= 230) {
    beepTone(BEEP_F2);
    beepStep = 2;
  } else if (beepStep == 2 && t >= 410) {
    beepSilence();
    beepStep = 3;
  } else if (beepStep == 3 && t >= 490) {
    beepTone(BEEP_F1);
    beepStep = 4;
  } else if (beepStep == 4 && t >= 640) {
    beepSilence();
    beepActive = false;
  }
}

static void addNotifEx(const char* src, const char* title, const char* msg, uint32_t uid, bool fromPhone) {
  if (fromPhone) {
    for (int i = 0; i < notifCount; i++) {
      if (notifs[i].fromPhone && notifs[i].uid == uid) {
        copyUtf8(notifs[i].src, sizeof(notifs[i].src), src);
        copyUtf8(notifs[i].title, sizeof(notifs[i].title), title);
        copyUtf8(notifs[i].msg, sizeof(notifs[i].msg), msg);
        if (screen == SCR_MAIN) notifPendingOpen = true;
        else notifDirty = true;
        return;
      }
    }
  }
  if (notifCount < NOTIF_MAX) notifCount++;
  for (int i = notifCount - 1; i > 0; i--) notifs[i] = notifs[i - 1];
  copyUtf8(notifs[0].src, sizeof(notifs[0].src), src);
  copyUtf8(notifs[0].title, sizeof(notifs[0].title), title);
  copyUtf8(notifs[0].msg, sizeof(notifs[0].msg), msg);
  notifs[0].uid = uid;
  notifs[0].fromPhone = fromPhone;
  beepNotify();
  if (screen == SCR_MAIN) notifPendingOpen = true;
  else notifDirty = true;
}

static void addNotif(const char* src, const char* title, const char* msg) {
  addNotifEx(src, title, msg, 0, false);
}

static void removePhoneNotif(uint32_t uid) {
  for (int i = 0; i < notifCount; i++) {
    if (notifs[i].fromPhone && notifs[i].uid == uid) {
      for (int j = i; j < notifCount - 1; j++) notifs[j] = notifs[j + 1];
      notifCount--;
      if (notifSel >= notifCount) notifSel = (notifCount > 0) ? notifCount - 1 : 0;
      notifDirty = true;
      return;
    }
  }
}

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
      uiLine(0, "Сброс Wi-Fi", true);
      uiLine(1, "Перезагрузка...");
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
static int buildMainLines(String* lines, int cap) {
  int n = 0;
  auto add = [&](const String& s) { if (n < cap) lines[n++] = s; };
  add("EsPager");
  if (!ok) {
    add("Нет связи");
    add("с роутером");
  } else {
    if (cfgShowTs) {
      String s = "TS " + String(tsOnline) + "/" + String(tsTotal);
      if (cfgShowClients) s += " C:" + String(clients);
      add(s);
    } else if (cfgShowClients) {
      add("Клиенты " + String(clients));
    }
    if (cfgShowSteer) {
      add(String("Steer ") + (steerStopped ? "ВЫКЛ" : "ВКЛ") + " W" + String(steerWarn) + " F" + String(steerFail));
    }
    if (cfgShowCpu || cfgShowMem) {
      String s = "";
      if (cfgShowCpu) s += "CPU " + String(cpuPct) + "%";
      if (cfgShowCpu && cfgShowMem) s += " ";
      if (cfgShowMem) s += "M" + String(memPct) + "%";
      add(s);
    }
    add(pcMainLine());
    if (cfgShowPcTemp) {
      String c = pcCpuTemp >= 0 ? String(pcCpuTemp) + "C" : String("--");
      String g = pcGpuTemp >= 0 ? String(pcGpuTemp) + "C" : String("--");
      add("ПК cpu" + c + " gpu" + g);
    }
    if (cfgShowIphoneBatt) {
      String b = iphoneBatt >= 0 ? String(iphoneBatt) + "%" : String("--");
      add(String("iP АКБ ") + b);
    }
    if (cfgShowBat) {
      if (batPct < 0) add("АКБ --");
      else if (batCharging) add("АКБ " + String(batPct) + "% ЗАР");
      else add("АКБ " + String(batPct) + "% " + String(batVolt, 1) + "В");
    }
    if (cfgShowVpn) {
      if (vpnUp) add(String("VPN ВКЛ ") + String(vpnRx, 1) + "/" + String(vpnTx, 1));
      else add("VPN ВЫКЛ");
    }
    if (cfgShowWan && strlen(wanIp) > 0) add("WAN " + String(wanIp));
    if (cfgShowUptime && strlen(uptimeStr) > 0) add("Up " + String(uptimeStr));
  }
  return n;
}

static void drawMain() {
  lcd.clearDisplay();
  String lines[12];
  int n = buildMainLines(lines, 12);
  for (int i = 0; i < n && i < 8; i++) uiLine(i, lines[i], i == 0);
  lcd.display();
}

static String pcMainLine() {
  char host[64];
  getPcHost(host, sizeof(host));
  if (host[0] == 0) return "ПК не найден";
  if (pcOnline) return String("ПК ") + host;
  return "ПК нет связи";
}

static void drawMenu() {
  lcd.clearDisplay();
  uiLine(0, "Меню", true);
  for (int i = 0; i < mainCount && i < 6; i++) {
    uiLine(1 + i, String(mainItems[i].label), i == mainSel);
  }
  uiLine(7, "Удерж OK - выход");
  lcd.display();
}

static void drawSubmenu() {
  lcd.clearDisplay();
  const CatDef& d = cats[cat];
  uiLine(0, String(d.title), true);
  if (cat == CAT_OPENWRT) {
    if (!ok) {
      uiLine(1, "Нет связи");
      uiLine(2, "с роутером");
      uiLine(3, "");
    } else {
      uiLine(1, "TS " + String(tsOnline) + "/" + String(tsTotal) + " Кл " + String(clients));
      uiLine(2, String("Steer ") + (steerStopped ? "ВЫКЛ" : "ВКЛ") + " W" + String(steerWarn) + " F" + String(steerFail));
      uiLine(3, "CPU " + String(cpuPct) + "% Пам " + String(memPct) + "%");
    }
  } else if (cat == CAT_PC) {
    char host[64];
    getPcHost(host, sizeof(host));
    String s;
    if (pcFinding) s = "Поиск ПК...";
    else if (pcStatus.length() > 0 && millis() < pcStatusUntil) s = pcStatus;
    else if (host[0] == 0) s = "ПК не найден";
    else s = String(host);
    uiLine(1, s);
  } else if (cat == CAT_IPHONE) {
    String s;
    if (bleStatus.length() > 0 && millis() < bleStatusUntil) s = bleStatus;
    else if (keyboard.isConnected()) s = ancsReady ? "BLE+ANCS OK" : "BLE подключен";
    else s = "Нет BLE связи";
    uiLine(1, s);
  }
  int row = 1 + d.statusLines;
  int visible = 8 - row;
  int count = d.count;
  if (subSel >= count) subSel = count - 1;
  if (subSel < 0) subSel = 0;
  if (subSel < subTop) subTop = subSel;
  if (subSel >= subTop + visible) subTop = subSel - visible + 1;
  if (subTop < 0) subTop = 0;
  for (int i = 0; i < visible; i++) {
    int idx = subTop + i;
    if (idx >= count) break;
    uiLine(row + i, String(d.items[idx].label), idx == subSel);
  }
  lcd.display();
}

static int buildDetailLines(String* lines, int cap) {
  int n = 0;
  auto add = [&](const String& s) { wrapUtf8(s, lines, n, cap); };
  add("Детали");
  add(String("IP ") + (apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString()));
  add("TS " + String(tsOnline) + "/" + String(tsTotal));
  add(String("Steer ") + (steerStopped ? "ВЫКЛ" : "ВКЛ") + " W" + String(steerWarn) + " F" + String(steerFail));
  add("Клиенты " + String(clients));
  add(String("Warp ") + (warpUp ? "ВКЛ" : "ВЫКЛ") + " " + String(warpIf));
  if (strlen(warpIp)) add(String("IP ") + warpIp);
  add(String("R") + String(warpRx, 2) + " T" + String(warpTx, 2) + " МБ/с");
  add(String("VPN ") + (vpnUp ? "ВКЛ" : "ВЫКЛ") + " " + String(vpnIf));
  if (strlen(vpnIp)) add(String("IP ") + vpnIp);
  add(String("R") + String(vpnRx, 2) + " T" + String(vpnTx, 2) + " МБ/с");
  add("CPU " + String(cpuPct) + "%");
  add("Память " + String(memPct) + "%");
  add("ПК cpu " + (pcCpuTemp >= 0 ? String(pcCpuTemp) + "C" : String("н/д")) + " gpu " + (pcGpuTemp >= 0 ? String(pcGpuTemp) + "C" : String("н/д")));
  add("iP АКБ " + (iphoneBatt >= 0 ? String(iphoneBatt) + "%" : String("н/д")));
  add("АКБ " + (batPct < 0 ? String("н/д")
                : batCharging ? String(batPct) + "% ЗАР"
                              : String(batPct) + "% " + String(batVolt, 1) + "В"));
  add("WAN " + (strlen(wanIp) > 0 ? String(wanIp) : String("н/д")));
  add("Аптайм " + (strlen(uptimeStr) > 0 ? String(uptimeStr) : String("н/д")));
  char host[64], mac[24];
  getPcHost(host, sizeof(host));
  getPcMac(mac, sizeof(mac));
  add("ПК " + (host[0] ? String(host) : String("не найден")));
  add("Порт " + String(cfgPcPort));
  add("MAC " + (mac[0] ? String(mac) : String("н/д")));
  add(String("BLE ") + (keyboard.isConnected() ? "подключен" : "нет связи"));
  return n;
}

static void drawDetail() {
  String lines[32];
  int n = buildDetailLines(lines, 32);
  int maxScroll = n - 8;
  if (maxScroll < 0) maxScroll = 0;
  if (detailScroll > maxScroll) detailScroll = maxScroll;
  if (detailScroll < 0) detailScroll = 0;
  lcd.clearDisplay();
  for (int i = 0; i < 8 && (detailScroll + i) < n; i++) {
    uiLine(i, lines[detailScroll + i], i == 0 && detailScroll == 0);
  }
  lcd.display();
}

static const char* confirmText(int act) {
  switch (act) {
    case ACT_ROUTER_REBOOT: return "Перезагрузить роутер?";
    case ACT_RESET_WIFI: return "Сбросить Wi-Fi?";
    case ACT_FULL_RESET: return "Полный сброс? Все настройки и связи";
    case ACT_PC_SHUTDOWN: return "Выключить ПК?";
    case ACT_PC_REBOOT: return "Перезагрузить ПК?";
    default: return "Точно?";
  }
}

static void drawConfirm() {
  lcd.clearDisplay();
  String lines[4];
  int n = 0;
  wrapUtf8(String(confirmText(pendingAct)), lines, n, 4);
  for (int i = 0; i < n; i++) uiLine(i, lines[i]);
  uiLine(5, "OK - да");
  uiLine(6, "Удерж OK - нет");
  lcd.display();
}

static void drawNotif() {
  lcd.clearDisplay();
  if (notifCount == 0) {
    uiLine(0, "Уведомления", true);
    uiLine(1, "Нет уведомлений");
    lcd.display();
    return;
  }
  if (notifSel >= notifCount) notifSel = notifCount - 1;
  if (notifSel < 0) notifSel = 0;
  String lines[7];
  int n = 0;
  wrapUtf8(String(notifs[notifSel].title), lines, n, 6);
  wrapUtf8(String(notifs[notifSel].msg), lines, n, 6);
  String srcLine = notifs[notifSel].fromPhone ? String("iP") : String("ПК");
  if (strlen(notifs[notifSel].src) > 0 && strcmp(notifs[notifSel].src, "PC") != 0) {
    srcLine += " ";
    srcLine += notifs[notifSel].src;
  }
  uiLine(0, srcLine, true);
  for (int i = 0; i < 6; i++) uiLine(1 + i, lines[i]);
  uiLine(7, "OK " + String(notifSel + 1) + "/" + String(notifCount));
  lcd.display();
}

static void drawAP() {
  lcd.clearDisplay();
  uiLine(0, "AP режим", true);
     uiLine(1, "SSID: EsPager_Setup");
  uiLine(2, "Пароль: 12345678");
  uiLine(3, "Откройте:");
  if (apMode && WiFi.getMode() == WIFI_AP) uiLine(4, WiFi.softAPIP().toString());
  else uiLine(4, WiFi.localIP().toString());
  lcd.display();
}

static void drawCurrent() {
  switch (screen) {
    case SCR_MAIN: drawMain(); break;
    case SCR_MENU: drawMenu(); break;
    case SCR_SUBMENU: drawSubmenu(); break;
    case SCR_DETAIL: drawDetail(); break;
    case SCR_CONFIRM: drawConfirm(); break;
    case SCR_NOTIF: drawNotif(); break;
  }
}

static void openNotif(Screen back, bool autoClose) {
  notifSel = 0;
  notifBackScreen = back;
  notifAutoClose = autoClose ? millis() + 8000 : 0;
  screen = SCR_NOTIF;
  drawNotif();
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
      cpuPct = doc["cpu_pct"] | 0;
      memPct = doc["mem_pct"] | 0;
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

static int routerAction(const char* cmd) {
  HTTPClient http;
  String url = actionUrl() + "?cmd=" + cmd;
  http.begin(url);
  if (strlen(cfgRouterUser) > 0) http.setAuthorization(cfgRouterUser, cfgRouterPass);
  http.setTimeout(5000);
  int code = http.GET();
  http.end();
  return code;
}

static int pcCommand(const char* cmd) {
  char host[64];
  getPcHost(host, sizeof(host));
  if (host[0] == 0) return -1;
  HTTPClient http;
  String url = String("http://") + host + ":" + String(cfgPcPort) + "/cmd?action=" + cmd;
  http.setTimeout(3000);
  http.begin(url);
  int code = http.GET();
  http.end();
  return code;
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool parseMac(const char* s, uint8_t out[6]) {
  int idx = 0;
  const char* p = s;
  while (*p && idx < 6) {
    int hi = hexVal(*p++); if (hi < 0) continue;
    int lo = hexVal(*p++); if (lo < 0) return false;
    out[idx++] = (uint8_t)((hi << 4) | lo);
    while (*p == ':' || *p == '-' || *p == ' ') p++;
  }
  return idx == 6;
}

static bool sendWOL() {
  uint8_t mac[6];
  char macStr[24];
  getPcMac(macStr, sizeof(macStr));
  if (!parseMac(macStr, mac)) return false;
  if (WiFi.status() != WL_CONNECTED) return false;
  uint8_t packet[102];
  for (int i = 0; i < 6; i++) packet[i] = 0xFF;
  for (int i = 0; i < 16; i++) memcpy(packet + 6 + i * 6, mac, 6);
  WiFiUDP udp;
  udp.begin(0);
  udp.beginPacket(IPAddress(255, 255, 255, 255), 9);
  udp.write(packet, 102);
  udp.endPacket();
  udp.stop();
  return true;
}

// ---------- PC discovery (UDP broadcast + announce from other networks) ----------
static WiFiUDP announceUdp;

static void pollPcAnnounce() {
  int sz = announceUdp.parsePacket();
  if (sz <= 0) return;
  char buf[224];
  int len = announceUdp.read(buf, sizeof(buf) - 1);
  if (len < 0) len = 0;
  buf[len] = 0;
  StaticJsonDocument<256> doc;
  if (deserializeJson(doc, buf)) return;
  const char* svc = doc["service"] | "";
  if (strcmp(svc, "esp32-remote") != 0) return;
  char ip[32] = "";
  const char* pip = doc["ip"] | "";
  if (pip[0]) {
    strncpy(ip, pip, sizeof(ip) - 1);
  } else {
    IPAddress rip = announceUdp.remoteIP();
    snprintf(ip, sizeof(ip), "%u.%u.%u.%u", rip[0], rip[1], rip[2], rip[3]);
  }
  const char* mac = doc["mac"] | "";
  char oldHost[64], oldMac[24];
  getPcHost(oldHost, sizeof(oldHost));
  getPcMac(oldMac, sizeof(oldMac));
  bool changed = (strcmp(oldHost, ip) != 0) || (mac[0] && strcmp(oldMac, mac) != 0);
  if (changed) {
    setPcConfig(ip, mac);
    savePcConfig(ip, mac);
    uiDirty = true;
  }
}

static volatile unsigned long discSeq = 0;
static volatile bool discFound = false;
static volatile char discIp[32] = "";
static unsigned long discSeen = 0;

static bool discoverPc(int timeoutMs, char* outIp, size_t ipCap, char* outMac, size_t macCap) {
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFiUDP udp;
  if (!udp.begin(0)) return false;
  const char* msg = "ESP32-REMOTE-DISCOVER";
  udp.beginPacket(IPAddress(255, 255, 255, 255), PC_DISCOVER_PORT);
  udp.write((const uint8_t*)msg, strlen(msg));
  udp.endPacket();
  IPAddress bc = WiFi.broadcastIP();
  if (bc != IPAddress(255, 255, 255, 255)) {
    udp.beginPacket(bc, PC_DISCOVER_PORT);
    udp.write((const uint8_t*)msg, strlen(msg));
    udp.endPacket();
  }
  // Extra targets for PCs in other networks (directed broadcast or unicast IP).
  {
    char list[sizeof(cfgPcTargets)];
    strncpy(list, cfgPcTargets, sizeof(list) - 1);
    list[sizeof(list) - 1] = 0;
    char* save = nullptr;
    for (char* tok = strtok_r(list, ",;", &save); tok; tok = strtok_r(nullptr, ",;", &save)) {
      while (*tok == ' ') tok++;
      IPAddress t;
      if (t.fromString(tok)) {
        udp.beginPacket(t, PC_DISCOVER_PORT);
        udp.write((const uint8_t*)msg, strlen(msg));
        udp.endPacket();
      }
    }
  }
  unsigned long start = millis();
  bool found = false;
  while (millis() - start < (unsigned long)timeoutMs) {
    int sz = udp.parsePacket();
    if (sz > 0) {
      char buf[224];
      int len = udp.read(buf, sizeof(buf) - 1);
      if (len < 0) len = 0;
      buf[len] = 0;
      StaticJsonDocument<256> doc;
      if (!deserializeJson(doc, buf)) {
        const char* svc = doc["service"] | "";
        if (strcmp(svc, "esp32-remote") == 0) {
          IPAddress rip = udp.remoteIP();
          snprintf(outIp, ipCap, "%u.%u.%u.%u", rip[0], rip[1], rip[2], rip[3]);
          const char* mac = doc["mac"] | "";
          strncpy(outMac, mac, macCap - 1);
          outMac[macCap - 1] = 0;
          found = true;
          break;
        }
      }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  udp.stop();
  return found;
}

// Tell the PC agent our IP so it can send Windows notifications back.
// The agent replies with its IP MAC, so the device keeps it for Wake-on-LAN.
static void pcRegisterSelf(const char* host) {
  HTTPClient http;
  http.setTimeout(1500);
  http.begin(String("http://") + host + ":" + String(cfgPcPort) + "/hello?ip=" + WiFi.localIP().toString());
  int code = http.GET();
  if (code == 200) {
    String body = http.getString();
    StaticJsonDocument<256> doc;
    if (!deserializeJson(doc, body)) {
      const char* mac = doc["mac"] | "";
      if (mac[0]) {
        char oldMac[24];
        getPcMac(oldMac, sizeof(oldMac));
        if (strcmp(oldMac, mac) != 0) {
          setPcConfig(host, mac);
          savePcConfig(host, mac);
          uiDirty = true;
        }
      }
    }
  }
  http.end();
  Serial.printf("[DISC] register esp32 -> %d\n", code);
}

// Returns true when the PC was found. Reports the result to the UI when
// manual or when the address changed.
static bool runPcDiscover(bool manual) {
  char oldHost[64];
  getPcHost(oldHost, sizeof(oldHost));
  char ip[32] = "", mac[24] = "";
  pcFinding = true;
  uiDirty = true;
  bool found = discoverPc(1800, ip, sizeof(ip), mac, sizeof(mac));
  pcFinding = false;
  Serial.printf("[DISC] %s -> %s mac=%s\n", manual ? "manual" : "auto", found ? ip : "not found", mac);
  if (found) pcRegisterSelf(ip);
  bool report = manual;
  if (found) {
    bool changed = (strcmp(oldHost, ip) != 0);
    char oldMac[24];
    getPcMac(oldMac, sizeof(oldMac));
    bool macChanged = (mac[0] && strcmp(oldMac, mac) != 0);
    if (changed || macChanged) {
      report = true;
      setPcConfig(ip, mac);
      savePcConfig(ip, mac);
      Serial.printf("[DISC] PC found: %s mac=%s\n", ip, mac);
    }
  }
  if (report) {
    strncpy((char*)discIp, ip, sizeof(discIp) - 1);
    ((char*)discIp)[sizeof(discIp) - 1] = 0;
    discFound = found;
    discSeq = discSeq + 1;
  }
  uiDirty = true;
  return found;
}

// ---------- background commands ----------
enum CmdKind : uint8_t { CMD_ROUTER, CMD_PC, CMD_DISCOVER };
struct Cmd { CmdKind kind; char cmd[16]; };
static QueueHandle_t cmdQueue = nullptr;
static volatile int pcLastCode = 0;
static volatile unsigned long pcResultSeq = 0;

static unsigned long pcResultSeen = 0;

static void queueCmd(CmdKind kind, const char* cmd) {
  if (!cmdQueue) return;
  Cmd c;
  c.kind = kind;
  strncpy(c.cmd, cmd, sizeof(c.cmd) - 1);
  c.cmd[sizeof(c.cmd) - 1] = 0;
  xQueueSend(cmdQueue, &c, 0);
}

static bool pcCheckOnline() {
  char host[64];
  getPcHost(host, sizeof(host));
  if (host[0] == 0 || WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http;
  http.setTimeout(1500);
  http.begin(String("http://") + host + ":" + String(cfgPcPort) + "/status");
  int code = http.GET();
  if (code == 200) {
    String payload = http.getString();
    StaticJsonDocument<512> doc;
    if (!deserializeJson(doc, payload)) {
      int ct = doc["cpu_temp"] | -1;
      int gt = doc["gpu_temp"] | -1;
      if (ct != pcCpuTemp || gt != pcGpuTemp) {
        pcCpuTemp = ct;
        pcGpuTemp = gt;
        uiDirty = true;
      }
    }
  }
  http.end();
  return code == 200;
}

static void cmdTask(void* pv) {
  Cmd c;
  for (;;) {
    xQueueReceive(cmdQueue, &c, portMAX_DELAY);
    {
      if (c.kind == CMD_ROUTER) {
        unsigned long t0 = millis();
        int code = routerAction(c.cmd);
        (void)t0;
      } else if (c.kind == CMD_DISCOVER) {
        runPcDiscover(true);
      } else if (c.kind == CMD_PC) {
        unsigned long t0 = millis();
        int code = pcCommand(c.cmd);
        if (code <= 0) {
          // PC did not answer: look for it again and retry once.
          char oldHost[64];
          getPcHost(oldHost, sizeof(oldHost));
          if (runPcDiscover(false)) {
            char newHost[64];
            getPcHost(newHost, sizeof(newHost));
            if (strcmp(oldHost, newHost) != 0) code = pcCommand(c.cmd);
          }
        }
        pcLastCode = code;
        pcResultSeq = pcResultSeq + 1;
        pcOnline = (code == 200);

      }
      uiDirty = true;
    }
  }
}

// Periodic PC discovery and presence check run in their own task so they never
// delay button commands.
static void pcMonTask(void* pv) {
  unsigned long lastDiscover = 0;
  unsigned long lastCheck = 0;
  for (;;) {
    unsigned long now = millis();
    char host[64];
    getPcHost(host, sizeof(host));
    bool due = false;
    if (host[0] == 0) due = (lastDiscover == 0 || now - lastDiscover >= 15000UL);
    else due = (now - lastDiscover >= 120000UL);
    if (due) {
      runPcDiscover(false);
      lastDiscover = millis();
      lastCheck = 0;
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
    }
    if (now - lastCheck >= 8000UL) {
      lastCheck = now;
      bool on = pcCheckOnline();
      if (on != pcOnline) {
        pcOnline = on;

        uiDirty = true;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(200));
  }
}

// ---------- deep sleep (any button wakes the board) ----------
static void enterDeepSleep() {
  // Wait for all buttons to be released, else the board wakes at once.
  while (digitalRead(BTN_UP) == LOW || digitalRead(BTN_DOWN) == LOW || digitalRead(BTN_OK) == LOW) delay(10);

  // Any button, or the charger (CHRG goes LOW), wakes the board.
  const int pins[4] = { BTN_UP, BTN_DOWN, BTN_OK, PIN_CHRG };
  uint64_t mask = 0;
  for (int i = 0; i < 4; i++) {
    rtc_gpio_init((gpio_num_t)pins[i]);
    rtc_gpio_set_direction((gpio_num_t)pins[i], RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en((gpio_num_t)pins[i]);   // pull-ups stay on in deep sleep
    rtc_gpio_pulldown_dis((gpio_num_t)pins[i]);
    mask |= (1ULL << pins[i]);
  }
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
  esp_err_t err = esp_sleep_enable_ext1_wakeup_io(mask, ESP_EXT1_WAKEUP_ANY_LOW);
  Serial.printf("[PWR] deep sleep, wake cfg=%d\n", (int)err);
  Serial.flush();
  if (err != ESP_OK) {
    // Do not sleep without a working wake source.
    lcd.clearDisplay();
    uiLine(0, "Ошибка сна", true);
    uiLine(1, String("код ") + String((int)err));
    lcd.display();
    delay(3000);
    return;
  }
  esp_deep_sleep_start();
}

static void powerOff() {
  lcd.clearDisplay();
  uiLine(0, "Выключение", true);
  uiLine(1, "Кнопка - вкл");
  lcd.display();
  beepTone(BEEP_F1);
  delay(150);
  beepSilence();
  delay(900);
  enterDeepSleep();
}

// Battery too low to run: a loaded cell browns out and resets in a boot loop.
// Show a hint and go straight to deep sleep instead.
static void lowBatterySleep() {
  lcd.clearDisplay();
  uiLine(0, "АКБ разряжена", true);
  uiLine(1, "На зарядку");
  lcd.display();
  Serial.printf("[PWR] battery %d%% < 5%%, check charger\n", batPct);
  Serial.flush();
  delay(1200);
  // The charger needs a moment to pull CHRG low: re-check for 3 s.
  for (int i = 0; i < 6; i++) {
    delay(500);
    readBattery();
    if (batCharging) {
      Serial.println("[PWR] charger on: stay awake");
      return;
    }
  }
  Serial.println("[PWR] no charger: deep sleep");
  Serial.flush();
  enterDeepSleep();
}

// Erase all saved data: settings, notifications, BLE bonds (all NVS).
static void fullReset() {
  lcd.clearDisplay();
  uiLine(0, "Полный сброс...", true);
  uiLine(1, "Перезагрузка");
  lcd.display();
  notifCount = 0;
  clearConfig();
  nvs_flash_erase();
  delay(700);
  ESP.restart();
}

static void doAction(int act) {
  if (act == ACT_SLEEP) {
    powerOff();
    return;
  }
  if (act == ACT_RESET_WIFI) {
    clearConfig();
    lcd.clearDisplay();
    uiLine(0, "Сброс Wi-Fi...", true);
    uiLine(1, "Перезагрузка");
    lcd.display();
    delay(700);
    ESP.restart();
    return;
  }
  if (act == ACT_FULL_RESET) {
    fullReset();
    return;
  }
  if (act == ACT_DETAILS) {
    detailScroll = 0;
    screen = SCR_DETAIL;
    drawDetail();
    return;
  }
  if (act == ACT_STEER_TOGGLE) {
    steerStopped = !steerStopped;
    queueCmd(CMD_ROUTER, steerStopped ? "steer_off" : "steer_on");
    uiDirty = true;
    return;
  }
  if (act == ACT_ROUTER_REBOOT) {
    queueCmd(CMD_ROUTER, "reboot");
    return;
  }
  if (act == ACT_PC_WAKE) {
    bool sent = sendWOL();
    pcStatus = sent ? "WOL отправлен" : "Нет MAC или сети";
    pcStatusUntil = millis() + 2500;
    uiDirty = true;
    return;
  }
  if (act == ACT_PC_FIND) {
    queueCmd(CMD_DISCOVER, "");
    return;
  }
  if (act >= ACT_PC_SHUTDOWN && act <= ACT_PC_VOLDOWN) {
    const char* cmd = nullptr;
    switch (act) {
      case ACT_PC_SHUTDOWN: cmd = "shutdown"; break;
      case ACT_PC_REBOOT: cmd = "reboot"; break;
      case ACT_PC_SLEEP: cmd = "sleep"; break;
      case ACT_PC_LOCK: cmd = "lock"; break;
      case ACT_PC_PLAYPAUSE: cmd = "playpause"; break;
      case ACT_PC_NEXT: cmd = "next"; break;
      case ACT_PC_PREV: cmd = "prev"; break;
      case ACT_PC_VOLUP: cmd = "volup"; break;
      case ACT_PC_VOLDOWN: cmd = "voldown"; break;
      default: break;
    }
    if (cmd) {
      char host[64];
      getPcHost(host, sizeof(host));
      if (host[0] == 0) {
        // No PC known yet: search it in the local network first.
        queueCmd(CMD_DISCOVER, "");
        queueCmd(CMD_PC, cmd);
      } else {
        queueCmd(CMD_PC, cmd);
      }
    }
    return;
  }
  if (act >= ACT_BLE_PLAYPAUSE && act <= ACT_BLE_MUTE) {
    if (!keyboard.isConnected()) {
      bleStatus = "Нет BLE связи";
      bleStatusUntil = millis() + 2500;
      uiDirty = true;
      return;
    }
    switch (act) {
      case ACT_BLE_PLAYPAUSE: keyboard.tap(MEDIA_PLAY_PAUSE); break;
      case ACT_BLE_NEXT: keyboard.tap(MEDIA_NEXT_TRACK); break;
      case ACT_BLE_PREV: keyboard.tap(MEDIA_PREV_TRACK); break;
      case ACT_BLE_SHUTTER: keyboard.tap(MEDIA_VOLUME_UP); break;
      case ACT_BLE_VOLDOWN: keyboard.tap(MEDIA_VOLUME_DOWN); break;
      case ACT_BLE_MUTE: keyboard.tap(MEDIA_MUTE); break;
    }
    uiDirty = true;
    return;
  }
}

static void fetchTask(void* pv) {
  for (;;) {
    fetchStatus(false);
    dataDirty = true;
    vTaskDelay(pdMS_TO_TICKS(cfgRefresh * 1000));
  }
}

// ---------- Telegram bot (menu mirrors the device menu) ----------
static QueueHandle_t tgActQueue = nullptr;
static volatile bool tgReplyReady = false;
static char tgReply[900] = "";

static void tgSetReply(const String& s) {
  strncpy(tgReply, s.c_str(), sizeof(tgReply) - 1);
  tgReply[sizeof(tgReply) - 1] = 0;
  tgReplyReady = true;
}

static String tgUrlEnc(const String& s) {
  static const char* hex = "0123456789ABCDEF";
  String out = "";
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s.charAt(i);
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

static String tgJsonEsc(const String& s) {
  String out = "";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s.charAt(i);
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (c == '\n') out += "\\n";
    else if ((uint8_t)c >= 32) out += c;
  }
  return out;
}

static bool tgApi(const char* method, const String& body, String* resp = nullptr) {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (strlen(cfgTgToken) < 20) return false;
  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(6000);
  HTTPClient http;
  http.setTimeout(9000);
  String url = String("https://api.telegram.org/bot") + cfgTgToken + "/" + method;
  if (!http.begin(client, url)) { Serial.println("[TG] begin failed"); return false; }
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  int code = http.POST(body);
  String r = http.getString();
  if (resp) *resp = r;
  http.end();
  if (code == 400 && r.indexOf("message is not modified") >= 0) return true;
  if (code != 200) {
    Serial.printf("[TG] %s code=%d heap=%u %s\n", method, code, (unsigned)ESP.getFreeHeap(), r.substring(0, 180).c_str());
  }
  return code == 200;
}

static long long tgParseMsgId(const String& r) {
  int p = r.indexOf("\"message_id\":");
  if (p < 0) return 0;
  p += 13;
  long long id = 0;
  while (p < (int)r.length() && r.charAt(p) >= '0' && r.charAt(p) <= '9') {
    id = id * 10 + (r.charAt(p) - '0');
    p++;
  }
  return id;
}

static String tgShort(const String& s, int maxBytes) {
  if ((int)s.length() <= maxBytes) return s;
  int n = maxBytes;
  while (n > 0 && ((uint8_t)s.charAt(n) & 0xC0) == 0x80) n--;
  return s.substring(0, n) + "…";
}

static long long tgSend(const String& chat, const String& text, const String& markup = "") {
  String body = "chat_id=" + tgUrlEnc(chat) + "&text=" + tgUrlEnc(text);
  if (markup.length()) body += "&reply_markup=" + tgUrlEnc(markup);
  String r;
  if (!tgApi("sendMessage", body, &r)) return 0;
  return tgParseMsgId(r);
}

// Bot UI: a screen is one message edited in place (no new messages on taps).
static void tgScreen(const String& chat, long long msgId, const String& text, const String& markup) {
  if (msgId > 0) {
    String body = "chat_id=" + tgUrlEnc(chat) + "&message_id=" + String(msgId) + "&text=" + tgUrlEnc(text);
    if (markup.length()) body += "&reply_markup=" + tgUrlEnc(markup);
    if (tgApi("editMessageText", body)) return;
  }
  tgSend(chat, text, markup);
}

static void tgAnswer(const String& id, const String& text = "") {
  if (!id.length()) return;
  String body = "callback_query_id=" + tgUrlEnc(id);
  if (text.length()) body += "&text=" + tgUrlEnc(text);
  tgApi("answerCallbackQuery", body);
}

static String tgMainMenu() {
  String kb = "{\"inline_keyboard\":[";
  for (int i = 0; i < mainCount; i++) {
    if (i) kb += ",";
    String cb = mainItems[i].target < 0 ? String("n") : String("c") + String(mainItems[i].target);
    kb += "[{\"text\":\"" + tgJsonEsc(mainItems[i].label) + "\",\"callback_data\":\"" + cb + "\"}]";
  }
  kb += ",[{\"text\":\"Обновить\",\"callback_data\":\"menu\"}]]}";
  return kb;
}

static String tgCatMenu(int c) {
  const CatDef& d = cats[c];
  String kb = "{\"inline_keyboard\":[";
  for (int i = 0; i < d.count; i++) {
    if (i) kb += ",";
    kb += "[{\"text\":\"" + tgJsonEsc(String(d.items[i].label)) + "\",\"callback_data\":\"a" + String(d.items[i].act) + "\"}]";
  }
  kb += ",[{\"text\":\"Обновить\",\"callback_data\":\"c" + String(c) +
        "\"},{\"text\":\"Назад\",\"callback_data\":\"menu\"}]]}";
  return kb;
}

static bool tgNeedsConfirm(int act) {
  switch (act) {
    case ACT_ROUTER_REBOOT:
    case ACT_RESET_WIFI:
    case ACT_FULL_RESET:
    case ACT_SLEEP:
    case ACT_PC_SHUTDOWN:
    case ACT_PC_REBOOT:
      return true;
    default:
      return false;
  }
}

static int tgCatOfAct(int act) {
  for (int c = 0; c < 4; c++) {
    for (int i = 0; i < cats[c].count; i++) {
      if (cats[c].items[i].act == act) return c;
    }
  }
  return -1;
}

static String tgConfirmMenu(int act) {
  int c = tgCatOfAct(act);
  String back = c >= 0 ? String("c") + String(c) : String("menu");
  return "{\"inline_keyboard\":[[{\"text\":\"Да\",\"callback_data\":\"ok" + String(act) +
         "\"},{\"text\":\"Нет\",\"callback_data\":\"" + back + "\"}]]}";
}

// Runs in the main loop task (same context as the UI).
static void tgHandleAct(int act) {
  if (act == ACT_NOTIFS) {
    String s = "";
    for (int i = 0; i < notifCount; i++) {
      s += (notifs[i].fromPhone ? "iP " : "ПК ");
      s += notifs[i].title;
      s += "\n";
      if (notifs[i].msg[0]) { s += notifs[i].msg; s += "\n"; }
      s += "\n";
      if (s.length() > (int)sizeof(tgReply) - 160) break;
    }
    if (!notifCount) s = "Нет уведомлений";
    tgSetReply(s);
    return;
  }
  if (act == ACT_DETAILS) {
    String lines[32];
    int n = buildDetailLines(lines, 32);
    String s = "";
    for (int i = 0; i < n; i++) {
      if (i) s += "\n";
      s += lines[i];
    }
    tgSetReply(s);
    return;
  }
  if (act == ACT_PC_WAKE) {
    doAction(act);
    tgSetReply(pcStatus);
    return;
  }
  if (act >= ACT_BLE_PLAYPAUSE && act <= ACT_BLE_MUTE) {
    if (!keyboard.isConnected()) { tgSetReply("Нет BLE связи"); return; }
    doAction(act);
    tgSetReply("Отправлено");
    return;
  }
  if (act == ACT_STEER_TOGGLE) {
    doAction(act);
    tgSetReply(steerStopped ? "Steer ВЫКЛ" : "Steer ВКЛ");
    return;
  }
  if (act == ACT_PC_FIND) {
    doAction(act);
    tgSetReply("Поиск ПК...");
    return;
  }
  if (act == ACT_ROUTER_REBOOT) {
    doAction(act);
    tgSetReply("Роутер перезагружается");
    return;
  }
  doAction(act);
  tgSetReply("Отправлено");
}

static String tgRunAct(int act) {
  tgReplyReady = false;
  if (xQueueSend(tgActQueue, &act, 0) != pdTRUE) return "Занято";
  for (int i = 0; i < 70 && !tgReplyReady; i++) vTaskDelay(pdMS_TO_TICKS(50));
  if (tgReplyReady) {
    tgReplyReady = false;
    return String(tgReply);
  }
  return "Нет ответа";
}

// Screens: same data as on the device LCD.
static String tgMainText() {
  String lines[12];
  int n = buildMainLines(lines, 12);
  String s = "EsPager";
  for (int i = 0; i < n; i++) { s += "\n"; s += lines[i]; }
  return s;
}

static String tgCatText(int c) {
  String s = String(cats[c].title);
  if (c == CAT_OPENWRT) {
    if (!ok) s += "\n\nНет связи с роутером";
    else s += "\n\nTS " + String(tsOnline) + "/" + String(tsTotal) + " Кл " + String(clients) +
              "\nSteer " + (steerStopped ? "ВЫКЛ" : "ВКЛ") + " W" + String(steerWarn) + " F" + String(steerFail) +
              "\nCPU " + String(cpuPct) + "% Пам " + String(memPct) + "%";
  } else if (c == CAT_PC) {
    char host[64];
    getPcHost(host, sizeof(host));
    s += "\n\n";
    if (pcFinding) s += "Поиск ПК...";
    else if (pcStatus.length() > 0 && millis() < pcStatusUntil) s += pcStatus;
    else if (host[0] == 0) s += "ПК не найден";
    else s += String(host);
  } else if (c == CAT_IPHONE) {
    s += "\n\n";
    if (bleStatus.length() > 0 && millis() < bleStatusUntil) s += bleStatus;
    else if (keyboard.isConnected()) s += ancsReady ? "BLE+ANCS OK" : "BLE подключен";
    else s += "Нет BLE связи";
  }
  return s;
}

static String tgDetailsText() {
  String lines[32];
  int n = buildDetailLines(lines, 32);
  String s = "";
  for (int i = 0; i < n; i++) {
    if (i) s += "\n";
    s += lines[i];
  }
  return s;
}

static String tgNotifsText() {
  if (!notifCount) return "Уведомления\n\nНет уведомлений";
  String s = "Уведомления\n";
  for (int i = 0; i < notifCount; i++) {
    s += "\n" + String(notifs[i].fromPhone ? "iP " : "ПК ") + notifs[i].title;
    if (notifs[i].msg[0]) s += "\n" + String(notifs[i].msg);
  }
  return s;
}

static String tgDataMenu(const char* cb) {
  return String("{\"inline_keyboard\":[[{\"text\":\"Обновить\",\"callback_data\":\"") + cb +
         "\"},{\"text\":\"Назад\",\"callback_data\":\"menu\"}]]}";
}

// kind 0 = message text in `a`; kind 1 = callback (id in `a`, data in `b`), msgId = UI message.
static void tgHandleUpdate(int kind, long long msgId, const String& chat, const String& a, const String& b) {
  if (chat != String(cfgTgChat)) {
    Serial.printf("[TG] skip chat %s (allowed %s)\n", chat.c_str(), cfgTgChat);
    return;
  }
  tgBeepReq = true;
  if (kind == 0) {
    tgScreen(chat, 0, tgMainText(), tgMainMenu());
    return;
  }
  const String& data = b;
  if (data == "menu") {
    tgAnswer(a);
    tgScreen(chat, msgId, tgMainText(), tgMainMenu());
    return;
  }
  if (data == "d") {
    tgAnswer(a);
    tgScreen(chat, msgId, tgDetailsText(), tgDataMenu("d"));
    return;
  }
  if (data == "n") {
    tgAnswer(a);
    tgScreen(chat, msgId, tgNotifsText(), tgDataMenu("n"));
    return;
  }
  if (data.startsWith("c")) {
    int c = data.substring(1).toInt();
    tgAnswer(a);
    if (c >= 0 && c < 4) tgScreen(chat, msgId, tgCatText(c), tgCatMenu(c));
    return;
  }
  int act = -1;
  bool confirmed = false;
  if (data.startsWith("ok")) { act = data.substring(2).toInt(); confirmed = true; }
  else if (data.startsWith("a")) { act = data.substring(1).toInt(); }
  if (act < 0) { tgAnswer(a); return; }
  if (act == ACT_DETAILS) {
    tgAnswer(a);
    tgScreen(chat, msgId, tgDetailsText(), tgDataMenu("d"));
    return;
  }
  if (!confirmed && tgNeedsConfirm(act)) {
    tgAnswer(a);
    tgScreen(chat, msgId, String(confirmText(act)), tgConfirmMenu(act));
    return;
  }
  if (act == ACT_SLEEP || act == ACT_RESET_WIFI || act == ACT_FULL_RESET) {
    const char* t = act == ACT_SLEEP ? "Выключаю устройство..."
                  : act == ACT_RESET_WIFI ? "Сброс Wi-Fi. Перезагрузка..."
                  : "Полный сброс. Перезагрузка...";
    tgScreen(chat, msgId, t, "{\"inline_keyboard\":[]}");
    tgAnswer(a);
    vTaskDelay(pdMS_TO_TICKS(400));
    xQueueSend(tgActQueue, &act, 0);
    return;
  }
  String res = tgRunAct(act);
  tgAnswer(a, tgShort(res, 180));
  int cat = tgCatOfAct(act);
  if (cat >= 0) tgScreen(chat, msgId, tgCatText(cat), tgCatMenu(cat));
  else tgScreen(chat, msgId, tgMainText(), tgMainMenu());
}

static void tgTask(void* pv) {
  long long offset = 0;
  bool started = false;
  for (;;) {
    if (!started && strlen(cfgTgToken) >= 20 && strlen(cfgTgChat) > 0) {
      started = true;
      Serial.printf("[TG] polling start, chat=%s heap=%u\n", cfgTgChat, (unsigned)ESP.getFreeHeap());
    }
    if (strlen(cfgTgToken) < 20 || strlen(cfgTgChat) == 0 || WiFi.status() != WL_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(3000));
      continue;
    }
    if (ESP.getFreeHeap() < 45000) {
      vTaskDelay(pdMS_TO_TICKS(4000));
      continue;
    }
    bool gotData = false;
    struct TgUpd { int kind; long long uid; long long msgId; String chat; String a; String b; };
    TgUpd ups[6];
    int nu = 0;
    {
      WiFiClientSecure client;
      client.setInsecure();
      client.setTimeout(6000);
      HTTPClient http;
      http.setTimeout(9000);
      String url = String("https://api.telegram.org/bot") + cfgTgToken + "/getUpdates";
      String body = String("timeout=0&offset=") + String((long long)offset) +
                    "&allowed_updates=%5B%22message%22%2C%22callback_query%22%5D";
      if (http.begin(client, url)) {
        http.addHeader("Content-Type", "application/x-www-form-urlencoded");
        int code = http.POST(body);
        String resp = "";
        if (code == 200) resp = http.getString();
        http.end();  // close TLS before the next request: low RAM
        if (code != 200) {
          Serial.printf("[TG] getUpdates code=%d heap=%u\n", code, (unsigned)ESP.getFreeHeap());
        } else {
          {
            DynamicJsonDocument doc(5120);
            if (deserializeJson(doc, resp)) {
              Serial.printf("[TG] json err: %s\n", resp.substring(0, 150).c_str());
            } else {
              for (JsonObject up : doc["result"].as<JsonArray>()) {
                if (nu >= 6) break;
                TgUpd& u = ups[nu];
                u.uid = up["update_id"] | 0LL;
                if (u.uid >= offset) offset = u.uid + 1;
                if (up.containsKey("message")) {
                  JsonObject m = up["message"];
                  u.kind = 0;
                  u.msgId = 0;
                  u.chat = String((long long)(m["chat"]["id"] | 0LL));
                  u.a = String((const char*)(m["text"] | ""));
                  nu++;
                } else if (up.containsKey("callback_query")) {
                  JsonObject cq = up["callback_query"];
                  u.kind = 1;
                  u.a = String((const char*)(cq["id"] | ""));
                  u.b = String((const char*)(cq["data"] | ""));
                  u.msgId = 0;
                  if (cq.containsKey("message")) {
                    long long mc = cq["message"]["chat"]["id"] | 0LL;
                    u.chat = mc ? String(mc) : String(cfgTgChat);
                    u.msgId = cq["message"]["message_id"] | 0;
                  } else {
                    u.chat = String(cfgTgChat);
                  }
                  nu++;
                }
              }
            }
          }
          resp = "";
        }
      }
    }
    // The getUpdates TLS client is destroyed now: process with full free RAM.
    if (nu > 0) gotData = true;
    for (int i = 0; i < nu; i++) {
      tgHandleUpdate(ups[i].kind, ups[i].msgId, ups[i].chat, ups[i].a, ups[i].b);
    }
    static int pollCnt = 0;
    if (gotData || (++pollCnt % 8 == 0)) {
      Serial.printf("[TG] poll heap=%u\n", (unsigned)ESP.getFreeHeap());
    }
    vTaskDelay(pdMS_TO_TICKS(gotData ? 500 : 2500));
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
  server.send(200, "text/html", "<h2>Full reset. Rebooting...</h2>");
  delay(800);
  fullReset();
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

static void handleNotify() {
  String title = "", msg = "", src = "";
  if (server.hasArg("plain")) {
    StaticJsonDocument<512> doc;
    if (!deserializeJson(doc, server.arg("plain"))) {
      title = doc["title"] | "";
      msg = doc["msg"] | "";
      if (msg.length() == 0) msg = doc["message"] | "";
      src = doc["src"] | "";
      if (src.length() == 0) src = doc["source"] | "";
    }
  }
  if (title.length() == 0) title = server.arg("title");
  if (msg.length() == 0) msg = server.arg("msg");
  if (msg.length() == 0) msg = server.arg("message");
  if (src.length() == 0) src = server.arg("src");
  if (src.length() == 0) src = server.arg("source");
  if (src.length() == 0) src = "PC";
  if (title.length() == 0 && msg.length() == 0) {
    server.send(400, "application/json", "{\"ok\":false,\"err\":\"empty\"}");
    return;
  }
  addNotif(src.c_str(), title.c_str(), msg.c_str());
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handleRoot() {
  String ip = apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
  String page = "<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>EsPager Setup</title>"
    "<style>body{font-family:sans-serif;max-width:520px;margin:20px auto;padding:0 16px}input,select{width:100%;padding:8px;margin:6px 0;box-sizing:border-box}button{padding:10px 16px;margin-top:8px}label{font-weight:bold;margin-top:10px;display:block}fieldset{margin-top:12px}</style></head><body>"
    "<h2>EsPager Settings</h2>"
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
    "<label><input type='checkbox' name='showbat' " + chk(cfgShowBat) + "> Device battery</label>"
    "<label><input type='checkbox' name='showvpn' " + chk(cfgShowVpn) + "> VPN</label>"
    "<label><input type='checkbox' name='showcpu' " + chk(cfgShowCpu) + "> CPU load</label>"
    "<label><input type='checkbox' name='showmem' " + chk(cfgShowMem) + "> Memory</label>"
    "<label><input type='checkbox' name='showwan' " + chk(cfgShowWan) + "> WAN IP</label>"
    "<label><input type='checkbox' name='showpct' " + chk(cfgShowPcTemp) + "> PC CPU/GPU temp</label>"
    "<label><input type='checkbox' name='showipb' " + chk(cfgShowIphoneBatt) + "> iPhone battery</label>"
    "<label><input type='checkbox' name='showup' " + chk(cfgShowUptime) + "> Uptime</label>"
    "</fieldset>"
    "<fieldset><legend>PC (Windows) over LAN</legend>"
    "<label>PC IP (empty = auto find)</label><input name='pchost' value='" + htmlEscape(cfgPcHost) + "'>"
    "<label>PC agent port</label><input name='pcport' type='number' min='1' max='65535' value='" + String(cfgPcPort) + "'>"
    "<label>PC MAC (Wake-on-LAN, auto find)</label><input name='pcmac' value='" + htmlEscape(cfgPcMac) + "'>"
    "<label>Extra find addresses (other networks, comma separated)</label><input name='pctargets' value='" + htmlEscape(cfgPcTargets) + "'>"
    "<p>Auto find uses UDP port 8766; pc_agent.py answers on it. For a PC in another network add its broadcast address (e.g. 192.168.2.255) or its IP.</p>"
    "</fieldset>"
    "<fieldset><legend>iPhone (Bluetooth)</legend>"
    "<label><input type='checkbox' name='ble' " + chk(cfgBle) + "> Enable BLE HID keyboard</label>"
    "<p>Pair in iPhone Settings &gt; Bluetooth as \"EsPager\". Tap Allow to share notifications.</p>"
    "</fieldset>"
    "<fieldset><legend>Notifications</legend>"
    "<label><input type='checkbox' name='beep' " + chk(cfgBeep) + "> Beep on new notification (GPIO 12)</label>"
    "</fieldset>"
    "<fieldset><legend>Telegram bot</legend>"
    "<label>Bot token (from @BotFather)</label><input name='tgtoken' value='" + htmlEscape(cfgTgToken) + "'>"
    "<label>Your chat ID (only this chat can control)</label><input name='tgchat' value='" + htmlEscape(cfgTgChat) + "'>"
    "<p>Send /start to the bot to open the menu. The device polls Telegram every few seconds.</p>"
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
  String pchost = server.arg("pchost");
  String pcport = server.arg("pcport");
  String pcmac = server.arg("pcmac");
  String pctargets = server.arg("pctargets");
  String tgtoken = server.arg("tgtoken");
  String tgchat = server.arg("tgchat");
  tgtoken.trim();
  tgchat.trim();
  bool ble = server.hasArg("ble");
  cfgBeep = server.hasArg("beep");
  if (router.length() == 0) router = "192.168.1.1";
  if (ruser.length() == 0) ruser = "root";
  if (warpif.length() == 0) warpif = "zmwarp";
  if (vpnif.length() == 0) vpnif = "zm_vpn2";
  if (pcmac.length() == 0) pcmac = "";
  int r = refresh.toInt();
  if (r < 3) r = 3;
  int pport = pcport.toInt();
  if (pport < 1 || pport > 65535) pport = 8765;

  bool wifiChanged = (ssid != String(cfgSsid)) || (pass != String(cfgPass)) || (router != String(cfgRouter));
  bool bleChanged = (ble != cfgBle);

  strncpy(cfgSsid, ssid.c_str(), sizeof(cfgSsid)-1); cfgSsid[sizeof(cfgSsid)-1]=0;
  strncpy(cfgPass, pass.c_str(), sizeof(cfgPass)-1); cfgPass[sizeof(cfgPass)-1]=0;
  strncpy(cfgRouter, router.c_str(), sizeof(cfgRouter)-1); cfgRouter[sizeof(cfgRouter)-1]=0;
  strncpy(cfgRouterUser, ruser.c_str(), sizeof(cfgRouterUser)-1); cfgRouterUser[sizeof(cfgRouterUser)-1]=0;
  strncpy(cfgRouterPass, rpass.c_str(), sizeof(cfgRouterPass)-1); cfgRouterPass[sizeof(cfgRouterPass)-1]=0;
  strncpy(cfgWarpIf, warpif.c_str(), sizeof(cfgWarpIf)-1); cfgWarpIf[sizeof(cfgWarpIf)-1]=0;
  strncpy(cfgVpnIf, vpnif.c_str(), sizeof(cfgVpnIf)-1); cfgVpnIf[sizeof(cfgVpnIf)-1]=0;
  setPcConfig(pchost.c_str(), pcmac.c_str());
  strncpy(cfgPcTargets, pctargets.c_str(), sizeof(cfgPcTargets)-1); cfgPcTargets[sizeof(cfgPcTargets)-1]=0;
  strncpy(cfgTgToken, tgtoken.c_str(), sizeof(cfgTgToken)-1); cfgTgToken[sizeof(cfgTgToken)-1]=0;
  strncpy(cfgTgChat, tgchat.c_str(), sizeof(cfgTgChat)-1); cfgTgChat[sizeof(cfgTgChat)-1]=0;
  cfgPcPort = pport;
  cfgBle = ble;
  cfgShowTs = server.hasArg("showts");
  cfgShowSteer = server.hasArg("showsteer");
  cfgShowClients = server.hasArg("showcli");
  cfgShowBat = server.hasArg("showbat");
  cfgShowVpn = server.hasArg("showvpn");
  cfgShowCpu = server.hasArg("showcpu");
  cfgShowMem = server.hasArg("showmem");
  cfgShowWan = server.hasArg("showwan");
  cfgShowPcTemp = server.hasArg("showpct");
  cfgShowIphoneBatt = server.hasArg("showipb");
  cfgShowUptime = server.hasArg("showup");
  cfgRefresh = r;

  saveConfig();

  if (wifiChanged || bleChanged) {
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
  server.on("/notify", HTTP_ANY, handleNotify);
  server.begin();
}

// ---------- iPhone ANCS (Bluetooth notifications) ----------
// The iPhone connects to our HID keyboard. Over that same encrypted link we act
// as a GATT client and use Apple's Notification Center Service (ANCS).
static const char* ANCS_SVC_UUID = "7905F431-B5CE-4E99-A40F-4B1E122D00D0";
static const char* ANCS_NS_UUID  = "9FBF120D-6301-42D9-8C58-25E699A21DBD";
static const char* ANCS_CP_UUID  = "69D1D8F3-45E1-49A8-9821-9BBDFDAAD9D9";
static const char* ANCS_DS_UUID  = "22EAC6E9-24D6-4BB5-BE44-B36ACE7C7BFB";

#define ANCS_EV_MAX 12
struct AncsEvent { uint8_t eventId, flags, category, catCount; uint32_t uid; };
static AncsEvent ancsEv[ANCS_EV_MAX];
static volatile uint8_t ancsEvHead = 0, ancsEvTail = 0;

#define ANCS_REQ_MAX 8
static uint32_t ancsReq[ANCS_REQ_MAX];
static volatile uint8_t ancsReqHead = 0, ancsReqTail = 0;

#define ANCS_DS_MAX 768
static uint8_t ancsDsBuf[ANCS_DS_MAX];
static uint8_t ancsDsTmp[ANCS_DS_MAX];
static volatile size_t ancsDsLen = 0;
static volatile unsigned long ancsDsLastMs = 0;
static volatile bool ancsDsDirty = false;
static portMUX_TYPE ancsMux = portMUX_INITIALIZER_UNLOCKED;

static NimBLEClient* ancsClient = nullptr;
static NimBLERemoteCharacteristic* ancsNS = nullptr;
static NimBLERemoteCharacteristic* ancsCP = nullptr;
static NimBLERemoteCharacteristic* ancsDS = nullptr;
static bool ancsWaitReply = false;
static bool ancsNotFoundLogged = false;
static NimBLERemoteCharacteristic* ancsBatt = nullptr;
static unsigned long ancsBattAt = 0;

static void ancsOnBatt(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  if (len >= 1 && data[0] <= 100) {
    iphoneBatt = data[0];
    uiDirty = true;
  }
}
static uint16_t ancsPeerHandle = 0xFFFF;
static unsigned long ancsNextTry = 0;
static unsigned long ancsReplyAt = 0;
static unsigned long ancsLastReqAt = 0;

static void ancsOnNS(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  if (len < 8) return;
  portENTER_CRITICAL(&ancsMux);
  uint8_t next = (ancsEvHead + 1) % ANCS_EV_MAX;
  if (next != ancsEvTail) {
    AncsEvent& e = ancsEv[ancsEvHead];
    e.eventId = data[0]; e.flags = data[1]; e.category = data[2]; e.catCount = data[3];
    e.uid = (uint32_t)data[4] | ((uint32_t)data[5] << 8) | ((uint32_t)data[6] << 16) | ((uint32_t)data[7] << 24);
    ancsEvHead = next;
  }
  portEXIT_CRITICAL(&ancsMux);
}

static void ancsOnDS(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  unsigned long now = millis();
  if (len > ANCS_DS_MAX) len = ANCS_DS_MAX;
  portENTER_CRITICAL(&ancsMux);
  if (ancsDsLen + len > ANCS_DS_MAX) ancsDsLen = 0;
  memcpy(ancsDsBuf + ancsDsLen, data, len);
  ancsDsLen += len;
  ancsDsLastMs = now;
  ancsDsDirty = true;
  portEXIT_CRITICAL(&ancsMux);
}

static void ancsReset() {
  ancsReady = false;
  ancsClient = nullptr;
  ancsNS = ancsCP = ancsDS = nullptr;
  ancsBatt = nullptr;
  iphoneBatt = -1;
  ancsBattAt = 0;
  ancsWaitReply = false;
  ancsNotFoundLogged = false;
  ancsPeerHandle = 0xFFFF;
  uiDirty = true;
  portENTER_CRITICAL(&ancsMux);
  ancsEvHead = 0;
  ancsEvTail = 0;
  ancsReqHead = 0;
  ancsReqTail = 0;
  ancsDsLen = 0;
  ancsDsDirty = false;
  portEXIT_CRITICAL(&ancsMux);
}

static void ancsEnqueueReq(uint32_t uid) {
  portENTER_CRITICAL(&ancsMux);
  uint8_t next = (ancsReqHead + 1) % ANCS_REQ_MAX;
  if (next != ancsReqTail) {
    ancsReq[ancsReqHead] = uid;
    ancsReqHead = next;
  }
  portEXIT_CRITICAL(&ancsMux);
}

static const char* ancsAppName(const char* id) {
  if (!id || !id[0]) return "iPhone";
  if (strstr(id, "MobileSMS")) return "SMS";
  if (strstr(id, "mobilephone")) return "Phone";
  if (strstr(id, "mobilemail")) return "Mail";
  if (strstr(id, "MobileCalendar")) return "Calendar";
  if (strstr(id, "Telegraph")) return "Telegram";
  if (strstr(id, "WhatsApp")) return "WhatsApp";
  if (strstr(id, "viber")) return "Viber";
  if (strstr(id, "instagram")) return "Instagram";
  if (strstr(id, "youtube")) return "YouTube";
  if (strstr(id, "spotify")) return "Spotify";
  const char* dot = strrchr(id, '.');
  return (dot && dot[1]) ? dot + 1 : id;
}

static bool ancsRequestAttrs(uint32_t uid) {
  if (!ancsReady || !ancsCP) return false;
  uint8_t req[16];
  size_t n = 0;
  req[n++] = 0x00; // CommandIDGetNotificationAttributes
  req[n++] = (uint8_t)(uid & 0xFF);
  req[n++] = (uint8_t)((uid >> 8) & 0xFF);
  req[n++] = (uint8_t)((uid >> 16) & 0xFF);
  req[n++] = (uint8_t)((uid >> 24) & 0xFF);
  req[n++] = 0x00; // AppIdentifier
  req[n++] = 0x01; req[n++] = 60; req[n++] = 0;   // Title, max 60 bytes
  req[n++] = 0x03; req[n++] = 120; req[n++] = 0;  // Message, max 120 bytes
  return ancsCP->writeValue(req, n, true);
}

// Returns 1 when the response was handled, 0 when more fragments are needed.
static int ancsParseDs(const uint8_t* buf, size_t len, bool final) {
  if (len < 5) return 0;
  if (buf[0] != 0x00) return 1; // not a GetNotificationAttributes response
  uint32_t uid = (uint32_t)buf[1] | ((uint32_t)buf[2] << 8) | ((uint32_t)buf[3] << 16) | ((uint32_t)buf[4] << 24);
  char app[48] = "", title[72] = "", msg[140] = "";
  bool gotTitle = false, gotMsg = false;
  size_t pos = 5;
  while (pos + 3 <= len) {
    uint8_t aid = buf[pos];
    size_t alen = (size_t)buf[pos + 1] | ((size_t)buf[pos + 2] << 8);
    pos += 3;
    size_t avail = len - pos;
    bool cut = alen > avail;
    size_t useLen = cut ? avail : alen;
    if (cut && !final) return 0; // wait for the rest of this attribute
    char* dst = nullptr;
    size_t cap = 0;
    if (aid == 0x00) { dst = app; cap = sizeof(app); }
    else if (aid == 0x01) { dst = title; cap = sizeof(title); gotTitle = true; }
    else if (aid == 0x03) { dst = msg; cap = sizeof(msg); gotMsg = true; }
    if (dst) {
      size_t c = useLen < cap - 1 ? useLen : cap - 1;
      memcpy(dst, buf + pos, c);
      dst[c] = 0;
    }
    pos += useLen;
    if (cut || (gotMsg && !final)) break;
    if (gotMsg) break; // Message is the last requested attribute
  }
  if (!final && !gotMsg) return 0; // wait for the remaining attributes
  if (!gotTitle && !gotMsg) return 1;

  addNotifEx(ancsAppName(app), title, msg, uid, true);
  return 1;
}

static void ancsTryDiscover(uint16_t handle) {
  ancsNextTry = millis() + 4000;
  NimBLEServer* srv = NimBLEDevice::getServer();
  if (!srv) return;
  if (!ancsClient) {
    ancsClient = srv->getClient(handle);
    if (!ancsClient) return;
  }
  NimBLERemoteService* svc = ancsClient->getService(ANCS_SVC_UUID);
  if (!svc) {
    if (!ancsNotFoundLogged) {
      ancsNotFoundLogged = true;
      Serial.println("[ANCS] service not available yet (Allow notifications on iPhone)");
    }
    return;
  }
  ancsDS = svc->getCharacteristic(ANCS_DS_UUID);
  ancsCP = svc->getCharacteristic(ANCS_CP_UUID);
  ancsNS = svc->getCharacteristic(ANCS_NS_UUID);
  if (!ancsDS || !ancsCP || !ancsNS) {
    Serial.println("[ANCS] characteristics missing");
    return;
  }
  // Apple spec: Data Source first, then Notification Source.
  bool okDS = ancsDS->subscribe(true, ancsOnDS, true);
  bool okNS = ancsNS->subscribe(true, ancsOnNS, true);
  if (okDS && okNS) {
    ancsReady = true;
    Serial.println("[ANCS] ready: waiting for iPhone notifications");
  } else {
    Serial.printf("[ANCS] subscribe failed DS=%d NS=%d\n", okDS, okNS);
  }
  // iPhone battery level (Battery Service 0x180F, Battery Level 0x2A19).
  ancsBatt = nullptr;
  NimBLERemoteService* bs = ancsClient->getService(NimBLEUUID((uint16_t)0x180F));
  Serial.printf("[ANCS] battery service: %s\n", bs ? "yes" : "no");
  if (bs) {
    ancsBatt = bs->getCharacteristic(NimBLEUUID((uint16_t)0x2A19));
    Serial.printf("[ANCS] battery char: %s\n", ancsBatt ? "yes" : "no");
    if (ancsBatt) ancsBatt->subscribe(true, ancsOnBatt, true);
  }
  ancsBattAt = 0;
  uiDirty = true;
}

static uint16_t ancsFindEncryptedPeer() {
  NimBLEServer* srv = NimBLEDevice::getServer();
  if (!srv) return 0xFFFF;
  uint8_t cnt = srv->getConnectedCount();
  for (uint8_t i = 0; i < cnt; i++) {
    NimBLEConnInfo ci = srv->getPeerInfo(i);
    if (ci.isEncrypted()) return ci.getConnHandle();
  }
  return 0xFFFF;
}

static void ancsLoop() {
  unsigned long now = millis();
  uint16_t handle = ancsFindEncryptedPeer();
  if (handle == 0xFFFF) {
    if (ancsReady || ancsPeerHandle != 0xFFFF || ancsClient) ancsReset();
    return;
  }
  if (handle != ancsPeerHandle) {
    if (ancsPeerHandle != 0xFFFF || ancsClient) ancsReset();
    ancsPeerHandle = handle;
    ancsNextTry = now;
  }
  if (!ancsReady) {
    if (now >= ancsNextTry) ancsTryDiscover(handle);
    return;
  }
  // Refresh iPhone battery level every 30 s (and once right after connect).
  if (now - ancsBattAt >= 30000UL) {
    ancsBattAt = now;
    if (ancsBatt) {
      NimBLEAttValue v = ancsBatt->readValue();

      if (v.size() >= 1 && v[0] <= 100) {
        if (iphoneBatt != (int)v[0]) {
          iphoneBatt = v[0];
          uiDirty = true;
        }

      }
    }
  }

  // Pop Notification Source events.
  AncsEvent evs[ANCS_EV_MAX];
  uint8_t evN = 0;
  portENTER_CRITICAL(&ancsMux);
  while (ancsEvTail != ancsEvHead && evN < ANCS_EV_MAX) {
    evs[evN++] = ancsEv[ancsEvTail];
    ancsEvTail = (ancsEvTail + 1) % ANCS_EV_MAX;
  }
  portEXIT_CRITICAL(&ancsMux);
  for (uint8_t i = 0; i < evN; i++) {
    if (evs[i].eventId == 2) {
      removePhoneNotif(evs[i].uid);
    } else if (evs[i].eventId == 0 || evs[i].eventId == 1) {
      if (evs[i].eventId == 0 && (evs[i].flags & 0x04)) continue; // skip pre-existing

      ancsEnqueueReq(evs[i].uid);
    }
  }

  // Collect a Data Source response (may be split into several notifications).
  if (ancsWaitReply) {
    bool dirty = false;
    unsigned long last = 0;
    size_t n = 0;
    portENTER_CRITICAL(&ancsMux);
    dirty = ancsDsDirty;
    last = ancsDsLastMs;
    if (dirty) {
      n = ancsDsLen;
      if (n > ANCS_DS_MAX) n = ANCS_DS_MAX;
      memcpy(ancsDsTmp, ancsDsBuf, n);
    }
    portEXIT_CRITICAL(&ancsMux);
    if (dirty) {
      int r = ancsParseDs(ancsDsTmp, n, false);
      if (r == 0 && now - last >= 600) r = ancsParseDs(ancsDsTmp, n, true);
      if (r == 1) {
        portENTER_CRITICAL(&ancsMux);
        ancsDsLen = 0;
        ancsDsDirty = false;
        portEXIT_CRITICAL(&ancsMux);
        ancsWaitReply = false;
      }
    } else if (now - ancsReplyAt > 2500) {
      ancsWaitReply = false;
    }
  }

  // Send the next attribute request (one at a time).
  if (!ancsWaitReply && now - ancsLastReqAt >= 250) {
    bool hasReq = false;
    uint32_t uid = 0;
    portENTER_CRITICAL(&ancsMux);
    if (ancsReqTail != ancsReqHead) {
      uid = ancsReq[ancsReqTail];
      ancsReqTail = (ancsReqTail + 1) % ANCS_REQ_MAX;
      hasReq = true;
    }
    portEXIT_CRITICAL(&ancsMux);
    if (hasReq) {
      ancsLastReqAt = now;
      ancsReplyAt = now;
      portENTER_CRITICAL(&ancsMux);
      ancsDsLen = 0;
      ancsDsDirty = false;
      portEXIT_CRITICAL(&ancsMux);
      if (ancsRequestAttrs(uid)) ancsWaitReply = true;
    }
  }
}

static void ancsInitAdvertisement() {
  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  if (!adv) return;
  NimBLEDevice::stopAdvertising();
  // 27 bytes: Flags (3) + HID/Battery 16-bit UUIDs (6) + ANCS solicitation (18).
  // Appearance and preferred params are dropped from the primary packet to fit.
  NimBLEAdvertisementData d;
  d.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  d.addServiceUUID(NimBLEUUID((uint16_t)0x1812));
  d.addServiceUUID(NimBLEUUID((uint16_t)0x180F));
  static const uint8_t sol[18] = {
    17, 0x15, // AD type 0x15: 128-bit service solicitation UUIDs
    0xD0, 0x00, 0x2D, 0x12, 0x1E, 0x4B, 0x0F, 0xA4,
    0x99, 0x4E, 0xCE, 0xB5, 0x31, 0xF4, 0x05, 0x79
  };
  bool ok = d.addData(sol, sizeof(sol));
  if (ok) ok = adv->setAdvertisementData(d);
  NimBLEAdvertisementData sr;
     sr.setName("EsPager");
  adv->setScanResponseData(sr);
  Serial.printf("ANCS adv: %s (%u bytes)\n", ok ? "ok" : "failed", (unsigned)d.getPayload().size());
  adv->start();
}

static void startBle() {
  if (!cfgBle) return;
  keyboard.setLogLevel(HIDLogLevel::Normal);
  keyboard.begin();
  NimBLEDevice::setMTU(247);
  ancsInitAdvertisement();
     Serial.println("BLE HID started: EsPager");
}

static void startAP() {
  apMode = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP("EsPager_Setup", "12345678");
  Serial.print("AP IP: "); Serial.println(WiFi.softAPIP());
  startServer();
}

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(1);

  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, HIGH);
  ledcAttach(PIN_BUZZ, BEEP_F1, 8);
  ledcWrite(PIN_BUZZ, 0);
  analogReadResolution(12);
  analogSetPinAttenuation(PIN_BAT, ADC_11db);
  pinMode(PIN_CHRG, INPUT_PULLUP);
  delay(400); // let the charger pull CHRG low before the first battery read
  loadBatBase();
  readBattery();
  Serial.printf("[BAT] boot %.2f V %d%% CHRG raw=%d %umV\n", batVolt, batPct,
                digitalRead(PIN_CHRG), (unsigned)analogReadMilliVolts(PIN_CHRG));

  // After deep sleep the wake pins stay in RTC mode: release them before pinMode().
  esp_sleep_wakeup_cause_t wakeCause = esp_sleep_get_wakeup_cause();
  if (wakeCause != ESP_SLEEP_WAKEUP_UNDEFINED) {
    delay(2500); // USB re-enumerates after deep sleep: wait so the log is not lost
    rtc_gpio_deinit(GPIO_NUM_4);
    rtc_gpio_deinit(GPIO_NUM_5);
    rtc_gpio_deinit(GPIO_NUM_11);
    rtc_gpio_deinit((gpio_num_t)PIN_CHRG);
    Serial.printf("[PWR] wake cause=%d ext1=0x%llx\n", (int)wakeCause,
                  (unsigned long long)esp_sleep_get_ext1_wakeup_status());
  }

  initButtons();

  lcd.begin();
  lcd.clearDisplay();
  uiLine(0, "Загрузка...", true);
  lcd.display();

  // Empty battery and no charger: do not boot, sleep until a button is pressed.
  if (batPct >= 0 && batPct < 5 && !batCharging) lowBatterySleep();

  if (digitalRead(BTN_UP) == LOW && digitalRead(BTN_DOWN) == LOW) {
    unsigned long s = millis();
    while (digitalRead(BTN_UP) == LOW && digitalRead(BTN_DOWN) == LOW && millis() - s < 2000) delay(10);
    if (millis() - s >= 2000) clearConfig();
  }

  if (!loadConfig()) {
    startBle();
    startAP();
    drawAP();
    return;
  }

  startBle();

  WiFi.mode(WIFI_STA);
  WiFi.setHostname("EsPager");
  WiFi.setSleep(false); // lower ping/command latency on the local network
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
  announceUdp.begin(PC_ANNOUNCE_PORT);

  fetchStatus(true);

  xTaskCreate(fetchTask, "fetch", 8192, NULL, 1, NULL);
  cmdQueue = xQueueCreate(8, sizeof(Cmd));
  xTaskCreate(cmdTask, "cmd", 8192, NULL, 2, NULL);
  xTaskCreate(pcMonTask, "pcmon", 8192, NULL, 1, NULL);
  tgActQueue = xQueueCreate(8, sizeof(int));
  xTaskCreate(tgTask, "tg", 16384, NULL, 1, NULL);
  queueCmd(CMD_DISCOVER, "");
}

static void goBack() {
  notifAutoClose = 0;
  switch (screen) {
    case SCR_CONFIRM:
    case SCR_DETAIL:
      screen = SCR_SUBMENU;
      drawSubmenu();
      break;
    case SCR_SUBMENU:
      screen = SCR_MENU;
      drawMenu();
      break;
    case SCR_MENU:
      screen = SCR_MAIN;
      drawMain();
      break;
    case SCR_NOTIF:
      if (notifBackScreen == SCR_MENU) {
        screen = SCR_MENU;
        drawMenu();
      } else {
        screen = SCR_MAIN;
        drawMain();
      }
      break;
    default:
      screen = SCR_MAIN;
      drawMain();
      break;
  }
}

// Report this device's battery to the host (BLE Battery Service 0x180F).
// iPhone shows it in the Batteries widget / Bluetooth list.
static int bleBatSent = -1;
static void updateBleBattery(bool force) {
  if (!cfgBle || batPct < 0 || batPct > 100) return;
  if (!keyboard.isConnected()) return;
  if (!force && batPct == bleBatSent) return;
  keyboard.setBatteryLevel((uint8_t)(batPct < 1 ? 1 : batPct));
  bleBatSent = batPct;
}

void loop() {
  checkResetHold();

  updateBeep();
  if (tgBeepReq) {
    tgBeepReq = false;
    beepShort();
  }

  static unsigned long lastBatRead = 0;
  if (millis() - lastBatRead >= 5000) {
    lastBatRead = millis();
    int oldPct = batPct;
    bool oldChg = batCharging;
    readBattery();
    if (batPct >= 0 && batPct < 5 && !batCharging) lowBatterySleep();
    if ((batPct != oldPct || batCharging != oldChg) && screen == SCR_MAIN) dataDirty = true;
    if (oldChg != batCharging) {
      Serial.printf("[BAT] charge state -> %d (volt=%.2f peak=%.2f)\n", batCharging, batVolt, batChgMax);
    }
    static unsigned long lastBatLog = 0;
    if (batPct != oldPct || millis() - lastBatLog >= 60000) {
      lastBatLog = millis();
      Serial.printf("[BAT] %.2f V %d%% chg=%d CHRG raw=%d %umV\n", batVolt, batPct, batCharging,
                    digitalRead(PIN_CHRG), (unsigned)analogReadMilliVolts(PIN_CHRG));
    }
    updateBleBattery(false);
  }

  if (apMode) {
    server.handleClient();
    ancsLoop();
    delay(10);
    return;
  }

  server.handleClient();
  ancsLoop();
  pollPcAnnounce();
  if (tgActQueue) {
    int tga;
    while (xQueueReceive(tgActQueue, &tga, 0) == pdTRUE) tgHandleAct(tga);
  }

  // Live BLE / ANCS state tracking.
  static bool lastBleConn = false;
  static bool lastAncsReady = false;
  if ((bool)keyboard.isConnected() != lastBleConn) {
    lastBleConn = keyboard.isConnected();
    uiDirty = true;
    if (!lastBleConn) bleBatSent = -1;  // resend level after reconnect
  }
  updateBleBattery(false);
  if (ancsReady != lastAncsReady) {
    lastAncsReady = ancsReady;
    uiDirty = true;
  }

  // Background command result -> inline status.
  if (pcResultSeq != pcResultSeen) {
    pcResultSeen = pcResultSeq;
    int code = pcLastCode;
    if (code == 200) pcStatus = "OK";
    else if (code < 0) pcStatus = "ПК не задан";
    else pcStatus = "Ошибка " + String(code);
    pcStatusUntil = millis() + 2500;
    uiDirty = true;
  }
  if (discSeq != discSeen) {
    discSeen = discSeq;
    pcStatus = discFound ? String("ПК найден") : String("ПК не найден");
    pcStatusUntil = millis() + 2500;
    uiDirty = true;
  }
  if (pcStatusUntil && millis() >= pcStatusUntil) { pcStatus = ""; pcStatusUntil = 0; uiDirty = true; }
  if (bleStatusUntil && millis() >= bleStatusUntil) { bleStatus = ""; bleStatusUntil = 0; uiDirty = true; }

  if (notifPendingOpen && screen == SCR_MAIN) {
    notifPendingOpen = false;
    openNotif(SCR_MAIN, true);
  }
  if (notifDirty) {
    notifDirty = false;
    if (screen == SCR_NOTIF) drawNotif();
  }

  updateButtons();
  bool longOk = consumeLong(2);

  if (longOk && screen != SCR_MAIN) {
    goBack();
  } else if (screen == SCR_MAIN) {
    if (consume(2)) {
      screen = SCR_MENU;
      mainSel = 0;
      drawMenu();
    }
  } else if (screen == SCR_MENU) {
    if (consume(0)) {
      mainSel = (mainSel + mainCount - 1) % mainCount;
      drawMenu();
    }
    if (consume(1)) {
      mainSel = (mainSel + 1) % mainCount;
      drawMenu();
    }
    if (consume(2)) {
      const MainEntry& e = mainItems[mainSel];
      if (e.target < 0) {
        openNotif(SCR_MENU, false);
      } else {
        cat = e.target;
        subSel = 0;
        subTop = 0;
        screen = SCR_SUBMENU;
        drawSubmenu();
      }
    }
  } else if (screen == SCR_SUBMENU) {
    const CatDef& d = cats[cat];
    if (consume(0)) {
      subSel = (subSel + d.count - 1) % d.count;
      drawSubmenu();
    }
    if (consume(1)) {
      subSel = (subSel + 1) % d.count;
      drawSubmenu();
    }
    if (consume(2)) {
      const SubItem& it = d.items[subSel];
      if (it.confirm) {
        pendingAct = it.act;
        screen = SCR_CONFIRM;
        drawConfirm();
      } else {
        doAction(it.act);
        if (screen == SCR_SUBMENU) drawSubmenu();
      }
    }
  } else if (screen == SCR_DETAIL) {
    if (consume(0)) { if (detailScroll > 0) { detailScroll--; drawDetail(); } }
    if (consume(1)) { detailScroll++; drawDetail(); }
    if (consume(2)) { goBack(); }
  } else if (screen == SCR_CONFIRM) {
    if (consume(2)) {
      int act = pendingAct;
      screen = SCR_SUBMENU;
      doAction(act);
      if (screen == SCR_SUBMENU) drawSubmenu();
    }
  } else if (screen == SCR_NOTIF) {
    if (consume(0)) { if (notifSel > 0) { notifSel--; drawNotif(); } notifAutoClose = 0; }
    if (consume(1)) { if (notifSel + 1 < notifCount) { notifSel++; drawNotif(); } notifAutoClose = 0; }
    if (consume(2)) { notifAutoClose = 0; goBack(); }
  }

  if (dataDirty) {
    dataDirty = false;
    if (screen == SCR_MAIN) drawMain();
    else if (screen == SCR_SUBMENU) drawSubmenu();
    else if (screen == SCR_DETAIL) drawDetail();
  }
  if (uiDirty) {
    uiDirty = false;
    if (screen == SCR_MAIN) drawMain();
    else if (screen == SCR_MENU) drawMenu();
    else if (screen == SCR_SUBMENU) drawSubmenu();
    else if (screen == SCR_DETAIL) drawDetail();
  }

  if (screen == SCR_NOTIF && notifAutoClose && millis() >= notifAutoClose) {
    notifAutoClose = 0;
    screen = SCR_MAIN;
    drawMain();
  }

  delay(2);
}
