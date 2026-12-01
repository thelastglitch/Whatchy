// Game registry. To add a game: implement these functions in its own
// .cpp file, keep its state in RTC_DATA_ATTR memory (so it survives deep
// sleep), and add an entry to GAMES[] in LastGlitch.ino.
#pragma once
#include <Arduino.h>

// PLAY_SLEEP: the player left the game alone; the app deep-sleeps with the
// game screen untouched and calls play() again on the next button press.
// PLAY_SLEEP_TICK: the same, but also wake every minute (the reader's clock);
// play() is then called with playTimerWake set.
// PLAY_EXIT: leave straight to the main menu (no logo, no game-over screen).
enum PlayResult : uint8_t { PLAY_OVER, PLAY_QUIT, PLAY_SLEEP, PLAY_SLEEP_TICK, PLAY_EXIT };

// Set by the app before play(): false when resuming straight from deep sleep,
// so the game redraws with a quick partial refresh instead of a full one.
extern bool playEntryFull;
// Buttons that woke the watch from deep sleep straight into play(); a game
// may act on them (the reader turns the page) or ignore them. Cleared by it.
extern uint8_t playWakeButtons;
// Set when play() is called for a minute tick (after PLAY_SLEEP_TICK).
extern bool playTimerWake;

struct Game {
  const char *name;
  const char *bestKey;           // NVS key for the high score
  const char *const *modes;      // optional mode names, asked before starting (e.g. 1P/2P)
  uint8_t modeCount;             // 0 = no mode picker
  void (*newGame)(uint8_t mode);
  PlayResult (*play)();          // runs until the game ends, sleeps or quits
  uint32_t (*score)();
  // Optional: fills a status line (e.g. "BOTTOM 3 - TOP 2") shown on the
  // game-over screen instead of the score, and returns true; such
  // a game result is not recorded as a high score. Return false to use the
  // normal score/best display.
  bool (*status)(char *buf, size_t n);
};

namespace rebound {
  void newGame(uint8_t mode);  // 0 = one player, 1 = two players
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
}

namespace codebreak {
  void newGame(uint8_t mode);  // 0 natural, 1 super natural, 2 legend, 3 unreal
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
}

namespace tiltmaze {
  void newGame(uint8_t mode);  // 0 = from level 1, 1 = continue at highest unlocked level
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
}

namespace mancala {
  void newGame(uint8_t mode);  // 0-2 = one player easy/medium/hard, 3 = two players
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
}

namespace gemroll {
  void newGame(uint8_t mode);
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
}

namespace archery {
  void newGame(uint8_t mode);
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
}

namespace darts {
  void newGame(uint8_t mode);  // 0 = one player, 1 = two players
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
}

namespace books {
  void newGame(uint8_t mode);
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
  bool consumeUsbReturn();  // true once after the restart that ends USB transfer
  bool sleepingOnPage();    // asleep on a book page (its clock wakes every minute)
}

namespace ultimate {
  void newGame(uint8_t mode);  // 0 = 1P easy, 1 = 1P hard, 2 = two players
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
}

namespace rooftops {
  void newGame(uint8_t mode);  // 0 = against the watch, 1 = two players
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
}

namespace sudoku {
  void newGame(uint8_t mode);  // 0 easy, 1 medium, 2 hard
  PlayResult play();
  uint32_t score();
  bool status(char *buf, size_t n);
}

namespace blockfall {
  void newGame(uint8_t mode);
  PlayResult play();
  uint32_t score();
}
