// Books: an EPUB reader.
//
// - Books live on the watch's FAT partition (~5.9 MB). Copy .epub files with
//   "USB TRANSFER" in the library: the watch shows up as a USB drive.
// - The first time a book is opened it is converted to plain text and its
//   pages are laid out for the current font size; both are cached, so later
//   page turns and re-opens are instant.
// - Your place in every book is remembered (byte position, so it survives a
//   font size change).
//
// Library:  UP/DOWN choose, MENU open, BACK main menu.
// Reading:  DOWN next page, UP previous page, MENU reader menu (font size,
//           alignment: left / justify / hyphenate, view: portrait /
//           landscape, go to chapter, library), BACK library.
//           Top two held: quit.
// The page stays on screen while the watch deep-sleeps; any button wakes it
// and that same press turns the page. The clock in the footer is updated
// every minute meanwhile.
#include "games.h"
#include "hw.h"
#include "screen.h"
#include "epub.h"
#include "clock.h"
#include <FFat.h>
#include <sys/stat.h>
#include <Preferences.h>
#include <vector>
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSerif9pt7b.h>
#include <Fonts/FreeSerifBold9pt7b.h>
#include <Fonts/FreeSerif12pt7b.h>
#include <Fonts/FreeSerifBold12pt7b.h>
#include <Fonts/FreeSerif18pt7b.h>
#include <Fonts/FreeSerifBold18pt7b.h>
#include <Fonts/FreeSans9pt7b.h>        // "SANS": a free Helvetica/Arial-style face
#include <Fonts/FreeSansBold9pt7b.h>
#include <Fonts/FreeSans12pt7b.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <Fonts/FreeSans18pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>

#include "USB.h"
#include "USBMSC.h"
#include "wear_levelling.h"
#include "esp_partition.h"

