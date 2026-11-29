// EPUB -> plain text converter (portable: runs on the watch and on a PC for
// testing). Uses only stdio file access and a streaming inflater.
//
// Output format (one book per file):
//   "LGB1\n" "<title>\n"
//   then paragraphs, one per line:
//     '\x01' + text   heading
//     '\x02'          chapter break (start a new page)
//     text            normal paragraph
// Text is folded to printable ASCII (the reader's fonts are ASCII only).
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace epub {
  // progress: called with 0..100 while converting (may be null)
  typedef void (*Progress)(uint8_t percent);
  // Returns true on success. title receives the book title (or file name).
  bool convert(const char *epubPath, const char *outPath, char *title, size_t titleLen,
               Progress progress = nullptr);
  // Reads just the title from an EPUB (fast: container.xml + OPF only).
  bool readTitle(const char *epubPath, char *title, size_t titleLen);
}
