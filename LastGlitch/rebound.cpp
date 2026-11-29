// Rebound: a vertical paddle-ball game for one or two players.
//
// The ball travels up and down. Each button moves its paddle toward the
// button's own side, so it feels right from either end of the watch:
//   Bottom paddle: MENU (bottom-left) left, DOWN (bottom-right) right
//   Top paddle:    BACK (top-left) left,    UP (top-right) right
// 1 player: a brick wall on top bounces the ball back; any button moves the
//           paddle. 3 balls; score = number of returns.
// 2 players: first to 5 points wins.
// The ball speeds up on every paddle hit and each serve starts a bit faster.
// Hold both bottom buttons for 1 s to pause; hold both top buttons to quit.
#include "games.h"
#include "hw.h"
#include "screen.h"
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>

namespace rebound {

static const int16_t W = DISPLAY_WIDTH, H = DISPLAY_HEIGHT;
static const int16_t WALL_X0 = 3, WALL_X1 = W - 4;     // inner edges of the side walls
static const int16_t PW = 40, PH = 7;                   // paddle size
static const int16_t TOP_PY = 8;                        // top paddle y (2P)
static const int16_t BOT_PY = H - 8 - PH;               // bottom paddle y
static const int16_t BRICK_H = 12;                      // 1P top wall height
static const float BALL_R = 4.5f;

static const float BASE_SPEED = 60;      // px/s at the first serve
static const float SERVE_STEP = 4;       // each serve starts this much faster
static const float HIT_GAIN = 1.07f;     // speed-up on every paddle hit
static const float MAX_SPEED = 200;
// Paddle control: a tap nudges; holding starts slow and speeds up.
static const float PADDLE_NUDGE = 5;       // px per new press
static const float PADDLE_SLOW = 70;       // px/s for the first part of a hold
static const float PADDLE_FAST = 170;      // px/s after holding a while
static const uint16_t RAMP_START_MS = 200, RAMP_END_MS = 500;
static const uint32_t SERVE_MS = 1000;
static const uint32_t PAUSE_HOLD_MS = 1000;
static const uint32_t IDLE_SLEEP_MS = 600000;
static const uint8_t LIVES_1P = 3;
static const uint8_t WIN_2P = 5;
static const uint8_t FULL_REFRESH_EVERY = 3;  // serves between ghost-clearing refreshes

struct State {
  bool twoPlayer;
  float bx, by, vx, vy, speed;
  float topX, botX;          // paddle centers
  uint16_t hits;             // 1P: returns (score)
  uint8_t topScore, botScore;
  uint8_t lives;
  uint8_t serves;
  bool serving;
  bool over;
};
RTC_DATA_ATTR static State s;

// ------------------------------------------------------- button sampling
// Buttons are sampled every ~10 ms, also while the e-paper refreshes, and the
// exact held time is turned into paddle movement for the next physics step.
static struct {
  uint32_t last;
  uint8_t prev;
  uint16_t holdMs[4];
  float botDisp, topDisp;
} smp;

static float holdSpeed(uint16_t ms) {
  if (ms <= RAMP_START_MS) return PADDLE_SLOW;
  if (ms >= RAMP_END_MS) return PADDLE_FAST;
  return PADDLE_SLOW + (PADDLE_FAST - PADDLE_SLOW) * (ms - RAMP_START_MS) / (RAMP_END_MS - RAMP_START_MS);
}

static void sampleButtons() {
  uint32_t now = millis();
  uint32_t dt = now - smp.last;
  smp.last = now;
  uint8_t cur = input::poll();
  // button -> (paddle, direction); top buttons drive the bottom paddle in 1P
  static const uint8_t BTN[4] = {BTN_MENU, BTN_DOWN, BTN_BACK, BTN_UP};
  static const int8_t DIR[4] = {-1, 1, -1, 1};
  for (uint8_t i = 0; i < 4; i++) {
    bool top = i >= 2 && s.twoPlayer;
    float &disp = top ? smp.topDisp : smp.botDisp;
    bool was = smp.prev & BTN[i], is = cur & BTN[i];
    if (was) {
      smp.holdMs[i] += dt;
      disp += DIR[i] * holdSpeed(smp.holdMs[i]) * dt / 1000.0f;
    }
    if (is && !was) { disp += DIR[i] * PADDLE_NUDGE; smp.holdMs[i] = 0; }
    if (!is) smp.holdMs[i] = 0;
  }
  smp.prev = cur;
}

// Trail of previous frame positions (drawn as fading outlines)
static int16_t trailX[2], trailY[2];
static uint8_t trailN = 0;

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void serve(bool towardBottom) {
  s.bx = W / 2;
  s.by = H / 2;
  float sp = BASE_SPEED + SERVE_STEP * s.serves;
  s.speed = sp > MAX_SPEED * 0.6f ? MAX_SPEED * 0.6f : sp;
  // random serve angle: 10..35 degrees off vertical, either side
  float deg = 10 + (esp_random() % 26);
  if (esp_random() & 1) deg = -deg;
  s.vx = s.speed * tanf(deg * 0.0174533f);
  s.vy = towardBottom ? s.speed : -s.speed;
  s.serving = true;
  s.serves++;
  trailN = 0;
}

static void start(bool two) {
  memset(&s, 0, sizeof(s));
  s.twoPlayer = two;
  s.topX = s.botX = W / 2;
  s.lives = LIVES_1P;
  serve(true);
}

void newGame(uint8_t mode) { start(mode == 1); }

uint32_t score() { return s.twoPlayer ? s.botScore : s.hits; }

bool status(char *buf, size_t n) {
  if (!s.twoPlayer) return false;
  if (s.over) snprintf(buf, n, "%s WINS %u-%u", s.botScore > s.topScore ? "BOTTOM" : "TOP",
                       max(s.botScore, s.topScore), min(s.botScore, s.topScore));
  else snprintf(buf, n, "BOTTOM %u - TOP %u", s.botScore, s.topScore);
  return true;
}

// ---------------------------------------------------------------- drawing

static void drawPaddle(float cx, int16_t y) {
  int16_t x = (int16_t)(cx - PW / 2);
  display.fillRoundRect(x, y, PW, PH, 3, GxEPD_BLACK);
  display.drawFastHLine(x + 5, y + 2, PW - 10, GxEPD_WHITE);    // shine
  display.drawFastVLine(x + 8, y + 1, PH - 2, GxEPD_WHITE);     // grip marks
  display.drawFastVLine(x + PW - 9, y + 1, PH - 2, GxEPD_WHITE);
}

static void drawBall(int16_t x, int16_t y) {
  display.fillCircle(x, y, 5, GxEPD_BLACK);
  display.fillRect(x - 2, y - 2, 2, 2, GxEPD_WHITE);  // highlight
}

static void drawBrickWall() {
  display.fillRect(0, 0, W, BRICK_H, GxEPD_BLACK);
  display.drawFastHLine(0, 5, W, GxEPD_WHITE);
  for (int16_t x = 0; x < W; x += 20) {
    display.drawFastVLine(x + 10, 0, 5, GxEPD_WHITE);
    display.drawFastVLine(x, 6, 5, GxEPD_WHITE);
  }
}

static void drawSideWalls() {
  for (int16_t x : {0, 2, W - 1, W - 3}) display.drawFastVLine(x, 0, H, GxEPD_BLACK);
}

static void bigNumber(uint8_t v, int16_t x, int16_t baseline) {
  char b[4];
  snprintf(b, sizeof(b), "%u", v);
  display.setFont(&FreeSansBold18pt7b);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor(x, baseline);
  display.print(b);
}

static void smallCentered(const char *t, int16_t y) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(GxEPD_BLACK);
  display.setCursor((W - (int16_t)strlen(t) * 6) / 2, y);
  display.print(t);
}

