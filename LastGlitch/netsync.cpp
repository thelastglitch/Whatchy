#include "netsync.h"
#include "hw.h"
#include "screen.h"
#include "clock.h"
#include <WiFi.h>
#include <WiFiManager.h>
#include <esp_wifi.h>
#include <esp_sntp.h>
#include <sys/time.h>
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

// ------------------------------------------------------------------ NTP

bool syncTime(char *msg, size_t n) {
  panel("SYNC TIME", "Connecting...", nullptr, nullptr, nullptr, nullptr);
  WiFi.mode(WIFI_STA);
  WiFi.begin();  // the network saved by WIFI SETUP
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < CONNECT_TIMEOUT_MS) delay(100);
  if (WiFi.status() != WL_CONNECTED) {
    radioOff();
    snprintf(msg, n, "No Wi-Fi");
    return false;
  }
  // NTP sets the system clock to UTC; the watch keeps local time, so read the
  // UTC result and shift it by the time zone afterwards.
  sntp_set_time_sync_notification_cb(nullptr);
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  t0 = millis();
  while (sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED && millis() - t0 < NTP_TIMEOUT_MS) delay(100);
  bool synced = sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED;
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  esp_sntp_stop();
  radioOff();
  if (!synced) { snprintf(msg, n, "No reply"); return false; }
  tv.tv_sec += (time_t)wclock::tzMinutes() * 60;
  settimeofday(&tv, nullptr);
  struct tm t;
  wclock::now(t);
  snprintf(msg, n, "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
  return true;
}

}  // namespace wnet
