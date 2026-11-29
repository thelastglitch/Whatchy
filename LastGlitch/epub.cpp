#include "epub.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <new>

#ifdef ARDUINO
#include "miniz.h"   // ESP32 ROM tinfl
#else
// Host build (tests): system zlib, declared here so no -dev headers are needed.
extern "C" {
typedef struct z_stream_s {
  const unsigned char *next_in; unsigned avail_in; unsigned long total_in;
  unsigned char *next_out; unsigned avail_out; unsigned long total_out;
  const char *msg; void *state; void *zalloc; void *zfree; void *opaque;
  int data_type; unsigned long adler; unsigned long reserved;
} z_stream;
int inflateInit2_(z_stream *, int, const char *, int);
int inflate(z_stream *, int);
int inflateEnd(z_stream *);
}
#endif

namespace epub {

// ---------------------------------------------------------------- zip

struct Entry {
  char name[96];
  uint16_t method;
  uint32_t csize, usize, local;
};

static uint16_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

struct Zip {
  FILE *f = nullptr;
  Entry *e = nullptr;
  uint16_t n = 0;

  bool open(const char *path) {
    f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    long scan = size < 65557 ? size : 65557;
    uint8_t *tail = (uint8_t *)malloc(scan);
    if (!tail) return false;
    fseek(f, size - scan, SEEK_SET);
    if (fread(tail, 1, scan, f) != (size_t)scan) { free(tail); return false; }
    long eocd = -1;
    for (long i = scan - 22; i >= 0; i--)
      if (rd32(tail + i) == 0x06054b50) { eocd = i; break; }
    if (eocd < 0) { free(tail); return false; }
    uint16_t count = rd16(tail + eocd + 10);
    uint32_t cdOff = rd32(tail + eocd + 16);
    free(tail);
    e = (Entry *)calloc(count, sizeof(Entry));
    if (!e) return false;
    fseek(f, cdOff, SEEK_SET);
    uint8_t h[46];
    for (uint16_t i = 0; i < count; i++) {
      if (fread(h, 1, 46, f) != 46 || rd32(h) != 0x02014b50) break;
      uint16_t nl = rd16(h + 28), xl = rd16(h + 30), cl = rd16(h + 32);
      Entry &x = e[n];
      x.method = rd16(h + 10);
      x.csize = rd32(h + 20);
      x.usize = rd32(h + 24);
      x.local = rd32(h + 42);
      uint16_t keep = nl < sizeof(x.name) - 1 ? nl : sizeof(x.name) - 1;
      if (fread(x.name, 1, keep, f) != keep) break;
      x.name[keep] = 0;
      fseek(f, (nl - keep) + xl + cl, SEEK_CUR);
      n++;
    }
    return n > 0;
  }

  void close() {
    if (f) fclose(f);
    free(e);
    f = nullptr; e = nullptr; n = 0;
  }

  const Entry *find(const char *name) const {
    for (uint16_t i = 0; i < n; i++)
      if (!strcmp(e[i].name, name)) return &e[i];
    return nullptr;
  }

