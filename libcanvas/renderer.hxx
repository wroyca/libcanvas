#pragma once

#include <libcanvas/draw.hxx>
#include <libcanvas/text.hxx>
#include <libcanvas/types.hxx>
#include <libcanvas/camera.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // The Vulkan renderer.
  //
  // This is a narrow boundary. The renderer sees the draw data produced by
  // the compiler and nothing from the element side of the interface. In
  // particular, there is no object to ask for more information while a frame
  // is being drawn and no application code to call back into.
  //
  // The unit submitted to the device is a quad instance. Rectangles and
  // glyphs both end up in that form, with the fragment shader doing the work
  // that depends on the covered pixel. The frame data stays compact that way,
  // and a draw instance means the same however many pixels end up covered.
  //
  // Keep Vulkan out of this interface. The platform side supplies its native
  // handles as opaque values and renderer.cxx is the one place that gives
  // them graphics-interface meaning.
  //
  struct renderer;

  struct renderer_config
  {
    // The native objects that identify the surface we are going to present
    // to. Their types belong to the platform backend, so keep them opaque
    // here and interpret them when the renderer is opened.
    //
    void* native_display;
    void* native_surface;

    // The size known by the platform when the renderer is opened. Note that
    // the presentation surface can still dictate another extent, in which
    // case the renderer uses that value instead.
    //
    uint32_t width;
    uint32_t height;

    // Ask Vulkan for its validation layer while opening the renderer.
    //
    // This is meant for developing the backend and is optional. A machine
    // without the layer is still allowed to open the renderer; the
    // implementation retries without validation in that case.
    //
    bool validate = false;
  };

  // Open a renderer for the supplied native surface.
  //
  // Return null if we could not establish the complete presentation path for
  // that surface. This includes having no suitable Vulkan device or queue,
  // as well as failing to create one of the objects needed before frames can
  // be submitted. The implementation reports the useful failure reason on
  // the error stream.
  //
  LIBCANVAS_SYMEXPORT renderer*
  renderer_open (const renderer_config&) noexcept;

  // Close the renderer and release the presentation resources it owns.
  //
  // Null is accepted, which is useful for the failure paths that construct a
  // renderer incrementally.
  //
  LIBCANVAS_SYMEXPORT void
  renderer_close (renderer*) noexcept;

  // Tell the renderer that the platform has observed a new surface size.
  //
  // Repeated notifications of the current size are cheap. A real change
  // causes the swapchain to be replaced before another frame is presented.
  // Note that the compositor may have the final say on the actual extent, so
  // width and height are a requested size rather than a promise about the
  // next swapchain.
  //
  LIBCANVAS_SYMEXPORT void
  renderer_resize (renderer*, uint32_t width, uint32_t height) noexcept;

  // Set the camera used for subsequent frames.
  //
  // A newly opened renderer starts with the camera that maps ordinary
  // two-dimensional layout back onto the surface. Code that has no spatial
  // placement to express therefore does not need a separate rendering path.
  //
  LIBCANVAS_SYMEXPORT void
  renderer_set_camera (renderer*, const camera&) noexcept;

  // Replace a glyph atlas sampled by the fragment shader (see atlas_kind).
  //
  // The image contains one byte of coverage per texel, or for the color
  // atlas four (BGRA, premultiplied). Replacing it establishes new backing
  // storage and waits for the old image to stop being sampled, so this is
  // expected to happen when an atlas is established or resized and not as
  // part of drawing every frame.
  //
  // Return false if the image or its memory cannot be created.
  //
  LIBCANVAS_SYMEXPORT bool
  renderer_set_atlas (renderer*,
                      atlas_kind,
                      const uint8_t* texels,
                      uint32_t width,
                      uint32_t height) noexcept;

  // Copy a changed rectangle into an atlas.
  //
  // This is the path for glyphs packed after the atlas has already been
  // bound. The backing image stays mapped, so the newly rasterized coverage
  // can be written directly into its final texels without replacing the
  // image.
  //
  // The rectangle has to name atlas space that no submitted frame can already
  // be sampling, which a region returned by the packer for a glyph that has
  // only just been inserted does.
  //
  // pitch is the source row pitch in bytes. The coordinates form the usual
  // half-open rectangle [x0, x1) by [y0, y1).
  //
  LIBCANVAS_SYMEXPORT void
  renderer_update_atlas (renderer*,
                         atlas_kind,
                         const uint8_t* texels,
                         uint32_t pitch,
                         uint32_t x0,
                         uint32_t y0,
                         uint32_t x1,
                         uint32_t y1) noexcept;

  // How many meshes the renderer keeps, numbered from zero.
  //
  constexpr uint32_t renderer_mesh_capacity (64);

  // Give the renderer mesh n to draw solids of (see solid_instance),
  // replacing the one it had under that number, if any. The triangles are
  // copied, so they needn't outlive the call. A mesh of no triangles leaves
  // nothing under the number, and a solid of it isn't drawn.
  //
  // Replacing a mesh waits for the frames that may draw it to be drawn, so
  // this is expected when a model is opened and not as part of drawing
  // every frame.
  //
  // Return false if the device can't keep it, in which case nothing is
  // under the number.
  //
  LIBCANVAS_SYMEXPORT bool
  renderer_set_mesh (renderer*, uint32_t n, const mesh_data&) noexcept;

  // How many textures the renderer keeps, numbered from zero.
  //
  constexpr uint32_t renderer_texture_capacity (256);

  // Give the renderer texture n for solids to be drawn with (see
  // solid_instance), replacing the one it had under that number, if any.
  // The pixels are copied, as a mesh's triangles are, and replacing one
  // likewise waits for the frames that may draw it. A texture of no pixels
  // leaves nothing under the number, and a solid of it is drawn as one
  // without a texture.
  //
  // Return false if the device can't keep it, in which case nothing is
  // under the number.
  //
  LIBCANVAS_SYMEXPORT bool
  renderer_set_texture (renderer*, uint32_t n, const texture_data&) noexcept;

  // Draw and present one compiled frame.
  //
  // clear is the packed color used to initialize the surface before the draw
  // commands are applied.
  //
  // The renderer handles an ordinary stale swapchain internally and will
  // rebuild it as part of this call when possible. Return false if the frame
  // could not be carried through the presentation path, at which point the
  // caller can return to the platform side and decide whether the surface
  // itself has changed or gone away.
  //
  LIBCANVAS_SYMEXPORT bool
  renderer_frame (renderer*, const draw_data&, uint32_t clear) noexcept;
}
