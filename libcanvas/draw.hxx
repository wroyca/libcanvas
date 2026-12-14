#pragma once

#include <libcanvas/frame.hxx>
#include <libcanvas/geometry.hxx>
#include <libcanvas/style.hxx>
#include <libcanvas/text.hxx>
#include <libcanvas/types.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Draw data.
  //
  // The draw data is what remains of a frame once layout, styling, text
  // shaping, and visibility have all been resolved. In other words, by the
  // time we get here there should be nothing left for the renderer to
  // discover about the interface. It gets a sequence of commands and a
  // sequence of instances and draws them in order.
  //
  // Note that this is also the point where the element model ends. There is
  // no element id in the draw data and no pointer back into the application.
  // That keeps the renderer on the simple side of the boundary: it consumes a
  // finished picture instead of participating in producing one.
  //
  // We also keep one instance per logical quad. In particular, a rounded
  // rectangle with a border and a gradient is still one rectangle here. The
  // shader already has everything it needs to recover the actual shape from
  // its bounds and style parameters, so expanding it into several processor-
  // generated quads only makes the stream larger.
  //
  // With that expansion a single styled rectangle turns into somewhere
  // between seven and fourteen quads. Keeping the analytical representation
  // here is both simpler and considerably smaller.
  //

  // What kind of quad this instance describes.
  //
  // These bits live in the same flags word as the style flags. Keep them
  // above the range used by style so the renderer can inspect one word and
  // still distinguish the instance representation.
  //
  enum : uint32_t
  {
    quad_rect  = 0,
    quad_glyph = 1u << 8,

    // With quad_glyph: the glyph is in the color atlas, drawn in its own
    // colors (faded by the instance color's alpha) rather than in the
    // instance's.
    //
    quad_color = 1u << 9,

    // An element's shapes (see frame::shape_first). A segment's rectangle
    // is its two ends and its border width how thick it is, which the
    // vertex shader turns into a quad along it. An ellipse is in its
    // rectangle, with its fill, border, and border width as a rectangle's.
    //
    quad_segment = 1u << 10,
    quad_ellipse = 1u << 11
  };

  // One quad in the draw stream.
  //
  // Rectangles and glyphs use the same record, so an element with both a
  // background and some text can emit a rectangle followed immediately by its
  // glyphs without switching to another instance buffer.
  //
  // Separate streams are the obvious alternative. The awkward part is not the
  // extra arrays themselves, but that every element containing both kinds of
  // geometry becomes a natural place to break a command. On a large grid that
  // quickly turns a small number of renderer state changes into thousands of
  // them.
  //
  // Sharing the record is not especially wasteful either. The fields that
  // describe the second fill color and border for a rectangle carry the atlas
  // coordinates for a glyph, so most of the representation is useful in both
  // cases.
  //
  struct quad_instance
  {
    // Rectangle in the element's local layout coordinates.
    //
    // For a rectangle these are its actual bounds. For a glyph they are the
    // bounds produced by shaping after the element origin and text alignment
    // have been applied.
    //
    float x0;
    float y0;
    float x1;
    float y1;

    // Placement of the element in the composed scene.
    //
    // The first three values are translation, the next four are a quaternion,
    // and the last one is uniform scale. Keeping these on the instance means
    // the processor can leave the quad in its simple local rectangle form and
    // let the renderer carry it through placement and the camera.
    //
    // Note that this also avoids projecting four corners here. Besides
    // writing less data, doing the transform in the shader preserves the
    // perspective interpolation across the quad.
    //
    // The ordinary two-dimensional case is represented by zero translation,
    // the identity quaternion, and scale one. There is therefore no separate
    // instance format for elements that were never placed into a 3D scene.
    //
    float px;
    float py;
    float pz;

    float qx;
    float qy;
    float qz;
    float qw;

    float scale;

    // For a rectangle this is the primary fill color. For a glyph it is the
    // text color.
    //
    uint32_t color;

    // For a rectangle this is the second fill color used by the gradient. For
    // a glyph it contains the low atlas coordinate packed as two sixteen-bit
    // texel coordinates.
    //
    uint32_t color_alt;

    // For a rectangle this is the border color. For a glyph it contains the
    // high atlas coordinate.
    //
    uint32_t border;

    // Four rectangle corner radii packed one byte each. Glyphs do not use
    // this field.
    //
    uint32_t corner;

    // Rectangle border width. Glyphs leave this at zero.
    //
    float border_width;

    // Style flags together with the quad kind above.
    //
    uint32_t flags;
  };

  static_assert (sizeof (quad_instance) == 72);

  // A contiguous run of instances that the renderer can draw without changing
  // the state represented here.
  //
  // first and count select the instances. clip is the clipping rectangle for
  // the complete run and texture is the texture, if any, that its instances
  // sample.
  //
  // Commands are formed while generate_draw_data() walks the frame. A new one
  // is normally needed when the clip changes or when another non-zero texture
  // has to be bound. Since nearby elements usually share both, a frame can
  // contain thousands of instances while still producing only a small number
  // of commands.
  //
  struct draw_command
  {
    rect clip;

    uint32_t texture;

    uint32_t first;
    uint32_t count;

    // The solid this command draws (see solid_instance), instead of its
    // instances, or UINT32_MAX if it draws instances.
    //
    uint32_t solid;
  };

  static_assert (sizeof (draw_command) == 32);

  // Solids.
  //
  // A solid is a mesh of triangles drawn into an element's rectangle as
  // though the rectangle were a window onto another space (a model, its
  // grid, a gizmo): through a matrix, depth tested against the solids drawn
  // into the same rectangle before it, and lit. Nothing else is depth
  // tested, so a solid covers what was drawn under it (the element's
  // background, say) and is covered by whatever is drawn after it (its
  // text, its children).
  //
  // The triangles themselves are not part of the draw data, nor are the
  // textures they are colored with. A mesh and a texture are large and
  // unchanging things next to a frame, so the renderer is given each once
  // (see renderer_set_mesh(), renderer_set_texture(), and rasterize()),
  // under a number, and a solid only names them: which of a mesh's
  // triangles it is, and its texture, if any.
  //

  // A mesh's triangles: vertex_count positions and normals (three floats
  // each, normals of unit length) and texture coordinates (two floats each,
  // from 0 at the texture's left and top to 1 at its right and bottom, and
  // repeating past them, or none if null), and index_count indices into
  // them, three to a triangle. A triangle is drawn whichever way it faces.
  //
  struct mesh_data
  {
    const float* position;
    const float* normal;
    const float* uv;

    uint32_t vertex_count;

    const uint32_t* index;

    uint32_t index_count;
  };

  // A texture: its levels, the first width by height pixels and each
  // after half the size of the last (but no smaller than a pixel, rounded
  // down), one after another, each R, G, B, and A a byte each, a row after
  // another from its top. Its alpha is a solid's (see solid_blend). It is
  // sampled between its four nearest pixels of the two levels nearest its
  // size where it is drawn.
  //
  struct texture_data
  {
    const uint8_t* rgba;

    uint32_t width;
    uint32_t height;
    uint32_t levels;
  };

  // Return the offset into a texture's rgba of its level l, and its size
  // (w and h).
  //
  inline size_t
  texture_level (const texture_data& t,
                 uint32_t l,
                 uint32_t& w,
                 uint32_t& h) noexcept
  {
    LIBCANVAS_PRE (l < t.levels);

    size_t o (0);

    w = t.width;
    h = t.height;

    for (; l != 0; --l)
    {
      o += size_t (w) * h * 4;
      w = w > 1 ? w / 2 : 1;
      h = h > 1 ? h / 2 : 1;
    }

    return o;
  }


  // With solid_instance::flags: clear the depth of the rectangle before
  // drawing, which makes the solid the first drawn into it.
  //
  enum : uint32_t
  {
    solid_clear = 1u << 0
  };

  struct solid_instance
  {
    // From the mesh's space to the rectangle's clip space: x and y from -1
    // at its left and top to 1 at its right and bottom, and depth (z/w)
    // from 0 nearest to 1 furthest, of which anything outside is cut away.
    //
    float transform[16]; // By column.

    // The rectangle, in the surface's pixels.
    //
    float x0;
    float y0;
    float x1;
    float y1;

    // Towards the light, in the mesh's space, of unit length. A triangle
    // facing it (or facing away from it) is lit fully and one edge on to
    // it only by solid_ambient.
    //
    float lx;
    float ly;
    float lz;

    uint32_t mesh;
    uint32_t first;   // Index.
    uint32_t count;   // Indices.
    uint32_t texture; // Or texture_none.
    uint32_t color;
    uint32_t flags;

    solid_blend blend;
    uint8_t     cutoff;
  };

  static_assert (sizeof (solid_instance) == 120);

  // How much of its color a solid has where the light doesn't reach.
  //
  constexpr float solid_ambient (0.35f);

  // The read-only view handed to a renderer.
  //
  // This is only the two generated arrays and their used sizes. The storage
  // belongs to draw_list and remains valid until that list is reused or
  // destroyed.
  //
  // A renderer can therefore consume this by walking commands in order and
  // drawing the instance range named by each one. There is no ownership
  // protocol hidden in this type.
  //
  struct draw_data
  {
    const draw_command* commands;
    uint32_t            command_count;

    const quad_instance* instances;
    uint32_t             instance_count;

    const solid_instance* solids;
    uint32_t              solid_count;
  };

  // Storage used while producing the draw data for a frame.
  //
  // Both arrays are reserved when the list is created and reused afterwards.
  // Starting another frame only rewinds the counts. This is the same basic
  // arrangement used by the rest of the frame pipeline: the maximum amount of
  // storage is decided up front and the hot path only writes into it.
  //
  struct draw_list
  {
    draw_command*   commands;
    quad_instance*  instances;
    solid_instance* solids;

    uint32_t command_count;
    uint32_t instance_count;
    uint32_t solid_count;

    uint32_t command_capacity;
    uint32_t instance_capacity;
    uint32_t solid_capacity;
  };

  // Maximum amount of draw data a list reserves.
  //
  // These are capacities rather than growth hints. generate_draw_data() does
  // not allocate or resize either array, so a frame that reaches one of these
  // limits simply stops producing more draw data.
  //
  struct draw_config
  {
    uint32_t command_capacity  = 1u << 14;
    uint32_t instance_capacity = 1u << 21;
    uint32_t solid_capacity    = 1u << 10;
  };

  LIBCANVAS_SYMEXPORT bool
  draw_list_create (draw_list*, const draw_config&) noexcept;

  LIBCANVAS_SYMEXPORT void
  draw_list_destroy (draw_list*) noexcept;

  // Where the glyph instances generated for a frame sample from.
  //
  // By this point the text has already been shaped and every shaped glyph
  // carries its atlas coordinates. The only remaining renderer-side piece of
  // information is the texture those coordinates belong to.
  //
  struct glyph_source
  {
    uint32_t texture;
  };

  // Placement carried by an element into the draw stream.
  //
  // This is supplied by whatever composed the scene after ordinary layout has
  // established the element's rectangle. Keeping placement separate from
  // bounds is useful here since layout can stay two-dimensional while the
  // same resulting interface is positioned in a larger scene afterwards.
  //
  // Passing no placement array to generate_draw_data() means all elements use
  // placement_none.
  //
  struct placement
  {
    float px;
    float py;
    float pz;

    float qx;
    float qy;
    float qz;
    float qw;

    float scale;
  };

  static_assert (sizeof (placement) == 32);

  // Identity placement.
  //
  // Using this for the ordinary interface case keeps draw generation and the
  // renderer on one representation. An element that was never explicitly
  // placed simply has nothing to translate or rotate and keeps its original
  // scale.
  //
  constexpr placement placement_none {0.0f, 0.0f, 0.0f,
                                      0.0f, 0.0f, 0.0f, 1.0f,
                                      1.0f};

  // Compile a resolved frame into renderer input.
  //
  // Elements are visited in construction order, which is also their draw
  // order. Layout has already marked elements that cannot contribute inside
  // their clipping region, so those are skipped without producing geometry.
  //
  // Rectangle instances and shaped glyph instances are appended directly to
  // the same stream. While doing so, adjacent instances with compatible clip
  // and texture state are collected into draw commands. There is no sorting
  // pass afterwards.
  //
  // place, when supplied, has one entry per frame element. Passing null uses
  // placement_none for every element.
  //
  LIBCANVAS_SYMEXPORT void
  generate_draw_data (draw_list*,
                      const frame*,
                      const glyph_source&,
                      const placement* = nullptr) noexcept;

  // Return the currently generated portion of a draw list.
  //
  // Note that this does not copy anything. The returned pointers refer
  // directly to the reservations owned by d and are only meaningful while
  // those reservations remain intact.
  //
  inline draw_data
  draw_data_of (const draw_list* d) noexcept
  {
    return draw_data {d->commands,
                      d->command_count,
                      d->instances,
                      d->instance_count,
                      d->solids,
                      d->solid_count};
  }
}
