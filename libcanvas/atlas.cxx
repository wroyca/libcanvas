#include <libcanvas/atlas.hxx>

#include <cstring>

#include <libcanvas/buffer.hxx>

using namespace std;

namespace canvas
{
  namespace
  {
    inline uint32_t
    mix32 (uint32_t x) noexcept
    {
      // Glyph indices tend to be small and nearby characters often have
      // nearby indices. Since the cache size is a power of two, using the key
      // directly would make those low bits determine the initial slot. Mix
      // them first so such runs do not all start life in the same part of the
      // table.
      //
      x ^= x >> 16;
      x *= 0x7feb352du;
      x ^= x >> 15;
      x *= 0x846ca68bu;
      x ^= x >> 16;

      return x;
    }
  }

  bool
  glyph_atlas_create (glyph_atlas* a,
                      uint32_t size,
                      uint32_t bytes,
                      uint32_t entries) noexcept
  {
    LIBCANVAS_PRE ((entries & (entries - 1)) == 0);
    LIBCANVAS_PRE (bytes == 1 || bytes == 4);

    memset (a, 0, sizeof (glyph_atlas));

    a->size       = size;
    a->bytes      = bytes;
    a->texels     = buffer_reserve_array<uint8_t> (size * size * bytes);
    a->cache      = buffer_reserve_array<glyph_entry> (entries);
    a->cache_mask = entries - 1;

    // Leave the atlas destroyable on every failure path. The packer may also
    // be the part that failed, and it accepts its own zero state.
    //
    if (a->texels == nullptr ||
        a->cache == nullptr ||
        !packer_create (&a->pack,
                        static_cast<uint16_t> (size),
                        static_cast<uint16_t> (size)))
      return false;

    // 0xffffffff is the unused key. Initialize the whole table in one go;
    // glyph_atlas_key() cannot produce this value because of the face limit
    // its callers observe.
    //
    memset (a->cache,
            0xff,
            static_cast<size_t> (entries) * sizeof (glyph_entry));

    return true;
  }

  void
  glyph_atlas_destroy (glyph_atlas* a) noexcept
  {
    packer_destroy (&a->pack);

    // Use the original reservation sizes when releasing these arrays.
    // cache_mask + 1 is the table size we started with, and is zero for an
    // atlas that never reached glyph_atlas_create().
    //
    buffer_release_array (a->texels, a->size * a->size * a->bytes);
    buffer_release_array (a->cache, a->cache_mask + 1);

    memset (a, 0, sizeof (glyph_atlas));
  }

  namespace
  {
    // Find where key belongs in the table, and whether it is already there.
    //
    // Return the number of slots inspected; reaching the whole table means
    // there is nowhere for this key to go. Note that this is shared by find
    // and insert so that the probe rule is stated once.
    //
    inline uint32_t
    probe_for (const glyph_atlas* a, uint32_t key, uint32_t* slot) noexcept
    {
      uint32_t h (mix32 (key) & a->cache_mask);
      uint32_t probe (0);

      // An empty slot ends the search as well as a match: with linear probing
      // and no deletion, our key could not have been inserted past one.
      //
      for (; probe <= a->cache_mask; ++probe)
      {
        uint32_t k (a->cache[h].key);

        if (k == key || k == 0xffffffffu)
          break;

        h = (h + 1) & a->cache_mask;
      }

      *slot = h;
      return probe;
    }
  }

  const glyph_entry*
  glyph_atlas_find (const glyph_atlas* a, uint32_t key, bool* room) noexcept
  {
    uint32_t h;

    if (probe_for (a, key, &h) > a->cache_mask)
    {
      // Every slot was occupied by another key.
      //
      *room = false;
      return nullptr;
    }

    if (a->cache[h].key == key)
    {
      *room = true;
      return a->cache + h;
    }

    *room = true;
    return nullptr;
  }

