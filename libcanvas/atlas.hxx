#pragma once

#include <libcanvas/types.hxx>

#include <libcanvas/pack.hxx>

namespace canvas
{
  // The glyph atlas.
  //
  // This is the half of the font library that does not depend on which font
  // engine produced a bitmap. Where a face comes from, how a string is
  // shaped, and how a glyph is rasterized are all questions with a different
  // answer on each platform. Where the resulting coverage is kept, how it is
  // found again, and what the renderer is told about it are not, and those
  // parts live here.
  //
  // The split does more than it looks. A font backend is otherwise mostly
  // bookkeeping around the atlas, so without this another backend would be a
  // copy of this one with the interesting quarter replaced. Bugs in the
  // packing, the separation gap, or the dirty rectangle would then have two
  // places to be fixed and only one place to be noticed.
  //
  // This header is internal. It is not installed and is not part of what
  // font.hxx promises.
  //

  // A rasterized glyph.
  //
  // Where it sits in the atlas, and where it sits relative to the pen. The
  // second is what turns a shaping result into a rectangle.
  //
  struct glyph_entry
  {
    uint32_t key;    // Face and glyph index together.
    uint16_t u;
    uint16_t v;
    uint16_t w;
    uint16_t h;
    int16_t  left;
    int16_t  top;
  };

  // Coverage for every glyph rasterized so far, and the means of finding one
  // again.
  //
  // Both the image and the table keep their addresses for the lifetime of the
  // atlas. In particular, glyphs can be added to either without invalidating
  // anything a previous shaping call produced, which is what allows a shaped
  // run to be written straight into a frame and left there.
  //
  struct glyph_atlas
  {
    // Size by size texels: one byte of coverage each, or four of color
    // (premultiplied, in FreeType's order, BGRA).
    //
    uint8_t* texels;
    uint32_t size;
    uint32_t bytes; // Of a texel.

    // Changes whenever rasterizing a glyph changes the image. A renderer can
    // remember the value it has uploaded and do no atlas work while it is
    // unchanged.
    //
    uint32_t generation;

    // The region written since the renderer last took it. Both far edges zero
    // is the empty state; a real bitmap has positive extent, so even one
    // placed at the origin cannot leave them both zero.
    //
    uint16_t dirty_x0, dirty_y0, dirty_x1, dirty_y1;

    packer pack;

    // Rasterized glyphs in an open addressed table. A glyph is rasterized
    // once for the life of the atlas.
    //
    glyph_entry* cache;
    uint32_t     cache_mask;
    uint32_t     cache_count;
  };

  // Reserve an atlas of size by size texels of bytes bytes each (one for
  // coverage, four for color) and a table of entries glyphs.
  //
  // entries must be a power of two: the same mask selects the initial slot
  // and wraps the linear probe. Return false if a reservation fails. The
  // atlas is then in a state that glyph_atlas_destroy() accepts, which is
  // also what a partially constructed font library needs from it.
  //
  bool
  glyph_atlas_create (glyph_atlas*,
                      uint32_t size,
                      uint32_t bytes,
                      uint32_t entries) noexcept;

  // Release the reservations. A zero-initialized atlas is accepted.
  //
  void
  glyph_atlas_destroy (glyph_atlas*) noexcept;

  // Combine a face index and a glyph index into a cache key.
  //
  // A glyph index only has meaning in a particular face, so both have to be
  // in the key. Putting them in one word gives us one value to hash and,
  // while walking the table, a single comparison per slot.
  //
  // Note also that 0xffffffff marks an unused slot. The face index is bounded
  // well below 255, so the high byte of a real key can never be 0xff and that
  // value stays available as the marker.
  //
  inline uint32_t
  glyph_atlas_key (uint32_t face, uint32_t index) noexcept
  {
    return (face << 24) | (index & 0x00ffffffu);
  }

  // The largest face index glyph_atlas_key() can represent while leaving the
  // unused-slot marker unreachable.
  //
  constexpr uint32_t glyph_atlas_max_faces = 0xff;

  // Look up a glyph.
  //
  // Return the entry if this glyph has already been rasterized and null
  // otherwise, in which case room says whether glyph_atlas_insert() would
  // have somewhere to put one.
  //
  // The distinction is worth the out parameter. The table has no resize path,
  // so it can eventually fill; without knowing that in advance a caller would
  // rasterize a glyph, discover there is no slot for it, and do the same work
  // again for every string that mentions it.
  //
  const glyph_entry*
  glyph_atlas_find (const glyph_atlas*, uint32_t key, bool* room) noexcept;

  // Place a rasterized glyph and record it under key.
  //
  // bitmap is h rows of w texels (of the atlas's bytes each) with pitch
  // bytes between rows.
  // left and top are the bearings, carried through to the entry untouched.
  //
  // A glyph with no pixels is normal (space is the usual example) and is
  // still recorded, so that the next string containing one doesn't go back
  // to the font engine to discover the same thing. Such a glyph changes the
  // table but not the image, and so does not advance the generation.
  //
  // Return null if the table is full or the packer cannot place the
  // rectangle. There is no compaction once glyph coordinates have escaped
  // into shaped runs, so the second is final for this atlas rather than
  // something to retry. The caller's useful response to either is to keep the
  // shaping advance and emit no bitmap.
  //
  const glyph_entry*
  glyph_atlas_insert (glyph_atlas*,
                      uint32_t key,
                      const uint8_t* bitmap,
                      uint32_t pitch,
                      uint32_t w,
                      uint32_t h,
                      int16_t left,
                      int16_t top) noexcept;

  // Implement font_atlas() for a backend holding one of these.
  //
  const uint8_t*
  glyph_atlas_image (const glyph_atlas*,
                     uint32_t* width,
                     uint32_t* height,
                     uint32_t* generation) noexcept;

  // Implement font_atlas_take_dirty() for a backend holding one of these.
  //
  bool
  glyph_atlas_take_dirty (glyph_atlas*,
                          uint32_t* x0,
                          uint32_t* y0,
                          uint32_t* x1,
                          uint32_t* y1) noexcept;
}
