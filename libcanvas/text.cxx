#include <libcanvas/text.hxx>

#include <cstdint> // INT32_MAX, UINT16_MAX, UINT32_MAX

#include <unicode/utf8.h>

using namespace std;

namespace canvas
{
  // The boundary walks and the decoder are ICU's (unicode/utf8.h). Its
  // macros work in int32_t offsets and UChar32 values, which our interface
  // keeps out of sight: the offsets fit since a frame's text reservation is
  // far below INT32_MAX (and we check), and a decoded value is never
  // negative.
  //
  uint32_t
  utf8_count (const uint8_t* p, uint32_t size) noexcept
  {
    LIBCANVAS_PRE (size <= INT32_MAX);

    // Count the steps of a forward walk rather than the bytes that aren't
    // continuations. That way a malformed sequence counts the same as it does
    // for utf8_next() and utf8_decode(), that is, as one replacement
    // character per maximal subpart.
    //
    int32_t n (static_cast<int32_t> (size));
    uint32_t r (0);

    for (int32_t i (0); i != n; ++r)
      U8_FWD_1 (p, i, n);

    return r;
  }

  uint32_t
  utf8_floor (const uint8_t* p, uint32_t size, uint32_t offset) noexcept
  {
    LIBCANVAS_PRE (size <= INT32_MAX);

    // size itself is a valid boundary (the one past the last character). Also
    // clamp anything beyond it since there is obviously no byte there for us
    // to inspect.
    //
    if (offset >= size)
      return size;

    // The offset may point somewhere in the middle of a character (for
    // example, after converting a mouse position into a byte offset). In this
    // case back up to the beginning of that character.
    //
    int32_t i (static_cast<int32_t> (offset));
    U8_SET_CP_START (p, 0, i);

    return static_cast<uint32_t> (i);
  }

  uint32_t
  utf8_next (const uint8_t* p, uint32_t size, uint32_t offset) noexcept
  {
    LIBCANVAS_PRE (size <= INT32_MAX);

    // Keep the end sticky. This lets a caller repeatedly use utf8_next()
    // without having to special-case reaching the end itself.
    //
    if (offset >= size)
      return size;

    int32_t i (static_cast<int32_t> (offset));
    U8_FWD_1 (p, i, static_cast<int32_t> (size));

    return static_cast<uint32_t> (i);
  }

  uint32_t
  utf8_prev (const uint8_t* p, uint32_t offset) noexcept
  {
    LIBCANVAS_PRE (offset <= INT32_MAX);

    // Bail out at the beginning, where there is no previous character.
    //
    if (offset == 0)
      return 0;

    int32_t i (static_cast<int32_t> (offset));
    U8_BACK_1 (p, 0, i);

    return static_cast<uint32_t> (i);
  }

  uint32_t
  utf8_decode (const uint8_t* p, uint32_t size, uint32_t* offset) noexcept
  {
    LIBCANVAS_PRE (size <= INT32_MAX);
    LIBCANVAS_PRE (*offset < size);

    // Note that U8_NEXT_OR_FFFD() reports a malformed sequence as U+FFFD
    // rather than as a negative value, so the result is always a valid code
    // point.
    //
    int32_t i (static_cast<int32_t> (*offset));
    UChar32 c;
    U8_NEXT_OR_FFFD (p, i, static_cast<int32_t> (size), c);

    *offset = static_cast<uint32_t> (i);
    return static_cast<uint32_t> (c);
  }

