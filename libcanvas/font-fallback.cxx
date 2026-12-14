#include <libcanvas/font-fallback.hxx>

#include <cstring> // strlen()

#include <libcanvas/key.hxx>
#include <libcanvas/font-source.hxx>

using namespace std;

namespace canvas
{
  namespace
  {
    // Return true if a face has a character.
    //
    inline bool
    has_char (const font_library& l, uint32_t f, int32_t cp) noexcept
    {
      return FT_Get_Char_Index (l.faces.ft[f],
                                static_cast<FT_ULong> (cp)) != 0;
    }

    // Open the face of a font the machine's fonts found at a size, or find
    // it opened. Return its index or UINT32_MAX if it can't be opened.
    //
    uint32_t
    open_match (font_library& l,
                const font_file& m,
                float pixel_size) noexcept
    {
      // The file and the face in it are what name a face found by fallback,
      // as the description does one asked for (see font_load()).
      //
      const char* p (m.path);
      const int   index (m.index);
      uint64_t    name (key_mix (key_text (key_root, p, strlen (p)),
                                 static_cast<uint64_t> (index)).v);

      if (uint32_t i = find_face (l,
                                  name,
                                  static_cast<uint32_t> (pixel_size + 0.5f));
          i != UINT32_MAX)
        return i;

      FT_Face ft (nullptr);
      if (FT_New_Face (l.ft, p, index, &ft) != 0)
        return UINT32_MAX;

      return add_face (l, ft, name, pixel_size);
    }

    // Find a face for a character that a primary and its fallbacks don't
    // have: the first of the fonts the machine has for it (in the
    // primary's family, if it can) that has it and isn't a color one,
    // which becomes another of the primary's fallbacks. Return its index or
    // UINT32_MAX if there is none, or no room for another fallback.
    //
    uint32_t
    find_fallback (font_library& l, uint32_t primary, int32_t cp) noexcept
    {
      font_faces& fs (l.faces);

      if (fs.fallback_count[primary] == font_max_fallbacks)
        return UINT32_MAX;

      // Ask for the character, preferring the primary's family.
      //
      font_file      ms[8];
      const uint32_t n (font_source_fallbacks (fs.ft[primary]->family_name,
                                               cp,
                                               ms,
                                               8));

      // Take the first that has it. Note that a font can say it has a
      // character and still map it to no glyph, so we take FreeType's
      // word for it.
      //
      uint32_t r (UINT32_MAX);

      for (uint32_t i (0); i != n && r == UINT32_MAX; ++i)
      {
        uint32_t f (open_match (l, ms[i], fs.size[primary]));

        if (f != UINT32_MAX && f != primary && has_char (l, f, cp))
          r = f;
      }

      if (r != UINT32_MAX)
        fs.fallbacks[primary][fs.fallback_count[primary]++] =
          static_cast<uint8_t> (r);

      return r;
    }

    // Find the emoji face (see font_load_emoji()) at a primary's size if it
    // has a character. Return its index or UINT32_MAX.
    //
    uint32_t
    find_emoji (font_library& l, uint32_t primary, int32_t cp) noexcept
    {
      if (l.emoji.bytes == nullptr)
        return UINT32_MAX;

      font_id e (font_load_memory (&l, l.emoji, l.faces.size[primary]));

      return e.v != 0 && has_char (l, e.v - 1, cp) ? e.v - 1 : UINT32_MAX;
    }
  }

  uint32_t
  resolve_face (font_library& l,
                uint32_t primary,
                int32_t cp,
                bool emoji) noexcept
  {
    LIBCANVAS_PRE (primary < l.faces.count);
    LIBCANVAS_PRE (cp >= 0 && cp <= 0x10ffff);

    font_resolution& rs (l.resolution);

    // See if it was resolved before. The key is unique: the character takes
    // 21 bits, the emoji flag one, and the primary (under 64) the rest.
    //
    const uint32_t key ((primary << 22 | uint32_t (emoji) << 21 |
                         static_cast<uint32_t> (cp)) + 1);

    uint32_t s ((key * 0x9e3779b1u) >> (32 - font_resolution_bits));

    for (;; s = (s + 1) & (font_resolution_slots - 1))
    {
      uint32_t k (rs.keys[s]);

      if (k == key)
      {
        uint8_t f (rs.faces[s]);
        return f != font_resolved_none ? f : primary;
      }

      if (k == 0)
        break;
    }

    // Resolve it, in the order documented in the header.
    //
    const font_faces& fs (l.faces);

    uint32_t r (emoji ? find_emoji (l, primary, cp) : UINT32_MAX);

    if (r == UINT32_MAX && has_char (l, primary, cp))
      r = primary;

    for (uint32_t i (0);
         r == UINT32_MAX && i != fs.fallback_count[primary];
         ++i)
    {
      if (has_char (l, fs.fallbacks[primary][i], cp))
        r = fs.fallbacks[primary][i];
    }

    if (r == UINT32_MAX)
      r = find_fallback (l, primary, cp);

    if (r == UINT32_MAX && !emoji)
      r = find_emoji (l, primary, cp);

    // Keep it, while the table has room.
    //
    if (rs.count < font_resolution_slots / 2)
    {
      rs.keys[s]  = key;
      rs.faces[s] = r != UINT32_MAX
                    ? static_cast<uint8_t> (r)
                    : font_resolved_none;
      ++rs.count;
    }

    return r != UINT32_MAX ? r : primary;
  }
}
