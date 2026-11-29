// Mancala (Kalah rules): 6 holes per side, 4 marbles each, a store at each end.
//
// Sowing goes counter-clockwise, skipping the opponent's store.
//  - Last marble in your own store: you move again.
//  - Last marble in an empty hole on your side: capture it and the marbles
//    in the opposite hole (if any) into your store.
//  - When one side is empty, the other side's marbles go to their owner's
//    store; the bigger store wins.
//
// Modes: 1P EASY / MEDIUM / HARD (the watch plays the top side, searching
// 1 / 4 / 9 moves ahead) and 2 PLAYERS (top player's numbers are drawn
// upside down for them).
//
// Controls (on your turn):
//   Bottom player: DOWN (bottom-right) next hole, MENU (bottom-left) sow
//                  (1P: UP also steps back; hold BACK 1 s to pause)
//   Top player:    UP (top-right) next hole, BACK (top-left) sow
//   all four together: quit to the main menu
#include "games.h"
#include "hw.h"
#include "screen.h"
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>

namespace mancala {

// Board indices: 0-5 bottom holes (screen left->right), 6 bottom store,
// 7-12 top holes (screen right->left), 13 top store.
static const uint8_t BOT_STORE = 6, TOP_STORE = 13;
enum Mode : uint8_t { EASY, MEDIUM, HARD, TWO_PLAYER };
static const uint8_t DEPTH[3] = {1, 4, 9};
static const uint32_t NODE_BUDGET = 300000;
static const uint32_t PAUSE_HOLD_MS = 1000;
static const uint32_t IDLE_SLEEP_MS = 600000;
static const uint32_t CPU_SHOW_MS = 900;   // let you see the watch's move
static const uint32_t CPU_WAIT_MS = 1200;  // pause before the watch starts its move

enum Msg : uint8_t { MSG_NONE, MSG_EXTRA, MSG_CAPTURE };

struct Board { uint8_t p[14]; };

struct State {
  Board b;
  uint8_t mode;
  uint8_t turn;          // 0 bottom, 1 top
  uint8_t cursor[2];     // selected hole per side (board index)
  bool over;
  int8_t lastSrc;        // last sown hole (-1 none)
  uint16_t changed;      // holes that received marbles in the last move
  uint8_t msg, captured, msgBy;
};
RTC_DATA_ATTR static State s;

// ------------------------------------------------------------------ rules

static inline bool ownHole(uint8_t player, uint8_t i) {
  return player == 0 ? i <= 5 : (i >= 7 && i <= 12);
}
static inline uint8_t storeOf(uint8_t player) { return player == 0 ? BOT_STORE : TOP_STORE; }

static bool sideEmpty(const Board &b, uint8_t player) {
  uint8_t base = player == 0 ? 0 : 7;
  for (uint8_t i = 0; i < 6; i++) if (b.p[base + i]) return false;
  return true;
}

// Moves the marbles from hole i. Returns true if the same player moves again.
// Optionally reports which holes changed, a capture size, and game end.
static bool sow(Board &b, uint8_t player, uint8_t i, uint16_t *changed = nullptr,
                uint8_t *captured = nullptr, bool *ended = nullptr) {
  uint8_t n = b.p[i];
  b.p[i] = 0;
  uint8_t skip = storeOf(1 - player);
  uint8_t pos = i;
  uint16_t ch = 0;
  while (n) {
    pos = (pos + 1) % 14;
    if (pos == skip) continue;
    b.p[pos]++;
    ch |= 1 << pos;
    n--;
  }
  bool extra = pos == storeOf(player);
  uint8_t cap = 0;
  if (!extra && ownHole(player, pos) && b.p[pos] == 1 && b.p[12 - pos] > 0) {
    cap = b.p[12 - pos] + 1;
    b.p[storeOf(player)] += cap;
    b.p[pos] = 0;
    b.p[12 - pos] = 0;
    ch |= (1 << storeOf(player)) | (1 << (12 - pos));
  }
  bool end = false;
  if (sideEmpty(b, 0) || sideEmpty(b, 1)) {
    for (uint8_t k = 0; k < 6; k++) {
      b.p[BOT_STORE] += b.p[k];       b.p[k] = 0;
      b.p[TOP_STORE] += b.p[7 + k];   b.p[7 + k] = 0;
    }
    end = true;
    extra = false;
  }
  if (changed) *changed = ch;
  if (captured) *captured = cap;
  if (ended) *ended = end;
  return extra;
}

// ------------------------------------------------------------ computer side

static uint32_t nodes;

static int16_t evaluate(const Board &b, uint8_t player) {
  int16_t d = (int16_t)b.p[storeOf(player)] - b.p[storeOf(1 - player)];
  // small bonus for marbles still on your side (future options)
  int16_t mine = 0, theirs = 0;
  for (uint8_t k = 0; k < 6; k++) {
    mine += b.p[(player == 0 ? 0 : 7) + k];
    theirs += b.p[(player == 0 ? 7 : 0) + k];
  }
  return d * 4 + (mine - theirs);
}

// Negamax with alpha-beta; an extra turn keeps the same player to move.
static int16_t search(const Board &b, uint8_t player, uint8_t depth, int16_t alpha, int16_t beta) {
  nodes++;
  bool done = sideEmpty(b, 0) || sideEmpty(b, 1);
  if (done) {
    int16_t d = (int16_t)b.p[storeOf(player)] - b.p[storeOf(1 - player)];
    for (uint8_t k = 0; k < 6; k++) {
      d += (player == 0 ? 1 : -1) * ((int16_t)b.p[k] - b.p[7 + k]);
    }
    return d * 1000;
  }
  if (depth == 0 || nodes > NODE_BUDGET) return evaluate(b, player);

  uint8_t base = player == 0 ? 0 : 7;
  // try extra-turn moves first (better pruning)
  uint8_t order[6], k = 0;
  for (uint8_t i = 0; i < 6; i++) {
    uint8_t h = base + i, n = b.p[h];
    if (n && h + n == storeOf(player)) order[k++] = h;
  }
  for (uint8_t i = 0; i < 6; i++) {
    uint8_t h = base + i, n = b.p[h];
    if (n && !(h + n == storeOf(player))) order[k++] = h;
  }
  int16_t best = -32000;
  for (uint8_t m = 0; m < k; m++) {
    Board nb = b;
    bool extra = sow(nb, player, order[m]);
    int16_t v = extra ? search(nb, player, depth - 1, alpha, beta)
                      : -search(nb, 1 - player, depth - 1, -beta, -alpha);
    if (v > best) best = v;
    if (v > alpha) alpha = v;
    if (alpha >= beta) break;
  }
  return best;
}

static uint8_t cpuMove() {
  const uint8_t player = 1;
  uint8_t legal[6], k = 0;
  for (uint8_t i = 7; i <= 12; i++) if (s.b.p[i]) legal[k++] = i;
  if (s.mode == EASY && (esp_random() % 100) < 35) return legal[esp_random() % k];  // easy slips up

  nodes = 0;
  int16_t bestV = -32001;
  uint8_t bestMoves[6], nb = 0;
  for (uint8_t m = 0; m < k; m++) {
    Board b = s.b;
    bool extra = sow(b, player, legal[m]);
    uint8_t d = DEPTH[s.mode] - 1;
    int16_t v = extra ? search(b, player, d, -32000, 32000) : -search(b, 0, d, -32000, 32000);
    if (v > bestV) { bestV = v; nb = 0; }
    if (v == bestV) bestMoves[nb++] = legal[m];
  }
  return bestMoves[esp_random() % nb];  // vary among equally good moves
}

// ---------------------------------------------------------------- drawing

static const int16_t HOLE_X0 = 28, HOLE_W = 24, TOP_Y = 28, BOT_Y = 82, HOLE_H = 50;

static int16_t holeX(uint8_t i) {  // left edge of a hole on screen
  uint8_t col = i <= 5 ? i : 12 - i;
  return HOLE_X0 + col * HOLE_W;
}

// One glyph centred on (cx, cy) in the current font.
static void glyphCentered(char ch, int16_t cx, int16_t cy) {
  char t[2] = {ch, 0};
  int16_t x1, y1; uint16_t w, h;
  display.getTextBounds(t, 0, 0, &x1, &y1, &w, &h);
  display.setCursor(cx - (int16_t)w / 2 - x1, cy - (int16_t)h / 2 - y1);
  display.print(t);
}

// Marble count in a hole/store. Two-digit counts are stacked top to bottom
// so the digits can stay large in the narrow holes.
static void number(int16_t cx, int16_t cy, uint8_t v, uint16_t color, bool upsideDown) {
  if (upsideDown) {  // draw in a 180-degree rotated frame
    display.setRotation(2);
    cx = DISPLAY_WIDTH - 1 - cx;
    cy = DISPLAY_HEIGHT - 1 - cy;
  }
  display.setFont(&FreeSansBold12pt7b);
  display.setTextColor(color);
  if (v < 10) {
    glyphCentered('0' + v, cx, cy);
  } else {
    glyphCentered('0' + v / 10, cx, cy - 10);
    glyphCentered('0' + v % 10, cx, cy + 10);
  }
  display.setRotation(0);
}

static void smallText(int16_t x, int16_t y, const char *t, uint16_t c = GxEPD_BLACK) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(c);
  display.setCursor(x, y);
  display.print(t);
}

