#pragma once

#include <cstdint>

// The machine's fonts: what turns a description of a font into a file the
// font library opens (see font.hxx), and finds the fonts that have a
// character another doesn't.
//
// This is fontconfig on POSIX, and DirectWrite (the system's font service,
// so that there is nothing to configure or ship) on Windows.
//
namespace canvas
{
  // A font: its file, and its face in the file (for a collection, which
  // has several).
  //
  // The path is UTF-8, which on Windows is the short (8.3) form of a path
  // that isn't ASCII, where there is one, since FreeType opens a path in
  // the code page there.
  //
  struct font_file
  {
    char path[1024];
    int  index;
  };

  // Start the machine's fonts, which is idempotent and, once it has
  // succeeded, lasts for the process. Return false if it fails, in which
  // case there are no fonts to be had.
  //
  bool
  font_source_open () noexcept;

  // Return true and the font a description names (a family, say, or a
  // generic name such as sans-serif or monospace, with fontconfig's
  // pattern syntax on POSIX and the family, a size, and a weight and style
  // after a colon, bold or italic, say, on Windows), or false if there is
  // none.
  //
  // A description that names no font there is is the machine's default
  // font's, as fontconfig has it.
  //
  bool
  font_source_match (const char* description, font_file&) noexcept;

  // Write up to n fonts that have the character, best first and the
  // family's own (if it is given and has it) before others, to out, and
  // return how many there are. Color fonts (emoji) are left out.
  //
  // Note that a font can say it has a character and still map it to no
  // glyph, so the caller makes sure.
  //
  std::uint32_t
  font_source_fallbacks (const char* family,
                         std::int32_t cp,
                         font_file* out,
                         std::uint32_t n) noexcept;
}
