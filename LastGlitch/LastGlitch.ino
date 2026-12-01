// The Last Glitch: a low-power watch, e-book reader and game console for
// Watchy V3.
//
// Watch face (time + date, updated every minute from deep sleep)
//   bottom-left  -> home menu: BOOKS / GAMES / SETTINGS
//   top-left     -> next watch mode: STOPWATCH / TIMER / ALARMS
//   top-right    -> the last book, bottom-right -> the last game
// Wi-Fi only on request (network search, internet time); no Bluetooth.
// Between inputs the ESP32-S3 light-sleeps; when idle
// it deep-sleeps with the current screen left on the e-paper (the watch face
// wakes once a minute to update), and state is kept in RTC memory.
//
// Board: ESP32S3 Dev Module, Flash 8MB, USB Mode "USB-OTG (TinyUSB)",
// custom partitions.csv (2 MB app + ~6 MB FAT for books).
#include <Preferences.h>
#include "hw.h"
#include "screen.h"
#include "games.h"
#include "clock.h"
#include "netsync.h"
#include "alarms.h"
#include "watchmodes.h"
#include "esp_system.h"

static const char *const REBOUND_MODES[] = {"1 PLAYER", "2 PLAYERS"};
static const char *const CODEBREAK_MODES[] = {"NATURAL", "SUPER NATURAL", "LEGEND", "UNREAL"};
static const char *const TILTMAZE_MODES[] = {"FROM LEVEL 1", "CONTINUE"};
static const char *const MANCALA_MODES[] = {"1P EASY", "1P MEDIUM", "1P HARD", "2 PLAYERS"};
static const char *const ARCHERY_MODES[] = {"1 PLAYER", "2 PLAYERS"};
static const char *const DARTS_MODES[] = {"1 PLAYER", "2 PLAYERS"};
static const char *const ULTIMATE_MODES[] = {"1P EASY", "1P HARD", "2 PLAYERS"};
static const char *const ROOFTOPS_MODES[] = {"1 PLAYER", "2 PLAYERS"};
static const char *const SUDOKU_MODES[] = {"EASY", "MEDIUM", "HARD"};

static const Game GAMES[] = {
  {"Blockfall", "bf_best", nullptr,       0, blockfall::newGame, blockfall::play, blockfall::score, nullptr},
  {"Rebound",   "rb_best", REBOUND_MODES, 2, rebound::newGame,   rebound::play,   rebound::score,   rebound::status},
  {"Codebreak", "cb_best", CODEBREAK_MODES, 4, codebreak::newGame, codebreak::play, codebreak::score, codebreak::status},
  {"Tilt Maze", "tm_best", TILTMAZE_MODES,  2, tiltmaze::newGame,  tiltmaze::play,  tiltmaze::score,  tiltmaze::status},
  {"Mancala",   "mc_best", MANCALA_MODES,   4, mancala::newGame,   mancala::play,   mancala::score,   mancala::status},
  {"Gem Roll",  "gr_best", nullptr,         0, gemroll::newGame,   gemroll::play,   gemroll::score,   gemroll::status},
  {"Archery",   "ar_best", ARCHERY_MODES,   2, archery::newGame,   archery::play,   archery::score,   archery::status},
  {"Darts",     "dt_best", DARTS_MODES,     2, darts::newGame,     darts::play,     darts::score,     darts::status},
  {"Ultimate",  "ut",      ULTIMATE_MODES,  3, ultimate::newGame,  ultimate::play,  ultimate::score,  ultimate::status},
  {"Rooftops",  "rt",      ROOFTOPS_MODES,  2, rooftops::newGame,  rooftops::play,  rooftops::score,  rooftops::status},
  {"Sudoku",    "sd",      SUDOKU_MODES,    3, sudoku::newGame,    sudoku::play,    sudoku::score,    sudoku::status},
};
static const uint8_t GAME_COUNT = sizeof(GAMES) / sizeof(GAMES[0]);
// The e-book reader runs through the same "play" machinery as the games.
static const Game BOOKS_APP = {"Books", "bk", nullptr, 0, books::newGame, books::play, books::score, books::status};
static const uint8_t BOOKS_IDX = 0xFF;