static void render(bool full, const char *banner = nullptr) {
  display.fillScreen(GxEPD_WHITE);
  drawSideWalls();

  if (s.twoPlayer) {
    for (int16_t x = 8; x < W - 8; x += 10) display.fillRect(x, H / 2 - 1, 5, 2, GxEPD_BLACK);
    bigNumber(s.botScore, 12, H / 2 + 40);   // bottom player's score, lower half
    display.setRotation(2);                  // top player's score, upside down for them
    bigNumber(s.topScore, 12, H / 2 + 40);
    display.setRotation(0);
    drawPaddle(s.topX, TOP_PY);
  } else {
    drawBrickWall();
    char b[8];
    snprintf(b, sizeof(b), "%u", s.hits);
    display.setFont(&FreeMonoBold9pt7b);
    display.setTextColor(GxEPD_BLACK);
    display.setCursor(8, BRICK_H + 16);
    display.print(b);
    for (uint8_t i = 0; i < s.lives; i++) {
      int16_t cx = W - 12 - i * 12, cy = BRICK_H + 10;
      display.fillCircle(cx, cy, 3, GxEPD_BLACK);
    }
  }
  drawPaddle(s.botX, BOT_PY);

  // Motion trail: dotted outlines where the ball was in earlier frames.
  if (!s.serving) {
    for (uint8_t i = 0; i < trailN; i++) {
      int16_t r = i == 0 ? 4 : 2;
      for (int16_t a = 0; a < 360; a += 30) {
        float rad = a * 0.0174533f;
        display.drawPixel(trailX[i] + (int16_t)(r * cosf(rad)), trailY[i] + (int16_t)(r * sinf(rad)), GxEPD_BLACK);
      }
    }
  }
  int16_t bx = (int16_t)s.bx, by = (int16_t)s.by;
  drawBall(bx, by);

  if (s.serving) {
    if (banner) {
      display.setFont(&FreeMonoBold9pt7b);
      display.setTextColor(GxEPD_BLACK);
      int16_t x1, y1; uint16_t tw, th;
      display.getTextBounds(banner, 0, 0, &x1, &y1, &tw, &th);
      int16_t ty = s.twoPlayer ? H / 2 - 14 : H / 2 - 22;
      display.fillRect((W - tw) / 2 - 6, ty - th - 2, tw + 12, th + 8, GxEPD_WHITE);
      display.setCursor((W - tw) / 2 - x1, ty);
      display.print(banner);
    }
    smallCentered("hold both bottom buttons: pause", H / 2 + (s.twoPlayer ? 14 : 22));
  }

  screen::show(full);

  // remember this frame's ball position for the next frame's trail
  trailX[1] = trailX[0]; trailY[1] = trailY[0];
  trailX[0] = bx; trailY[0] = by;
  if (trailN < 2) trailN++;
}