  const glyph_entry*
  glyph_atlas_insert (glyph_atlas* a,
                      uint32_t key,
                      const uint8_t* bitmap,
                      uint32_t pitch,
                      uint32_t w,
                      uint32_t h,
                      int16_t left,
                      int16_t top) noexcept
  {
    uint32_t slot;

    if (probe_for (a, key, &slot) > a->cache_mask)
      return nullptr;

    // An already present key is returned rather than placed a second time.
    // Nothing in the library asks for this, but it keeps insert from being a
    // way to leak atlas space.
    //
    if (a->cache[slot].key == key)
      return a->cache + slot;

    uint16_t px (0);
    uint16_t py (0);

    if (w != 0 && h != 0)
    {
      // Leave a texel after the bitmap on each axis. The atlas uses ordinary
      // neighboring rectangles, so without this gap a sample sufficiently
      // close to an edge can pick up the next glyph.
      //
      if (!packer_place (&a->pack,
                         static_cast<uint16_t> (w + 1),
                         static_cast<uint16_t> (h + 1),
                         &px,
                         &py))
        return nullptr;

      // The source has its own row pitch while the atlas is a tightly packed
      // byte image. Copy only the bitmap itself; the extra row and column
      // reserved above are the separation between neighboring glyphs, so we
      // don't write them.
      //
      for (uint32_t y (0); y != h; ++y)
        memcpy (a->texels + ((py + y) * a->size + px) * a->bytes,
                bitmap + static_cast<size_t> (pitch) * y,
                static_cast<size_t> (w) * a->bytes);

      // Keep one dirty rectangle for everything added since the renderer last
      // asked. We normally meet only a handful of new glyphs together and
      // uploading the enclosing rectangle keeps the handoff especially
      // simple.
      //
      if (a->dirty_x1 == 0 && a->dirty_y1 == 0)
      {
        a->dirty_x0 = px;
        a->dirty_y0 = py;
        a->dirty_x1 = static_cast<uint16_t> (px + w);
        a->dirty_y1 = static_cast<uint16_t> (py + h);
      }
      else
      {
        if (px < a->dirty_x0)
          a->dirty_x0 = px;

        if (py < a->dirty_y0)
          a->dirty_y0 = py;

        if (px + w > a->dirty_x1)
          a->dirty_x1 = static_cast<uint16_t> (px + w);

        if (py + h > a->dirty_y1)
          a->dirty_y1 = static_cast<uint16_t> (py + h);
      }

      // generation follows changes to the image. An empty glyph changes the
      // table only and therefore does not advance it.
      //
      a->generation += 1;
    }

    // Only make the entry visible after the pixels it describes have been
    // copied. From here on finding this key means the rectangle is ready to
    // use.
    //
    a->cache[slot] = glyph_entry {key,
                                  px,
                                  py,
                                  static_cast<uint16_t> (w),
                                  static_cast<uint16_t> (h),
                                  left,
                                  top};

    a->cache_count += 1;

    return a->cache + slot;
  }

  const uint8_t*
  glyph_atlas_image (const glyph_atlas* a,
                     uint32_t* width,
                     uint32_t* height,
                     uint32_t* generation) noexcept
  {
    // The image itself never moves. generation tells the renderer whether
    // anything has been rasterized into it since the version it knows about;
    // glyph_atlas_take_dirty() can then tell it what part needs copying.
    //
    *width      = a->size;
    *height     = a->size;
    *generation = a->generation;

    return a->texels;
  }

  bool
  glyph_atlas_take_dirty (glyph_atlas* a,
                          uint32_t* x0,
                          uint32_t* y0,
                          uint32_t* x1,
                          uint32_t* y1) noexcept
  {
    // Both far edges being zero is the empty marker established on insert. A
    // real bitmap always has positive extent, including one whose top-left
    // corner happens to be (0, 0).
    //
    if (a->dirty_x1 == 0 && a->dirty_y1 == 0)
      return false;

    *x0 = a->dirty_x0;
    *y0 = a->dirty_y0;

    // Include the one-texel gap reserved after the glyphs. Besides making the
    // returned rectangle half-open, this gets the clean sampling edge onto
    // the device together with the glyph that needs it.
    //
    *x1 = static_cast<uint32_t> (a->dirty_x1) + 1;
    *y1 = static_cast<uint32_t> (a->dirty_y1) + 1;

    // Taking the region means the renderer has taken responsibility for this
    // update. The next glyph added should therefore start a new region
    // instead of extending this one.
    //
    // Leave generation alone. It identifies contents and does not go
    // backwards when an update is consumed.
    //
    a->dirty_x0 = 0;
    a->dirty_y0 = 0;
    a->dirty_x1 = 0;
    a->dirty_y1 = 0;

    return true;
  }
}
