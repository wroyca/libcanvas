#pragma once

#include <libcanvas/frame.hxx>
#include <libcanvas/text.hxx>
#include <libcanvas/types.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Fonts.
  //
  // Using it is simple. We ask for a face by the description the system font
  // matcher understands and at the pixel size at which we are going to draw
  // it. We then shape a string with that face and get back glyph rectangles
  // that already know where they go in the font atlas.
  //
  // There are two pieces of state worth keeping between frames. An opened
  // face is kept since finding and opening it again on every frame would be
  // expensive. And once we have rasterized a glyph, we keep its bitmap in the
  // atlas for the same reason.
  //
  // Note that we don't keep shaped strings here. Shaping happens when text is
  // attached to an element and the result is written into that frame. So once
  // the frame has been built, nothing downstream needs to call back into the
  // font library to find out what a string means or where one of its glyphs
  // should go.
  //
  struct font_library;

  struct font_config
  {
    // Size of one atlas page in texels. The atlas is square, so this is both
    // dimensions.
    //
    // In practice this wants to be large enough that the usual working set of
    // glyphs doesn't immediately force another page while still being a
    // sensible texture size for the renderer.
    //
    uint32_t atlas_size = 1024;

    // Maximum number of pages we are prepared to grow to.
    //
    // This is a limit on retained raster data rather than something that
    // changes from frame to frame. Once a glyph has been handed out from a
    // page, that page and its coordinates have to remain valid for as long as
    // the library does.
    //
    uint32_t atlas_pages = 4;
  };

  // Open a font library.
  //
  // This sets up the system font machinery and reserves the storage that is
  // reused while frames are built. In particular, the glyph atlas belongs to
  // the library rather than to a frame since rasterized glyphs survive from
  // one frame to the next.
  //
  // Return null if we cannot construct a usable library.
  //
  LIBCANVAS_SYMEXPORT font_library*
  font_open (const font_config&) noexcept;

  // Close the library and all the faces that were opened through it.
  //
  // nullptr is allowed. This is also useful to the implementation while
  // unwinding a partially opened library.
  //
  LIBCANVAS_SYMEXPORT void
  font_close (font_library*) noexcept;

  // Find a face by description and open it at the requested pixel size.
  //
  // The description is passed to the machine's fonts (fontconfig, or
  // DirectWrite on Windows, see font-source.hxx), so names such as
  // "sans-serif", "monospace", and "DejaVu Sans:bold" have their usual
  // system meaning. We don't try to duplicate any of those matching rules
  // here.
  //
  // The size is already in pixels. Everything above the font layer also works
  // in pixels. If the application applies display scaling, then the scaled
  // size is what should be passed here.
  //
  // Asking for the same description and size again finds the face that was
  // opened by the first call. An application normally asks for its fonts
  // again while constructing every frame, so a repeated request costs a
  // lookup and not an open.
  //
  // Return font_none if the description cannot be resolved or the face
  // cannot be opened at this size.
  //
  LIBCANVAS_SYMEXPORT font_id
  font_load (font_library*,
             const char* description,
             float pixel_size) noexcept;

  // Open a face for describing a frame: the size is in logical units and
  // the face is opened at that size taken to the frame's physical pixels
  // (see frame::scale). So text is rasterized at the resolution it is
  // presented at rather than stretched, and a change of scale simply opens
  // (or finds) the face at the new size.
  //
  inline font_id
  font_load (font_library* l,
             const frame* f,
             const char* description,
             float size) noexcept
  {
    return font_load (l, description, size * f->scale);
  }

  // A font file held in memory, such as one embedded in the program.
  //
  struct font_data
  {
    const uint8_t* bytes;
    uint32_t       size;
  };

  // Open the first face of a font file held in memory at the requested
  // pixel size.
  //
  // This is for a font the program carries rather than one it finds on the
  // system, such as its icons. The bytes are read in place, so they must
  // stay where they are for as long as the library is open. As with
  // font_load(), asking again finds the face the first call opened.
  //
  // Return font_none if the data is not a font FreeType can open or the
  // library has no room for another face.
  //
  LIBCANVAS_SYMEXPORT font_id
  font_load_memory (font_library*,
                    const font_data&,
                    float pixel_size) noexcept;

  // As above, for describing a frame (see the frame form of font_load()).
  //
  inline font_id
  font_load_memory (font_library* l,
                    const frame* f,
                    const font_data& d,
                    float size) noexcept
  {
    return font_load_memory (l, d, size * f->scale);
  }

  // Load the font emoji are drawn in from memory (the bytes stay where they
  // are for as long as the library is open, as for font_load_memory()). It is
  // then preferred to any other font for a character that is an emoji: one
  // presented as an emoji by default (Emoji_Presentation) or followed by
  // U+FE0F, which asks for that. A face whose glyphs come with their colors
  // (such as Noto Color Emoji's bitmaps) is drawn from the color atlas (see
  // atlas_kind), and one of fixed sizes is scaled to the size asked for.
  // Loading another replaces it.
  //
  // The data must not be empty. Return false if it is not a font FreeType can
  // open, in which case the library is left as it was.
  //
  LIBCANVAS_SYMEXPORT bool
  font_load_emoji (font_library*, const font_data&) noexcept;

  // Return the metrics of an opened face at the size it was opened with.
  //
  // font_none, as well as an id that doesn't name one of our faces, gives
  // zero metrics. So layout can handle the absent-font case, and callers
  // don't need to check the id first.
  //
  LIBCANVAS_SYMEXPORT font_metrics
  font_metrics_of (const font_library*, font_id) noexcept;

  // Shape a UTF-8 string and place the glyphs that have something to draw.
  //
  // size is the number of bytes of the string. Up to capacity shaped_glyph
  // records are written to out. Return the number actually written.
  //
  // Note that this count can be smaller than the number of glyphs HarfBuzz
  // produced. A space, for example, advances the pen but has no bitmap and so
  // there is no useful rectangle to put in the frame. Its advance still
  // contributes to the width reported through extent.
  //
  // extent is filled while we shape so the caller doesn't have to run the
  // string through the font machinery once to measure it and again to place
  // it. For a valid font the height is the line box even for an empty string.
  //
  // This is also where a glyph first enters the atlas. If shaping produces a
  // glyph we haven't seen before, we rasterize it and keep the resulting
  // bitmap so subsequent strings only have to find it. And what a string is
  // shaped into is kept as well, so that shaping it again (as an interface
  // does every frame) is a lookup and a copy.
  //
  // A font that isn't one of the library's (font_none included) shapes
  // nothing, and the extent is zero.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  font_shape (font_library*,
              font_id,
              const char* text,
              uint32_t size,
              shaped_glyph* out,
              uint32_t capacity,
              text_extent& extent) noexcept;

  // Shape a string directly into the frame and attach the resulting run to an
  // element.
  //
  // This is the usual entry point for application code. The useful part here
  // is that the run is shaped straight into the unused end of the frame's
  // glyph storage. We can therefore attach that range to the element without
  // first building a temporary run and copying it afterwards.
  //
  // Once this returns the frame has the source text, its measured extent, and
  // the placed glyphs. The rest of the frame pipeline can work entirely from
  // that data.
  //
  LIBCANVAS_SYMEXPORT void
  font_equip_text (font_library*,
                   frame*,
                   uint32_t element,
                   font_id,
                   const char* utf8,
                   uint32_t size) noexcept;

  // A glyph atlas as the renderer takes it (see font_atlas()).
  //
  struct font_atlas_image
  {
    const uint8_t* texels;     // Of atlas_bytes() each, tightly packed.
    uint32_t       width;
    uint32_t       height;
    uint32_t       generation; // Changes whenever the image does.
  };

  // A rectangle of an atlas: [x0, x1) by [y0, y1).
  //
  struct atlas_region
  {
    uint32_t x0;
    uint32_t y0;
    uint32_t x1;
    uint32_t y1;
  };

  // Return a glyph atlas for the renderer (see atlas_kind): the coverage
  // one, a byte a texel, or the color one, four. The storage belongs to the
  // library and stays valid while new glyphs are added to it.
  //
  // The generation changes whenever rasterizing a glyph changes the atlas.
  // The renderer can remember the generation it has uploaded and avoid
  // doing any atlas work while that value is unchanged.
  //
  LIBCANVAS_SYMEXPORT font_atlas_image
  font_atlas (const font_library*, atlas_kind) noexcept;

  // Take the part of an atlas written since the previous take into r.
  //
  // Several glyphs may have been added in the meantime. We keep one rectangle
  // enclosing all of them so the renderer has one region to upload.
  //
  // Taking the rectangle clears it. So if the renderer calls this after
  // shaping the frame, every newly rasterized part of the atlas is handed
  // over once and the next call starts accumulating from whatever is added
  // later.
  //
  // Return false (and leave r as it was) if nothing has been written since
  // the previous take.
  //
  LIBCANVAS_SYMEXPORT bool
  font_atlas_take_dirty (font_library*, atlas_kind, atlas_region& r)
    noexcept;
}
