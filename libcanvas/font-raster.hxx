#pragma once

#include <libcanvas/types.hxx>
#include <libcanvas/atlas.hxx>
#include <libcanvas/font-library.hxx>

namespace canvas
{
  // Rasterizing glyphs.
  //
  // A glyph is rasterized by FreeType the first time it is asked for and kept
  // in an atlas from then on: the coverage atlas for a face of one color, and
  // the color atlas for a face whose glyphs come with their colors (an emoji
  // font). A face of fixed sizes (bitmaps, such as Noto Color Emoji's, at 109
  // pixels) has its bitmaps scaled to the size asked for, each texel the
  // average of the source texels its area covers.
  //

  // Return a glyph of a face, rasterizing it into its atlas if this is the
  // first time it is asked for. Return null if it can't be rasterized, or
  // the atlas has no room for it, in which case it isn't drawn (and is
  // rasterized again when asked again, unless the atlas's table is full).
  //
  // The face must be a face of the library.
  //
  const glyph_entry*
  rasterize_glyph (font_library&, uint32_t face, uint32_t glyph) noexcept;

  // Scale a bitmap of premultiplied BGRA texels (sw by sh, with pitch bytes
  // between rows) to dw by dh tightly packed ones, into the library's
  // scratch. Return the scaled texels, or null if the scale is out of what
  // an axis can hold (see font_scale_axis).
  //
  // None of the sizes may be zero, and the source width times the
  // destination height may not exceed font_scratch_texels, nor the
  // destination's.
  //
  const uint8_t*
  scale_bitmap (font_library&,
                const uint8_t* src,
                uint32_t pitch,
                uint32_t sw,
                uint32_t sh,
                uint32_t dw,
                uint32_t dh) noexcept;
}