// ---------------------------------------------------------------- physics

enum Event : uint8_t { EV_NONE, EV_MISS_BOTTOM, EV_MISS_TOP };

static void bounceOffPaddle(float paddleX, float paddleVel, bool goingUp) {
  float off = clampf((s.bx - paddleX) / (PW / 2 + BALL_R), -1, 1);
  s.hits++;
  s.speed = s.speed * HIT_GAIN;
  if (s.speed > MAX_SPEED) s.speed = MAX_SPEED;
  s.vy = goingUp ? -s.speed : s.speed;
  s.vx = clampf(s.speed * 0.8f * off + paddleVel * 0.25f, -s.speed, s.speed);
}

// Advance the simulation by dt seconds in small steps so fast balls still
// collide properly. Paddle velocities are px/s.
static Event simulate(float dt, float topVel, float botVel) {
  const float STEP = 0.004f;
  const float minX = WALL_X0 + PW / 2, maxX = WALL_X1 - PW / 2;
  while (dt > 0) {
    float h = dt < STEP ? dt : STEP;
    dt -= h;
    s.botX = clampf(s.botX + botVel * h, minX, maxX);
    if (s.twoPlayer) s.topX = clampf(s.topX + topVel * h, minX, maxX);

    float py = s.by;
    s.bx += s.vx * h;
    s.by += s.vy * h;

    if (s.bx - BALL_R < WALL_X0) { s.bx = WALL_X0 + BALL_R; s.vx = fabsf(s.vx); }
    if (s.bx + BALL_R > WALL_X1) { s.bx = WALL_X1 - BALL_R; s.vx = -fabsf(s.vx); }

    // bottom paddle
    if (s.vy > 0 && py + BALL_R <= BOT_PY + 1 && s.by + BALL_R >= BOT_PY &&
        fabsf(s.bx - s.botX) <= PW / 2 + BALL_R) {
      s.by = BOT_PY - BALL_R;
      bounceOffPaddle(s.botX, botVel, true);
    }
    if (s.twoPlayer) {
      const float edge = TOP_PY + PH;
      if (s.vy < 0 && py - BALL_R >= edge - 1 && s.by - BALL_R <= edge &&
          fabsf(s.bx - s.topX) <= PW / 2 + BALL_R) {
        s.by = edge + BALL_R;
        bounceOffPaddle(s.topX, topVel, false);
      }
      if (s.by < -BALL_R * 2) return EV_MISS_TOP;
    } else if (s.vy < 0 && s.by - BALL_R <= BRICK_H) {
      s.by = BRICK_H + BALL_R;
      s.vy = -s.vy;
    }
    if (s.by > H + BALL_R * 2) return EV_MISS_BOTTOM;
  }
  return EV_NONE;
}