  // Streams an entry's uncompressed bytes to sink(data, len, ctx).
  typedef void (*Sink)(const char *, size_t, void *);
  bool read(const Entry *x, Sink sink, void *ctx) {
    uint8_t h[30];
    fseek(f, x->local, SEEK_SET);
    if (fread(h, 1, 30, f) != 30 || rd32(h) != 0x04034b50) return false;
    fseek(f, rd16(h + 26) + rd16(h + 28), SEEK_CUR);
    const size_t IN = 4096;
    uint8_t *in = (uint8_t *)malloc(IN);
    if (!in) return false;
    uint32_t left = x->csize;
    bool ok = true;
    if (x->method == 0) {
      while (left) {
        size_t k = left < IN ? left : IN;
        if (fread(in, 1, k, f) != k) { ok = false; break; }
        sink((const char *)in, k, ctx);
        left -= k;
      }
    } else if (x->method == 8) {
#ifdef ARDUINO
      const size_t DICT = TINFL_LZ_DICT_SIZE;
      uint8_t *dict = (uint8_t *)malloc(DICT);
      tinfl_decompressor *d = (tinfl_decompressor *)malloc(sizeof(tinfl_decompressor));
      if (!dict || !d) { free(dict); free(d); free(in); return false; }
      tinfl_init(d);
      size_t inAvail = 0, inPos = 0, dictOfs = 0;
      for (;;) {
        if (inAvail == 0 && left) {
          size_t k = left < IN ? left : IN;
          if (fread(in, 1, k, f) != k) { ok = false; break; }
          left -= k; inAvail = k; inPos = 0;
        }
        size_t inBytes = inAvail, outBytes = DICT - dictOfs;
        tinfl_status st = tinfl_decompress(d, in + inPos, &inBytes, dict, dict + dictOfs, &outBytes,
                                           left ? TINFL_FLAG_HAS_MORE_INPUT : 0);
        inPos += inBytes; inAvail -= inBytes;
        if (outBytes) sink((const char *)dict + dictOfs, outBytes, ctx);
        dictOfs = (dictOfs + outBytes) & (DICT - 1);
        if (st == TINFL_STATUS_DONE) break;
        if (st < 0) { ok = false; break; }
        if (st == TINFL_STATUS_NEEDS_MORE_INPUT && !left && inAvail == 0) { ok = false; break; }
      }
      free(dict); free(d);
#else
      z_stream zs;
      memset(&zs, 0, sizeof(zs));
      inflateInit2_(&zs, -15, "1.3.1", sizeof(zs));
      uint8_t out[8192];
      int st = 0;
      while (st != 1) {  // Z_STREAM_END
        if (zs.avail_in == 0 && left) {
          size_t k = left < IN ? left : IN;
          if (fread(in, 1, k, f) != k) { ok = false; break; }
          left -= k; zs.next_in = in; zs.avail_in = k;
        }
        zs.next_out = out; zs.avail_out = sizeof(out);
        st = inflate(&zs, 0);
        size_t got = sizeof(out) - zs.avail_out;
        if (got) sink((const char *)out, got, ctx);
        if (st < 0 || (st != 1 && !got && !zs.avail_in && !left)) { ok = st == 1; break; }
      }
      inflateEnd(&zs);
#endif
    } else {
      ok = false;
    }
    free(in);
    return ok;
  }

