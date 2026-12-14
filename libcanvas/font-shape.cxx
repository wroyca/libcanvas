#include <libcanvas/font-shape.hxx>

#include <bit>       // endian, byteswap()
#include <cstring>   // memcpy(), memcmp(), memset()
#include <algorithm> // min()

#include <unicode/utf8.h>
#include <unicode/uchar.h>

#include <libcanvas/font-raster.hxx>
#include <libcanvas/font-fallback.hxx>

using namespace std;

namespace canvas
{
  namespace
  {
    inline uint64_t
    load64 (const char* p) noexcept
    {
      uint64_t v;
      memcpy (&v, p, 8);

      if constexpr (endian::native == endian::big)
        v = byteswap (v);

      return v;
    }

    inline uint64_t
    load32 (const char* p) noexcept
    {
      uint32_t v;
      memcpy (&v, p, 4);

      if constexpr (endian::native == endian::big)
        v = byteswap (v);

      return v;
    }
  }

  uint64_t
  hash_run (uint32_t face, const char* text, uint32_t size) noexcept
  {
    // A word at a time, each mixed in with a multiply and a shift, and what
    // is left of a string (which never reads outside it) as one last word:
    // its last eight bytes (overlapping what was hashed) for a string of
    // eight or more, its first and last four for one of four or more, and
    // three of its bytes for a shorter one. These are fixed size loads,
    // where a copy of a size known only at run time would be a call.
    //
    uint64_t h ((0x9e3779b97f4a7c15ull ^ size) + face);

    auto mix = [] (uint64_t h, uint64_t w)
    {
      h = (h ^ w) * 0xbf58476d1ce4e5b9ull;
      return h ^ (h >> 29);
    };

    if (size >= 8)
    {
      uint32_t i (0);
      for (; i + 8 <= size; i += 8)
        h = mix (h, load64 (text + i));

      if (i != size)
        h = mix (h, load64 (text + size - 8));
    }
    else if (size >= 4)
      h = mix (h, load32 (text) | load32 (text + size - 4) << 32);
    else if (size != 0)
    {
      auto byte = [text] (uint32_t i)
      {
        return static_cast<uint64_t> (static_cast<unsigned char> (text[i]));
      };

      h = mix (h, byte (0) << 16 | byte (size >> 1) << 8 | byte (size - 1));
    }

    return h ^ (h >> 32);
  }

  namespace
  {
    // Find the run kept for a string in a face. Return its index or
    // UINT32_MAX.
    //
    uint32_t
    find_run (const font_runs& rs,
              uint64_t h,
              uint32_t face,
              const char* text,
              uint32_t size) noexcept
    {
      for (uint32_t s (static_cast<uint32_t> (h >> (64 - font_run_bits)));;
           s = (s + 1) & (font_run_slots - 1))
      {
        uint32_t v (rs.slots[s]);

        if (v == 0)
          return UINT32_MAX;

        uint32_t i (v - 1);

        if (rs.hash[i] == h          &&
            rs.face[i] == face       &&
            rs.text_size[i] == size  &&
            memcmp (rs.text + rs.text_begin[i], text, size) == 0)
          return i;
      }
    }

    // Forget every run kept.
    //
    void
    clear_runs (font_runs& rs) noexcept
    {
      memset (rs.slots, 0, sizeof (rs.slots));

      rs.count      = 0;
      rs.text_used  = 0;
      rs.glyph_used = 0;
    }

    // Keep the run shaping a string in a face gave. If there is no room for
    // it, forget every run kept first (which is cheaper than finding out
    // which are still wanted, and only happens when an interface shows
    // much more text than it did).
    //
    void
    keep_run (font_runs& rs,
              uint64_t h,
              uint32_t face,
              const char* text,
              uint32_t size,
              const shaped_glyph* glyphs,
              uint32_t count,
              float width) noexcept
    {
      // A run that could never fit isn't kept at all.
      //
      if (size > font_run_text || count > font_run_glyphs)
        return;

      if (rs.count == font_max_runs                   ||
          font_run_text - rs.text_used < size         ||
          font_run_glyphs - rs.glyph_used < count)
        clear_runs (rs);

      uint32_t i (rs.count++);

      rs.hash[i]        = h;
      rs.face[i]        = static_cast<uint8_t> (face);
      rs.text_begin[i]  = rs.text_used;
      rs.text_size[i]   = size;
      rs.glyph_begin[i] = rs.glyph_used;
      rs.glyph_count[i] = count;
      rs.width[i]       = width;

      memcpy (rs.text + rs.text_used, text, size);
      memcpy (rs.glyphs + rs.glyph_used, glyphs, count * sizeof (*glyphs));

      rs.text_used  += size;
      rs.glyph_used += count;

      // Note that the table is never more than half full (font_max_runs),
      // so there is always an empty slot to stop at.
      //
      uint32_t s (static_cast<uint32_t> (h >> (64 - font_run_bits)));
      while (rs.slots[s] != 0)
        s = (s + 1) & (font_run_slots - 1);

      rs.slots[s] = i + 1;
    }

