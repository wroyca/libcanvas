#pragma once

#include <libcanvas/types.hxx>
#include <libcanvas/font-library.hxx>

namespace canvas
{
  // Shaping (see font_shape() for the interface).
  //
  // A string is shaped in runs of the characters one face draws (see
  // font-fallback.hxx), each run by HarfBuzz with the whole string as its
  // context, and its glyphs set on the baseline of the face asked for.
  // Most strings are ASCII, which the face asked for has, and are one run
  // without looking for anything to fall back on.
  //
  // What shaping a string in a face gave is kept (see font_runs), so that
  // a string described again, as an interface's are every frame, costs a
  // hash, a comparison, and a copy rather than HarfBuzz. A run is kept only
  // if all its glyph records fit what it was shaped into.
  //

  // Return the hash a run is kept under: of the face and the size bytes of
  // the string, eight bytes at a time.
  //
  uint64_t
  hash_run (uint32_t face, const char* text, uint32_t size) noexcept;
}