static void smallCentered(const char *t, int16_t y) {
  smallText((DISPLAY_WIDTH - (int16_t)strlen(t) * 6) / 2, y, t);
}

// "Gray" on a black/white panel: a checkerboard (half the pixels black).
static inline bool grayOn(int16_t x, int16_t y) { return ((x + y) & 1) == 0; }

static void grayRect(int16_t x, int16_t y, int16_t w, int16_t h) {
  for (int16_t yy = y; yy < y + h; yy++)
    for (int16_t xx = x; xx < x + w; xx++)
      if (grayOn(xx, yy)) display.drawPixel(xx, yy, GxEPD_BLACK);
}

// Arrowhead pointing left (dir -1) or right (dir +1) with its tip at (tx, cy).
static void grayHead(int16_t tx, int16_t cy, int8_t dir, int16_t len, int16_t half) {
  for (int16_t d = 0; d <= len; d++) {
    int16_t hh = half * d / len;
    int16_t x = tx - dir * d;
    for (int16_t yy = cy - hh; yy <= cy + hh; yy++)
      if (grayOn(x, yy)) display.drawPixel(x, yy, GxEPD_BLACK);
  }
}

// One gray arrow centred under the board: marbles travel to the right along
// the bottom row (counter-clockwise around the board).
static void drawDirection() {
  const int16_t th = 6, cy = BOT_Y + HOLE_H + 9;
  const int16_t x0 = 70, x1 = 130;
  grayRect(x0, cy - th / 2, x1 - x0 - 10, th);
  grayHead(x1, cy, 1, 12, 7);
}

