#pragma once

#include <libcanvas/types.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Text in the core.
  //
  // There are really two bits of text information that the core needs to
  // carry around: the bytes that make up the string and the space the string
  // occupies once it has been shaped. With no more than that, building and
  // laying out a frame does not involve calling back into a font
  // implementation.
  //
  // UTF-8 is the one place where we do have to know something about the
  // contents of the string. Editing, hit testing, and similar operations
  // produce byte offsets and occasionally we have to move one of those onto a
  // character boundary. For that we provide the small helpers below. They
  // stop there; turning characters into glyphs belongs to the font layer.
  //

  // The space occupied by a piece of text.
  //
  // This is the result that layout cares about. In particular, it doesn't
  // matter to layout how many glyphs produced this extent or which font
  // produced them. By the time the value reaches the frame both questions
  // have already been answered.
  //
  struct text_extent
  {
    float width;
    float height;
  };

  static_assert (sizeof (text_extent) == 8);

  // Vertical metrics of a font at one size.
  //
  // These are kept with the font information since the baseline used by
  // layout and the placement used by drawing must come from the same numbers.
  // If the two sides were allowed to derive these independently, text could
  // measure correctly and still end up drawn a few pixels away from where
  // layout thought it was.
  //
  struct font_metrics
  {
    float ascent;
    float descent;
    float line_height;
  };

  // A font identifier.
  //
  // This is only an identifier. The font layer is free to keep whatever
  // object or cache it needs behind it, while the core only stores the value
  // and compares it when necessary.
  //
  // Note that keeping the handle opaque also means there is no accidental
  // path from frame processing back into the font implementation.
  //
  struct font_id
  {
    uint32_t v;
  };

  inline bool
  font_equal (font_id a, font_id b) noexcept
  {
    return a.v == b.v;
  }

  // The identifier that names no font.
  //
  // Zero is reserved for this purpose so a value-initialized font_id also has
  // the useful "no font" meaning.
  //
  constexpr font_id font_none {0};

  // UTF-8.
  //
  // Most of what we need to do with UTF-8 here is move between byte offsets
  // without splitting a character, and occasionally decode one. All of it is
  // done by ICU, which also decides what malformed input means: each maximal
  // subpart of an ill-formed sequence (as the Unicode Standard defines it)
  // is one character, decoded as U+FFFD. The functions below agree on this,
  // so counting, walking, and decoding the same bytes always see the same
  // characters.
  //
  // Offsets are byte offsets and size must not exceed INT32_MAX, which is
  // what ICU works in.
  //

  // Count the UTF-8 characters in a byte string.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  utf8_count (const uint8_t*, uint32_t size) noexcept;

  // Return the character boundary at or before offset.
  //
  // This is useful for offsets that come from something which knows about
  // byte positions but not UTF-8 boundaries. If offset happens to point into
  // a multi-byte character, we walk back to its first byte before the caller
  // uses it to index the text.
  //
  // An offset at or beyond size is clamped to size, which is itself the
  // boundary immediately after the last character.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  utf8_floor (const uint8_t*, uint32_t size, uint32_t offset) noexcept;

  // Return the character boundary after offset, or size if offset is at or
  // beyond it.
  //
  // offset is expected to name the beginning of a character.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  utf8_next (const uint8_t*, uint32_t size, uint32_t offset) noexcept;

  // Return the character boundary before offset, or zero if offset is zero.
  //
  // offset is expected to be a boundary.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  utf8_prev (const uint8_t*, uint32_t offset) noexcept;

  // Decode the character beginning at offset and advance offset past it.
  //
  // Malformed input produces U+FFFD and consumes its maximal subpart, which
  // is at least one byte and never a byte that could begin the next valid
  // character. So the decoder always makes progress and recovers at the
  // first well-formed character that follows.
  //
  // The function never reads beyond size.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  utf8_decode (const uint8_t*, uint32_t size, uint32_t* offset) noexcept;

  // Wrapping.
  //
  // A paragraph is wrapped by breaking it into lines between its words,
  // each line taking as many of the words as fit, which is what a reader
  // expects of text that isn't typeset (no hyphens, no balancing). The
  // words come measured, a width and a count of characters each, so that
  // wrapping again at another width (as a window is resized, say) is a
  // pass over a few numbers rather than over the font.
  //
  // A line is at most max_width wide and max_columns characters long,
  // counting a space between two words as space wide and one character.
  // A word wider than a whole line still gets a line, with nothing else on
  // it (cutting it short is then up to the caller). Note that a max_width of
  // UINT32_MAX is out of reach of any practical line, which is how a
  // paragraph is wrapped by its length alone.
  //
  // The widths are integers in a unit of the caller's choosing, normally
  // 26.6 fixed point pixels as FreeType's are (see text_fixed()). Integers
  // rather than floats since the sum a line accumulates is what each word
  // waits on, and an integer addition takes one cycle where a float one
  // takes four.
  //
  // Write the index of each line's first word to first, at most capacity
  // of them (the last line written then takes the rest of the words), and
  // return how many were written, which is zero for no words.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  text_wrap (const uint32_t* width,
             const uint16_t* columns,
             uint32_t count,
             uint32_t space,
             uint32_t max_width,
             uint32_t max_columns,
             uint16_t* first,
             uint32_t capacity) noexcept;

  // Convert a width in pixels to 26.6 fixed point (as text_wrap() takes
  // it), rounding to the nearest, with a negative width (or NaN) zero and
  // one past the range (an infinite one, say) UINT32_MAX.
  //
  constexpr uint32_t
  text_fixed (float w) noexcept
  {
    const float f (w * 64.0f + 0.5f);

    return !(f >= 1.0f)        ? 0u
           : f < 4294967040.0f ? static_cast<uint32_t> (f)
           :                     UINT32_MAX;
  }

  // Pack a texel coordinate into one word.
  //
  // Atlas coordinates are sixteen bits per axis. That gives us considerably
  // more range than a practical glyph atlas needs and lets both coordinates
  // travel as a single uint32_t.
  //
  // We use this representation for the two corners below so a shaped glyph
  // doesn't have to carry four separate integers.
  //
  constexpr uint32_t
  texel (uint32_t u, uint32_t v) noexcept
  {
    return u | (v << 16);
  }

  // The atlases glyphs are drawn from: coverage, a byte a texel that the
  // text's color is drawn with, and color, four bytes a texel (BGRA,
  // premultiplied) that are drawn as they are, for a glyph that has its
  // own colors (an emoji).
  //
  enum class atlas_kind: uint8_t
  {
    coverage,
    color
  };

  constexpr uint32_t atlas_kinds (2);

  // Return the bytes of a texel of an atlas of the kind.
  //
  constexpr uint32_t
  atlas_bytes (atlas_kind k) noexcept
  {
    return k == atlas_kind::color ? 4 : 1;
  }

  // The bit of a glyph's high corner (its uv1) that says it is in the color
  // atlas. Atlas coordinates are well under 32768, so the top bit of the
  // high corner's v is free to carry it.
  //
  constexpr uint32_t texel_color (uint32_t (1) << 31);

  // One placed glyph.
  //
  // This is the hand-off between shaping and drawing. The font layer resolves
  // the string into these records once, after which drawing only has to
  // offset the recorded position by the origin of the text run.
  //
  // We keep the resolved geometry here since shaping is not a cheap
  // operation. A real shaper may have to inspect the complete run and consult
  // font tables before it can decide where a glyph belongs. Doing that again
  // from the renderer would put font work back onto the frame path.
  //
  // The representation below is the small piece of data that lets us shape
  // the text once, for measurement, and then draw from the same result
  // rather than shaping it again.
  //
  struct shaped_glyph
  {
    float x;
    float y;
    float w;
    float h;

    // The atlas rectangle as two packed texel corners.
    //
    // Keeping these packed also makes the record match what the drawing side
    // actually needs to upload.
    //
    uint32_t uv0;
    uint32_t uv1;
  };

  static_assert (sizeof (shaped_glyph) == 24);

  // A font with one fixed advance for every character.
  //
  // This is mostly useful for code that wants deterministic text geometry
  // without bringing a font engine into the picture. With a fixed advance the
  // width of a string depends only on its number of characters, which makes
  // expected layout coordinates pleasantly obvious in tests.
  //
  // It also exercises the same contract as a real font: measurement produces
  // an extent and shaping produces positioned glyph records. So the frame and
  // layout code don't need a special testing path.
  //
  struct fixed_font
  {
    float        advance;
    font_metrics metrics;
  };

  // The fixed font used by the headless tests.
  //
  // Eight pixels of advance on a sixteen pixel line keep the rectangles the
  // tests expect small and easy to work out by inspection.
  //
  constexpr fixed_font fixed_font_default {8.0f, {12.0f, 4.0f, 16.0f}};

  // Measure a string with a fixed-advance font.
  //
  // Each UTF-8 character contributes one advance, irrespective of how many
  // bytes were needed to encode it. So the implementation counts character
  // boundaries instead of multiplying by size.
  //
  // The height is the font's line height since this helper represents one
  // unbroken text run.
  //
  LIBCANVAS_SYMEXPORT text_extent
  fixed_font_measure (const fixed_font&,
                      const uint8_t*,
                      uint32_t size) noexcept;

  // Shape a string with a fixed-advance font.
  //
  // There isn't any real glyph selection here. We emit one placed glyph for
  // each UTF-8 character, advancing by the same amount every time, and use
  // the supplied atlas rectangle for every record.
  //
  // That is enough for tests to exercise the complete placement path without
  // making their answer depend on a particular font file or shaping library.
  //
  // Write at most capacity records and return the number written.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  fixed_font_shape (const fixed_font&,
                    const uint8_t*,
                    uint32_t size,
                    uint32_t uv0,
                    uint32_t uv1,
                    shaped_glyph* out,
                    uint32_t capacity) noexcept;
}
