#include <libcanvas/font-raster.hxx>

#include <algorithm> // max(), min()

using namespace std;

namespace canvas
{
  namespace
  {
    // Compute how n source texels are scaled to m (see font_scale_axis).
    // Return false if that is out of what an axis can hold: a texel
    // covering more than font_scale_taps, or more than font_scale_texels
    // either side.
    //
    bool
    compute_scale (uint32_t n, uint32_t m, font_scale_axis& a) noexcept
    {
      LIBCANVAS_PRE (n != 0 && m != 0);

      if (n > font_scale_texels || m > font_scale_texels)
        return false;

      const float k (static_cast<float> (n) / static_cast<float> (m));

      for (uint32_t i (0); i != m; ++i)
      {
        // The source span [b, e) of destination texel i, and the part of
        // each source texel in it.
        //
        const float b (static_cast<float> (i) * k);
        const float e (b + k);

        uint32_t j (static_cast<uint32_t> (b));
        uint32_t c (0);

        for (; j + c != n && static_cast<float> (j + c) < e; ++c)
        {
          if (c == font_scale_taps)
            return false;

          float lo (max (static_cast<float> (j + c), b));
          float hi (min (static_cast<float> (j + c + 1), e));

          a.weight[i][c] = (hi - lo) / k;
        }

        a.first[i] = j;
        a.count[i] = c;
      }

      return true;
    }
  }

  const uint8_t*
  scale_bitmap (font_library& l,
                const uint8_t* src,
                uint32_t pitch,
                uint32_t sw,
                uint32_t sh,
                uint32_t dw,
                uint32_t dh) noexcept
  {
    LIBCANVAS_PRE (src != nullptr);
    LIBCANVAS_PRE (sw != 0 && sh != 0 && dw != 0 && dh != 0);
    LIBCANVAS_PRE (static_cast<size_t> (sw) * dh <= font_scratch_texels &&
                    static_cast<size_t> (dw) * dh <= font_scratch_texels);

    font_scratch& s (l.scratch);

    if (!compute_scale (sw, dw, s.across) || !compute_scale (sh, dh, s.down))
      return nullptr;

    // We go down first and then across, which for scaling down (an emoji,
    // from 136 texels to a few dozen) is the cheap order: a row down is the
    // weighted sum of whole source rows, which are contiguous and which the
    // compiler vectorizes as they are, and so the across pass, whose taps
    // are a few texels each, is left with dh rows rather than sh. Note
    // that in this order plain code is faster than the other order written
    // with SSE2 intrinsics.
    //
    const uint32_t n (sw * 4); // Floats in a row.

    // Go down: dh rows of sw texels, in floats.
    //
    for (uint32_t y (0); y != dh; ++y)
    {
      float*       r (s.rows + static_cast<size_t> (y) * n);
      const float* w (s.down.weight[y]);

      for (uint32_t i (0); i != n; ++i)
        r[i] = 0.0f;

      for (uint32_t j (0); j != s.down.count[y]; ++j)
      {
        const size_t   row (s.down.first[y] + j);
        const uint8_t* t (src + static_cast<size_t> (pitch) * row);
        const float    k (w[j]);

        for (uint32_t i (0); i != n; ++i)
          r[i] += k * static_cast<float> (t[i]);
      }
    }

    // Go across: dh rows of dw texels, rounded to bytes. The four channels
    // of a texel the compiler keeps in a vector.
    //
    for (uint32_t y (0); y != dh; ++y)
    {
      const float* r (s.rows + static_cast<size_t> (y) * n);
      uint8_t*     d (s.texels + static_cast<size_t> (y) * dw * 4);

      for (uint32_t x (0); x != dw; ++x)
      {
        const float* t (r + s.across.first[x] * 4);
        const float* w (s.across.weight[x]);

        float v[4] {0.5f, 0.5f, 0.5f, 0.5f}; // Rounds the conversion.

        for (uint32_t j (0); j != s.across.count[x]; ++j)
          for (uint32_t c (0); c != 4; ++c)
            v[c] += w[j] * t[j * 4 + c];

        for (uint32_t c (0); c != 4; ++c)
          d[x * 4 + c] = static_cast<uint8_t> (min (v[c], 255.0f));
      }
    }

    return s.texels;
  }

  const glyph_entry*
  rasterize_glyph (font_library& l, uint32_t face, uint32_t glyph) noexcept
  {
    LIBCANVAS_PRE (face < l.faces.count);

    const font_faces& fs (l.faces);
    const bool        color ((fs.flags[face] & face_color) != 0);

    glyph_atlas& a (atlas_of (l, color ? atlas_kind::color
                                       : atlas_kind::coverage));

    // See if it is in the atlas already.
    //
    const uint32_t k (glyph_atlas_key (face, glyph));

    bool room;
    if (const glyph_entry* e = glyph_atlas_find (&a, k, &room))
      return e;

    // A full table has nowhere to put this glyph, so rasterizing it would
    // be work thrown away again on every string that mentions it. The
    // caller already has a useful meaning for null: keep the shaping
    // advance and emit no bitmap.
    //
    if (!room)
      return nullptr;

    // Ask FreeType for the rendered bitmap at the size installed when the
    // face was opened, in color for a color face (face_color). Nothing
    // is recorded until this succeeds, so a FreeType failure leaves the
    // slot empty and a later request can try again.
    //
    const FT_Face  ft (fs.ft[face]);
    const FT_Int32 flags (FT_LOAD_RENDER |
                          (color ? FT_LOAD_COLOR : FT_LOAD_TARGET_NORMAL));

    if (FT_Load_Glyph (ft, glyph, flags) != 0)
      return nullptr;

    const FT_GlyphSlot s (ft->glyph);
    const FT_Bitmap&   m (s->bitmap);

    const uint8_t* texels (m.buffer);
    uint32_t       pitch (static_cast<uint32_t> (m.pitch));
    uint32_t       w (m.width);
    uint32_t       h (m.rows);
    float          left (static_cast<float> (s->bitmap_left));
    float          top (static_cast<float> (s->bitmap_top));

    if (color)
    {
      // A face with colors can still have a glyph without (an outline it
      // rendered as coverage), which the color atlas can't take as it is.
      //
      if (m.pixel_mode != FT_PIXEL_MODE_BGRA)
        return nullptr;

      // Scale the bitmap of a face of fixed sizes to the size asked for.
      // Note that an empty one (a space) has nothing to scale.
      //
      const float scale (fs.scale[face]);

      if ((fs.flags[face] & face_fixed) != 0 && w != 0 && h != 0)
      {
        auto scaled = [scale] (uint32_t v)
        {
          return max (static_cast<uint32_t> (
                        static_cast<float> (v) * scale + 0.5f),
                      uint32_t (1));
        };

        uint32_t dw (scaled (w));
        uint32_t dh (scaled (h));

        if (static_cast<size_t> (w) * dh > font_scratch_texels ||
            static_cast<size_t> (dw) * dh > font_scratch_texels)
          return nullptr;

        texels = scale_bitmap (l, texels, pitch, w, h, dw, dh);

        if (texels == nullptr)
          return nullptr;

        pitch = dw * 4;
        w     = dw;
        h     = dh;
        left *= scale;
        top   = top * scale + 0.5f;
      }
    }

    // A zero-sized bitmap is quite normal (space is the common example) and
    // the atlas records one rather than making every space come back
    // through FreeType to discover again that there is nothing to draw.
    //
    return glyph_atlas_insert (&a,
                               k,
                               texels,
                               pitch,
                               w,
                               h,
                               static_cast<int16_t> (left),
                               static_cast<int16_t> (top));
  }
}