static bool humanTurn() { return s.mode == TWO_PLAYER || s.turn == 0; }

// Animation state while marbles are being sown (focus = hole just dropped
// into, hand = marbles still to drop).
static int8_t animFocus = -1;
static uint8_t animHand = 0;
static bool animating = false;

static void render(bool full, bool thinking = false) {
  bool flipTop = s.mode == TWO_PLAYER;
  display.fillScreen(GxEPD_WHITE);

  // header
  display.fillRect(0, 0, DISPLAY_WIDTH, 22, GxEPD_BLACK);
  display.setFont(&FreeMonoBold9pt7b);
  display.setTextColor(GxEPD_WHITE);
  display.setCursor(4, 16);
  display.print("MANCALA");
  const char *who;
  if (s.over) who = "GAME OVER";
  else if (thinking) who = "THINKING...";
  else if (s.mode == TWO_PLAYER) who = s.turn == 0 ? "BOTTOM'S TURN" : "TOP'S TURN";
  else who = s.turn == 0 ? "YOUR TURN" : "WATCH'S TURN";
  smallText(DISPLAY_WIDTH - 4 - strlen(who) * 6, 8, who, GxEPD_WHITE);

  // stores
  const int16_t sy = TOP_Y, sh = BOT_Y + HOLE_H - TOP_Y;
  display.drawRoundRect(2, sy, 24, sh, 10, GxEPD_BLACK);
  display.drawRoundRect(3, sy + 1, 22, sh - 2, 9, GxEPD_BLACK);
  display.drawRoundRect(174, sy, 24, sh, 10, GxEPD_BLACK);
  display.drawRoundRect(175, sy + 1, 22, sh - 2, 9, GxEPD_BLACK);
  number(14, sy + sh / 2, s.b.p[TOP_STORE], GxEPD_BLACK, flipTop);
  number(186, sy + sh / 2, s.b.p[BOT_STORE], GxEPD_BLACK, false);
  if (s.changed & (1 << TOP_STORE)) display.fillCircle(14, sy + sh / 2 + (flipTop ? -28 : 28), 2, GxEPD_BLACK);
  if (s.changed & (1 << BOT_STORE)) display.fillCircle(186, sy + sh / 2 + 28, 2, GxEPD_BLACK);

  drawDirection();

  // holes
  for (uint8_t i = 0; i < 14; i++) {
    if (i == BOT_STORE || i == TOP_STORE) continue;
    bool top = i >= 7;
    int16_t x = holeX(i), y = top ? TOP_Y : BOT_Y;
    uint8_t side = top ? 1 : 0;
    bool sel = !s.over && !animating && humanTurn() && s.turn == side && s.cursor[side] == i && !thinking;
    if (sel) display.fillRoundRect(x + 1, y, HOLE_W - 2, HOLE_H, 9, GxEPD_BLACK);
    else display.drawRoundRect(x + 1, y, HOLE_W - 2, HOLE_H, 9, GxEPD_BLACK);
    if (s.lastSrc == (int8_t)i && !sel) {  // where the last move started: dashed inner ring
      for (int16_t yy = y + 4; yy < y + HOLE_H - 4; yy += 4) {
        display.drawPixel(x + 4, yy, GxEPD_BLACK);
        display.drawPixel(x + HOLE_W - 5, yy, GxEPD_BLACK);
      }
    }
    int16_t cy = y + HOLE_H / 2;
    number(x + HOLE_W / 2, cy, s.b.p[i], sel ? GxEPD_WHITE : GxEPD_BLACK, top && flipTop);
    if (animFocus == (int8_t)i) {  // the hole that just got a marble: bold ring
      display.drawRoundRect(x + 3, y + 2, HOLE_W - 6, HOLE_H - 4, 7, GxEPD_BLACK);
      display.drawRoundRect(x + 4, y + 3, HOLE_W - 8, HOLE_H - 6, 6, GxEPD_BLACK);
    }
    if (s.changed & (1 << i)) {  // received marbles in the last move
      int16_t my = (top && flipTop) ? y + 4 : y + HOLE_H - 5;
      display.fillCircle(x + HOLE_W / 2, my, 2, sel ? GxEPD_WHITE : GxEPD_BLACK);
    }
  }

  // message + hints
  display.drawFastHLine(0, 152, DISPLAY_WIDTH, GxEPD_BLACK);
  char m[28] = "";
  const char *by = s.mode == TWO_PLAYER ? (s.msgBy == 0 ? "BOTTOM: " : "TOP: ")
                                        : (s.msgBy == 0 ? "" : "WATCH: ");
  if (s.over) {
    uint8_t a = s.b.p[BOT_STORE], t = s.b.p[TOP_STORE];
    if (a == t) snprintf(m, sizeof(m), "DRAW %u-%u", a, t);
    else if (s.mode == TWO_PLAYER) snprintf(m, sizeof(m), "%s WINS %u-%u", a > t ? "BOTTOM" : "TOP", max(a, t), min(a, t));
    else snprintf(m, sizeof(m), "%s %u-%u", a > t ? "YOU WIN" : "WATCH WINS", max(a, t), min(a, t));
  } else if (s.msg == MSG_EXTRA) snprintf(m, sizeof(m), "%sEXTRA TURN", by);
  else if (s.msg == MSG_CAPTURE) snprintf(m, sizeof(m), "%sCAPTURED %u", by, s.captured);
  if (animating) {
    if (animHand) snprintf(m, sizeof(m), "%sSOWING %u", by, animHand);
    else if (!m[0]) snprintf(m, sizeof(m), "%sSOWING", by);
  }
  if (m[0]) screen::centered(m, 170, &FreeMonoBold9pt7b);
  if (s.over) smallCentered("press a button", 190);
  else if (thinking) smallCentered("the watch is thinking", 190);
  else if (animating) {}  // no hints while marbles move
  else if (s.turn == 0) smallCentered("DOWN: next hole   MENU: sow", 190);
  else smallCentered("TOP: UP next hole  BACK sow", 190);

  screen::show(full);
}