  // Reads a small entry fully (NUL-terminated). Caller frees.
  char *readAll(const Entry *x, size_t maxLen = 262144) {
    if (!x || x->usize > maxLen) return nullptr;
    struct Buf { char *p; size_t n, cap; } b{(char *)malloc(x->usize + 1), 0, x->usize};
    if (!b.p) return nullptr;
    bool ok = read(x, [](const char *d, size_t k, void *c) {
      Buf *bb = (Buf *)c;
      size_t take = bb->n + k <= bb->cap ? k : bb->cap - bb->n;
      memcpy(bb->p + bb->n, d, take);
      bb->n += take;
    }, &b);
    if (!ok) { free(b.p); return nullptr; }
    b.p[b.n] = 0;
    return b.p;
  }
};

// ------------------------------------------------------------ small helpers

// Value of attr="..." inside a tag string (case-insensitive name).
static bool attr(const char *tag, const char *name, char *out, size_t outLen) {
  size_t nl = strlen(name);
  for (const char *p = tag; *p; p++) {
    if (strncasecmp(p, name, nl) == 0 && (p == tag || isspace((unsigned char)p[-1]))) {
      const char *q = p + nl;
      while (isspace((unsigned char)*q)) q++;
      if (*q != '=') continue;
      q++;
      while (isspace((unsigned char)*q)) q++;
      char quote = (*q == '"' || *q == '\'') ? *q++ : 0;
      size_t i = 0;
      while (*q && (quote ? *q != quote : !isspace((unsigned char)*q) && *q != '>') && i + 1 < outLen) out[i++] = *q++;
      out[i] = 0;
      return true;
    }
  }
  return false;
}

static void urlDecode(char *s) {
  char *w = s;
  for (char *r = s; *r; r++) {
    if (*r == '%' && isxdigit((unsigned char)r[1]) && isxdigit((unsigned char)r[2])) {
      char h[3] = {r[1], r[2], 0};
      *w++ = (char)strtol(h, nullptr, 16);
      r += 2;
    } else *w++ = *r;
  }
  *w = 0;
}

// Joins an OPF-relative href to the OPF directory, resolving "../".
static void joinPath(const char *dir, const char *href, char *out, size_t outLen) {
  char tmp[192];
  snprintf(tmp, sizeof(tmp), "%s%s", dir, href);
  urlDecode(tmp);
  char *hash = strchr(tmp, '#');
  if (hash) *hash = 0;
  // resolve ../ segments
  char parts[16][64]; int np = 0;
  for (char *tok = strtok(tmp, "/"); tok && np < 16; tok = strtok(nullptr, "/")) {
    if (!strcmp(tok, ".")) continue;
    if (!strcmp(tok, "..")) { if (np) np--; continue; }
    strncpy(parts[np], tok, 63); parts[np][63] = 0; np++;
  }
  out[0] = 0;
  for (int i = 0; i < np; i++) {
    if (i) strncat(out, "/", outLen - strlen(out) - 1);
    strncat(out, parts[i], outLen - strlen(out) - 1);
  }
}

// Unicode code point -> printable ASCII (best effort for Latin text).
static const char *fold(uint32_t c, char *one) {
  if (c >= 0x20 && c < 0x7F) { one[0] = (char)c; one[1] = 0; return one; }
  switch (c) {
    case 0x09: case 0x0A: case 0x0D: case 0xA0: case 0x2002: case 0x2003: case 0x2009: case 0x200A:
    case 0x202F: return " ";
    case 0x2018: case 0x2019: case 0x201A: case 0x2032: case 0xB4: return "'";
    case 0x201C: case 0x201D: case 0x201E: case 0x2033: case 0xAB: case 0xBB: return "\"";
    case 0x2013: case 0x2010: case 0x2011: case 0x2212: return "-";
    case 0x2014: case 0x2015: return "--";
    case 0x2026: return "...";
    case 0x2022: case 0xB7: return "*";
    case 0xA9: return "(c)";
    case 0xAE: return "(R)";
    case 0x2122: return "TM";
    case 0xA7: return "S.";
    case 0xB0: return " deg";
    case 0xD7: return "x";
    case 0xBD: return "1/2";
    case 0xBC: return "1/4";
    case 0xBE: return "3/4";
    case 0xDF: return "ss";
    case 0xC6: return "AE";
    case 0xE6: return "ae";
    case 0x152: return "OE";
    case 0x153: return "oe";
    case 0xFEFF: case 0x200B: case 0xAD: return "";  // BOM, zero-width space, soft hyphen
  }
  // Latin-1 / Latin Extended-A letters without their accents
  static const char L1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
  if (c >= 0xC0 && c <= 0xFF) { one[0] = L1[c - 0xC0]; one[1] = 0; return one; }
  if (c >= 0x100 && c <= 0x17F) {
    static const char LA[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiJjJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    one[0] = LA[c - 0x100]; one[1] = 0; return one;
  }
  return "?";
}

// ---------------------------------------------------------- HTML -> text

struct Converter {
  FILE *out = nullptr;
  // classes that indent their first line (a new paragraph in PDF-style books)
  char indentCls[48][24];
  uint8_t nIndent = 0;

  // tag / text parsing state
  enum { TEXT, TAG, ENTITY, COMMENT } st = TEXT;
  char tag[320]; size_t tagLen = 0;
  char ent[12]; size_t entLen = 0;
  uint8_t skipDepth = 0;        // inside <head>, <style>, <script>
  uint32_t utfCp = 0; uint8_t utfLeft = 0;
  char commentTail[3] = {0, 0, 0};

  // current paragraph
  char para[4096]; size_t paraLen = 0;
  bool paraHeading = false, paraIndent = false, paraCentered = false;
  bool inBlock = false;         // between a block's open and close tag
  uint8_t headingDepth = 0;

  // previous emitted paragraph (held back so PDF-style lines can be joined)
  char prev[8192]; size_t prevLen = 0;
  bool prevHeading = false, prevHeld = false;
  size_t prevLastLine = 0;      // length of the last joined source line
  bool prevEndSpace = false;    // the last source line ended with whitespace

  bool chapterPending = false;
  bool anyText = false;

  void addIndentClasses(const char *css) {
    // ".name { ... text-indent: X ... }" with X not zero
    for (const char *p = css; (p = strstr(p, "text-indent")) != nullptr; p++) {
      const char *v = strchr(p, ':');
      if (!v) break;
      v++;
      while (isspace((unsigned char)*v)) v++;
      if (*v == '0' && !isdigit((unsigned char)v[1]) && v[1] != '.') continue;  // 0 / 0em
      if (*v == '-') continue;                                                 // hanging indent
      // walk back to the selector
      const char *brace = p;
      while (brace > css && *brace != '{') brace--;
      const char *sel = brace;
      while (sel > css && sel[-1] != '}') sel--;
      for (const char *q = sel; q < brace; q++) {
        if (*q != '.') continue;
        char name[24]; size_t i = 0;
        q++;
        while (q < brace && (isalnum((unsigned char)*q) || *q == '-' || *q == '_') && i < sizeof(name) - 1) name[i++] = *q++;
        name[i] = 0;
        if (i && nIndent < 48) { strcpy(indentCls[nIndent++], name); }
      }
    }
  }

  bool isIndentClass(const char *cls) {
    char buf[96];
    strncpy(buf, cls, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
    for (char *t = strtok(buf, " "); t; t = strtok(nullptr, " "))
      for (uint8_t i = 0; i < nIndent; i++)
        if (!strcmp(t, indentCls[i])) return true;
    return false;
  }

  void writeLine(const char *prefix, const char *s, size_t n) {
    if (chapterPending && anyText) fputs("\x02\n", out);
    chapterPending = false;
    if (prefix) fputs(prefix, out);
    fwrite(s, 1, n, out);
    fputc('\n', out);
    anyText = true;
  }

  void flushPrev() {
    if (prevHeld && prevLen) writeLine(prevHeading ? "\x01" : nullptr, prev, prevLen);
    prevHeld = false; prevLen = 0;
  }

  // A finished source paragraph: decide whether it continues the previous one.
  void emitPara(bool endedWithSpace) {
    // trim
    size_t s = 0, e = paraLen;
    while (s < e && para[s] == ' ') s++;
    while (e > s && para[e - 1] == ' ') e--;
    size_t n = e - s;
    if (n == 0) { flushPrev(); return; }  // an empty <p> separates paragraphs

    bool join = prevHeld && !prevHeading && !paraHeading && !paraIndent && !paraCentered &&
                prevLastLine <= 110 && n <= 140 &&
                (prevEndSpace || prev[prevLen - 1] == '-');
    if (join && prevLen + 1 + n < sizeof(prev)) {
      if (prev[prevLen - 1] != '-' || prevEndSpace) prev[prevLen++] = ' ';
      memcpy(prev + prevLen, para + s, n);
      prevLen += n;
    } else {
      flushPrev();
      size_t k = n < sizeof(prev) ? n : sizeof(prev);
      memcpy(prev, para + s, k);
      prevLen = k;
      prevHeading = paraHeading;
      prevHeld = true;
    }
    prevLastLine = n;
    prevEndSpace = endedWithSpace;
  }

  void endBlock() {
    bool trailingSpace = paraLen && para[paraLen - 1] == ' ';
    bool blank = true;
    for (size_t i = 0; i < paraLen && blank; i++) blank = para[i] == ' ';
    // whitespace between tags is not a paragraph; an empty block (<p> </p>) is
    if (!blank || (inBlock && paraLen) || paraHeading) emitPara(trailingSpace);
    paraLen = 0;
    paraHeading = headingDepth > 0;
    paraIndent = paraCentered = false;
  }

  void addText(const char *s) {
    for (; *s; s++) {
      char c = *s;
      if (c == ' ' && (paraLen == 0 ? false : para[paraLen - 1] == ' ')) continue;
      if (paraLen >= sizeof(para) - 1) { endBlock(); }
      para[paraLen++] = c;
    }
  }

  void addCodepoint(uint32_t c) {
    if (skipDepth) return;
    char one[2];
    addText(fold(c, one));
  }

  void handleTag() {
    tag[tagLen] = 0;
    const char *t = tag;
    bool closing = *t == '/';
    if (closing) t++;
    char name[16]; size_t i = 0;
    while (*t && !isspace((unsigned char)*t) && *t != '/' && *t != '>' && i < sizeof(name) - 1)
      name[i++] = (char)tolower((unsigned char)*t++);
    name[i] = 0;
    bool selfClose = tagLen && tag[tagLen - 1] == '/';

    if (!strcmp(name, "head") || !strcmp(name, "style") || !strcmp(name, "script")) {
      if (closing) { if (skipDepth) skipDepth--; }
      else if (!selfClose) skipDepth++;
      return;
    }
    if (skipDepth) return;

    bool heading = name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && !name[2];
    bool block = heading || !strcmp(name, "p") || !strcmp(name, "div") || !strcmp(name, "li") ||
                 !strcmp(name, "blockquote") || !strcmp(name, "tr") || !strcmp(name, "section") ||
                 !strcmp(name, "article") || !strcmp(name, "dd") || !strcmp(name, "dt") ||
                 !strcmp(name, "pre") || !strcmp(name, "hr") || !strcmp(name, "body");
    if (!strcmp(name, "br")) { endBlock(); return; }
    if (!block) {
      if (!strcmp(name, "td") || !strcmp(name, "th")) addText(" ");
      return;
    }
    endBlock();
    inBlock = !closing && !selfClose;
    if (heading) {
      if (closing) { if (headingDepth) headingDepth--; }
      else headingDepth++;
      paraHeading = headingDepth > 0;
    }
    if (!closing) {
      char cls[96];
      if (attr(tag, "class", cls, sizeof(cls))) paraIndent = isIndentClass(cls);
      char style[96];
      if (attr(tag, "style", style, sizeof(style)) && strstr(style, "text-indent") && !strstr(style, "text-indent:0") &&
          !strstr(style, "text-indent: 0"))
        paraIndent = true;
    }
  }

  void feed(const char *d, size_t n) {
    for (size_t k = 0; k < n; k++) {
      unsigned char c = (unsigned char)d[k];
      switch (st) {
        case TEXT:
          if (c == '<') { st = TAG; tagLen = 0; break; }
          if (c == '&') { st = ENTITY; entLen = 0; break; }
          if (utfLeft) {
            if ((c & 0xC0) == 0x80) { utfCp = (utfCp << 6) | (c & 0x3F); if (--utfLeft == 0) addCodepoint(utfCp); break; }
            utfLeft = 0;
          }
          if (c < 0x80) addCodepoint(c);
          else if ((c & 0xE0) == 0xC0) { utfCp = c & 0x1F; utfLeft = 1; }
          else if ((c & 0xF0) == 0xE0) { utfCp = c & 0x0F; utfLeft = 2; }
          else if ((c & 0xF8) == 0xF0) { utfCp = c & 0x07; utfLeft = 3; }
          break;
        case TAG:
          if (c == '>') { st = TEXT; handleTag(); break; }
          if (tagLen == 3 && !strncmp(tag, "!--", 3)) { st = COMMENT; commentTail[0] = commentTail[1] = 0; break; }
          if (tagLen < sizeof(tag) - 1) tag[tagLen++] = (char)c;
          break;
        case COMMENT:
          if (c == '>' && commentTail[0] == '-' && commentTail[1] == '-') { st = TEXT; break; }
          commentTail[0] = commentTail[1]; commentTail[1] = (char)c;
          break;
        case ENTITY:
          if (c == ';' || entLen >= sizeof(ent) - 1) {
            ent[entLen] = 0;
            uint32_t cp = '?';
            if (ent[0] == '#') cp = (ent[1] == 'x' || ent[1] == 'X') ? strtoul(ent + 2, nullptr, 16) : strtoul(ent + 1, nullptr, 10);
            else if (!strcmp(ent, "amp")) cp = '&';
            else if (!strcmp(ent, "lt")) cp = '<';
            else if (!strcmp(ent, "gt")) cp = '>';
            else if (!strcmp(ent, "quot")) cp = '"';
            else if (!strcmp(ent, "apos")) cp = '\'';
            else if (!strcmp(ent, "nbsp")) cp = ' ';
            else if (!strcmp(ent, "mdash")) cp = 0x2014;
            else if (!strcmp(ent, "ndash")) cp = 0x2013;
            else if (!strcmp(ent, "hellip")) cp = 0x2026;
            else if (!strcmp(ent, "lsquo") || !strcmp(ent, "rsquo")) cp = 0x2019;
            else if (!strcmp(ent, "ldquo") || !strcmp(ent, "rdquo")) cp = 0x201D;
            addCodepoint(cp);
            st = TEXT;
            if (c != ';') addCodepoint(c);
          } else ent[entLen++] = (char)c;
          break;
      }
    }
  }

  void startChapter() {
    endBlock();
    flushPrev();
    st = TEXT; skipDepth = 0; headingDepth = 0; utfLeft = 0;
    paraHeading = false;
    chapterPending = true;
  }
  void endChapter() { endBlock(); flushPrev(); }
};

// ------------------------------------------------------------ OPF reading

// Finds "<name" followed by whitespace, '/' or '>' (so "<item" never matches
// "<itemref" and "<rootfile" never matches "<rootfiles").
static const char *findTag(const char *s, const char *name) {
  size_t n = strlen(name);
  for (const char *p = s; (p = strstr(p, name)) != nullptr; p++) {
    char c = p[n];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '/' || c == '>') return p;
  }
  return nullptr;
}

struct Book {
  char opfDir[96];
  char title[96];
  // spine as entry indices into the zip
  uint16_t spine[400]; uint16_t nSpine = 0;
  uint16_t css[8]; uint8_t nCss = 0;
};

static bool readOpf(Zip &z, Book &b, bool full) {
  char *cont = z.readAll(z.find("META-INF/container.xml"), 16384);
  if (!cont) return false;
  char opfPath[128] = "";
  const char *rf = findTag(cont, "<rootfile");
  if (rf) {
    const char *end = strchr(rf, '>');
    char tagbuf[256];
    size_t l = end ? (size_t)(end - rf) : 0;
    if (l >= sizeof(tagbuf)) l = sizeof(tagbuf) - 1;
    memcpy(tagbuf, rf, l); tagbuf[l] = 0;
    attr(tagbuf, "full-path", opfPath, sizeof(opfPath));
  }
  free(cont);
  if (!opfPath[0]) return false;
  urlDecode(opfPath);
  strncpy(b.opfDir, opfPath, sizeof(b.opfDir) - 1); b.opfDir[sizeof(b.opfDir) - 1] = 0;
  char *slash = strrchr(b.opfDir, '/');
  if (slash) slash[1] = 0; else b.opfDir[0] = 0;

  char *opf = z.readAll(z.find(opfPath), 262144);
  if (!opf) return false;

  // title
  b.title[0] = 0;
  const char *t = findTag(opf, "<dc:title");
  if (t && (t = strchr(t, '>'))) {
    t++;
    Converter tc;  // decode entities/UTF-8 via the converter's folding
    char out[96]; size_t o = 0;
    for (; *t && *t != '<' && o < sizeof(out) - 4; t++) {
      unsigned char c = (unsigned char)*t;
      if (c < 0x80) { out[o++] = (char)(c == '\n' ? ' ' : c); continue; }
      uint32_t cp = 0; int extra = 0;
      if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
      else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
      else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
      for (int i = 0; i < extra && t[1]; i++) cp = (cp << 6) | (*++t & 0x3F);
      char one[2]; const char *f = fold(cp, one);
      while (*f && o < sizeof(out) - 1) out[o++] = *f++;
    }
    out[o] = 0;
    strncpy(b.title, out, sizeof(b.title) - 1);
    b.title[sizeof(b.title) - 1] = 0;
    (void)tc;
  }
  if (!full) { free(opf); return true; }

  // manifest: id -> href; remember css files
  struct Item { char id[48]; uint16_t entry; };
  Item *items = (Item *)calloc(512, sizeof(Item));
  uint16_t nItems = 0;
  if (!items) { free(opf); return false; }
  for (const char *p = opf; (p = findTag(p, "<item")) != nullptr && nItems < 512; p++) {
    const char *end = strchr(p, '>');
    if (!end) break;
    char tagbuf[400];
    size_t l = (size_t)(end - p);
    if (l >= sizeof(tagbuf)) l = sizeof(tagbuf) - 1;
    memcpy(tagbuf, p, l); tagbuf[l] = 0;
    char id[48], href[160], type[64] = "";
    if (!attr(tagbuf, "id", id, sizeof(id)) || !attr(tagbuf, "href", href, sizeof(href))) continue;
    attr(tagbuf, "media-type", type, sizeof(type));
    char full[192];
    joinPath(b.opfDir, href, full, sizeof(full));
    const Entry *e = z.find(full);
    if (!e) continue;
    strncpy(items[nItems].id, id, sizeof(items[nItems].id) - 1);
    items[nItems].entry = (uint16_t)(e - z.e);
    if (strstr(type, "css") && b.nCss < 8) b.css[b.nCss++] = items[nItems].entry;
    nItems++;
  }
  // spine
  const char *sp = findTag(opf, "<spine");
  for (const char *p = sp; p && (p = findTag(p, "<itemref")) != nullptr && b.nSpine < 400; p++) {
    const char *end = strchr(p, '>');
    if (!end) break;
    char tagbuf[256];
    size_t l = (size_t)(end - p);
    if (l >= sizeof(tagbuf)) l = sizeof(tagbuf) - 1;
    memcpy(tagbuf, p, l); tagbuf[l] = 0;
    char idref[48], linear[8] = "yes";
    if (!attr(tagbuf, "idref", idref, sizeof(idref))) continue;
    attr(tagbuf, "linear", linear, sizeof(linear));
    if (!strcmp(linear, "no")) continue;
    for (uint16_t i = 0; i < nItems; i++)
      if (!strcmp(items[i].id, idref)) { b.spine[b.nSpine++] = items[i].entry; break; }
  }
  free(items);
  free(opf);
  return b.nSpine > 0;
}

static void baseName(const char *path, char *out, size_t n) {
  const char *s = strrchr(path, '/');
  s = s ? s + 1 : path;
  strncpy(out, s, n - 1); out[n - 1] = 0;
  char *dot = strrchr(out, '.');
  if (dot) *dot = 0;
}

// Some converters store a file path as the title; prefer the file name then.
static bool looksLikePath(const char *t) {
  return !t[0] || strstr(t, "file:") || strstr(t, ":\\") || strstr(t, "%20") || strchr(t, '\\') ||
         (strchr(t, '/') && !strchr(t, ' '));
}

bool readTitle(const char *epubPath, char *title, size_t titleLen) {
  Zip z;
  Book *b = (Book *)calloc(1, sizeof(Book));
  bool ok = b && z.open(epubPath) && readOpf(z, *b, false);
  if (ok && !looksLikePath(b->title)) { strncpy(title, b->title, titleLen - 1); title[titleLen - 1] = 0; }
  else baseName(epubPath, title, titleLen);
  z.close();
  free(b);
  return ok;
}

bool convert(const char *epubPath, const char *outPath, char *title, size_t titleLen, Progress progress) {
  Zip z;
  Book *b = (Book *)calloc(1, sizeof(Book));
  Converter *c = (Converter *)calloc(1, sizeof(Converter));
  bool ok = b && c && z.open(epubPath) && readOpf(z, *b, true);
  if (ok) {
    new (c) Converter();
    for (uint8_t i = 0; i < b->nCss; i++) {
      char *css = z.readAll(&z.e[b->css[i]], 131072);
      if (css) { c->addIndentClasses(css); free(css); }
    }
    char tmpPath[160];
    snprintf(tmpPath, sizeof(tmpPath), "%s.tmp", outPath);
    c->out = fopen(tmpPath, "wb");
    ok = c->out != nullptr;
    if (ok) {
      if (looksLikePath(b->title)) baseName(epubPath, b->title, sizeof(b->title));
      fprintf(c->out, "LGB1\n%s\n", b->title);
      for (uint16_t i = 0; i < b->nSpine && ok; i++) {
        c->startChapter();
        ok = z.read(&z.e[b->spine[i]], [](const char *d, size_t n, void *ctx) {
          ((Converter *)ctx)->feed(d, n);
        }, c);
        c->endChapter();
        if (progress) progress((uint8_t)((i + 1) * 100 / b->nSpine));
      }
      fclose(c->out);
      if (ok) {
        remove(outPath);
        ok = rename(tmpPath, outPath) == 0;
      } else remove(tmpPath);
    }
    if (title) { strncpy(title, b->title, titleLen - 1); title[titleLen - 1] = 0; }
  }
  z.close();
  free(c);
  free(b);
  return ok;
}

}  // namespace epub
