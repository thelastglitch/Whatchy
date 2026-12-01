#include "netsync.h"
#include "hw.h"
#include "screen.h"
#include "clock.h"
#include "alarms.h"
#include <WiFi.h>
#include <WiFiManager.h>
#include <esp_wifi.h>
#include <esp_mac.h>
#include <WiFiUdp.h>
#include <sys/time.h>
#include "ping/ping_sock.h"
#include <Fonts/FreeMonoBold9pt7b.h>

namespace wnet {

static const char *AP_NAME = "Last Glitch AP";
static const uint32_t PORTAL_TIMEOUT_MS = 180000;
static const uint32_t CONNECT_TIMEOUT_MS = 15000;
static const uint32_t NTP_TIMEOUT_MS = 12000;

static void smallText(int16_t x, int16_t y, const char *t) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor(x, y);
  display.print(t);
}

static void panel(const char *title, const char *l1, const char *l2, const char *l3, const char *l4,
                  const char *foot) {
  display.fillScreen(GxEPD_WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
  screen::centered(title, 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
  const char *ls[4] = {l1, l2, l3, l4};
  for (uint8_t i = 0; i < 4; i++)
    if (ls[i]) screen::centered(ls[i], 60 + i * 24, &FreeMonoBold9pt7b);
  display.drawFastHLine(0, 172, DISPLAY_WIDTH, GxEPD_BLACK);
  if (foot) smallText(4, 182, foot);
  screen::show(false);
}

static void radioOff() {
  WiFi.disconnect(true, false);  // keep the saved network
  WiFi.mode(WIFI_OFF);
}

bool hasCredentials() {
  WiFi.mode(WIFI_STA);
  wifi_config_t c;
  bool ok = esp_wifi_get_config(WIFI_IF_STA, &c) == ESP_OK && c.sta.ssid[0];
  WiFi.mode(WIFI_OFF);
  return ok;
}

void savedSsid(char *out, size_t n) {
  out[0] = 0;
  WiFi.mode(WIFI_STA);
  wifi_config_t c;
  if (esp_wifi_get_config(WIFI_IF_STA, &c) == ESP_OK) snprintf(out, n, "%.32s", (const char *)c.sta.ssid);
  WiFi.mode(WIFI_OFF);
}

void macAddress(char *out, size_t n) {
  uint8_t m[6] = {0};
  esp_read_mac(m, ESP_MAC_WIFI_STA);  // read from eFuse: no need to start the radio
  snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

// --------------------------------------------------------------- set-up

bool setup() {
  panel("WIFI SETUP", "On your phone,", "join Wi-Fi", AP_NAME, "open 192.168.4.1",
        "BACK cancels (3 min timeout)");
  WiFiManager wm;
  wm.setDebugOutput(false);
  wm.setConfigPortalBlocking(false);
  wm.setConfigPortalTimeout(PORTAL_TIMEOUT_MS / 1000);
  wm.setTitle("The Last Glitch");
  wm.startConfigPortal(AP_NAME);
  uint32_t start = millis();
  bool ok = false;
  // stay awake (no light sleep) while the radio is on
  while (millis() - start < PORTAL_TIMEOUT_MS) {
    wm.process();
    if (WiFi.status() == WL_CONNECTED) { ok = true; break; }
    if (input::poll() & BTN_BACK) break;
    delay(10);
  }
  wm.stopConfigPortal();
  char ip[24] = "", ssid[34] = "";
  if (ok) {
    snprintf(ip, sizeof(ip), "%s", WiFi.localIP().toString().c_str());
    snprintf(ssid, sizeof(ssid), "%.32s", WiFi.SSID().c_str());
  }
  radioOff();
  input::waitRelease(3000);
  if (ok) panel("WIFI SETUP", "Connected!", ssid, ip, nullptr, "Saved. Syncing the time next...");
  else panel("WIFI SETUP", "Not set up", "(cancelled or", "timed out)", nullptr, "Press a button");
  if (!ok) input::wait(10000);
  return ok;
}

// ------------------------------------------------------------ 2.4 GHz monitor

// Each network is drawn as its 20 MHz channel shape (about 4 channels wide)
// at its signal strength, like a spectrum view, rescanned every couple of
// seconds. MENU pauses, BACK leaves; it stops by itself after 3 minutes.
static const int16_t GX0 = 22, GX1 = 198, GY0 = 32, GY1 = 158;  // graph area
static const int8_t RSSI_TOP = -30, RSSI_FLOOR = -95;

static int16_t chX(float ch) {  // channels -1..15 across the graph
  return GX0 + (int16_t)((ch + 1) * (GX1 - GX0) / 16.0f);
}
static int16_t rssiY(int8_t r) {
  if (r > RSSI_TOP) r = RSSI_TOP;
  if (r < RSSI_FLOOR) r = RSSI_FLOOR;
  return GY1 - (int16_t)(r - RSSI_FLOOR) * (GY1 - GY0) / (RSSI_TOP - RSSI_FLOOR);
}

static void drawMonitor(int16_t n, bool paused, uint8_t sweeps) {
  display.fillScreen(GxEPD_WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 24, GxEPD_BLACK);
  screen::centered("2.4 GHZ MONITOR", 17, &FreeMonoBold9pt7b, GxEPD_WHITE);
  // grid: dBm lines and channel ticks
  for (int8_t r = -40; r >= -90; r -= 20) {
    int16_t y = rssiY(r);
    for (int16_t x = GX0; x < GX1; x += 4) display.drawPixel(x, y, GxEPD_BLACK);
    char l[5]; snprintf(l, sizeof(l), "%d", r);
    smallText(0, y - 3, l);
  }
  display.drawFastHLine(GX0, GY1, GX1 - GX0, GxEPD_BLACK);
  display.drawFastVLine(GX0, GY0, GY1 - GY0, GxEPD_BLACK);
  for (uint8_t c = 1; c <= 13; c++) {
    int16_t x = chX(c);
    display.drawFastVLine(x, GY1, c % 5 == 1 ? 5 : 3, GxEPD_BLACK);
    if (c % 2 == 1) {
      char l[3]; snprintf(l, sizeof(l), "%u", c);
      smallText(x - (c >= 10 ? 5 : 2), GY1 + 7, l);
    }
  }
  // networks; tally per channel for the "best channel" hint
  uint8_t count[15] = {0};
  int16_t load[15] = {0};
  int16_t strongest = -1;
  for (int16_t i = 0; i < n; i++) {
    int32_t ch = WiFi.channel(i);
    if (ch < 1 || ch > 14) continue;
    int8_t r = WiFi.RSSI(i);
    count[ch]++;
    for (int8_t d = -2; d <= 2; d++)  // overlap reaches 2 channels each side
      if (ch + d >= 1 && ch + d <= 14) load[ch + d] += (r - RSSI_FLOOR) * (3 - abs(d));
    if (strongest < 0 || r > WiFi.RSSI(strongest)) strongest = i;
    int16_t yT = rssiY(r), yB = GY1;
    int16_t xa = chX(ch - 2), xb = chX(ch - 1), xc = chX(ch + 1), xd = chX(ch + 2);
    if (xa < GX0) xa = GX0;
    display.drawLine(xa, yB, xb, yT, GxEPD_BLACK);
    display.drawFastHLine(xb, yT, xc - xb, GxEPD_BLACK);
    display.drawLine(xc, yT, xd > GX1 ? GX1 : xd, yB, GxEPD_BLACK);
  }
  if (strongest >= 0) {  // name the strongest one at its peak
    char nm[12];
    snprintf(nm, sizeof(nm), "%.10s", WiFi.SSID(strongest).c_str());
    if (!nm[0]) snprintf(nm, sizeof(nm), "(hidden)");
    int16_t x = chX(WiFi.channel(strongest)) - (int16_t)strlen(nm) * 3;
    if (x < GX0 + 2) x = GX0 + 2;
    if (x + (int16_t)strlen(nm) * 6 > GX1) x = GX1 - strlen(nm) * 6;
    int16_t y = rssiY(WiFi.RSSI(strongest)) - 10;
    if (y < GY0 - 4) y = GY0 - 4;
    display.fillRect(x - 1, y - 1, strlen(nm) * 6 + 1, 9, GxEPD_WHITE);
    smallText(x, y, nm);
  }
  // quietest of the non-overlapping channels 1, 6, 11
  uint8_t best = 1;
  static const uint8_t ALT[] = {6, 11};
  for (uint8_t c : ALT) if (load[c] < load[best]) best = c;
  char l1[32], l2[32];
  snprintf(l1, sizeof(l1), "%d NETS  BEST CH%u %uMHZ", n < 0 ? 0 : n, best, 2407 + 5 * best);
  snprintf(l2, sizeof(l2), "%s  BACK: exit",
           paused ? "PAUSED  MENU: go" : sweeps & 1 ? "LIVE *  MENU: hold" : "LIVE    MENU: hold");
  smallText(2, 179, l1);
  smallText(2, 191, l2);
  screen::show(false);
}

void monitor() {
  panel("2.4 GHZ MONITOR", "Listening...", nullptr, nullptr, nullptr, nullptr);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  const uint32_t LIMIT_MS = 180000;
  uint32_t t0 = millis();
  bool paused = false;
  uint8_t sweeps = 0;
  int16_t n = 0;
  input::waitRelease(2000);
  uint8_t was = input::poll();
  for (;;) {
    if (!paused) {
      WiFi.scanNetworks(true, true, false, 120);  // async, hidden too, active, 120 ms a channel
    }
    // wait for the scan (or just for buttons while paused), watching the keys
    bool exitNow = false, toggle = false;
    uint32_t w0 = millis();
    for (;;) {
      uint8_t b = input::poll(), down = b & ~was;
      was = b;
      if (down & BTN_BACK) { exitNow = true; break; }
      if (down & BTN_MENU) { toggle = true; break; }
      if (!paused) {
        int16_t r = WiFi.scanComplete();
        if (r >= 0 || r == WIFI_SCAN_FAILED) { n = r < 0 ? 0 : r; break; }
        if (millis() - w0 > 8000) { n = 0; break; }
      } else if (millis() - w0 > 60000) { exitNow = true; break; }
      delay(25);
    }
    if (exitNow) break;
    if (toggle) {
      if (!paused) {  // freeze the last picture
        while (WiFi.scanComplete() == WIFI_SCAN_RUNNING) delay(20);
        int16_t r = WiFi.scanComplete();
        n = r < 0 ? 0 : r;
      }
      paused = !paused;
      if (paused) { drawMonitor(n, true, sweeps); continue; }
      t0 = millis();
      continue;
    }
    if (!paused) {
      sweeps++;
      bool timeUp = millis() - t0 > LIMIT_MS;
      if (timeUp) paused = true;
      drawMonitor(n, paused, sweeps);
      if (!paused) WiFi.scanDelete();
    }
  }
  while (WiFi.scanComplete() == WIFI_SCAN_RUNNING) delay(20);
  WiFi.scanDelete();
  radioOff();
  input::waitRelease(2000);
  input::refresh();
}

// ------------------------------------------------------------ search

struct Net { char ssid[33]; int8_t rssi; bool open; };
static const uint8_t MAX_NETS = 16;

// Scan and keep each network name once (strongest signal), strongest first.
static uint8_t scan(Net *nets) {
  panel("WIFI SEARCH", "Searching...", nullptr, nullptr, nullptr, nullptr);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  int16_t n = WiFi.scanNetworks();
  uint8_t count = 0;
  for (int16_t i = 0; i < n; i++) {
    String name = WiFi.SSID(i);
    if (!name.length()) continue;  // hidden network
    int8_t rssi = WiFi.RSSI(i);
    bool open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    int8_t found = -1;
    for (uint8_t k = 0; k < count; k++)
      if (!strcmp(nets[k].ssid, name.c_str())) found = k;
    if (found >= 0) {
      if (rssi > nets[found].rssi) nets[found].rssi = rssi;
      continue;
    }
    if (count >= MAX_NETS) {  // full: replace the weakest if this one is stronger
      uint8_t w = 0;
      for (uint8_t k = 1; k < count; k++) if (nets[k].rssi < nets[w].rssi) w = k;
      if (rssi <= nets[w].rssi) continue;
      found = w;
    } else {
      found = count++;
    }
    snprintf(nets[found].ssid, sizeof(nets[found].ssid), "%s", name.c_str());
    nets[found].rssi = rssi;
    nets[found].open = open;
  }
  WiFi.scanDelete();
  radioOff();
  for (uint8_t i = 1; i < count; i++)  // strongest first
    for (uint8_t j = i; j > 0 && nets[j].rssi > nets[j - 1].rssi; j--) {
      Net t = nets[j]; nets[j] = nets[j - 1]; nets[j - 1] = t;
    }
  return count;
}

static void bars(int16_t x, int16_t y, int8_t rssi, uint16_t c) {  // 4 bars, bottom at y
  uint8_t lit = rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -78 ? 2 : 1;
  for (uint8_t i = 0; i < 4; i++) {
    int16_t h = 3 + i * 3;
    if (i < lit) display.fillRect(x + i * 4, y - h, 3, h, c);
    else display.drawFastHLine(x + i * 4, y - 1, 3, c);
  }
}

static void lockIcon(int16_t x, int16_t y, uint16_t c) {  // 7x9, top-left at x,y
  display.drawRoundRect(x + 1, y, 5, 6, 2, c);
  display.fillRect(x, y + 4, 7, 5, c);
}

// Network list; the last row scans again. Returns the index, n for rescan,
// or -1 to cancel.
static int16_t pickNetwork(const Net *nets, uint8_t n, const char *saved) {
  uint8_t sel = 0;
  const uint8_t rows = n + 1, VISIBLE = 5;
  for (;;) {
    display.fillScreen(GxEPD_WHITE);
    display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
    screen::centered(n ? "WIFI NETWORKS" : "NO NETWORKS", 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
    uint8_t first = sel >= VISIBLE ? sel - VISIBLE + 1 : 0;
    for (uint8_t r = 0; r < VISIBLE && first + r < rows; r++) {
      uint8_t i = first + r;
      int16_t y = 30 + r * 28;
      bool s = i == sel;
      uint16_t fg = s ? GxEPD_WHITE : GxEPD_BLACK;
      if (s) display.fillRoundRect(2, y, 190, 25, 5, GxEPD_BLACK);
      else display.drawRoundRect(2, y, 190, 25, 5, GxEPD_BLACK);
      display.setFont(&FreeMonoBold9pt7b);
      display.setTextColor(fg);
      display.setCursor(8, y + 17);
      if (i == n) { display.print("SEARCH AGAIN"); continue; }
      char name[16];
      bool isSaved = saved[0] && !strcmp(saved, nets[i].ssid);
      snprintf(name, sizeof(name), "%s%.12s", isSaved ? "*" : "", nets[i].ssid);
      if (strlen(nets[i].ssid) > 12) strcat(name, ".");
      display.print(name);
      if (!nets[i].open) lockIcon(158, y + 8, fg);
      bars(170, y + 19, nets[i].rssi, fg);
    }
    if (rows > VISIBLE) {  // scrollbar
      int16_t th = VISIBLE * 28 - 3, thumb = max<int16_t>(10, th * VISIBLE / rows);
      int16_t ty = 30 + (int32_t)(th - thumb) * first / (rows - VISIBLE);
      display.fillRect(195, ty, 3, thumb, GxEPD_BLACK);
    }
    display.drawFastHLine(0, 172, DISPLAY_WIDTH, GxEPD_BLACK);
    smallText(4, 178, "UP/DOWN choose   MENU join");
    smallText(4, 189, "BACK cancel   * = saved");
    screen::show(false);
    uint8_t ev = input::wait(120000);
    if (!ev || (ev & BTN_BACK)) return -1;
    if (ev & BTN_UP) sel = (sel + rows - 1) % rows;
    if (ev & BTN_DOWN) sel = (sel + 1) % rows;
    if (ev & BTN_MENU) return sel;
  }
}

// On-screen keyboard: a 12 x 8 grid of every printable character plus OK.
//   DOWN (bottom-right): move right (round to the start of the row)
//   BACK (top-left): move down (round to the top of the column)
//   MENU: type the key (OK = done)   UP: delete (when empty: cancel)
static const char KEYS[] =
    "abcdefghijkl" "mnopqrstuvwx" "yz0123456789"
    "ABCDEFGHIJKL" "MNOPQRSTUVWX" "YZ!@#$%&*-_."
    " \"'()+,/:;<=" ">?[\\]^`{|}~";        // + the OK key at the end
static const uint8_t NKEYS = sizeof(KEYS) - 1 + 1;  // 95 characters + OK
static const uint8_t KEY_OK = NKEYS - 1, KCOLS = 12;
static_assert(NKEYS % KCOLS == 0, "full rows, so moving down wraps within a column");

static bool typePassword(const char *ssid, char *pass, size_t n) {
  uint8_t k = 0;
  size_t len = strlen(pass);
  for (;;) {
    display.fillScreen(GxEPD_WHITE);
    display.fillRect(0, 0, DISPLAY_WIDTH, 16, GxEPD_BLACK);
    char t[34];
    snprintf(t, sizeof(t), "PASSWORD: %.20s", ssid);
    display.setFont(nullptr);
    display.setTextSize(1);
    display.setTextColor(GxEPD_WHITE);
    display.setCursor(4, 4);
    display.print(t);
    // typed text (the end of it if long) with a cursor
    const char *tail = len > 16 ? pass + len - 16 : pass;
    display.setFont(&FreeMonoBold9pt7b);
    display.setTextColor(GxEPD_BLACK);
    display.setCursor(4, 34);
    display.print(tail);
    display.fillRect(4 + strlen(tail) * 11, 36, 10, 2, GxEPD_BLACK);
    display.drawFastHLine(0, 42, DISPLAY_WIDTH, GxEPD_BLACK);
    // keys
    for (uint8_t i = 0; i < NKEYS; i++) {
      int16_t x = 4 + (i % KCOLS) * 16, y = 46 + (i / KCOLS) * 16;
      bool s = i == k;
      if (s) display.fillRect(x, y, 16, 16, GxEPD_BLACK);
      display.setFont(nullptr);
      display.setTextSize(1);
      display.setTextColor(s ? GxEPD_WHITE : GxEPD_BLACK);
      if (i == KEY_OK) { display.setCursor(x + 2, y + 4); display.print("OK"); }
      else if (KEYS[i] == ' ') { display.setCursor(x + 2, y + 4); display.print("SP"); }
      else {
        display.setTextSize(2);
        display.setCursor(x + 3, y + 1);
        display.print(KEYS[i]);
      }
    }
    display.drawRect(4 + (KEY_OK % KCOLS) * 16, 46 + (KEY_OK / KCOLS) * 16, 16, 16, GxEPD_BLACK);
    display.drawFastHLine(0, 176, DISPLAY_WIDTH, GxEPD_BLACK);
    smallText(2, 180, "DOWN right  BACK down  MENU type");
    smallText(2, 191, len ? "UP delete       OK key: join" : "UP cancel       OK key: join");
    screen::show(false);

    uint8_t ev = input::wait(180000);
    if (!ev) return false;
    if (ev & BTN_DOWN) k = k / KCOLS * KCOLS + (k % KCOLS + 1) % KCOLS;  // right, round the row
    if (ev & BTN_BACK) k = (k + KCOLS) % NKEYS;                         // down, round the column
    if (ev & BTN_UP) {
      if (!len) return false;
      pass[--len] = 0;
    }
    if (ev & BTN_MENU) {
      if (k == KEY_OK) return true;
      if (len + 1 < n) { pass[len++] = KEYS[k]; pass[len] = 0; }
    }
  }
}

// Joins ssid (pass == nullptr: the saved password). The network is saved
// when it works.
static wl_status_t join(const char *ssid, const char *pass) {
  panel("WIFI SEARCH", "Connecting to", ssid, nullptr, nullptr, nullptr);
  WiFi.persistent(true);
  WiFi.mode(WIFI_STA);
  if (pass) WiFi.begin(ssid, pass[0] ? pass : nullptr);
  else WiFi.begin();
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) delay(100);
  return WiFi.status();
}

static const char *statusName(wl_status_t s);

bool search() {
  static Net nets[MAX_NETS];
  char saved[34];
  savedSsid(saved, sizeof(saved));
  uint8_t n = scan(nets);
  for (;;) {
    int16_t i = pickNetwork(nets, n, saved);
    if (i < 0) { input::waitRelease(2000); return false; }
    if (i == n) { n = scan(nets); continue; }
    const Net &net = nets[i];
    wl_status_t st = WL_DISCONNECTED;
    static char pass[64];
    pass[0] = 0;
    // the saved network: try its saved password first
    if (!strcmp(saved, net.ssid)) st = join(net.ssid, nullptr);
    while (st != WL_CONNECTED) {
      if (!net.open) {
        if (!typePassword(net.ssid, pass, sizeof(pass))) break;
      }
      st = join(net.ssid, net.open ? "" : pass);
      if (st == WL_CONNECTED) break;
      radioOff();
      panel("WIFI SEARCH", "Could not join", net.ssid, statusName(st), nullptr, "Press a button");
      input::wait(30000);
      if (net.open) break;  // nothing to retype
    }
    if (st == WL_CONNECTED) {
      char ip[24];
      snprintf(ip, sizeof(ip), "%s", WiFi.localIP().toString().c_str());
      radioOff();
      panel("WIFI SEARCH", "Connected!", net.ssid, ip, nullptr, "Saved. Syncing the time next...");
      hw::sleepMs(1500);
      return true;
    }
    radioOff();
  }
}

// ------------------------------------------------------------ connect

// Joins the saved network. Returns the final WiFi status.
static wl_status_t connect() {
  WiFi.mode(WIFI_STA);
  WiFi.begin();  // the network saved by WIFI SETUP
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < CONNECT_TIMEOUT_MS) delay(100);
  return WiFi.status();
}

// ------------------------------------------------------------------ NTP

// One NTP request straight over UDP; utc receives seconds since 1970.
static bool ntpQuery(const IPAddress &server, time_t &utc, uint32_t &fracUs) {
  WiFiUDP udp;
  if (!udp.begin(12300 + (esp_random() % 1000))) return false;
  uint8_t pkt[48] = {0};
  pkt[0] = 0x1B;  // LI 0, version 3, client mode
  bool ok = false;
  for (uint8_t attempt = 0; attempt < 3 && !ok; attempt++) {
    udp.beginPacket(server, 123);
    udp.write(pkt, sizeof(pkt));
    udp.endPacket();
    uint32_t t0 = millis();
    while (millis() - t0 < 1500) {
      if (udp.parsePacket() >= 48) {
        uint8_t r[48];
        udp.read(r, 48);
        uint32_t secs = (uint32_t)r[40] << 24 | (uint32_t)r[41] << 16 | (uint32_t)r[42] << 8 | r[43];
        uint32_t frac = (uint32_t)r[44] << 24 | (uint32_t)r[45] << 16 | (uint32_t)r[46] << 8 | r[47];
        if (secs > 2208988800UL) {
          utc = (time_t)(secs - 2208988800UL);  // NTP epoch is 1900
          fracUs = (uint32_t)(((uint64_t)frac * 1000000ULL) >> 32);
          ok = true;
        }
        break;
      }
      delay(10);
    }
  }
  udp.stop();
  return ok;
}

static const char *const NTP_SERVERS[] = {"pool.ntp.org", "time.google.com", "time.cloudflare.com"};

bool syncTime(char *msg, size_t n, bool quiet) {
  if (!quiet) panel("SYNC TIME", "Connecting...", nullptr, nullptr, nullptr, nullptr);
  if (connect() != WL_CONNECTED) {
    radioOff();
    snprintf(msg, n, "No Wi-Fi");
    wclock::recordSync(time(nullptr), 0, false);
    return false;
  }
  time_t utc = 0;
  uint32_t us = 0;
  bool ok = false;
  for (const char *name : NTP_SERVERS) {
    IPAddress ip;
    if (!WiFi.hostByName(name, ip)) continue;
    if (ntpQuery(ip, utc, us)) { ok = true; break; }
  }
  // the watch's own time at the moment the reply arrived
  struct timeval before;
  gettimeofday(&before, nullptr);
  radioOff();
  if (!ok) {
    snprintf(msg, n, "No reply");
    wclock::recordSync(time(nullptr), 0, false);
    return false;
  }
  // the watch keeps local time: shift internet (UTC) time by the time zone
  struct timeval tv = {utc + (time_t)wclock::tzMinutes() * 60, (suseconds_t)us};
  int64_t errMs = ((int64_t)before.tv_sec - tv.tv_sec) * 1000 + ((int64_t)before.tv_usec - tv.tv_usec) / 1000;
  settimeofday(&tv, nullptr);
  alarms::replan();
  if (errMs > 2000000000LL) errMs = 2000000000LL;    // clock was wildly off (e.g. never set)
  if (errMs < -2000000000LL) errMs = -2000000000LL;
  wclock::recordSync(tv.tv_sec, (int32_t)errMs, true);
  struct tm t;
  wclock::now(t);
  snprintf(msg, n, "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
  return true;
}

// ------------------------------------------------------------- Wi-Fi test

struct PingResult { uint32_t sent, recv, totalMs; volatile bool done; };

static void pingOk(esp_ping_handle_t h, void *arg) {
  PingResult *r = (PingResult *)arg;
  uint32_t t;
  esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &t, sizeof(t));
  r->recv++;
  r->totalMs += t;
}
static void pingEnd(esp_ping_handle_t h, void *arg) {
  PingResult *r = (PingResult *)arg;
  esp_ping_get_profile(h, ESP_PING_PROF_REQUEST, &r->sent, sizeof(r->sent));
  r->done = true;
}

static void ping(const IPAddress &target, PingResult &r) {
  r = {0, 0, 0, false};
  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  cfg.target_addr.type = IPADDR_TYPE_V4;
  cfg.target_addr.u_addr.ip4.addr = (uint32_t)target;
  cfg.count = 4;
  cfg.interval_ms = 300;
  cfg.timeout_ms = 1000;
  esp_ping_callbacks_t cbs = {};
  cbs.cb_args = &r;
  cbs.on_ping_success = pingOk;
  cbs.on_ping_end = pingEnd;
  esp_ping_handle_t h;
  if (esp_ping_new_session(&cfg, &cbs, &h) != ESP_OK) { r.done = true; return; }
  esp_ping_start(h);
  uint32_t t0 = millis();
  while (!r.done && millis() - t0 < 8000) delay(20);
  esp_ping_stop(h);
  esp_ping_delete_session(h);
}

// Shows each step's result as it completes (small text, one line per step).
static char lines[8][20];
static uint8_t nLines = 0;
static void addLine(const char *fmt, ...) {
  if (nLines >= 8) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(lines[nLines++], sizeof(lines[0]), fmt, ap);
  va_end(ap);
  display.fillScreen(GxEPD_WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
  screen::centered("WIFI TEST", 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextColor(GxEPD_BLACK);
  for (uint8_t i = 0; i < nLines; i++) {  // large type, up to 17 characters a line
    display.setCursor(4, 46 + i * 19);
    display.print(lines[i]);
  }
  screen::show(false);
}

static const char *statusName(wl_status_t s) {
  switch (s) {
    case WL_NO_SSID_AVAIL: return "no network";
    case WL_CONNECT_FAILED: return "password?";
    case WL_CONNECTION_LOST: return "lost";
    case WL_DISCONNECTED: return "timeout";
    case WL_IDLE_STATUS: return "idle";
    default: return "failed";
  }
}

void test() {
  nLines = 0;
  char ssid[34];
  savedSsid(ssid, sizeof(ssid));
  if (!ssid[0]) { addLine("No Wi-Fi saved"); addLine("use WIFI SETUP"); return; }
  addLine("JOIN %.12s", ssid);
  wl_status_t st = connect();
  if (st != WL_CONNECTED) {
    addLine("WIFI FAIL:");
    addLine(" %s", statusName(st));
    radioOff();
    return;
  }
  addLine("WIFI ok %ddBm", WiFi.RSSI());
  addLine("IP%s", WiFi.localIP().toString().c_str());
  PingResult r;
  ping(WiFi.gatewayIP(), r);
  addLine("ROUTER %lu/%lu %lums", (unsigned long)r.recv, (unsigned long)r.sent,
          (unsigned long)(r.recv ? r.totalMs / r.recv : 0));
  IPAddress ntpIp;
  bool dns = WiFi.hostByName(NTP_SERVERS[0], ntpIp);
  addLine(dns ? "DNS ok" : "DNS FAIL");
  ping(IPAddress(8, 8, 8, 8), r);
  addLine("NET %lu/%lu %lums", (unsigned long)r.recv, (unsigned long)r.sent,
          (unsigned long)(r.recv ? r.totalMs / r.recv : 0));
  time_t utc;
  uint32_t us;
  if (dns && ntpQuery(ntpIp, utc, us)) {
    struct tm t;
    gmtime_r(&utc, &t);
    addLine("NTP %02d:%02d:%02dZ", t.tm_hour, t.tm_min, t.tm_sec);
  } else if (ntpQuery(IPAddress(216, 239, 35, 0), utc, us)) {  // time.google.com by address
    addLine("NTP ok by IP");
  } else {
    addLine("NTP no reply");
  }
  radioOff();
}

}  // namespace wnet