namespace books {

static const char *ROOT = "/ffat";
static const char *CACHE = "/ffat/.reader";
static const uint8_t MAX_BOOKS = 24;
static const uint32_t IDLE_SLEEP_MS = 20000;   // page stays on screen; wake turns the page
static const uint32_t LIB_IDLE_MS = 600000;
static const uint8_t FULL_REFRESH_EVERY = 8;

// ------------------------------------------------------------------ fonts

struct Font { const char *name; const GFXfont *reg, *bold; };
// [typeface][size]: SERIF (FreeSerif) or SANS (FreeSans, Arial-like)
static const Font FONT_TABLE[2][4] = {
  {{"TINY", nullptr, nullptr},                      // built-in 6x8
   {"SMALL", &FreeSerif9pt7b, &FreeSerifBold9pt7b},
   {"MEDIUM", &FreeSerif12pt7b, &FreeSerifBold12pt7b},
   {"LARGE", &FreeSerif18pt7b, &FreeSerifBold18pt7b}},
  {{"TINY", nullptr, nullptr},
   {"SMALL", &FreeSans9pt7b, &FreeSansBold9pt7b},
   {"MEDIUM", &FreeSans12pt7b, &FreeSansBold12pt7b},
   {"LARGE", &FreeSans18pt7b, &FreeSansBold18pt7b}},
};
static const uint8_t NFONTS = 4;
static const char *const FACE_NAME[2] = {"SERIF", "SANS"};
#define FONTS (FONT_TABLE[s.face])

enum Align : uint8_t { ALIGN_LEFT, ALIGN_JUSTIFY, ALIGN_HYPHEN };
static const char *const ALIGN_NAME[3] = {"LEFT", "JUSTIFY", "HYPHEN"};
static const char *const VIEW_NAME[2] = {"PORTRAIT", "LANDSCAPE"};


static const int16_t TX0 = 5, TW = 190, TOP = 3, BOTTOM = 186;  // text box

static uint8_t charW(const GFXfont *f, char c) {
  if (!f) return 6;
  if ((uint8_t)c < f->first || (uint8_t)c > f->last) c = '?';
  return f->glyph[(uint8_t)c - f->first].xAdvance;
}
static int16_t textW(const GFXfont *f, const char *t) {
  int16_t w = 0;
  for (; *t; t++) w += charW(f, *t);
  return w;
}
static int16_t lineH(const GFXfont *f) { return f ? (int16_t)f->yAdvance * 85 / 100 : 10; }
static int16_t ascent(const GFXfont *f) { return f ? (int16_t)f->yAdvance * 60 / 100 : 0; }

// ------------------------------------------------------------------ state

enum Screen : uint8_t { LIBRARY, READING };

struct State {
  uint8_t screen;
  uint8_t libSel;
  char file[64];          // open book (file name in ROOT)
  uint32_t id;            // cache id of the open book
  uint8_t font;
  uint8_t face;           // 0 serif, 1 sans
  uint8_t align;          // ALIGN_LEFT / ALIGN_JUSTIFY / ALIGN_HYPHEN
  uint8_t rot;            // 0 portrait, 1 landscape
  uint32_t pos;           // byte offset of the current page
  uint8_t turns;          // page turns since the last full refresh
  bool needPos;           // load the saved position once the book is open
  bool asleep;            // deep-sleeping on a page (minute clock ticks)
};
RTC_DATA_ATTR static State s;
// The screen is square, so landscape is the same layout turned 90 degrees.
static void readerRotation(bool on) { display.setRotation(on && s.rot ? 1 : 0); }
RTC_NOINIT_ATTR static uint32_t usbReturnMagic;
static const uint32_t USB_RETURN = 0x5B00C5u;

// open-book runtime data (rebuilt after a deep-sleep wake)
static FILE *tf = nullptr;
static uint32_t dataStart = 0, dataSize = 0;
static std::vector<uint32_t> pages;
static char title[96];
static bool mounted = false;

// ------------------------------------------------------------- helpers

static bool mount() {
  if (!mounted) mounted = FFat.begin(true, ROOT, 4, "ffat");
  if (mounted) mkdir(CACHE, 0777);
  return mounted;
}

static uint32_t fnv(const char *s, uint32_t h = 2166136261u) {
  for (; *s; s++) { h ^= (uint8_t)*s; h *= 16777619u; }
  return h;
}

static bool isEpub(const char *n) {
  size_t l = strlen(n);
  return l > 5 && !strcasecmp(n + l - 5, ".epub") && n[0] != '.';
}

static void cachePath(char *out, size_t n, uint32_t id, const char *ext) {
  snprintf(out, n, "%s/%08lx%s", CACHE, (unsigned long)id, ext);
}

static void smallText(int16_t x, int16_t y, const char *t, uint16_t c = GxEPD_BLACK) {
  display.setFont(nullptr);
  display.setTextSize(1);
  display.setTextColor(c);
  display.setCursor(x, y);
  display.print(t);
}

static void progressScreen(const char *what, const char *name, uint8_t pct) {
  display.fillScreen(GxEPD_WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
  screen::centered("BOOKS", 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
  screen::centered(what, 70, &FreeMonoBold9pt7b);
  char n[34];
  snprintf(n, sizeof(n), "%.32s", name);
  smallText((DISPLAY_WIDTH - (int16_t)strlen(n) * 6) / 2, 90, n);
  display.drawRoundRect(20, 110, 160, 16, 4, GxEPD_BLACK);
  display.fillRoundRect(23, 113, 154 * pct / 100, 10, 2, GxEPD_BLACK);
  char p[8];
  snprintf(p, sizeof(p), "%u%%", pct);
  screen::centered(p, 150, &FreeMonoBold9pt7b);
  screen::show(false);
}

// --------------------------------------------------------------- library

struct Entry { char file[64]; char title[40]; };
static Entry lib[MAX_BOOKS];
static uint8_t nLib = 0;

static void scanLibrary() {
  nLib = 0;
  if (!mount()) return;
  File root = FFat.open("/");
  for (File f = root.openNextFile(); f && nLib < MAX_BOOKS; f = root.openNextFile()) {
    if (f.isDirectory() || !isEpub(f.name())) continue;
    Entry &e = lib[nLib];
    snprintf(e.file, sizeof(e.file), "%s", f.name());
    // title: from the converted cache if present, else from the EPUB
    uint32_t id = fnv(e.file, f.size());
    char cp[48];
    cachePath(cp, sizeof(cp), id, ".txt");
    FILE *c = fopen(cp, "rb");
    char t[96] = "";
    if (c) {
      char hdr[8];
      if (fgets(hdr, sizeof(hdr), c) && !strncmp(hdr, "LGB1", 4) && fgets(t, sizeof(t), c)) t[strcspn(t, "\n")] = 0;
      fclose(c);
    }
    if (!t[0]) {
      char full[96];
      snprintf(full, sizeof(full), "%s/%s", ROOT, e.file);
      epub::readTitle(full, t, sizeof(t));
    }
    for (char *q = t; *q; q++) if (*q == '_') *q = '\'';  // "Cuckoo_s" -> "Cuckoo's"
    snprintf(e.title, sizeof(e.title), "%s", t);
    nLib++;
  }
}

static void drawLibrary(bool full) {
  display.fillScreen(GxEPD_WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
  screen::centered("BOOKS", 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
  uint8_t count = nLib + 1;  // + USB TRANSFER
  const uint8_t VISIBLE = 5;
  const int16_t top = 30, rowH = 29;
  uint8_t first = s.libSel >= VISIBLE ? s.libSel - VISIBLE + 1 : 0;
  for (uint8_t r = 0; r < VISIBLE && first + r < count; r++) {
    uint8_t i = first + r;
    int16_t y = top + r * rowH;
    bool sel = i == s.libSel;
    if (sel) display.fillRoundRect(4, y, 192, rowH - 2, 4, GxEPD_BLACK);
    uint16_t fg = sel ? GxEPD_WHITE : GxEPD_BLACK;
    if (i < nLib) {  // the title in bigger type, cut to fit with "..."
      char t[48];
      snprintf(t, sizeof(t), "%s", lib[i].title);
      const int16_t maxW = 180;
      if (textW(&FreeSans12pt7b, t) > maxW) {
        size_t n = strlen(t);
        int16_t dots = 3 * charW(&FreeSans12pt7b, '.');
        while (n > 1 && textW(&FreeSans12pt7b, t) + dots > maxW) t[--n] = 0;
        strcat(t, "...");
      }
      display.setFont(&FreeSans12pt7b);
      display.setTextColor(fg);
      display.setCursor(9, y + 20);
      display.print(t);
    } else {
      display.setFont(&FreeMonoBold9pt7b);
      display.setTextColor(fg);
      display.setCursor(10, y + 18);
      display.print("USB TRANSFER");
    }
  }
  if (!nLib) smallText(14, top + rowH + 10, "No books yet: use USB TRANSFER");
  display.drawFastHLine(0, 178, DISPLAY_WIDTH, GxEPD_BLACK);
  smallText(4, 186, "MENU open   BACK main menu");
  screen::show(full);
}

// ---------------------------------------------------------- text access

static char buf[2048];
static uint32_t bufStart = 0xFFFFFFFF;
static uint16_t bufLen = 0;

static int at(uint32_t p) {  // byte at data offset p, -1 past the end
  if (p >= dataSize) return -1;
  if (p < bufStart || p >= bufStart + bufLen) {
    bufStart = p >= 512 ? p - 512 : 0;  // keep some look-behind
    fseek(tf, dataStart + bufStart, SEEK_SET);
    bufLen = fread(buf, 1, sizeof(buf), tf);
    if (p >= bufStart + bufLen) return -1;
  }
  return (uint8_t)buf[p - bufStart];
}

// ---------------------------------------------------------------- layout

// Lays out (and optionally draws) one page starting at data offset `start`.
// Returns the offset where the next page starts.
static uint32_t layoutPage(uint32_t start, bool draw) {
  const Font &F = FONTS[s.font];
  uint32_t p = start;
  int16_t y = TOP;
  bool pageEmpty = true;

  // where are we within the paragraph?
  bool paraStart = p == 0 || at(p - 1) == '\n';
  bool heading = false;
  if (!paraStart) {  // continuing a paragraph: is it a heading?
    uint32_t q = p;
    while (q > 0 && p - q < 1500 && at(q - 1) != '\n') q--;
    heading = at(q) == 1;
  }

  char line[200];
  int16_t wordX[48]; uint8_t wordStart[48];
  for (;;) {
    if (paraStart) {
      int c = at(p);
      if (c < 0) break;
      if (c == 2) {                      // chapter break
        if (!pageEmpty) break;
        p += 2;                          // "\x02\n"
        continue;
      }
      heading = c == 1;
      if (heading) p++;
      if (at(p) == '\n') { p++; continue; }  // empty line
    }
    const GFXfont *font = heading ? F.bold : F.reg;
    int16_t lh = lineH(font);
    if (y + lh > BOTTOM) break;

    // collect words for one line
    int16_t indent = (paraStart && !heading) ? (font ? charW(font, ' ') * 3 : 12) : 0;
    int16_t avail = TW - indent, used = 0, spaceW = charW(font, ' ');
    uint8_t n = 0, len = 0;
    bool paraEnd = false;
    uint32_t q = p;
    while (at(q) == ' ') q++;
    for (;;) {
      int c = at(q);
      if (c < 0 || c == '\n') { paraEnd = true; if (c == '\n') q++; break; }
      // measure the next word
      uint32_t w0 = q; int16_t ww = 0; uint8_t wl = 0;
      while (true) {
        int d = at(q);
        if (d < 0 || d == ' ' || d == '\n') break;
        ww += charW(font, (char)d);
        q++; wl++;
        if (wl >= 60) break;
      }
      int16_t need = (n ? spaceW : 0) + ww;
      if (n && used + need > avail) {                              // wrap
        q = w0;
        // hyphenate: put as much of the word as fits, plus '-', on this line
        if (s.align == ALIGN_HYPHEN && !heading && wl >= 5 && n < 48) {
          int16_t room = avail - used - spaceW - charW(font, '-');
          uint8_t k = 0; int16_t pw = 0;
          while (k < wl - 2 && pw + charW(font, (char)at(w0 + k)) <= room) { pw += charW(font, (char)at(w0 + k)); k++; }
          if (k >= 2 && isalpha(at(w0 + k - 1)) && isalpha(at(w0 + k)) && len + k + 2 < sizeof(line)) {
            wordStart[n] = len; wordX[n] = used + spaceW;
            for (uint8_t j = 0; j < k; j++) line[len++] = (char)at(w0 + j);
            line[len++] = '-';
            line[len++] = 0;
            used += spaceW + pw + charW(font, '-');
            n++;
            q = w0 + k;  // the rest of the word starts the next line
          }
        }
        break;
      }
      if (!n && ww > avail) {                                       // giant word: cut it
        q = w0; ww = 0; wl = 0;
        while (at(q) >= 0 && at(q) != ' ' && at(q) != '\n' && ww + charW(font, (char)at(q)) <= avail) {
          ww += charW(font, (char)at(q)); q++; wl++;
        }
        need = ww;
      }
      if (n >= 48 || len + wl + 1 >= sizeof(line)) { q = w0; break; }
      wordStart[n] = len; wordX[n] = used + (n ? spaceW : 0);
      for (uint8_t k = 0; k < wl; k++) line[len++] = (char)at(w0 + k);
      line[len++] = 0;
      used += need;
      n++;
      while (at(q) == ' ') q++;
    }

    if (draw && n) {
      display.setFont(font);
      display.setTextSize(1);
      display.setTextColor(GxEPD_BLACK);
      int16_t base = y + (font ? ascent(font) : 0);
      int16_t x0 = TX0 + indent;
      if (heading) x0 = TX0 + (TW - used) / 2;
      // fill full lines with space (not the last line of a paragraph, not
      // headings) unless the reader chose left alignment
      float extra = (s.align != ALIGN_LEFT && !paraEnd && !heading && n > 1) ? (float)(avail - used) / (n - 1) : 0;
      for (uint8_t k = 0; k < n; k++) {
        display.setCursor(x0 + wordX[k] + (int16_t)(extra * k), base);
        display.print(line + wordStart[k]);
      }
    }
    p = q;
    y += lh;
    pageEmpty = false;
    paraStart = paraEnd;
    if (paraEnd && heading) y += lh / 3;     // a little air after headings
    if (at(p) < 0) break;
  }
  return p > start ? p : start + 1;
}

static void drawFooter(uint32_t page) {
  display.drawFastHLine(TX0, 187, TW, GxEPD_BLACK);
  char b[24];
  if (wclock::isSet()) {  // the time, in the middle, in bold type
    struct tm t;
    wclock::now(t);
    if (wclock::use24h()) snprintf(b, sizeof(b), "%02d:%02d", t.tm_hour, t.tm_min);
    else snprintf(b, sizeof(b), "%d:%02d%s", t.tm_hour % 12 ? t.tm_hour % 12 : 12, t.tm_min,
                  t.tm_hour < 12 ? "am" : "pm");
    display.setFont(&FreeMonoBold9pt7b);
    display.setTextColor(GxEPD_BLACK);
    display.setCursor(TX0 + (TW - (int16_t)strlen(b) * 11) / 2, 199);
    display.print(b);
  }
  snprintf(b, sizeof(b), "%lu%%", (unsigned long)((uint64_t)s.pos * 100 / (dataSize ? dataSize : 1)));
  smallText(TX0, 192, b);
  snprintf(b, sizeof(b), "%lu/%u", (unsigned long)page + 1, (unsigned)pages.size());
  smallText(TX0 + TW - (int16_t)strlen(b) * 6, 192, b);
}

static uint32_t pageOf(uint32_t pos) {
  uint32_t lo = 0, hi = pages.size();
  while (hi - lo > 1) { uint32_t m = (lo + hi) / 2; if (pages[m] <= pos) lo = m; else hi = m; }
  return lo;
}

static void showPage(bool full) {
  readerRotation(true);
  display.fillScreen(GxEPD_WHITE);
  layoutPage(s.pos, true);
  drawFooter(pageOf(s.pos));
  readerRotation(false);
  screen::show(full);
}

// ------------------------------------------------------------ open book

static void savePos() {
  Preferences p;
  p.begin("reader", false);
  char k[12];
  snprintf(k, sizeof(k), "o%08lx", (unsigned long)s.id);
  p.putUInt(k, s.pos);
  p.putUChar("font", s.font);
  p.putUChar("face", s.face);
  p.putUChar("align", s.align);
  p.putUChar("rot", s.rot);
  p.end();
}

static void closeBook() {
  if (tf) fclose(tf);
  tf = nullptr;
  pages.clear();
  pages.shrink_to_fit();
  bufStart = 0xFFFFFFFF;
}

static void convProgress(uint8_t pct) {
  static uint8_t last = 255;
  if (pct / 20 != last / 20 || pct == 100) { last = pct; progressScreen("Converting", title, pct); }
}

// Builds or loads the page index for the current font.
static bool loadPages() {
  pages.clear();
  char ip[48];
  char ext[12];
  snprintf(ext, sizeof(ext), "_%u%s%s.idx", s.font, s.align == ALIGN_HYPHEN ? "h" : "", s.face ? "s" : "");
  cachePath(ip, sizeof(ip), s.id, ext);
  FILE *f = fopen(ip, "rb");
  if (f) {
    fseek(f, 0, SEEK_END);
    long n = ftell(f) / 4;
    fseek(f, 0, SEEK_SET);
    pages.resize(n);
    bool ok = n > 0 && fread(pages.data(), 4, n, f) == (size_t)n;
    fclose(f);
    if (ok) return true;
    pages.clear();
  }
  setCpuFrequencyMhz(240);
  uint8_t shown = 255;
  for (uint32_t p = 0; p < dataSize;) {
    pages.push_back(p);
    p = layoutPage(p, false);
    uint8_t pct = (uint64_t)p * 100 / dataSize;
    if (pct / 25 != shown / 25) { shown = pct; progressScreen("Laying out pages", title, pct); }
  }
  setCpuFrequencyMhz(80);
  f = fopen(ip, "wb");
  if (f) { fwrite(pages.data(), 4, pages.size(), f); fclose(f); }
  return !pages.empty();
}

static bool openBook(const char *file, bool showProgress) {
  closeBook();
  if (!mount()) return false;
  char full[96];
  snprintf(full, sizeof(full), "%s/%s", ROOT, file);
  struct stat st;
  if (stat(full, &st) != 0) return false;
  snprintf(s.file, sizeof(s.file), "%s", file);
  s.id = fnv(file, st.st_size);
  char tp[48];
  cachePath(tp, sizeof(tp), s.id, ".txt");
  tf = fopen(tp, "rb");
  if (!tf) {
    snprintf(title, sizeof(title), "%s", file);
    if (showProgress) progressScreen("Converting", title, 0);
    setCpuFrequencyMhz(240);
    bool ok = epub::convert(full, tp, title, sizeof(title), showProgress ? convProgress : nullptr);
    setCpuFrequencyMhz(80);
    if (!ok) return false;
    tf = fopen(tp, "rb");
    if (!tf) return false;
  }
  // header: "LGB1\n<title>\n"
  char hdr[8];
  if (!fgets(hdr, sizeof(hdr), tf) || strncmp(hdr, "LGB1", 4)) { closeBook(); return false; }
  if (!fgets(title, sizeof(title), tf)) title[0] = 0;
  title[strcspn(title, "\n")] = 0;
  dataStart = ftell(tf);
  fseek(tf, 0, SEEK_END);
  dataSize = ftell(tf) - dataStart;
  bufStart = 0xFFFFFFFF;
  return loadPages();
}

// ----------------------------------------------------------- USB transfer

static wl_handle_t wlh = WL_INVALID_HANDLE;
static uint32_t secSize = 4096;
static uint8_t *blk = nullptr;
static volatile bool ejected = false;
static USBMSC msc;

static int32_t mscRead(uint32_t lba, uint32_t offset, void *buffer, uint32_t size) {
  return wl_read(wlh, (size_t)lba * secSize + offset, buffer, size) == ESP_OK ? (int32_t)size : -1;
}

static int32_t mscWrite(uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t size) {
  size_t addr = (size_t)lba * secSize;
  if (offset == 0 && size == secSize) {
    if (wl_erase_range(wlh, addr, secSize) != ESP_OK) return -1;
    return wl_write(wlh, addr, buffer, size) == ESP_OK ? (int32_t)size : -1;
  }
  // partial sector: read-modify-write
  if (wl_read(wlh, addr, blk, secSize) != ESP_OK) return -1;
  memcpy(blk + offset, buffer, size);
  if (wl_erase_range(wlh, addr, secSize) != ESP_OK) return -1;
  return wl_write(wlh, addr, blk, secSize) == ESP_OK ? (int32_t)size : -1;
}

static bool mscStartStop(uint8_t, bool start, bool loadEject) {
  if (loadEject && !start) ejected = true;
  return true;
}

static void usbScreen(bool done) {
  display.fillScreen(GxEPD_WHITE);
  display.fillRect(0, 0, DISPLAY_WIDTH, 26, GxEPD_BLACK);
  screen::centered("USB TRANSFER", 18, &FreeMonoBold9pt7b, GxEPD_WHITE);
  if (!done) {
    screen::centered("Connected as", 60, &FreeMonoBold9pt7b);
    screen::centered("a USB drive", 80, &FreeMonoBold9pt7b);
    smallText(14, 104, "Copy .epub files onto it,");
    smallText(14, 116, "then eject the drive and");
    smallText(14, 128, "press BACK.");
  } else {
    screen::centered("Drive ejected", 70, &FreeMonoBold9pt7b);
    smallText(14, 100, "Press BACK to return");
    smallText(14, 112, "to your books.");
  }
  display.drawFastHLine(0, 178, DISPLAY_WIDTH, GxEPD_BLACK);
  smallText(4, 186, "BACK: finish (watch restarts)");
  screen::show(false);
}

// Exposes the FAT partition over USB until BACK, then restarts the watch
// (the USB stack cannot be cleanly shut down) and reopens the library.
static void usbTransfer() {
  closeBook();
  if (mounted) { FFat.end(); mounted = false; }
  const esp_partition_t *part =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "ffat");
  if (!part || wl_mount(part, &wlh) != ESP_OK) return;
  secSize = wl_sector_size(wlh);
  blk = (uint8_t *)malloc(secSize);
  msc.vendorID("LastGlch");
  msc.productID("Books");
  msc.productRevision("1.0");
  msc.onRead(mscRead);
  msc.onWrite(mscWrite);
  msc.onStartStop(mscStartStop);
  msc.mediaPresent(true);
  msc.begin(wl_size(wlh) / secSize, secSize);
  USB.begin();
  usbScreen(false);
  bool shownDone = false;
  for (;;) {  // stay awake: light sleep would drop the USB connection
    delay(30);
    uint8_t b = input::poll();
    if (b & BTN_BACK) break;
    if (ejected && !shownDone) { shownDone = true; usbScreen(true); }
  }
  msc.mediaPresent(false);
  delay(300);
  usbReturnMagic = USB_RETURN;
  wclock::saveForRestart();   // keep the time across the restart
  esp_restart();
}

// ------------------------------------------------------------- reader menu

// ---------------------------------------------------------------- chapters

struct Chapter { uint32_t pos; char title[34]; };
static std::vector<Chapter> chapters;

// Chapters start after each '\x02' marker; the title is the next line.
static void buildChapters() {
  chapters.clear();
  bool want = true;          // the next non-empty line starts a chapter
  uint32_t lineStart = 0;
  for (uint32_t p = 0; p <= dataSize; p++) {
    int c = p < dataSize ? at(p) : '\n';
    if (c != '\n') continue;
    uint32_t len = p - lineStart;
    if (len == 1 && at(lineStart) == 2) want = true;
    else if (want && len) {
      Chapter ch;
      ch.pos = lineStart;
      uint32_t q = lineStart + (at(lineStart) == 1 ? 1 : 0);
      uint8_t k = 0;
      while (q < p && k < sizeof(ch.title) - 1) ch.title[k++] = (char)at(q++);
      ch.title[k] = 0;
      chapters.push_back(ch);
      want = false;
    }
    lineStart = p + 1;
  }
}


// Chapter list; returns true if the reader jumped to a chapter.
static bool chapterMenu() {
  setCpuFrequencyMhz(240);
  buildChapters();
  setCpuFrequencyMhz(80);
  if (chapters.empty()) return false;
  // start on the chapter containing the current page
  uint16_t sel = 0;
  for (uint16_t i = 0; i < chapters.size(); i++) if (chapters[i].pos <= s.pos) sel = i;
  const uint8_t ROWS = 7;
  const int16_t top = 30, rowH = 22;
  for (;;) {
    readerRotation(true);
    display.fillScreen(GxEPD_WHITE);
    display.fillRect(0, 0, DISPLAY_WIDTH, 24, GxEPD_BLACK);
    screen::centered("CHAPTERS", 17, &FreeMonoBold9pt7b, GxEPD_WHITE);
    uint16_t first = sel >= ROWS ? sel - ROWS + 1 : 0;
    for (uint8_t r = 0; r < ROWS && first + r < chapters.size(); r++) {
      uint16_t i = first + r;
      int16_t y = top + r * rowH;
      bool hl = i == sel;
      if (hl) display.fillRoundRect(3, y, 194, rowH - 2, 4, GxEPD_BLACK);
      char t[40];
      snprintf(t, sizeof(t), "%u. %s", i + 1, chapters[i].title);
      while (strlen(t) > 4 && textW(&FreeSerif9pt7b, t) > 184) t[strlen(t) - 1] = 0;
      display.setFont(&FreeSerif9pt7b);
      display.setTextColor(hl ? GxEPD_WHITE : GxEPD_BLACK);
      display.setCursor(8, y + 15);
      display.print(t);
    }
    smallText(4, 190, "MENU go to   BACK cancel");
    readerRotation(false);
    screen::show(false);
    uint8_t ev = input::wait(LIB_IDLE_MS);
    if (!ev || (ev & BTN_BACK)) { chapters.clear(); return false; }
    if (ev & BTN_UP) sel = (sel + chapters.size() - 1) % chapters.size();
    if (ev & BTN_DOWN) sel = (sel + 1) % chapters.size();
    if (ev & BTN_MENU) {
      s.pos = pages[pageOf(chapters[sel].pos)];
      chapters.clear();
      return true;
    }
  }
}

// ------------------------------------------------------------- reader menu

// Full-screen menu in big type. Returns: 0 back to the book, 1 library, 3 quit.
static uint8_t readerMenu() {
  const uint8_t N = 7;
  uint8_t sel = 0;
  for (;;) {
    readerRotation(true);
    display.fillScreen(GxEPD_WHITE);
    display.fillRect(0, 0, DISPLAY_WIDTH, 24, GxEPD_BLACK);
    screen::centered("READER MENU", 17, &FreeMonoBold9pt7b, GxEPD_WHITE);
    for (uint8_t i = 0; i < N; i++) {
      int16_t y = 27 + i * 24;
      bool hl = i == sel;
      if (hl) display.fillRoundRect(4, y, 192, 22, 5, GxEPD_BLACK);
      else display.drawRoundRect(4, y, 192, 22, 5, GxEPD_BLACK);
      char t[24];
      switch (i) {
        case 0: snprintf(t, sizeof(t), "FONT: %s", FONTS[s.font].name); break;
        case 1: snprintf(t, sizeof(t), "TYPE: %s", FACE_NAME[s.face]); break;
        case 2: snprintf(t, sizeof(t), "ALIGN: %s", ALIGN_NAME[s.align]); break;
        case 3: snprintf(t, sizeof(t), "VIEW: %s", VIEW_NAME[s.rot]); break;
        case 4: snprintf(t, sizeof(t), "GO TO CHAPTER"); break;
        case 5: snprintf(t, sizeof(t), "LIBRARY"); break;
        default: snprintf(t, sizeof(t), "BACK TO BOOK"); break;
      }
      display.setFont(&FreeMonoBold9pt7b);
      display.setTextColor(hl ? GxEPD_WHITE : GxEPD_BLACK);
      display.setCursor(12, y + 16);
      display.print(t);
    }
    readerRotation(false);
    screen::show(false);
    uint8_t ev = input::wait(LIB_IDLE_MS);
    if (!ev || (ev & BTN_BACK)) return 0;
    if (input::quit()) return 3;
    if (ev & BTN_UP) sel = (sel + N - 1) % N;
    if (ev & BTN_DOWN) sel = (sel + 1) % N;
    if (ev & BTN_MENU) {
      switch (sel) {
        case 0:  // next font size: re-layout, stay on the same text
          s.font = (s.font + 1) % NFONTS;
          loadPages();
          s.pos = pages[pageOf(s.pos)];
          savePos();
          break;
        case 1:  // typeface: SERIF <-> SANS (Arial-like); re-layout
          s.face ^= 1;
          loadPages();
          s.pos = pages[pageOf(s.pos)];
          savePos();
          break;
        case 2: {  // alignment; hyphenation changes the layout
          bool wasHyphen = s.align == ALIGN_HYPHEN;
          s.align = (s.align + 1) % 3;
          if (wasHyphen != (s.align == ALIGN_HYPHEN)) { loadPages(); s.pos = pages[pageOf(s.pos)]; }
          savePos();
          break;
        }
        case 3:
          s.rot ^= 1;
          savePos();
          break;
        case 4:
          if (chapterMenu()) return 0;
          break;
        case 5: return 1;
        default: return 0;
      }
    }
  }
}

// --------------------------------------------------------------------- API

// mode 0: open the library; mode 1: continue the last book read (falls
// back to the library if there is none).
void newGame(uint8_t mode) {
  s.screen = LIBRARY;
  s.libSel = 0;
  s.turns = 0;
  s.needPos = false;
  closeBook();
  Preferences p;
  p.begin("reader", true);
  s.font = p.getUChar("font", 1);
  s.face = p.getUChar("face", 0) ? 1 : 0;
  s.align = p.getUChar("align", ALIGN_JUSTIFY);
  s.rot = p.getUChar("rot", 0);
  String last = p.getString("last", "");
  p.end();
  if (mode == 1 && last.length()) {
    snprintf(s.file, sizeof(s.file), "%s", last.c_str());
    s.screen = READING;
    s.needPos = true;
  }
  if (s.font >= NFONTS) s.font = 1;
  if (s.align > ALIGN_HYPHEN) s.align = ALIGN_JUSTIFY;
  if (s.rot > 1) s.rot = 0;
}

uint32_t score() { return 0; }

bool status(char *buf, size_t n) {
  if (s.screen == READING) snprintf(buf, n, "%.28s", title);
  else snprintf(buf, n, "LIBRARY");
  return true;
}

bool consumeUsbReturn() {
  bool r = esp_reset_reason() == ESP_RST_SW && usbReturnMagic == USB_RETURN;
  usbReturnMagic = 0;
  return r;
}

static uint32_t loadPos(uint32_t id) {
  Preferences p;
  p.begin("reader", true);
  char k[12];
  snprintf(k, sizeof(k), "o%08lx", (unsigned long)id);
  uint32_t v = p.getUInt(k, 0);
  p.end();
  return v;
}

bool sleepingOnPage() { return s.asleep && s.screen == READING; }

PlayResult play() {
  bool full = playEntryFull;
  uint8_t wake = playWakeButtons;   // the button that woke the watch acts too
  playWakeButtons = 0;
  bool tick = playTimerWake;        // minute tick: redraw the page (new time), sleep again
  playTimerWake = false;
  s.asleep = false;

  if (!mount()) {
    display.fillScreen(GxEPD_WHITE);
    screen::centered("STORAGE ERROR", 100, &FreeMonoBold9pt7b);
    screen::show(full);
    input::wait(LIB_IDLE_MS);
    return PLAY_EXIT;
  }

  for (;;) {
    if (s.screen == LIBRARY) {
      scanLibrary();
      if (s.libSel > nLib) s.libSel = nLib;
      drawLibrary(full);
      full = false;
      uint8_t ev = wake ? wake : input::wait(LIB_IDLE_MS);
      wake = 0;
      if (!ev) return PLAY_SLEEP;
      if (input::quit()) return PLAY_QUIT;
      if (ev & BTN_BACK) return PLAY_EXIT;
      if (ev & BTN_UP) s.libSel = (s.libSel + nLib) % (nLib + 1);
      if (ev & BTN_DOWN) s.libSel = (s.libSel + 1) % (nLib + 1);
      if (ev & BTN_MENU) {
        if (s.libSel == nLib) { usbTransfer(); continue; }
        if (!openBook(lib[s.libSel].file, true)) {
          display.fillScreen(GxEPD_WHITE);
          screen::centered("CANNOT OPEN", 90, &FreeMonoBold9pt7b);
          smallText(30, 110, "Is it a valid .epub?");
          screen::show(false);
          input::wait(5000);
          continue;
        }
        s.pos = loadPos(s.id);
        {  // remember it as the last book (for the watch face shortcut)
          Preferences p;
          p.begin("reader", false);
          p.putString("last", s.file);
          p.end();
        }
        if (s.pos >= dataSize) s.pos = 0;
        s.pos = pages[pageOf(s.pos)];
        s.screen = READING;
        s.turns = 0;
        showPage(true);
      }
      continue;
    }

    // ---- reading ----
    if (!tf) {  // after a deep-sleep wake: reopen the cached book
      if (!openBook(s.file, true)) { s.screen = LIBRARY; s.needPos = false; continue; }
      if (s.needPos) {  // opened from the watch face: go to the saved page
        s.needPos = false;
        s.pos = loadPos(s.id);
        if (s.pos >= dataSize) s.pos = 0;
        s.pos = pages[pageOf(s.pos)];
        s.turns = 0;
      }
      if (!wake) showPage(full);
      full = false;
    }
    if (tick) { s.asleep = true; return PLAY_SLEEP_TICK; }
    uint8_t ev = wake ? wake : input::wait(IDLE_SLEEP_MS);
    wake = 0;
    if (!ev) { savePos(); s.asleep = true; return PLAY_SLEEP_TICK; }
    if (input::quit()) { savePos(); closeBook(); return PLAY_QUIT; }
    uint32_t pg = pageOf(s.pos);
    bool turned = false;
    if ((ev & BTN_DOWN) && pg + 1 < pages.size()) { s.pos = pages[pg + 1]; turned = true; }
    if ((ev & BTN_UP) && pg > 0) { s.pos = pages[pg - 1]; turned = true; }
    if (ev & BTN_BACK) { savePos(); closeBook(); s.screen = LIBRARY; continue; }
    if (ev & BTN_MENU) {
      uint8_t r = readerMenu();
      savePos();
      if (r == 3) { closeBook(); return PLAY_QUIT; }
      s.turns = 0;
      if (r == 1) { closeBook(); s.screen = LIBRARY; continue; }
      showPage(true);
      s.turns = 0;
      continue;
    }
    if (turned) {
      bool fullNow = ++s.turns >= FULL_REFRESH_EVERY;
      if (fullNow) s.turns = 0;
      showPage(fullNow);
      if ((pg & 7) == 0) savePos();  // save now and then while reading
    }
  }
}

}  // namespace books