    // Return true if a character goes with the one before it, whichever
    // face that is in: an accent, a joiner, a variation selector, an emoji
    // modifier, or a tag (all of which break as Extend, ZWJ, or
    // SpacingMark).
    //
    inline bool
    attached (int32_t cp) noexcept
    {
      int32_t b (u_getIntPropertyValue (cp, UCHAR_GRAPHEME_CLUSTER_BREAK));
      return b == U_GCB_EXTEND || b == U_GCB_ZWJ || b == U_GCB_SPACING_MARK;
    }

    // Return true if a character is to be an emoji: one presented as such
    // by default, or one followed by U+FE0F, which asks for that (as a
    // keycap's digit is). The character is cp, and the next one starts at
    // offset e of the n bytes of the string.
    //
    inline bool
    wants_emoji (const uint8_t* s, int32_t n, int32_t e, int32_t cp)
      noexcept
    {
      if (cp >= 0x80 && u_hasBinaryProperty (cp, UCHAR_EMOJI_PRESENTATION))
        return true;

      return e + 2 < n                                             &&
             s[e] == 0xef && s[e + 1] == 0xb8 && s[e + 2] == 0x8f &&
             u_hasBinaryProperty (cp, UCHAR_EMOJI);
    }

    // What shaping a string has given so far: the records written, those
    // there was no room for, and the pen.
    //
    struct shaping
    {
      shaped_glyph* out;
      uint32_t      capacity;
      uint32_t      count;
      uint32_t      dropped;
      float         pen;
    };

    // Shape the bytes [begin, end) of a string in one face, its glyphs set
    // on the baseline at ascent, continuing what was shaped so far. The
    // whole string is given to HarfBuzz as the context the run is shaped
    // in.
    //
    void
    shape_run (font_library& l,
               uint32_t face,
               float ascent,
               const char* text,
               uint32_t size,
               uint32_t begin,
               uint32_t end,
               shaping& r) noexcept
    {
      LIBCANVAS_PRE (face < l.faces.count);
      LIBCANVAS_PRE (begin <= end && end <= size);

      const font_faces& fs (l.faces);
      hb_buffer_t*      b (l.shaping);

      // HarfBuzz's values are in 26.6 at the size the face is set to,
      // which for one of fixed sizes is then scaled to the size asked for.
      //
      const float    unit (fs.scale[face] / 64.0f);
      const uint32_t color ((fs.flags[face] & face_color) != 0
                            ? texel_color
                            : 0);

      // Reuse the library buffer. Resetting it discards the previous run
      // while retaining the storage HarfBuzz has already grown.
      //
      // We don't carry script or direction in the text API at present, so
      // HarfBuzz infers them from the text, which gives the expected result
      // for the usual case.
      //
      hb_buffer_reset (b);
      hb_buffer_add_utf8 (b,
                          text,
                          static_cast<int> (size),
                          begin,
                          static_cast<int> (end - begin));
      hb_buffer_guess_segment_properties (b);

      // After shaping, codepoint in the info array is a glyph index in this
      // face. The position array beside it tells us how to move the pen and
      // how this particular glyph is offset from that pen.
      //
      hb_shape (fs.hb[face], b, nullptr, 0);

      const uint32_t             n (hb_buffer_get_length (b));
      const hb_glyph_info_t*     gi (hb_buffer_get_glyph_infos (b, nullptr));
      const hb_glyph_position_t* gp (
        hb_buffer_get_glyph_positions (b, nullptr));

      for (uint32_t i (0); i != n; ++i)
      {
        // This may be the first occurrence of the glyph, in which case it
        // is rasterized into its atlas first.
        //
        const glyph_entry* g (rasterize_glyph (l, face, gi[i].codepoint));

        // Only bitmaps become records. In particular, a space gets its
        // advance without one. The same happens if rasterization failed or
        // the atlas was full.
        //
        // Note that we keep walking when there is no more room for records,
        // since the caller still needs the width of the whole string.
        //
        if (g != nullptr && g->w != 0)
        {
          if (r.count == r.capacity)
            ++r.dropped;
          else
          {
            // The left edge of the bitmap is the pen plus HarfBuzz's
            // shaping offset and FreeType's bitmap bearing. Its top is the
            // baseline (at ascent, which is the face asked for's, whichever
            // face this glyph is in) less the offset and FreeType's distance
            // from the baseline to the top of the bitmap, since the
            // element's coordinates start at the top of the line and y
            // grows downwards.
            //
            float x (r.pen +
                     static_cast<float> (gp[i].x_offset) * unit +
                     static_cast<float> (g->left));

            float y (ascent -
                     static_cast<float> (gp[i].y_offset) * unit -
                     static_cast<float> (g->top));

            r.out[r.count++] =
              shaped_glyph {x,
                            y,
                            static_cast<float> (g->w),
                            static_cast<float> (g->h),
                            texel (g->u, g->v),
                            texel (g->u + g->w, g->v + g->h) | color};
          }
        }

        r.pen += static_cast<float> (gp[i].x_advance) * unit;
      }
    }
  }

