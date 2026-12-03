// E-paper display and shared UI screens.
#pragma once
#include <Arduino.h>
#include <GxEPD2_BW.h>
#include "Display.h"

extern GxEPD2_BW<WatchyDisplay, WatchyDisplay::HEIGHT> display;
// The big 7-segment digits, defined once (watchface.cpp) and shared.
extern const GFXfont DSEG7_Classic_Bold_53;

namespace screen {
  void begin();
  // Copy of the frame buffer, to put a screen back after an alarm covered it.
  static const uint16_t FRAME_BYTES = DISPLAY_WIDTH / 8 * DISPLAY_HEIGHT;
  void saveFrame(uint8_t *dst);
  void restoreFrame(const uint8_t *src);
  // Push the frame buffer to the panel. Partial refresh is fast (~0.3 s) and
  // flicker-free; a full refresh (~2.5 s) clears ghosting.
  void show(bool full = false);

  // Text helpers (color defaults to black).
  void centered(const char *text, int16_t baselineY, const GFXfont *font, uint16_t color = GxEPD_BLACK);
  void rightAligned(const char *text, int16_t rightX, int16_t baselineY, const GFXfont *font, uint16_t color = GxEPD_BLACK);

  void bootLogo();  // animated "The Last Glitch" splash (cold boot only)
  void bootNote(const char *text);  // small boxed note under the logo (partial refresh)
  void menu(const char *const *items, uint8_t count, uint8_t selected, const uint32_t *best);
  void modeSelect(const char *game, const char *const *modes, uint8_t count, uint8_t selected,
                  const char *leftHint = "BACK: menu", const char *rightHint = "MENU: start");
  void watchFace(bool full, bool animate = false);  // time, date, battery; animate = minute glitch
  bool analogFace();                  // watch face style: analog (true) or digital
  void setAnalogFace(bool on);
  bool glitchOn();                    // the minute-change glitch animation on the watch face
  void setGlitchOn(bool on);
  bool editDateTime();                // interactive; true if a new time was saved
  bool editTimeZone();                // interactive; true if changed
  bool editAutoSync();                // interactive; true if changed
  // Scrolling list with a title bar (5 rows visible, scrollbar when longer).
  void list(const char *title, const char *const *items, uint8_t count, uint8_t selected,
            const char *leftHint, const char *rightHint);
  // simple info screen, 2 to 4 lines
  void message(const char *title, const char *l1, const char *l2, const char *l3 = nullptr,
               const char *l4 = nullptr);
  // "+0.8s", "-12s", "+3m", "+2d" ("RESET" when the clock had not been set)
  void fmtError(char *out, size_t n, int32_t ms);
  // status (optional) replaces the score/best lines
  void gameOver(const char *game, uint32_t score, uint32_t best, bool newBest, const char *status = nullptr);
}
