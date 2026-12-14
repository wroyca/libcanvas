#include <libcanvas/font.hxx>

using namespace std;

namespace canvas
{
  // Attaching a shaped run to an element says nothing about which font engine
  // shaped it. It is expressed entirely in terms of font_shape() and the
  // frame, so it lives beside the atlas rather than being written out once
  // per backend.
  //
  void
  font_equip_text (font_library* l,
                   frame* f,
                   uint32_t element,
                   font_id id,
                   const char* utf8,
                   uint32_t size) noexcept
  {
    // Shape straight into the unused end of the frame array. The resulting
    // run is already where the frame wants to keep it and therefore never
    // needs an intermediate allocation or copy.
    //
    // size is a conservative bound here since one input byte cannot require
    // more than one output glyph in the shaping result we store. The actual
    // count returned below is normally smaller, especially for multibyte
    // UTF-8 and glyphs with no bitmap.
    //
    if (f->shaped_count + size > f->shaped_capacity)
      frame_overflow ("glyphs");

    text_extent e {};

    uint32_t n (
      font_shape (l,
                  id,
                  utf8,
                  size,
                  f->shaped + f->shaped_count,
                  f->shaped_capacity - f->shaped_count,
                  e));

    // equip_text() records the text and extent. Give it the same address at
    // which the shaped run was just produced so every part of the element
    // refers to the frame's final storage from the start.
    //
    equip_text (f,
                element,
                utf8,
                size,
                e,
                f->shaped + f->shaped_count,
                0);

    // shaped_count still names the beginning of this run. Save that slice
    // before advancing it to the first free glyph for the next element.
    //
    f->text_run[element] = text_ref {f->shaped_count, n};

    f->shaped_count += n;
  }
}
