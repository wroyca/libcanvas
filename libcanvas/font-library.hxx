#pragma once

#include <ft2build.h>
#include FT_FREETYPE_H

#include <hb.h>

#include <libcanvas/font.hxx>
#include <libcanvas/text.hxx>
#include <libcanvas/atlas.hxx>
#include <libcanvas/types.hxx>

// The font library's data (see font.hxx).
//
// font.hxx only declares font_library, so nothing outside the font layer sees
// FreeType or HarfBuzz. The layer is in four parts, one file each, and they
// share what is declared here:
//
//   font-library  the library and its faces: opening, sizes, metrics
//   font-fallback which face draws a character a face lacks
//   font-raster   rasterizing glyphs into the atlases
//   font-shape    shaping strings, and keeping what was shaped
//
// Everything is reserved when the library is opened and kept at a fixed
// size, as tables of arrays (a face is an index into each), so that nothing
// is allocated while frames are described.
//
namespace canvas
{
  // Faces.
  //
  // A face is a font at one pixel size: a FreeType face set to it and the
  // HarfBuzz font made from that face. Faces are never closed before the
  // library is (the atlases key glyphs by face), so this bounds the faces
  // a library can ever open, those asked for (a primary) and those found
  // to fall back on. The atlas keys are what bound it from above.
  //
  constexpr uint32_t font_max_faces (64);

  static_assert (font_max_faces < glyph_atlas_max_faces);

  // The faces a primary falls back on (see font-fallback.hxx).
  //
  constexpr uint32_t font_max_fallbacks (8);

  // A face's flags.
  //
  enum font_face_flags: uint8_t
  {
    face_none  = 0,
    face_color = 1u << 0, // Its glyphs come with colors (FT_HAS_COLOR).
    face_fixed = 1u << 1  // Its sizes are fixed (bitmaps), so it is scaled.
  };

  // The faces, a table of arrays indexed by a face's index (its font_id
  // less one).
  //
  struct font_faces
  {
    uint32_t count;

    FT_Face    ft[font_max_faces];
    hb_font_t* hb[font_max_faces];

    // What opened it, so that asking again finds it rather than opening a
    // second copy: a key of its source (see font_load()) and the size in
    // whole pixels.
    //
    uint64_t name[font_max_faces];
    uint32_t pixels[font_max_faces];

    float size[font_max_faces]; // Pixels, as asked for.

    // What the face's own units are taken by to the size asked for: one
    // for a scalable face, and for one of fixed sizes, the size asked for
    // over the size of the bitmaps chosen. Its metrics are already scaled;
    // its advances, offsets, and bitmaps are scaled as they are used.
    //
    float scale[font_max_faces];

    font_metrics metrics[font_max_faces];

    // What one line of the face occupies, which is at least what it
    // recommends and at least what it spans.
    //
    float line_box[font_max_faces];

    uint8_t flags[font_max_faces];

    uint8_t fallback_count[font_max_faces];
    uint8_t fallbacks[font_max_faces][font_max_fallbacks];
  };

  // Which face draws a character of a primary (see resolve_face()): an
  // open addressing table of fixed size, keyed by the primary, whether the
  // character is to be an emoji, and the character (with one added, so
  // that zero is an empty slot), of a face index or font_resolved_none for
  // a character no face has. Once it is half full, nothing more is kept.
  //
  constexpr uint32_t font_resolution_bits (13);
  constexpr uint32_t font_resolution_slots (uint32_t (1) <<
                                            font_resolution_bits);

  constexpr uint8_t font_resolved_none (0xff);

  struct font_resolution
  {
    uint32_t keys[font_resolution_slots];
    uint8_t  faces[font_resolution_slots];
    uint32_t count;
  };