// ----------------------------------------------------------------- moves

static void fixCursor(uint8_t side) {
  uint8_t base = side == 0 ? 0 : 7;
  uint8_t &c = s.cursor[side];
  if (c < base || c > base + 5) c = base;
  for (uint8_t k = 0; k < 6; k++) {
    if (s.b.p[c]) return;
    c = base + (c - base + 1) % 6;
  }
}

static void stepCursor(uint8_t side, int8_t dir) {
  uint8_t base = side == 0 ? 0 : 7;
  uint8_t &c = s.cursor[side];
  for (uint8_t k = 0; k < 6; k++) {
    c = base + (c - base + 6 + dir) % 6;
    if (s.b.p[c]) return;
  }
}

// Shows the move marble by marble, one e-paper frame per drop, then the
// capture / end-of-game sweep, and leaves the final position in s.b.
// Plays the move from `hole` for the side to move: shows it marble by marble
// (one e-paper frame per drop), then any capture / end-of-game sweep, and
// updates the game state (final board, messages, whose turn).
static void makeMove(uint8_t hole) {
  uint8_t player = s.turn;
  Board final = s.b;
  uint16_t ch;
  uint8_t cap;
  bool ended;
  bool extra = sow(final, player, hole, &ch, &cap, &ended);

  animating = true;
  s.msgBy = player;
  s.msg = MSG_NONE;
  s.lastSrc = hole;
  s.changed = 0;
  animHand = s.b.p[hole];
  s.b.p[hole] = 0;
  animFocus = -1;
  render(false);                       // marbles picked up
  uint8_t skip = storeOf(1 - player), pos = hole;
  while (animHand) {
    pos = (pos + 1) % 14;
    if (pos == skip) continue;
    s.b.p[pos]++;
    s.changed |= 1 << pos;
    animHand--;
    animFocus = pos;
    render(false);                     // one marble dropped
  }
  animFocus = -1;
  animating = false;

  s.b = final;
  s.changed = ch;
  s.captured = cap;
  s.msg = cap ? MSG_CAPTURE : (extra ? MSG_EXTRA : MSG_NONE);
  if (cap) hw::buzz(40);
  if (ended) { s.over = true; return; }
  if (!extra) s.turn = 1 - player;
  fixCursor(s.turn);
}

