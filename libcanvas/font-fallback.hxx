#pragma once

#include <libcanvas/types.hxx>
#include <libcanvas/font-library.hxx>

namespace canvas
{
  // Fallback: which face draws a character.
  //
  // A face asked for (a primary) rarely has every character: a Latin
  // monospace face has no CJK and no emoji. A character it lacks is drawn
  // in a face the machine's fonts have it in, opened at the primary's size,
  // which becomes one of the primary's fallbacks, so that the next such
  // character is looked for in those first. Color fonts are passed over
  // there: an emoji is drawn in the emoji font (see font_load_emoji()),
  // which is looked for first for a character that is to be an emoji, and
  // last for any other.
  //
  // What is resolved for a character of a primary is kept (see
  // font_resolution), a character found nowhere included, so that each is
  // looked for once.
  //

  // Resolve the face that draws a character of a primary, which is to be an
  // emoji or not, and return its index: for an emoji, the emoji face if it
  // has it; otherwise the primary if it has it, else the first of its
  // fallbacks that does, else one found for it, else the emoji face if it
  // has it, else the primary (which draws its missing glyph).
  //
  // The primary must be a face of the library and the character a Unicode
  // scalar value.
  //
  uint32_t
  resolve_face (font_library&, uint32_t primary, int32_t cp, bool emoji)
    noexcept;
}