static const uint32_t MENU_IDLE_MS  = 30000;   // home / games / settings menus -> watch face
static const uint32_t MODE_IDLE_MS  = 600000;  // mode picker
static const uint32_t OVER_IDLE_MS  = 600000;

enum AppState : uint8_t { ST_MENU, ST_MODE, ST_PLAY, ST_OVER, ST_WATCH, ST_HOME, ST_SETTINGS,
                          ST_STOPWATCH, ST_TIMER, ST_ALARMS };

RTC_DATA_ATTR static AppState app = ST_WATCH;
RTC_DATA_ATTR static uint8_t menuIdx = 0;
RTC_DATA_ATTR static uint8_t gameIdx = 0;
RTC_DATA_ATTR static uint8_t modeIdx = 0;
RTC_DATA_ATTR static uint8_t homeIdx = 0;
RTC_DATA_ATTR static uint8_t settingsIdx = 0;
RTC_DATA_ATTR static uint32_t lastBest = 0;
RTC_DATA_ATTR static bool lastNewBest = false;
RTC_DATA_ATTR static int32_t drawnMinute = -1;   // minute currently on the watch face
RTC_DATA_ATTR static uint8_t watchKeys = 0;      // buttons pressed on the watch face
RTC_DATA_ATTR static bool lastGameLive = false;  // last game left unfinished (resumable)

// True when the panel already shows the screen for the current state, so we
// can skip a redraw (e.g. right after waking from deep sleep).
static bool screenShowing = false;
bool playEntryFull = true;
uint8_t playWakeButtons = 0;
bool playTimerWake = false;

static const Game &G() { return gameIdx == BOOKS_IDX ? BOOKS_APP : GAMES[gameIdx]; }

static uint32_t loadBest(const char *key) {
  Preferences p;
  p.begin("glitch", true);
  uint32_t v = p.getUInt(key, 0);
  p.end();
  return v;
}

static void saveBest(const char *key, uint32_t v) {
  Preferences p;
  p.begin("glitch", false);
  p.putUInt(key, v);
  p.end();
}

static void goTo(AppState st) {
  app = st;
  screenShowing = false;
}

static void watchAndSleep(bool forceFull = false);
static void startGame();

// Top two buttons held: the logo, then the watch face.
static void quitToMenu() {
  screen::bootLogo();
  hw::sleepMs(1200);
  input::waitRelease(3000);
  watchAndSleep(true);  // returns only if a button is pressed while drawing
}

// The last game played (index + mode), kept in flash for the watch face key.
static void saveLastGame() {
  Preferences p;
  p.begin("glitch", false);
  p.putUChar("lastGame", gameIdx);
  p.putUChar("lastMode", modeIdx);
  p.end();
}
static bool loadLastGame(uint8_t &idx, uint8_t &mode) {
  Preferences p;
  p.begin("glitch", true);
  idx = p.getUChar("lastGame", 0xFF);
  mode = p.getUChar("lastMode", 0);
  p.end();
  return idx < GAME_COUNT;
}

// ---------------------------------------------------------------- watch face

// Draw the watch face (full refresh once an hour to clear ghosting) and
// deep-sleep until the next minute, a button, or an alarm / timer event.
// Returns early (instead of sleeping) if a button is pressed meanwhile, so a
// press during a minute update is never lost.
static void watchAndSleep(bool forceFull) {
  bool fromMenu = app != ST_WATCH;
  app = ST_WATCH;
  input::refresh();
  uint8_t before = input::held();          // e.g. BACK still held from the menu
  // daily internet time sync, quietly, from the watch face
  if (wclock::autoSyncDue()) {
    wclock::markAutoSyncDone();  // once a day, even if it fails
    char msg[24];
    if (wnet::hasCredentials()) wnet::syncTime(msg, sizeof(msg), true);
    drawnMinute = -1;            // redraw with the new time / sync info
  }
  struct tm t;
  wclock::now(t);
  int32_t minuteId = (int32_t)(time(nullptr) / 60);
  // Redraw only when the shown minute is out of date (or coming back from a
  // menu); a timer that fires a little early just goes back to sleep.
  if (forceFull || fromMenu || minuteId != drawnMinute) {
    bool tick = !forceFull && !fromMenu && drawnMinute >= 0;  // a normal minute change
    screen::watchFace(forceFull || t.tm_min == 0, tick);
    drawnMinute = minuteId;
  }
  uint8_t pressed = input::poll() & ~before;
  if (pressed) { watchKeys = pressed; return; }  // pressed while drawing
  // wake a second after the minute changes; buttons wake us any time
  hw::deepSleep(wclock::secondsToNextMinute() + 1);
}