  // Scaling bitmaps (see font-raster.hxx).
  //
  // The largest bitmap of a face of fixed sizes that is scaled, in texels
  // before and after (well over an emoji's 136 by 128), and for each axis,
  // the source texels a destination texel covers at most (a scale down to
  // 1/15) and the texels either side.
  //
  constexpr uint32_t font_scratch_texels (512 * 512);
  constexpr uint32_t font_scale_taps (16);
  constexpr uint32_t font_scale_texels (512);

  // How one axis is scaled: for each destination texel, the first source
  // texel it covers, how many, and the weight of each (what of it the
  // destination's area covers, over that area).
  //
  struct font_scale_axis
  {
    uint32_t first[font_scale_texels];
    uint32_t count[font_scale_texels];
    float    weight[font_scale_texels][font_scale_taps];
  };

  struct font_scratch
  {
    float*   rows;   // 4 * font_scratch_texels, between the passes.
    uint8_t* texels; // 4 * font_scratch_texels, the scaled bitmap.

    font_scale_axis across;
    font_scale_axis down;
  };

  // Shaped runs (see font-shape.hxx).
  //
  // What shaping a string in a face gave (its glyph records and width),
  // kept so that a string described again, as most are every frame, is a
  // lookup and a copy rather than shaping. Runs are kept in arenas of fixed
  // size, as tables of arrays indexed by a run's index, and found through
  // an open addressing table of their hashes. Once any of them is full,
  // all of it is forgotten and filled again.
  //
  constexpr uint32_t font_run_bits (15);
  constexpr uint32_t font_run_slots (uint32_t (1) << font_run_bits);
  constexpr uint32_t font_max_runs (font_run_slots / 2);
  constexpr uint32_t font_run_text (uint32_t (1) << 20);   // Bytes.
  constexpr uint32_t font_run_glyphs (uint32_t (1) << 18); // Records.

  struct font_runs
  {
    uint32_t slots[font_run_slots]; // A run's index plus one, or zero.

    uint32_t count;
    uint64_t hash[font_max_runs];
    uint8_t  face[font_max_runs];
    uint32_t text_begin[font_max_runs];
    uint32_t text_size[font_max_runs];
    uint32_t glyph_begin[font_max_runs];
    uint32_t glyph_count[font_max_runs];
    float    width[font_max_runs];

    char*         text;   // font_run_text bytes.
    uint32_t      text_used;
    shaped_glyph* glyphs; // font_run_glyphs records.
    uint32_t      glyph_used;
  };

  struct font_library
  {
    FT_Library ft;

    // The buffer shaping works in, one for the life of the library (see
    // shape_run()).
    //
    hb_buffer_t* shaping;

    font_faces      faces;
    font_resolution resolution;

    // Where rasterized glyphs are kept (see atlas_kind). Everything about
    // them that does not depend on FreeType is in atlas.hxx.
    //
    glyph_atlas atlas;
    glyph_atlas color_atlas;

    // The font emoji are drawn in (see font_load_emoji()), if any.
    //
    font_data emoji;

    font_scratch scratch;
    font_runs    runs;
  };

  // Return the atlas of a kind.
  //
  inline glyph_atlas&
  atlas_of (font_library& l, atlas_kind k) noexcept
  {
    return k == atlas_kind::color ? l.color_atlas : l.atlas;
  }

  inline const glyph_atlas&
  atlas_of (const font_library& l, atlas_kind k) noexcept
  {
    return k == atlas_kind::color ? l.color_atlas : l.atlas;
  }

  // Open the face of a FreeType face (which the library owns from here on,
  // whatever the outcome) at a pixel size, under a name (see
  // font_faces::name). Return its index or UINT32_MAX if it can't be set
  // to the size or the library has no room for it.
  //
  uint32_t
  add_face (font_library&, FT_Face, uint64_t name, float pixel_size) noexcept;

  // Find the face opened under a name at a size in whole pixels. Return
  // its index or UINT32_MAX.
  //
  uint32_t
  find_face (const font_library&, uint64_t name, uint32_t pixels) noexcept;
}
