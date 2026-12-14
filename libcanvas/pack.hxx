#pragma once

#include <libcanvas/types.hxx>

namespace canvas
{
  // Atlas rectangle packing.
  //
  // Glyphs arrive here in the order in which they are first needed. That
  // order is generally unrelated to their dimensions, which rules out quite a
  // few of the simpler packing schemes if we want reasonable atlas usage.
  //
  // In particular, a shelf packer is a poor fit for this case. A shelf has to
  // be as tall as the tallest glyph placed on it, so encountering, say, a
  // capital before a punctuation mark leaves the punctuation consuming space
  // in a row sized for the capital. This is cheap to implement but the waste
  // is noticeable for the mixture of shapes found in a font.
  //
  // Instead we keep a list of free rectangles. A new rectangle is placed into
  // the free rectangle that gives the best short-side fit and is anchored at
  // its top-left corner. The placement is then cut out of every free
  // rectangle it overlaps.
  //
  // Note that this means the free rectangles do not form a partition of the
  // atlas. The pieces produced by a cut are maximal in one direction and may
  // overlap each other. That gives a later placement more useful regions to
  // choose from. A rectangle that is wholly contained in another free
  // rectangle is redundant and is removed.
  //
  // Every placement searches this list and then updates it, so its size sets
  // the cost. Left unconstrained it accumulates small remnants that are
  // technically usable but rarely useful to a glyph. Keeping a bounded list
  // makes the cost predictable. When the bound is reached the implementation
  // prefers the larger free rectangles and forgets the smallest ones.
  //
  // Forgetting free space can only cause a later placement to fail sooner. It
  // cannot make occupied space appear free, which is the invariant the packer
  // has to preserve.
  //
  // The default of 128 entries came from measuring real glyph sets. At that
  // size the bookkeeping remains substantially cheaper than rasterizing a
  // glyph and, in the measured cases, retaining the useful rectangles also
  // happened to pack slightly better than keeping every small remnant.
  //
  struct pack_rect
  {
    // Coordinates and dimensions are atlas pixels. Atlas dimensions use the
    // same representation, so a rectangle cannot describe anything outside
    // the coordinate range of its packer.
    //
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
  };

  static_assert (sizeof (pack_rect) == 8);

  struct packer
  {
    // Current description of the unused atlas area.
    //
    // As described above, entries may overlap. Code using this array must
    // therefore treat each entry as an independently valid place to put a
    // rectangle and must not, for example, sum their areas to determine how
    // much space remains.
    //
    // The storage is reserved by packer_create() and does not move until
    // packer_destroy(). count is the number of live entries and capacity is
    // the fixed upper bound used by packer_place().
    //
    pack_rect* free_space;
    uint32_t   count;
    uint32_t   capacity;

    // Dimensions of the complete atlas represented by this packer.
    //
    uint16_t width;
    uint16_t height;

    // Sum of the areas of all successful placements since creation or the
    // last reset. Successful placements do not overlap, so this gives the
    // occupied area directly even though the free rectangles themselves
    // overlap.
    //
    // This is kept for reporting only and does not participate in placement.
    //
    uint32_t used_area;
  };

  // Create a packer for an atlas of the specified dimensions.
  //
  // capacity bounds the number of free rectangles the implementation keeps.
  // The storage for that many entries is reserved here and retained for the
  // lifetime of the packer.
  //
  // A successful creation leaves the packer in the same state as
  // packer_reset(): the complete atlas is free and no area has been placed.
  //
  // Return false if the free rectangle storage could not be reserved.
  //
  bool
  packer_create (packer*,
                 uint16_t width,
                 uint16_t height,
                 uint32_t capacity = 128) noexcept;

  // Release the storage owned by the packer.
  //
  void
  packer_destroy (packer*) noexcept;

  // Return the packer to an empty atlas.
  //
  // The reservation made by packer_create() is retained. Resetting therefore
  // consists of making the whole atlas the single live free rectangle and
  // clearing the used area.
  //
  void
  packer_reset (packer*) noexcept;

  // Place a rectangle in the atlas.
  //
  // Return true and set x and y to the top-left corner of the placement on
  // success. If no remembered free rectangle can contain the requested size,
  // return false and leave the output coordinates alone.
  //
  // Note that w and h are the exact dimensions consumed by the packer. If a
  // glyph needs padding for filtering, extrusion, or simply separation from
  // its neighbors, that padding has to be included by the caller before the
  // rectangle gets here.
  //
  // Also note that failure only means the rectangle cannot be placed using
  // the free-space description currently retained by the packer. Since the
  // free list is bounded, some genuine free area may have been forgotten once
  // capacity was reached.
  //
  bool
  packer_place (packer*,
                uint16_t w,
                uint16_t h,
                uint16_t* x,
                uint16_t* y) noexcept;

  // Return the fraction of the atlas covered by successful placements.
  //
  // Calculate this from used_area instead of the free list since free
  // rectangles are allowed to overlap. A zero-sized atlas has zero occupancy.
  //
  inline float
  packer_occupancy (const packer* p) noexcept
  {
    float a (static_cast<float> (p->width) * static_cast<float> (p->height));

    return a > 0.0f ? static_cast<float> (p->used_area) / a : 0.0f;
  }
}