  uint32_t
  text_wrap (const uint32_t* width,
             const uint16_t* columns,
             uint32_t count,
             uint32_t space,
             uint32_t max_width,
             uint32_t max_columns,
             uint16_t* first,
             uint32_t capacity) noexcept
  {
    LIBCANVAS_PRE (count <= UINT16_MAX);
    LIBCANVAS_PRE (count == 0 || (width != nullptr && columns != nullptr));
    LIBCANVAS_PRE (capacity != 0 && first != nullptr);
    LIBCANVAS_PRE (max_columns <= UINT16_MAX);

    if (count == 0)
      return 0;

    first[0] = 0;

    if (capacity == 1)
      return 1;

    // A line is extended by a word for as long as the result fits, and
    // otherwise a new one is started with it. A break is frequent (one in
    // every handful of words) but not predictably so, so the loop doesn't
    // branch on it: the next line's first word is written on every step
    // (where it is overwritten until a break keeps it), the count of lines
    // is bumped by whether it broke, and what is carried over is selected
    // with a conditional move. The one branch left, out of capacity, is
    // taken at most once (which is also what keeps the write in bounds).
    //
    // What each step waits on is the previous one's line, so the line is
    // kept short to update: both of its measures packed in one word, the
    // width in the low wrap_width_bits and the columns above, each counted
    // up from its limit's distance below a guard bit at its top, which is
    // then set once the measure is past the limit. That makes a step an
    // addition (of the word, packed the same, and the space before it,
    // which is added up off the chain), a test of the guard bits, and a
    // conditional move: three cycles.
    //
    // A field is wide enough that it never carries into the next: what
    // it counts from is never negative (a limit is at most its guard),
    // and what it gets to is at most a word past the limit (a line that
    // reached it is broken), from a start that may be a word past it
    // already (a word wider than a line), which for 32-bit widths and
    // 16-bit columns is below twice the guard.
    //
    constexpr uint32_t wrap_width_bits   (35);
    constexpr uint32_t wrap_columns_bits (19);

    constexpr uint64_t gw (uint64_t (1) << (wrap_width_bits - 1));
    constexpr uint64_t gc (uint64_t (1) << (wrap_columns_bits - 1));
    constexpr uint64_t guards (gw | gc << wrap_width_bits);

    static_assert (wrap_width_bits + wrap_columns_bits <= 64);
    static_assert (gw > 3 * uint64_t (UINT32_MAX));
    static_assert (gc > 3 * uint64_t (UINT16_MAX) + 1);

    const uint64_t limit ((gw - 1 - max_width) |
                          (gc - 1 - max_columns) << wrap_width_bits);
    const uint64_t step  (uint64_t (space) |
                          uint64_t (1) << wrap_width_bits);

    auto pack = [width, columns] (uint32_t i) noexcept
    {
      return uint64_t (width[i]) | uint64_t (columns[i]) << wrap_width_bits;
    };

    uint32_t n (1);
    uint64_t l (limit + pack (0));

    for (uint32_t i (1); i != count; ++i)
    {
      const uint64_t p (pack (i));
      const uint64_t e (l + (p + step));
      const uint64_t g (e & guards);

      l = g != 0 ? limit + p : e;

      // Count the break from the guard bits rather than from the flags
      // the test leaves, which GCC would otherwise test again for (after
      // the count overwrites them), a cycle more on the chain.
      //
      first[n] = static_cast<uint16_t> (i);
      n += static_cast<uint32_t> ((g >> (wrap_width_bits - 1) |
                                   g >> (wrap_width_bits +
                                         wrap_columns_bits - 1)) & 1);

      if (n == capacity)
        break;
    }

    return n;
  }

  uint32_t
  fixed_font_shape (const fixed_font& f,
                    const uint8_t* p,
                    uint32_t size,
                    uint32_t uv0,
                    uint32_t uv1,
                    shaped_glyph* out,
                    uint32_t capacity) noexcept
  {
    // There isn't really any shaping to do for this font. Every character
    // gets the same advance and the same glyph rectangle, so all we need to
    // produce is one record for every UTF-8 character that fits into out.
    //
    // We still walk by UTF-8 boundaries, of course. Advancing by bytes would
    // make a multi-byte character occupy several cells.
    //
    uint32_t n (0);
    uint32_t o (0);

    while (o != size && n != capacity)
    {
      // Since the advance is fixed, the position of a glyph depends only on
      // how many glyphs precede it. There is no pen position to carry from
      // one iteration to the next.
      //
      // The vertical extent is the font box from ascent through descent. uv0
      // and uv1 already identify the image we are going to draw, so there is
      // nothing character-specific left to resolve here.
      //
      out[n] = shaped_glyph {static_cast<float> (n) * f.advance,
                             0.0f,
                             f.advance,
                             f.metrics.ascent + f.metrics.descent,
                             uv0,
                             uv1};

      ++n;

      // Move to the next character. Note that this path doesn't need the code
      // point itself; the boundary is all that changes the fixed-font output.
      //
      o = utf8_next (p, size, o);
    }

    // n is also the number of initialized entries in out. In particular, this
    // can be less than the number of characters if the caller supplied a
    // smaller output buffer.
    //
    return n;
  }

  text_extent
  fixed_font_measure (const fixed_font& f,
                      const uint8_t* p,
                      uint32_t size) noexcept
  {
    // Measurement is the same fixed-cell arithmetic as shaping without
    // actually writing the glyph records. Every character contributes one
    // advance and a line always has the font's line height.
    //
    // Note that utf8_count() only has to find the boundaries for this
    // purpose, which is why we don't decode the string first.
    //
    return text_extent {
      f.advance * static_cast<float> (utf8_count (p, size)),
      f.metrics.line_height};
  }
}