// --------------------------------------------------------------------- API

void newGame(uint8_t mode) {
  memset(&s, 0, sizeof(s));
  s.mode = mode > TWO_PLAYER ? EASY : mode;
  for (uint8_t i = 0; i < 6; i++) { s.b.p[i] = 4; s.b.p[7 + i] = 4; }
  s.cursor[0] = 0;
  s.cursor[1] = 7;   // top player's left-most hole (from their side)
  s.lastSrc = -1;
}

uint32_t score() { return s.b.p[BOT_STORE]; }

bool status(char *buf, size_t n) {
  uint8_t a = s.b.p[BOT_STORE], t = s.b.p[TOP_STORE];
  if (s.mode == TWO_PLAYER) {
    if (s.over && a != t) snprintf(buf, n, "%s WINS %u-%u", a > t ? "BOTTOM" : "TOP", max(a, t), min(a, t));
    else snprintf(buf, n, "BOTTOM %u - TOP %u", a, t);
  } else {
    if (s.over && a != t) snprintf(buf, n, "%s %u-%u", a > t ? "YOU WIN" : "WATCH WINS", max(a, t), min(a, t));
    else snprintf(buf, n, "YOU %u - WATCH %u", a, t);
  }
  return true;
}

PlayResult play() {
  render(playEntryFull);
  for (;;) {
    if (s.over) {
      uint8_t ev = input::wait(IDLE_SLEEP_MS);
      if (!ev) return PLAY_SLEEP;
      if (input::quit()) return PLAY_QUIT;
      return PLAY_OVER;
    }

    if (!humanTurn()) {
      render(false, true);
      uint32_t t0 = millis();
      uint8_t h = cpuMove();
      uint32_t spent = millis() - t0;
      if (spent < CPU_WAIT_MS) hw::sleepMs(CPU_WAIT_MS - spent);  // a short "thinking" pause
      makeMove(h);
      render(false);
      if ((input::poll(), input::quit())) return PLAY_QUIT;
      if (!s.over && s.turn == 1) hw::sleepMs(CPU_SHOW_MS);  // extra turn: let it be seen
      continue;
    }

    uint8_t side = s.turn;
    uint8_t ev = input::wait(IDLE_SLEEP_MS);
    if (!ev) return PLAY_SLEEP;
    if (input::quit()) return PLAY_QUIT;

    if (s.mode != TWO_PLAYER && (ev & BTN_BACK)) {  // 1P: hold BACK to pause
      uint32_t t0 = millis();
      while (input::held() & BTN_BACK) {
        if (millis() - t0 >= PAUSE_HOLD_MS) return PLAY_PAUSED;
        input::wait(PAUSE_HOLD_MS - (millis() - t0));
        if (input::quit()) return PLAY_QUIT;
        input::refresh();
      }
      continue;
    }

    uint8_t nextBtn = side == 0 ? BTN_DOWN : BTN_UP;
    uint8_t sowBtn = side == 0 ? BTN_MENU : BTN_BACK;
    if (ev & nextBtn) { stepCursor(side, 1); render(false); }
    else if (side == 0 && s.mode != TWO_PLAYER && (ev & BTN_UP)) { stepCursor(0, -1); render(false); }
    else if (ev & sowBtn) {
      fixCursor(side);
      if (s.b.p[s.cursor[side]]) {
        makeMove(s.cursor[side]);
        render(false);
      }
    }
  }
}

}  // namespace mancala