// Watch-face buttons act when released:
//   bottom-left: home menu   top-left: stopwatch (next mode)
//   top-right: last book     bottom-right: last game
static void stepWatch() {
  uint8_t keys = watchKeys;
  watchKeys = 0;
  input::waitRelease(5000);
  if ((keys & BTN_TOP) == BTN_TOP) keys = 0;  // both top buttons: no action here
  if (keys & BTN_MENU) { goTo(ST_HOME); return; }
  if (keys & BTN_BACK) { goTo(ST_STOPWATCH); return; }
  if (keys & BTN_UP) {
    gameIdx = BOOKS_IDX;
    BOOKS_APP.newGame(1);  // continue the last book (or the library)
    goTo(ST_PLAY);
    return;
  }
  if (keys & BTN_DOWN) {
    uint8_t idx, mode;
    if (!loadLastGame(idx, mode)) { goTo(ST_MENU); return; }
    gameIdx = menuIdx = idx;
    modeIdx = mode;
    if (lastGameLive) goTo(ST_PLAY);  // resume where it was left
    else startGame();
    return;
  }
  watchAndSleep();  // nothing to do (e.g. both top buttons)
}

// Stopwatch -> timer -> alarms -> clock, each on the top-left button.
static void stepWatchMode() {
  modes::Result r;
  AppState next;
  switch (app) {
    case ST_STOPWATCH: r = modes::stopwatch(); next = ST_TIMER; break;
    case ST_TIMER:     r = modes::timer();     next = ST_ALARMS; break;
    default:           r = modes::alarmList(); next = ST_WATCH; break;
  }
  if (r == modes::M_QUIT) { quitToMenu(); return; }
  if (r == modes::M_NEXT && next != ST_WATCH) { goTo(next); return; }
  input::waitRelease(2000);
  watchAndSleep();  // back to the clock face
}

// ----------------------------------------------------------------- menus

static void stepHome() {
  static const char *const ITEMS[] = {"BOOKS", "GAMES", "SETTINGS"};
  if (!screenShowing) {
    screen::modeSelect("THE LAST GLITCH", ITEMS, 3, homeIdx, "BACK: watch", "MENU: open");
    screenShowing = true;
  }
  uint8_t ev = input::wait(MENU_IDLE_MS);
  if (!ev || (ev & BTN_BACK)) { watchAndSleep(); return; }
  if (input::quit()) { quitToMenu(); return; }
  uint8_t prev = homeIdx;
  if (ev & BTN_UP) homeIdx = (homeIdx + 2) % 3;
  if (ev & BTN_DOWN) homeIdx = (homeIdx + 1) % 3;
  if (homeIdx != prev) screenShowing = false;
  if (ev & BTN_MENU) {
    if (homeIdx == 0) { gameIdx = BOOKS_IDX; BOOKS_APP.newGame(0); goTo(ST_PLAY); }
    else if (homeIdx == 1) goTo(ST_MENU);
    else goTo(ST_SETTINGS);
  }
}

static void drawGamesMenu() {
  const char *names[GAME_COUNT];
  uint32_t best[GAME_COUNT];
  for (uint8_t i = 0; i < GAME_COUNT; i++) {
    names[i] = GAMES[i].name;
    best[i] = loadBest(GAMES[i].bestKey);
  }
  screen::menu(names, GAME_COUNT, menuIdx, best);
}

static void startGame() {
  lastGameLive = true;
  if (gameIdx != BOOKS_IDX) saveLastGame();
  G().newGame(modeIdx);
  goTo(ST_PLAY);
}