// ---------------------------------------------------------------- game loop

PlayResult play() {
  const char *banner = s.serves <= 1 ? "READY" : nullptr;
  // On entry (new game, resume from pause or sleep) hold the ball still for a
  // moment so nobody loses a point before they are ready.
  s.serving = true;
  trailN = 0;
  render(playEntryFull, banner);

  uint32_t last = millis();
  uint32_t serveEnd = last + SERVE_MS;
  uint32_t pairStart = 0, lastInput = last;
  uint8_t sinceFull = 0;
  memset(&smp, 0, sizeof(smp));
  smp.last = last;
  smp.prev = input::poll();
  displayBusySampler = sampleButtons;
  struct Cleanup { ~Cleanup() { displayBusySampler = nullptr; } } cleanup;

  for (;;) {
    uint32_t now = millis();
    float dt = (now - last) / 1000.0f;
    if (dt > 0.6f) dt = 0.6f;  // e.g. after a full refresh
    last = now;

    sampleButtons();
    uint8_t b = smp.prev;
    if (b) lastInput = now;
    if (input::quit()) return PLAY_QUIT;
    if (b == (BTN_MENU | BTN_DOWN)) {  // bottom pair held: pause (top pair = quit)
      if (!pairStart) pairStart = now;
      else if (now - pairStart >= PAUSE_HOLD_MS) return PLAY_PAUSED;
    } else {
      pairStart = 0;
    }
    if (now - lastInput > IDLE_SLEEP_MS) return PLAY_SLEEP;

    // Paddle movement measured since the last frame, spread over this step.
    float botVel = 0, topVel = 0;
    if (dt > 0.001f) {
      botVel = smp.botDisp / dt;
      topVel = smp.topDisp / dt;
    }
    smp.botDisp = smp.topDisp = 0;
    if (pairStart) botVel = topVel = 0;  // a pair held together means "pause"

    const char *msg = nullptr;
    bool full = false;
    if (s.serving) {
      // ball waits at center; paddles can still move
      float saveBx = s.bx, saveBy = s.by;
      float svx = s.vx, svy = s.vy;
      s.vx = s.vy = 0;
      simulate(dt, topVel, botVel);
      s.bx = saveBx; s.by = saveBy; s.vx = svx; s.vy = svy;
      if ((int32_t)(now - serveEnd) >= 0) s.serving = false;
    } else {
      Event e = simulate(dt, topVel, botVel);
      if (e != EV_NONE) {
        hw::buzz(30);
        if (!s.twoPlayer) {
          if (--s.lives == 0) { s.over = true; render(false); return PLAY_OVER; }
          msg = "MISS!";
          serve(true);
        } else {
          if (e == EV_MISS_BOTTOM) s.topScore++; else s.botScore++;
          if (s.topScore >= WIN_2P || s.botScore >= WIN_2P) {
            s.over = true;
            render(false);
            return PLAY_OVER;
          }
          msg = "POINT!";
          serve(e == EV_MISS_BOTTOM);  // the player who conceded receives
        }
        serveEnd = millis() + SERVE_MS;
        if (++sinceFull >= FULL_REFRESH_EVERY) { full = true; sinceFull = 0; }
      }
    }
    render(full, msg);
  }
}

}  // namespace rebound
