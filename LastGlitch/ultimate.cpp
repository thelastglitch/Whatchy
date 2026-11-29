// Ultimate Tic-Tac-Toe: nine small boards in a 3x3 big board.
//
// - Your move's position inside its small board sends your opponent to the
//   small board in that same position. If that board is already won or full,
//   they may play in any open board.
// - Three in a row on a small board wins it; three won boards in a row on the
//   big board wins the game. X always moves first.
// Modes: 1P EASY / 1P HARD (you are X, the watch plays O) and 2 PLAYERS.
//
// Controls (on your turn):
//   DOWN / UP (right side)   next / previous free cell in the current board
//   BACK (top-left)          jump to the next board you may play in
//                            (hold 1 s to pause in 1-player games)
//   MENU (bottom-left)       place your mark
//   all four together        quit to the main menu
#include "games.h"
#include "hw.h"
#include "screen.h"
#include <Fonts/FreeMonoBold9pt7b.h>

namespace ultimate {

enum Mode : uint8_t { EASY, HARD, TWO_PLAYER };
enum : uint8_t { EMPTY = 0, X = 1, O = 2, DRAWN = 3 };
static const uint32_t PAUSE_HOLD_MS = 1000;
static const uint32_t IDLE_SLEEP_MS = 600000;
static const uint32_t CPU_MIN_MS = 900;

static const uint8_t LINES[8][3] = {{0, 1, 2}, {3, 4, 5}, {6, 7, 8}, {0, 3, 6},
                                    {1, 4, 7}, {2, 5, 8}, {0, 4, 8}, {2, 4, 6}};

struct Board {
  uint8_t cell[81];   // board b, cell c -> b * 9 + c
  uint8_t won[9];     // EMPTY / X / O / DRAWN per small board
  int8_t forced;      // small board the next player must use, -1 = any
  uint8_t turn;       // X or O
};

struct State {
  Board b;
  uint8_t mode;
  uint8_t cursor;     // 0..80
  int8_t last;        // last move (cell index) or -1
  uint8_t winner;     // EMPTY while playing, X / O / DRAWN at the end
  bool over;
};
RTC_DATA_ATTR static State s;

// ------------------------------------------------------------------ rules

static uint8_t lineWinner(const uint8_t *v) {  // 9 values -> X / O / EMPTY
  for (const auto &l : LINES)
    if (v[l[0]] != EMPTY && v[l[0]] != DRAWN && v[l[0]] == v[l[1]] && v[l[1]] == v[l[2]]) return v[l[0]];
  return EMPTY;
}

static bool boardOpen(const Board &b, uint8_t k) { return b.won[k] == EMPTY; }

static uint8_t moves(const Board &b, uint8_t *out) {
  uint8_t n = 0;
  for (uint8_t k = 0; k < 9; k++) {
    if (!boardOpen(b, k) || (b.forced >= 0 && b.forced != k)) continue;
    for (uint8_t c = 0; c < 9; c++)
      if (b.cell[k * 9 + c] == EMPTY) out[n++] = k * 9 + c;
  }
  return n;
}

// Plays a move; returns the game result (EMPTY = still going).
static uint8_t applyMove(Board &b, uint8_t m) {
  uint8_t k = m / 9, c = m % 9;
  b.cell[m] = b.turn;
  if (b.won[k] == EMPTY) {
    uint8_t w = lineWinner(&b.cell[k * 9]);
    if (w) b.won[k] = w;
    else {
      bool full = true;
      for (uint8_t i = 0; i < 9 && full; i++) full = b.cell[k * 9 + i] != EMPTY;
      if (full) b.won[k] = DRAWN;
    }
  }
  b.forced = boardOpen(b, c) ? c : -1;
  b.turn = b.turn == X ? O : X;
  uint8_t g = lineWinner(b.won);
  if (g) return g;
  for (uint8_t i = 0; i < 9; i++) if (boardOpen(b, i)) return EMPTY;
  return DRAWN;
}

// ------------------------------------------------------- computer player

static uint32_t nodes;
static const uint32_t NODE_BUDGET = 120000;
static const int16_t POS_W[9] = {3, 2, 3, 2, 4, 2, 3, 2, 3};  // corners/centre matter more

// Score from `me`'s point of view.
static int32_t lineScore(const uint8_t *v, uint8_t me, int32_t two, int32_t one) {
  int32_t sc = 0;
  uint8_t op = me == X ? O : X;
  for (const auto &l : LINES) {
    uint8_t m = 0, o = 0;
    for (uint8_t i = 0; i < 3; i++) {
      uint8_t x = v[l[i]];
      if (x == me) m++;
      else if (x == op) o++;
      else if (x == DRAWN) { m = o = 9; break; }  // dead line
    }
    if (m == 9) continue;
    if (o == 0) sc += m == 2 ? two : (m == 1 ? one : 0);
    if (m == 0) sc -= o == 2 ? two : (o == 1 ? one : 0);
  }
  return sc;
}

static int32_t evaluate(const Board &b, uint8_t me) {
  uint8_t op = me == X ? O : X;
  int32_t sc = lineScore(b.won, me, 400, 60);
  for (uint8_t k = 0; k < 9; k++) {
    if (b.won[k] == me) sc += 120 * POS_W[k];
    else if (b.won[k] == op) sc -= 120 * POS_W[k];
    else if (b.won[k] == EMPTY) sc += lineScore(&b.cell[k * 9], me, 12, 2) * POS_W[k] / 2;
  }
  // being sent anywhere is good for the side to move
  if (b.forced < 0) sc += b.turn == me ? 40 : -40;
  return sc;
}

static int32_t negamax(Board &b, uint8_t depth, int32_t alpha, int32_t beta) {
  nodes++;
  uint8_t me = b.turn;
  if (depth == 0 || nodes > NODE_BUDGET) return evaluate(b, me);
  uint8_t ms[81];
  uint8_t n = moves(b, ms);
  if (!n) return 0;
  int32_t best = -1000000;
  for (uint8_t i = 0; i < n; i++) {
    Board nb = b;
    uint8_t r = applyMove(nb, ms[i]);
    int32_t v;
    if (r == me) v = 100000 + depth;           // win sooner is better
    else if (r == DRAWN) v = 0;
    else if (r) v = -100000 - depth;
    else v = -negamax(nb, depth - 1, -beta, -alpha);
    if (v > best) best = v;
    if (v > alpha) alpha = v;
    if (alpha >= beta) break;
  }
  return best;
}

static uint8_t cpuMove() {
  uint8_t ms[81];
  uint8_t n = moves(s.b, ms);
  if (s.mode == EASY && (esp_random() % 100) < 30) return ms[esp_random() % n];
  // iterative deepening within the node budget
  uint8_t bestMove = ms[esp_random() % n];
  uint8_t maxDepth = s.mode == EASY ? 2 : 6;
  for (uint8_t depth = 1; depth <= maxDepth; depth++) {
    nodes = 0;
    int32_t bestV = -2000000;
    uint8_t cand[81], nc = 0;
    for (uint8_t i = 0; i < n; i++) {
      Board nb = s.b;
      uint8_t r = applyMove(nb, ms[i]);
      int32_t v = r == s.b.turn ? 200000 : (r == DRAWN ? 0 : -negamax(nb, depth - 1, -1000000, 1000000));
      if (v > bestV) { bestV = v; nc = 0; }
      if (v == bestV) cand[nc++] = ms[i];
    }
    if (nodes > NODE_BUDGET) break;  // this depth was cut short: keep the last full one
    bestMove = cand[esp_random() % nc];
    if (bestV >= 100000) break;      // found a forced win
  }
  return bestMove;
}

// ---------------------------------------------------------------- drawing

static const int16_t BX = 11, BY = 18, BIG = 60, CELL = 18, PAD = 3;

static int16_t cellX(uint8_t m) { return BX + (m / 9 % 3) * BIG + PAD + (m % 9 % 3) * CELL; }
static int16_t cellY(uint8_t m) { return BY + (m / 9 / 3) * BIG + PAD + (m % 9 / 3) * CELL; }

static void drawMark(uint8_t who, int16_t x, int16_t y, int16_t size, uint16_t c) {
  int16_t in = size / 5, t = size >= 30 ? 3 : 1;
  if (who == X) {
    for (int16_t o = -t / 2; o <= t / 2 + (t > 1 ? 0 : 0); o++) {
      display.drawLine(x + in + o, y + in, x + size - in + o, y + size - in, c);
      display.drawLine(x + size - in + o, y + in, x + in + o, y + size - in, c);
    }
    if (t == 1) {
      display.drawLine(x + in + 1, y + in, x + size - in + 1, y + size - in, c);
      display.drawLine(x + size - in - 1, y + in, x + in - 1, y + size - in, c);
    }
  } else if (who == O) {
    int16_t r = size / 2 - in;
    for (int16_t k = 0; k < (t > 1 ? 4 : 2); k++) display.drawCircle(x + size / 2, y + size / 2, r - k, c);
  }
}

static bool allowedBoard(uint8_t k) { return boardOpen(s.b, k) && (s.b.forced < 0 || s.b.forced == k); }

static void render(bool full, const char *headline) {
  display.fillScreen(GxEPD_WHITE);
  // header
  display.fillRect(0, 0, DISPLAY_WIDTH, 15, GxEPD_BLACK);
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(GxEPD_WHITE);
  display.setCursor(4, 4);
  display.print(headline);
  if (!s.over && s.b.forced < 0) {
    display.setCursor(DISPLAY_WIDTH - 4 - 9 * 6, 4);
    display.print("ANY BOARD");
  }

  for (uint8_t k = 0; k < 9; k++) {
    int16_t x = BX + (k % 3) * BIG, y = BY + (k / 3) * BIG;
    if (s.b.won[k] == X || s.b.won[k] == O) {  // a won board: one big mark
      // keep the small marks faint underneath
      for (uint8_t c = 0; c < 9; c++) {
        uint8_t m = k * 9 + c;
        if (s.b.cell[m]) display.drawPixel(cellX(m) + CELL / 2, cellY(m) + CELL / 2, GxEPD_BLACK);
      }
      drawMark(s.b.won[k], x + 4, y + 4, BIG - 8, GxEPD_BLACK);
      continue;
    }
    // thin grid of the small board
    for (uint8_t i = 1; i < 3; i++) {
      display.drawFastVLine(x + PAD + i * CELL, y + PAD + 1, 3 * CELL - 2, GxEPD_BLACK);
      display.drawFastHLine(x + PAD + 1, y + PAD + i * CELL, 3 * CELL - 2, GxEPD_BLACK);
    }
    for (uint8_t c = 0; c < 9; c++) {
      uint8_t m = k * 9 + c;
      if (s.b.cell[m]) drawMark(s.b.cell[m], cellX(m) + 1, cellY(m) + 1, CELL - 2, GxEPD_BLACK);
    }
    if (s.b.won[k] == DRAWN)  // full, nobody won: grey it out
      for (int16_t yy = y + 2; yy < y + BIG - 2; yy += 2)
        for (int16_t xx = x + 2 + (yy & 2); xx < x + BIG - 2; xx += 4) display.drawPixel(xx, yy, GxEPD_BLACK);
    if (!s.over && allowedBoard(k) && s.b.forced >= 0) {  // where you must play
      display.drawRoundRect(x + 1, y + 1, BIG - 2, BIG - 2, 4, GxEPD_BLACK);
      display.drawRoundRect(x + 2, y + 2, BIG - 4, BIG - 4, 3, GxEPD_BLACK);
    }
  }
  // thick lines of the big board
  for (uint8_t i = 1; i < 3; i++) {
    display.fillRect(BX + i * BIG - 1, BY, 3, 3 * BIG, GxEPD_BLACK);
    display.fillRect(BX, BY + i * BIG - 1, 3 * BIG, 3, GxEPD_BLACK);
  }
  // last move: small corner ticks around that cell
  if (s.last >= 0) {
    int16_t x = cellX(s.last), y = cellY(s.last);
    display.drawFastHLine(x, y, 4, GxEPD_BLACK); display.drawFastVLine(x, y, 4, GxEPD_BLACK);
    display.drawFastHLine(x + CELL - 4, y + CELL - 1, 4, GxEPD_BLACK);
    display.drawFastVLine(x + CELL - 1, y + CELL - 4, 4, GxEPD_BLACK);
  }
  // cursor: inverted cell
  bool humanToMove = !s.over && (s.mode == TWO_PLAYER || s.b.turn == X);
  if (humanToMove && headline[0] != 'W') {
    int16_t x = cellX(s.cursor), y = cellY(s.cursor);
    display.fillRect(x + 1, y + 1, CELL - 1, CELL - 1, GxEPD_BLACK);
    drawMark(s.b.turn, x + 2, y + 2, CELL - 4, GxEPD_WHITE);  // preview your mark
  }
  screen::show(full);
}

static void headline(char *buf, size_t n, bool thinking) {
  const char *mk = s.b.turn == X ? "X" : "O";
  if (s.over) {
    if (s.winner == DRAWN) snprintf(buf, n, "DRAW");
    else if (s.mode == TWO_PLAYER) snprintf(buf, n, "%s WINS!", s.winner == X ? "X" : "O");
    else snprintf(buf, n, s.winner == X ? "YOU WIN!" : "THE WATCH WINS");
  } else if (thinking) snprintf(buf, n, "WATCH IS THINKING");
  else if (s.mode == TWO_PLAYER) snprintf(buf, n, "%s TO MOVE", mk);
  else snprintf(buf, n, "YOUR MOVE (X)");
}

// ---------------------------------------------------------------- cursor

static void cursorToFirstLegal() {
  uint8_t ms[81];
  uint8_t n = moves(s.b, ms);
  if (!n) return;
  for (uint8_t i = 0; i < n; i++) if (ms[i] == s.cursor) return;  // still fine
  // prefer the centre cell of the first allowed board
  for (uint8_t i = 0; i < n; i++) if (ms[i] % 9 == 4) { s.cursor = ms[i]; return; }
  s.cursor = ms[0];
}

static void stepCell(int8_t dir) {  // within the cursor's board
  uint8_t k = s.cursor / 9;
  for (uint8_t i = 1; i <= 9; i++) {
    uint8_t c = (s.cursor % 9 + 9 + dir * i) % 9;
    if (s.b.cell[k * 9 + c] == EMPTY) { s.cursor = k * 9 + c; return; }
  }
}

static void stepBoard() {
  uint8_t k = s.cursor / 9;
  for (uint8_t i = 1; i <= 9; i++) {
    uint8_t nk = (k + i) % 9;
    if (!allowedBoard(nk)) continue;
    for (uint8_t c : {4, 0, 1, 2, 3, 5, 6, 7, 8})
      if (s.b.cell[nk * 9 + c] == EMPTY) { s.cursor = nk * 9 + c; return; }
  }
}

// --------------------------------------------------------------------- API

void newGame(uint8_t mode) {
  memset(&s, 0, sizeof(s));
  s.mode = mode > TWO_PLAYER ? EASY : mode;
  s.b.forced = -1;
  s.b.turn = X;
  s.cursor = 4 * 9 + 4;
  s.last = -1;
}

uint32_t score() { return 0; }

bool status(char *buf, size_t n) {
  headline(buf, n, false);
  return true;  // no high score
}

static void doMove(uint8_t m) {
  s.last = m;
  uint8_t r = applyMove(s.b, m);
  if (r) { s.over = true; s.winner = r; hw::buzz(r == DRAWN ? 40 : 120); }
  else if (s.b.won[m / 9] != EMPTY) hw::buzz(30);  // a small board was decided
  cursorToFirstLegal();
}

PlayResult play() {
  char h[28];
  headline(h, sizeof(h), false);
  render(playEntryFull, h);
  for (;;) {
    if (s.over) {
      headline(h, sizeof(h), false);
      uint8_t ev = input::wait(IDLE_SLEEP_MS);
      if (!ev) return PLAY_SLEEP;
      if (input::quit()) return PLAY_QUIT;
      return PLAY_OVER;
    }
    if (s.mode != TWO_PLAYER && s.b.turn == O) {  // the watch's move
      headline(h, sizeof(h), true);
      render(false, h);
      uint32_t t0 = millis();
      setCpuFrequencyMhz(240);
      uint8_t m = cpuMove();
      setCpuFrequencyMhz(80);
      uint32_t spent = millis() - t0;
      if (spent < CPU_MIN_MS) hw::sleepMs(CPU_MIN_MS - spent);
      doMove(m);
      headline(h, sizeof(h), false);
      render(false, h);
      if ((input::poll(), input::quit())) return PLAY_QUIT;
      continue;
    }

    uint8_t ev = input::wait(IDLE_SLEEP_MS);
    if (!ev) return PLAY_SLEEP;
    if (input::quit()) return PLAY_QUIT;
    bool redraw = true;
    if (ev & BTN_DOWN) stepCell(1);
    else if (ev & BTN_UP) stepCell(-1);
    else if (ev & BTN_BACK) {
      stepBoard();
      if (s.mode != TWO_PLAYER) {  // hold BACK to pause
        headline(h, sizeof(h), false);
        render(false, h);
        redraw = false;
        input::refresh();
        uint32_t t0 = millis();
        while (input::held() & BTN_BACK) {
          if (millis() - t0 >= PAUSE_HOLD_MS) return PLAY_PAUSED;
          input::wait(PAUSE_HOLD_MS - (millis() - t0));
          input::refresh();
        }
      }
    } else if (ev & BTN_MENU) {
      uint8_t ms[81];
      uint8_t n = moves(s.b, ms);
      bool legal = false;
      for (uint8_t i = 0; i < n && !legal; i++) legal = ms[i] == s.cursor;
      if (legal) doMove(s.cursor);
    }
    if (redraw) {
      headline(h, sizeof(h), false);
      render(false, h);
    }
  }
}

}  // namespace ultimate