static void stepMenu() {
  if (!screenShowing) { drawGamesMenu(); screenShowing = true; }
  input::watchPower(true);  // redraw the battery status when USB/charging changes
  uint8_t ev = input::wait(MENU_IDLE_MS);
  input::watchPower(false);
  if (!ev) { watchAndSleep(); return; }
  if (ev & EV_POWER) { screenShowing = false; return; }
  if (input::quit()) { quitToMenu(); return; }
  uint8_t prev = menuIdx;
  if (ev & BTN_UP) menuIdx = (menuIdx + GAME_COUNT - 1) % GAME_COUNT;
  if (ev & BTN_DOWN) menuIdx = (menuIdx + 1) % GAME_COUNT;
  if (menuIdx != prev) screenShowing = false;
  if (ev & BTN_BACK) { goTo(ST_HOME); return; }
  if (ev & BTN_MENU) {
    gameIdx = menuIdx;
    modeIdx = 0;
    if (G().modeCount) goTo(ST_MODE);
    else startGame();
  }
}

// Result of an internet time sync: the new time, how far off the clock was
// (now corrected) and what that means per day since the sync before.
static void showSyncResult(bool ok, const char *msg) {
  if (!ok) { screen::message("SYNC TIME", "Sync failed:", msg); return; }
  wclock::SyncInfo si = wclock::lastSync();
  char t[24], e[24], d[32], v[16];
  snprintf(t, sizeof(t), "TIME %s", msg);
  screen::fmtError(v, sizeof(v), si.errorMs);
  snprintf(e, sizeof(e), "WAS OFF %s", v);
  if (si.driftOk) {
    screen::fmtError(v, sizeof(v), si.driftMsDay);
    snprintf(d, sizeof(d), "DRIFT %s/DAY", v);
  } else {
    snprintf(d, sizeof(d), "DRIFT: NEXT SYNC");
  }
  screen::message("SYNC TIME", t, e, "NOW CORRECTED", d);
}

static void stepSettings() {
  enum : uint8_t { S_TIME, S_CLOCK, S_ZONE, S_FACE, S_AUTO, S_SEARCH, S_PHONE, S_SYNC, S_TEST, S_MON, S_MAC,
                   S_BACK, N };
  char clockItem[20], zoneItem[24], autoItem[24], faceItem[20];
  snprintf(clockItem, sizeof(clockItem), "CLOCK: %s", wclock::use24h() ? "24H" : "12H");
  int16_t tz = wclock::tzMinutes();
  snprintf(zoneItem, sizeof(zoneItem), "ZONE: UTC%c%d:%02d", tz < 0 ? '-' : '+', abs(tz) / 60, abs(tz) % 60);
  snprintf(faceItem, sizeof(faceItem), "FACE: %s", screen::analogFace() ? "ANALOG" : "DIGITAL");
  int16_t at = wclock::autoSyncMinute();
  if (at < 0) snprintf(autoItem, sizeof(autoItem), "AUTO SYNC: OFF");
  else snprintf(autoItem, sizeof(autoItem), "AUTO SYNC: %02d:%02d", at / 60, at % 60);
  const char *items[N] = {"SET TIME & DATE", clockItem, zoneItem, faceItem, autoItem, "WIFI SEARCH",
                          "WIFI BY PHONE", "SYNC NOW", "WIFI TEST", "2.4GHZ MONITOR", "WIFI MAC", "BACK"};
  if (settingsIdx >= N) settingsIdx = 0;
  if (!screenShowing) {
    screen::list("SETTINGS", items, N, settingsIdx, "BACK: home", "MENU: select");
    screenShowing = true;
  }
  uint8_t ev = input::wait(MENU_IDLE_MS);
  if (!ev) { watchAndSleep(); return; }
  if (input::quit()) { quitToMenu(); return; }
  uint8_t prev = settingsIdx;
  if (ev & BTN_UP) settingsIdx = (settingsIdx + N - 1) % N;
  if (ev & BTN_DOWN) settingsIdx = (settingsIdx + 1) % N;
  if (settingsIdx != prev) screenShowing = false;
  if (ev & BTN_BACK) { goTo(ST_HOME); return; }
  if (!(ev & BTN_MENU)) return;
  screenShowing = false;
  char msg[24];
  switch (settingsIdx) {
    case S_TIME:
      if (screen::editDateTime()) { watchAndSleep(true); return; }  // show the new time
      break;
    case S_CLOCK:
      wclock::setUse24h(!wclock::use24h());
      break;
    case S_ZONE:
      screen::editTimeZone();
      break;
    case S_FACE:
      screen::setAnalogFace(!screen::analogFace());
      break;
    case S_AUTO:
      screen::editAutoSync();
      break;
    case S_SEARCH:  // scan, pick a network, type its password; then set the clock
    case S_PHONE:   // or the set-up portal on a phone (like the original firmware)
      if (settingsIdx == S_SEARCH ? wnet::search() : wnet::setup()) {
        showSyncResult(wnet::syncTime(msg, sizeof(msg)), msg);
        input::wait(30000);
      }
      break;
    case S_SYNC:
      if (!wnet::hasCredentials()) {
        screen::message("SYNC TIME", "No Wi-Fi saved", "use WIFI SEARCH");
      } else {
        showSyncResult(wnet::syncTime(msg, sizeof(msg)), msg);
      }
      input::wait(30000);
      break;
    case S_TEST:  // step-by-step connection test; stays on screen until a button
      wnet::test();
      input::wait(120000);
      break;
    case S_MON:   // live view of the 2.4 GHz band: who is on which channel, how loud
      wnet::monitor();
      break;
    case S_MAC: {  // e.g. for a router's allow list
      char mac[20];
      wnet::macAddress(mac, sizeof(mac));
      screen::message("WIFI MAC ADDRESS", "This watch:", mac);
      input::wait(120000);
      break;
    }
    default:
      goTo(ST_HOME);
  }
}

