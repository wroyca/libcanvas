#include <libcanvas/pack.hxx>

#include <cstring>

#include <libcanvas/buffer.hxx>

using namespace std;

namespace canvas
{
  namespace
  {
    inline bool
    contains (const pack_rect& a, const pack_rect& b) noexcept
    {
      // Edges are inclusive for containment. This is also why the additions
      // below are harmless with uint16_t coordinates: the dimensions of a
      // rectangle are bounded by the dimensions of the atlas.
      //
      return b.x >= a.x && b.y >= a.y &&
             b.x + b.w <= a.x + a.w &&
             b.y + b.h <= a.y + a.h;
    }

    inline bool
    overlaps (const pack_rect& a, const pack_rect& b) noexcept
    {
      // Note that rectangles which only touch at an edge do not overlap. We
      // depend on this below after splitting a free rectangle around the one
      // we have just placed.
      //
      return a.x < b.x + b.w && a.x + a.w > b.x &&
             a.y < b.y + b.h && a.y + a.h > b.y;
    }
  }

  bool
  packer_create (packer* p,
                 uint16_t w,
                 uint16_t h,
                 uint32_t capacity) noexcept
  {
    memset (p, 0, sizeof (packer));

    // Reserve the free rectangle array once. This is the list we walk and
    // modify for every glyph, so growing it by reallocating would be
    // inconvenient here (besides being unnecessary since the caller already
    // gives us the bound).
    //
    p->free_space = buffer_reserve_array<pack_rect> (capacity);

    if (p->free_space == nullptr)
      return false;

    p->capacity = capacity;
    p->width    = w;
    p->height   = h;

    // Apart from having obtained the storage, creation and reset have the
    // same initial state.
    //
    packer_reset (p);

    return true;
  }

  void
  packer_destroy (packer* p) noexcept
  {
    buffer_release_array (p->free_space, p->capacity);

    // Clear this mostly so that an accidentally reused packer fails in an
    // obvious way instead of retaining a pointer into the released
    // reservation.
    //
    memset (p, 0, sizeof (packer));
  }

  void
  packer_reset (packer* p) noexcept
  {
    // There is no need to clear the old rectangles. count is the end of the
    // live list and initially the whole atlas is one free rectangle.
    //
    p->free_space[0] = pack_rect {0, 0, p->width, p->height};

    p->count     = 1;
    p->used_area = 0;
  }

