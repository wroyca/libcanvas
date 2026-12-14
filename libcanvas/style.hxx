#pragma once

#include <libcanvas/types.hxx>

namespace canvas
{
  // Style.
  //
  // How an element looks, held as frame data like everything else. There is
  // no style object, no inheritance chain, and nothing to query at draw time.
  //
  // An element stores a two byte index into the frame's style array. The
  // reason this works well is that while a frame can have thousands of
  // elements, it normally only has a small number of distinct appearances. So
  // most elements end up referring to one of the same few records and the
  // larger style stays out of the per-element arrays.
  //
  // This also means that a style is nothing but its fields: two styles with
  // equal fields are, as far as the frame is concerned, the same style and
  // share a table entry.
  //

  // A color, one byte per channel.
  //
  // Byte order in memory is red, green, blue, alpha, which is what
  // VK_FORMAT_R8G8B8A8_UNORM expects. Getting this wrong produces a plausible
  // looking but wrong palette instead of something that immediately falls
  // over, so keep the packing here in sync with the renderer.
  //
  constexpr uint32_t
  rgba (uint32_t r, uint32_t g, uint32_t b, uint32_t a = 255) noexcept
  {
    // Put red in the low byte and work our way up to alpha. Since all the
    // machines we draw on are little endian, this gives us R, G, B, A when
    // the word is looked at as four bytes.
    //
    // Note that we don't mask the arguments. They are channel values and are
    // expected to already be in the 0..255 range.
    //
    return r | (g << 8) | (b << 16) | (a << 24);
  }

  constexpr uint32_t color_transparent (0);

  inline uint32_t
  color_red (uint32_t c) noexcept
  {
    // Red is the first byte, so there is nothing to shift.
    //
    return c & 0xff;
  }

  inline uint32_t
  color_green (uint32_t c) noexcept
  {
    // Move green into the low byte and discard what follows it.
    //
    return (c >> 8) & 0xff;
  }

  inline uint32_t
  color_blue (uint32_t c) noexcept
  {
    // Same thing for blue, two bytes further up.
    //
    return (c >> 16) & 0xff;
  }

  inline uint32_t
  color_alpha (uint32_t c) noexcept
  {
    // Alpha is the last byte, so shifting it down already leaves the value we
    // want.
    //
    return c >> 24;
  }

  // Scale a color's alpha by a fraction, which is how an opacity applied to
  // a whole subtree reaches each of its elements.
  //
  inline uint32_t
  color_fade (uint32_t c, float f) noexcept
  {
    // The RGB part doesn't participate in opacity, so all we have to do here
    // is extract alpha, scale it, and put it back.
    //
    // Add half before converting back to an integer since for the usual
    // non-negative opacity values we want rounding, not truncation. This may
    // look unimportant for one color but the difference becomes noticeable
    // once opacity has been propagated through several levels.
    //
    uint32_t a (static_cast<uint32_t> (static_cast<float> (color_alpha (c)) *
                                       f + 0.5f));

    // Note that f can leave us above a byte. Clamp that case here and then
    // replace only the alpha byte, so the color itself is untouched.
    //
    return (c & 0x00ffffff) | ((a > 255 ? 255 : a) << 24);
  }

  // The four corner radii, one byte each, in the order top left, top right,
  // bottom left, bottom right.
  //
  // A byte covers the radii we use for interface rectangles and gets all four
  // corners into one word. So, much like color above, we have a small packed
  // value that can simply travel with the rest of the style.
  //
  constexpr uint32_t
  corners (uint32_t tl, uint32_t tr, uint32_t bl, uint32_t br) noexcept
  {
    // Use the same low-byte-first convention as rgba(). The renderer unpacks
    // this word using the same shifts, so the two have to agree.
    //
    return tl | (tr << 8) | (bl << 16) | (br << 24);
  }

  constexpr uint32_t
  corners (uint32_t all) noexcept
  {
    // The all-equal case is common enough to be convenient, and going through
    // the four-corner form keeps the packing in one place.
    //
    return corners (all, all, all, all);
  }

  // Scale each of the four packed corner radii, rounding to the nearest
  // pixel and clamping to what a byte holds.
  //
  // This runs for every style a frame appends, so the four corners are
  // independent lanes without a branch: the clamp is a select (minss).
  //
  constexpr uint32_t
  corners_scaled (uint32_t c, float k) noexcept
  {
    auto corner = [c, k] (uint32_t s) -> uint32_t
    {
      float v (static_cast<float> ((c >> s) & 0xff) * k + 0.5f);
      return static_cast<uint32_t> (v < 255.0f ? v : 255.0f) << s;
    };

    return corner (0) | corner (8) | corner (16) | corner (24);
  }

  enum : uint32_t
  {
    // The background runs from background to background_alt across the
    // element instead of using one flat color.
    //
    style_gradient = 1u << 0,

    // A shadow is cast beneath the element.
    //
    style_shadow = 1u << 1
  };

  // How one element looks.
  //
  // Keep this as a plain record. A style is written into frame storage and
  // then consumed by the later passes, with no lifetime or behavior attached
  // to the record itself.
  //
  struct style
  {
    uint32_t background;
    uint32_t background_alt;
    uint32_t border;
    uint32_t text;
    uint32_t corner;
    float    border_width;
    float    opacity;
    uint32_t flags;
  };

  // We rely on styles staying small enough for the indirection above to be
  // worthwhile, so catch accidental growth here. At the moment this is eight
  // words and fits neatly in 32 bytes.
  //
  static_assert (sizeof (style) == 32);

  // Nothing drawn. An element that says nothing about its appearance
  // contributes no geometry, which is what a container that exists only to
  // arrange its children should do.
  //
  // There is a small detail here with text. White is the useful neutral value
  // for it even though the style itself has no background, and opacity starts
  // at one so using style_none as the starting point doesn't make anything
  // subsequently added to the element disappear.
  //
  constexpr style style_none {color_transparent,
                              color_transparent,
                              color_transparent,
                              rgba (255, 255, 255),
                              0,
                              0.0f,
                              1.0f,
                              0};

  inline bool
  style_equal (const style& a, const style& b) noexcept
  {
    // This is used when looking for a style that is already in the frame's
    // table. Compare the actual fields since those are what define the style
    // and, as a bonus, this doesn't make equality depend on whatever padding
    // the structure may acquire if its layout changes.
    //
    // Note also that the float comparison is exact. These aren't results of a
    // numerical calculation that we are trying to consider "close enough".
    // They are the values written into two style records and we only want to
    // reuse the entry if those values are actually the same.
    //
    return a.background == b.background &&
           a.background_alt == b.background_alt &&
           a.border == b.border &&
           a.text == b.text &&
           a.corner == b.corner &&
           a.border_width == b.border_width &&
           a.opacity == b.opacity &&
           a.flags == b.flags;
  }

  // Return true if a style puts anything on the screen behind its element's
  // text.
  //
  inline bool
  style_draws (const style& s) noexcept
  {
    // This is mostly the cheap way of deciding whether the draw compiler has
    // to bother producing a rectangle for the element. Either background can
    // make that rectangle visible, while a border only does so if it has both
    // some alpha and some width.
    //
    // Note that we check background_alt even if style_gradient isn't set.
    // This test is only about whether the style contains something drawable.
    // The draw pass is where the flag is interpreted.
    //
    return color_alpha (s.background) != 0 ||
           color_alpha (s.background_alt) != 0 ||
           (color_alpha (s.border) != 0 && s.border_width > 0.0f);
  }
}