// ---------------------------------------------------------------- games

static void stepMode() {
  const Game &g = G();
  if (!screenShowing) { screen::modeSelect(g.name, g.modes, g.modeCount, modeIdx); screenShowing = true; }
  uint8_t ev = input::wait(MODE_IDLE_MS);
  if (!ev) hw::deepSleep();
  if (input::quit()) { quitToMenu(); return; }
  uint8_t prev = modeIdx;
  if (ev & BTN_UP) modeIdx = (modeIdx + g.modeCount - 1) % g.modeCount;
  if (ev & BTN_DOWN) modeIdx = (modeIdx + 1) % g.modeCount;
  if (modeIdx != prev) screenShowing = false;
  if (ev & BTN_MENU) startGame();
  else if (ev & BTN_BACK) goTo(ST_MENU);
}

static void stepPlay() {
  const Game &g = G();
  PlayResult r = g.play();
  playEntryFull = true;
  if (r == PLAY_SLEEP) hw::deepSleep();  // app stays in ST_PLAY; screen untouched
  if (r == PLAY_SLEEP_TICK) hw::deepSleep(wclock::secondsToNextMinute() + 1);  // reader clock
  screenShowing = false;
  if (r == PLAY_QUIT) { quitToMenu(); return; }
  if (r == PLAY_EXIT) { goTo(gameIdx == BOOKS_IDX ? ST_HOME : ST_MENU); return; }
  char st[32];
  lastGameLive = false;  // finished: the watch-face key starts a new one
  if (g.status && g.status(st, sizeof(st))) { app = ST_OVER; return; }  // no high score
  uint32_t sc = g.score();
  uint32_t best = loadBest(g.bestKey);
  lastNewBest = sc > best;
  if (lastNewBest) { best = sc; saveBest(g.bestKey, sc); }
  lastBest = best;
  app = ST_OVER;
}

static void stepOver() {
  const Game &g = G();
  if (!screenShowing) {
    char st[32];
    bool hasStatus = g.status && g.status(st, sizeof(st));
    screen::gameOver(g.name, g.score(), lastBest, lastNewBest, hasStatus ? st : nullptr);
    screenShowing = true;
  }
  uint8_t ev = input::wait(OVER_IDLE_MS);
  if (!ev) hw::deepSleep();
  if (input::quit()) quitToMenu();
  else if (ev & BTN_MENU) startGame();  // same game, same mode
  else if (ev & BTN_BACK) goTo(ST_MENU);
}