  bool
  packer_place (packer* p, uint16_t w, uint16_t h, uint16_t* ox,
                uint16_t* oy) noexcept
  {
    // Deal with these here since the rest of the algorithm assumes a real
    // rectangle that can at least conceivably fit into the atlas.
    //
    if (w == 0 || h == 0 || w > p->width || h > p->height)
      return false;

    // Find the free rectangle with the best short-side fit. In other words,
    // after putting the glyph in its top-left corner, prefer the rectangle
    // that leaves the smaller of the two remainders smallest. Use the other
    // remainder to break a tie.
    //
    // There isn't much more information available to us at this point. In
    // particular, we don't know what glyph comes next, so keeping the
    // leftover compact is about as good a choice as we can make.
    //
    uint32_t best (p->count);
    int32_t  best_short (0x7fffffff);
    int32_t  best_long (0x7fffffff);

    for (uint32_t i (0); i != p->count; ++i)
    {
      const pack_rect& f (p->free_space[i]);

      if (f.w < w || f.h < h)
        continue;

      int32_t dw (static_cast<int32_t> (f.w) - w);
      int32_t dh (static_cast<int32_t> (f.h) - h);

      int32_t s (dw < dh ? dw : dh);
      int32_t l (dw < dh ? dh : dw);

      if (s < best_short || (s == best_short && l < best_long))
      {
        best       = i;
        best_short = s;
        best_long  = l;
      }
    }

    if (best == p->count)
      return false;

    // We always place at the top-left corner of the selected free rectangle.
    // The interesting work starts after this: free rectangles are allowed to
    // overlap, so it isn't sufficient to remove just the rectangle we picked.
    //
    pack_rect placed {p->free_space[best].x, p->free_space[best].y, w, h};

    *ox = placed.x;
    *oy = placed.y;

    // Cut placed out of every free rectangle it intersects. A rectangle can
    // leave a piece on each of its four sides. These pieces may overlap; for
    // example, the left and top pieces will normally share their top-left
    // corner. A piece only has to describe an area in which a later glyph can
    // be placed.
    //
    // Keep the pieces separately for now. If we appended them immediately,
    // this loop would start seeing rectangles produced by the placement it is
    // currently processing and we would also lose the useful distinction
    // between the old free list and the small set of new candidates.
    //
    // There is another, less obvious, reason for cutting first. Once the cuts
    // are done we only need to compare these new pieces against the free
    // rectangles that survived. Comparing the complete free list with itself
    // after every glyph made this path quadratic in the number of free
    // rectangles. With real glyph sets that list gets large enough for this
    // to matter quite a bit.
    //
    pack_rect part[64];
    uint32_t  parts (0);

    for (uint32_t i (0); i < p->count;)
    {
      // Take a copy since removing this entry may overwrite it with the last
      // one in the list.
      //
      pack_rect f (p->free_space[i]);

      if (!overlaps (f, placed))
      {
        ++i;
        continue;
      }

      // Remove f by moving the last entry over it. Do not advance i in this
      // case since the entry we moved here has not been examined yet.
      //
      p->count -= 1;
      p->free_space[i] = p->free_space[p->count];

      // Each test below corresponds to one side of placed. Note that the
      // pieces use the complete opposite dimension of f. Thus, for example,
      // the left piece extends for the full height of f. The pieces overlap
      // as a result, which gives us maximal rectangles to choose from later.
      //
      if (placed.x > f.x && parts != 64)
        part[parts++] = pack_rect {f.x, f.y,
                                  static_cast<uint16_t> (placed.x - f.x),
                                  f.h};

      if (placed.x + placed.w < f.x + f.w && parts != 64)
        part[parts++] = pack_rect {
          static_cast<uint16_t> (placed.x + placed.w),
          f.y,
          static_cast<uint16_t> ((f.x + f.w) -
                                 (placed.x + placed.w)),
          f.h};

      if (placed.y > f.y && parts != 64)
        part[parts++] = pack_rect {f.x, f.y, f.w,
                                  static_cast<uint16_t> (placed.y - f.y)};

      if (placed.y + placed.h < f.y + f.h && parts != 64)
        part[parts++] = pack_rect {
          f.x,
          static_cast<uint16_t> (placed.y + placed.h),
          f.w,
          static_cast<uint16_t> ((f.y + f.h) -
                                 (placed.y + placed.h))};
    }

    // We can now add the pieces back, pruning rectangles that cannot possibly
    // improve a future placement along the way.
    //
    // First check whether an existing free rectangle already contains the
    // whole piece. In that case there is no point in remembering the piece:
    // anything that fits into it also fits into the rectangle we already
    // have.
    //
    // Do the same check between the pieces themselves. This is common since
    // several overlapping free rectangles can produce the same piece when
    // they are cut.
    //
    for (uint32_t k (0); k != parts; ++k)
    {
      const pack_rect& n (part[k]);

      bool covered (false);

      for (uint32_t j (0); j != p->count && !covered; ++j)
        if (contains (p->free_space[j], n))
          covered = true;

      // There is a small wrinkle with identical pieces. Each contains the
      // other, so without a tie-breaker they would both decide that they are
      // covered and neither would make it into the free list. Keep the first
      // one in this case.
      //
      for (uint32_t j (0); j != parts && !covered; ++j)
        if (j != k && contains (part[j], n) &&
            (part[j].w != n.w || part[j].h != n.h || j < k))
          covered = true;

      if (covered)
        continue;

      // And n may itself contain rectangles that survived the cut. Those are
      // now redundant for the same reason, so remove them before adding n.
      //
      // As above, don't increment j after a removal since the last rectangle
      // has just been moved into that position.
      //
      for (uint32_t j (0); j < p->count;)
      {
        if (contains (n, p->free_space[j]))
        {
          p->count -= 1;
          p->free_space[j] = p->free_space[p->count];
        }
        else
          ++j;
      }

      // The free list is bounded. Besides avoiding allocation, the bound caps
      // the search that begins every placement. Letting every little remnant
      // survive eventually makes packing glyphs spend most of its time
      // walking free rectangles.
      //
      // If we have reached the bound, keep the larger regions. Dropping a
      // free rectangle can only make us give up some usable atlas space; it
      // cannot make us place a glyph over occupied space. So this is a safe
      // degradation when the bookkeeping itself would otherwise become too
      // expensive.
      //
      if (p->count == p->capacity)
      {
        uint32_t worst (0);
        uint32_t worst_area (0xffffffff);

        for (uint32_t j (0); j != p->count; ++j)
        {
          uint32_t a (static_cast<uint32_t> (p->free_space[j].w) *
                      p->free_space[j].h);

          if (a < worst_area)
          {
            worst      = j;
            worst_area = a;
          }
        }

        // If n is no better than the smallest rectangle already in the list,
        // then there is nothing useful to exchange.
        //
        if (static_cast<uint32_t> (n.w) * n.h <= worst_area)
          continue;

        p->count -= 1;
        p->free_space[worst] = p->free_space[p->count];
      }

      p->free_space[p->count++] = n;
    }

    // Free rectangles overlap, so used area cannot be recovered from the free
    // list. Successful placements themselves don't overlap and give us the
    // value directly.
    //
    p->used_area += static_cast<uint32_t> (w) * h;

    return true;
  }
}
