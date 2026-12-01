// Wi-Fi features (off except while one of these runs):
//  - search(): scan for networks, pick one, type its password on the watch
//  - setup(): a captive-portal web page to enter your Wi-Fi network, like the
//    original Watchy firmware ("Last Glitch AP" -> 192.168.4.1)
//  - syncTime(): set the clock from internet time (NTP), using the time zone
//    from Settings
#pragma once
#include <Arduino.h>

namespace wnet {
  bool search();                        // interactive; true if connected + saved
  bool setup();                         // interactive screen; true if connected + saved
  // msg receives a short result line; quiet = no screen (daily auto-sync)
  bool syncTime(char *msg, size_t n, bool quiet = false);
  void monitor();                      // 2.4 GHz spectrum view of nearby networks, live
  void test();                          // step-by-step connection diagnosis on screen
  bool hasCredentials();
  void savedSsid(char *out, size_t n);
  void macAddress(char *out, size_t n);  // the watch's Wi-Fi (station) MAC, "AA:BB:CC:DD:EE:FF"
}
