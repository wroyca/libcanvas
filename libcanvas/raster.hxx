#pragma once

#include <libcanvas/draw.hxx>
#include <libcanvas/text.hxx>
#include <libcanvas/types.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Software rasterizer.
  //
  // This is mostly the reference implementation of draw_data. In other words,
  // if a backend is unsure what some combination of instance fields is
  // supposed to produce, this is the implementation to compare against.
  //
  // It is also useful for tests since rendering here needs no window, device,
  // compositor, etc. We can render into memory and inspect the resulting
  // pixels directly.
  //
  // Note that this isn't meant to compete with the device backends for speed.
  // The useful property here is that the implementation is small enough to
  // follow and deterministic enough to use as the reference.
  //

  // Pixel storage used by the software rasterizer.
  //
  // Pixels use the same packed color representation as the rest of the
  // drawing code. width and height describe the reservation owned by this
  // surface and are also needed when releasing it.
  //
  // depth is a value for each pixel as well, which solids are depth tested
  // against (see solid_instance) and nothing else uses.
  //
  struct surface
  {
    uint32_t* pixels;
    float*    depth;

    uint32_t width;
    uint32_t height;
  };

  // Glyph atlases (see atlas_kind).
  //
  // The coverage atlas has one coverage byte per texel. The glyph color isn't
  // stored there; it comes from the quad instance when the atlas is sampled.
  // So the same rasterized glyph can be reused for different text colors.
  //
  // The color atlas has four bytes per texel (BGRA, premultiplied), for a
  // glyph that the font colored (quad_color). Those colors are drawn as they
  // are, faded by the instance color's alpha. It may be left out (null) when
  // nothing drawn uses it.
  //
  struct atlas
  {
    const uint8_t* texels;

    uint32_t width;
    uint32_t height;

    const uint8_t* color;

    uint32_t color_width;
    uint32_t color_height;
  };

  // What solids are drawn of: the meshes and the textures, by number (see
  // solid_instance), which the renderer is given one by one.
  //
  struct solid_source
  {
    const mesh_data* meshes;
    uint32_t         mesh_count;

    const texture_data* textures;
    uint32_t            texture_count;
  };

  // Reserve a surface large enough for width*height pixels.
  //
  // On failure the surface is left in the empty state and can still be passed
  // to surface_destroy().
  //
  LIBCANVAS_SYMEXPORT bool
  surface_create (surface*, uint32_t width, uint32_t height) noexcept;

  // Release the surface reservation and return it to the empty state.
  //
  LIBCANVAS_SYMEXPORT void
  surface_destroy (surface*) noexcept;

  // Fill every pixel with color.
  //
  LIBCANVAS_SYMEXPORT void
  surface_clear (surface*, uint32_t color) noexcept;

  // Return a pixel from the surface. x and y are expected to be in bounds.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  surface_at (const surface*, uint32_t x, uint32_t y) noexcept;

  // Rasterize the compiled draw stream into the surface.
  //
  // Commands are consumed in their existing order and so are the instances
  // inside each command. This is painter's order and is significant because
  // blending depends on what has already been drawn.
  //
  // The atlas is only consulted for instances marked as glyphs, and the
  // solids' meshes and textures (see solid_source) only for solids. A solid
  // of a mesh past their count isn't drawn, and one of a texture past
  // theirs is drawn without it.
  //
  // Note that a solid's triangles are drawn where they cover a pixel's
  // center, unblended, with no coverage at their edges, as a device draws
  // them.
  //
  LIBCANVAS_SYMEXPORT void
  rasterize (surface*,
             const draw_data&,
             const atlas&,
             const solid_source& = solid_source {}) noexcept;

  // Write the surface as an RGBA PNG.
  //
  // The writer uses stored DEFLATE blocks, so the result isn't compressed.
  // The reference rasterizer then needs no compression library, and small
  // image files aren't worth one here.
  //
  // Return false if the file cannot be created or completely written.
  //
  LIBCANVAS_SYMEXPORT bool
  surface_write_png (const surface*, const char* path) noexcept;
}