  uint32_t
  font_shape (font_library* l,
              font_id id,
              const char* text,
              uint32_t size,
              shaped_glyph* out,
              uint32_t capacity,
              text_extent& extent) noexcept
  {
    LIBCANVAS_PRE (l != nullptr);
    LIBCANVAS_PRE (text != nullptr || size == 0);
    LIBCANVAS_PRE (out != nullptr || capacity == 0);

    // Give every exit a defined extent. With an invalid font there is no
    // line to measure, so both dimensions remain zero.
    //
    extent = text_extent {0.0f, 0.0f};

    if (id.v == 0 || id.v > l->faces.count)
      return 0;

    const uint32_t face (id.v - 1);
    const float    ascent (l->faces.metrics[face].ascent);

    // Once the font is valid, even an empty string has the height of one
    // line. An empty text element needs this since there will be no glyph
    // from which layout could infer it.
    //
    extent = text_extent {0.0f, l->faces.line_box[face]};

    if (size == 0)
      return 0;

    // See if this string was shaped in this face before.
    //
    font_runs&     rs (l->runs);
    const uint64_t h (hash_run (face, text, size));

    if (uint32_t i = find_run (rs, h, face, text, size); i != UINT32_MAX)
    {
      uint32_t n (min (rs.glyph_count[i], capacity));

      memcpy (out, rs.glyphs + rs.glyph_begin[i], n * sizeof (*out));

      extent.width = rs.width[i];
      return n;
    }

    // Shape it. If it is ASCII (most strings are), which every face asked
    // for has, it is one run in that face, without looking for anything to
    // fall back on. Note that the loop is one the compiler vectorizes.
    //
    shaping r {out, capacity, 0, 0, 0.0f};

    uint8_t high (0);
    for (uint32_t i (0); i != size; ++i)
      high |= static_cast<uint8_t> (text[i]);

    if ((high & 0x80) == 0)
      shape_run (*l, face, ascent, text, size, 0, size, r);
    else
    {
      // Shape the runs of characters that one face draws, each character
      // in the face resolved for it (see resolve_face()), except that one
      // that goes with the character before it (see attached()) is in that
      // character's face.
      //
      const uint8_t* s (reinterpret_cast<const uint8_t*> (text));
      const int32_t  n (static_cast<int32_t> (size));

      uint32_t begin (0);
      uint32_t run (UINT32_MAX); // The face of the run so far.

      for (int32_t i (0); i != n;)
      {
        int32_t b (i);
        UChar32 cp;
        U8_NEXT (s, i, n, cp);

        uint32_t f;

        if (cp < 0)                                  // Malformed.
          f = face;
        else if (wants_emoji (s, n, i, cp))
          f = resolve_face (*l, face, cp, true);
        else if (cp < 0x80)
          f = face;
        else if (run != UINT32_MAX && attached (cp))
          f = run;
        else
          f = resolve_face (*l, face, cp, false);

        if (run == UINT32_MAX)
          run = f;
        else if (f != run)
        {
          shape_run (*l, run, ascent, text, size, begin,
                     static_cast<uint32_t> (b), r);

          begin = static_cast<uint32_t> (b);
          run   = f;
        }
      }

      shape_run (*l, run, ascent, text, size, begin, size, r);
    }

    // Keep the run, unless some of its records didn't fit (it would then
    // be kept short).
    //
    if (r.dropped == 0)
      keep_run (rs, h, face, text, size, out, r.count, r.pen);

    // Use the final pen for the width. This is also why the runs keep
    // advancing through glyphs for which no record was written.
    //
    extent.width = r.pen;
    return r.count;
  }
}