// ------------------------------------------------------------------ boot

void setup() {
  hw::begin();
  wclock::begin();
  wclock::restoreAfterRestart();  // after the USB-transfer restart
  screen::begin();
  if (gameIdx != BOOKS_IDX && gameIdx >= GAME_COUNT) gameIdx = 0;
  if (menuIdx >= GAME_COUNT) menuIdx = 0;

  if (hw::wokeFromTimer()) {
    // A timer wake: an alarm / chime / end of the timer, the watch face's
    // minute, or the reader's clock.
    if (alarms::service(false)) {        // an alarm screen was shown and dismissed
      drawnMinute = -1;
      watchAndSleep(true);               // returns only if a button is pressed meanwhile
    } else if (app == ST_WATCH) {
      watchAndSleep();
    } else if (app == ST_PLAY && gameIdx == BOOKS_IDX && books::sleepingOnPage()) {
      playEntryFull = false;             // redraw the page with the new time, then sleep
      playTimerWake = true;
      screenShowing = true;
    } else {
      hw::deepSleep();                   // not for this screen: back to sleep
    }
  } else if (hw::wokeFromButton()) {
    // The e-paper still shows the screen we slept on; act on the button.
    if (G().modeCount && modeIdx >= G().modeCount) modeIdx = 0;
    screenShowing = true;
    if (app == ST_PLAY) {
      playEntryFull = false;  // the wake press only wakes the game...
      playWakeButtons = hw::wakeButtons();  // (a game may still use it)
      input::poll();          // ...so mark it as already held, not a new press
    }
    else if (app == ST_WATCH) watchKeys = hw::wakeButtons();  // act on release
    else input::inject(hw::wakeButtons());
  } else if (books::consumeUsbReturn()) {
    // Restart at the end of USB transfer: back to the book library.
    gameIdx = BOOKS_IDX;
    BOOKS_APP.newGame(0);
    app = ST_PLAY;
    screenShowing = false;
  } else {
    // Power-on / reset / fresh flash: logo, then the watch (or set the time).
    wclock::applyBuildTime();  // freshly flashed: take the time from the build
    hw::resetAccelerometer();
    screen::bootLogo();
    // An unexpected restart (not power-on / flashing / USB transfer end) is
    // named under the logo so it can be tracked down.
    esp_reset_reason_t rr = esp_reset_reason();
    const char *why = nullptr;
    switch (rr) {
      case ESP_RST_PANIC:    why = "RESET: PANIC"; break;
      case ESP_RST_BROWNOUT: why = "RESET: BROWNOUT"; break;
      case ESP_RST_INT_WDT:  why = "RESET: INT WDT"; break;
      case ESP_RST_TASK_WDT: why = "RESET: TASK WDT"; break;
      case ESP_RST_WDT:      why = "RESET: WDT"; break;
      default: break;
    }
    if (!why && !wclock::crystalOk()) why = "NO 32K CRYSTAL: CLOCK DRIFTS";
    if (why) screen::bootNote(why);
    hw::sleepMs(why ? 4000 : 1200);
    // Always land on the watch face; if the time was lost it says
    // "SET THE TIME" (Settings > SET TIME & DATE).
    app = ST_WATCH;
    drawnMinute = -1;
    watchAndSleep(true);  // returns only if a button was pressed meanwhile
  }

  for (;;) {
    switch (app) {
      case ST_WATCH:    stepWatch();    break;
      case ST_HOME:     stepHome();     break;
      case ST_SETTINGS: stepSettings(); break;
      case ST_MENU:     stepMenu();     break;
      case ST_MODE:     stepMode();     break;
      case ST_PLAY:     stepPlay();     break;
      case ST_STOPWATCH:
      case ST_TIMER:
      case ST_ALARMS:   stepWatchMode(); break;
      case ST_OVER:     stepOver();     break;
    }
  }
}

void loop() {}  // never reached: setup() runs until deep sleep
