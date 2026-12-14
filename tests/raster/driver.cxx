// Usage: argv[0] [scene <path>]
//
// Rendering is checked by reading the pixels it produced. Color order, alpha,
// clipping, borders, rounded corners, and text placement are each stated as a
// pixel that should hold a particular value, so a change that alters the
// picture fails here rather than in front of somebody.
//
// With 'scene <path>' a demonstration frame is written as a PNG, which is what
// makes the same arithmetic inspectable by eye.
//

#undef NDEBUG
#include <cassert>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include <libcanvas/draw.hxx>
#include <libcanvas/frame.hxx>
#include <libcanvas/layout.hxx>
#include <libcanvas/style.hxx>
#include <libcanvas/text.hxx>
#include <libcanvas/raster.hxx>

using namespace std;
using namespace canvas;
using namespace canvas::literals;

namespace
{
  // An atlas holding one solid block of coverage, so a glyph renders as a
  // filled box. The shape of a letter is the font layer's business, and what
  // is being checked here is that a glyph lands where it should in the color
  // it should.
  //
  constexpr uint32_t atlas_w (16);
  constexpr uint32_t atlas_h (16);

  uint8_t atlas_texels[atlas_w * atlas_h];

  atlas
  block_atlas ()
  {
    for (uint32_t i (0); i != atlas_w * atlas_h; ++i)
      atlas_texels[i] = 255;

    return atlas {atlas_texels, atlas_w, atlas_h, nullptr, 0, 0};
  }

  const glyph_source block_font {1};

  void
  label (frame* f, uint32_t i, const char* s)
  {
    uint32_t n (static_cast<uint32_t> (strlen (s)));
    equip_fixed_text (f, i, fixed_font_default, s, n,
                      texel (0, 0), texel (8, 16));
  }

  // A frame rendered onto a surface, which is what every check below reads.
  //
  struct scene
  {
    frame     f;
    draw_list d;
    surface   s;

    solid_source source {};

    scene (uint32_t w, uint32_t h)
    {
      assert (frame_create (&f, frame_config {}));
      assert (draw_list_create (&d, draw_config {}));
      assert (surface_create (&s, w, h));
    }

    ~scene ()
    {
      surface_destroy (&s);
      draw_list_destroy (&d);
      frame_destroy (&f);
    }

    void
    render (uint32_t background = 0)
    {
      frame_end (&f);
      layout (&f,
              static_cast<float> (s.width),
              static_cast<float> (s.height));
      generate_draw_data (&d, &f, block_font);
      surface_clear (&s, background);
      rasterize (&s, draw_data_of (&d), block_atlas (), source);
    }

    uint32_t
    at (uint32_t x, uint32_t y) const
    {
      return surface_at (&s, x, y);
    }
  };

  // A glyph that the font colored (an emoji): its atlas corner says so, the
  // draw stream carries it as a color quad with the corner as it is in the
  // atlas, and the rasterizer draws the color atlas's premultiplied BGRA
  // texel as the straight color it is, faded by the text's alpha rather than
  // tinted by its color.
  //
  void
  test_color_glyph ()
  {
    for (uint32_t ink: {rgba (255, 0, 0, 255), rgba (0, 0, 255, 128)})
    {
      frame     f;
      draw_list d;
      surface   s;

      assert (frame_create (&f, frame_config {}));
      assert (draw_list_create (&d, draw_config {}));
      assert (surface_create (&s, 32, 32));

      frame_begin (&f, 1);

      style st (style_none);
      st.text = ink;
      push_style (&f, st);

      uint32_t e (emit (&f, "e"_k));
      set_size (&f, e, size_text (), size_text ());
      set_float_x (&f, e, 4.0f);
      set_float_y (&f, e, 4.0f);
      equip_fixed_text (&f, e, fixed_font_default, "x", 1,
                        texel (0, 0), texel (8, 16) | texel_color);

      frame_end (&f);
      layout (&f, 32.0f, 32.0f);
      generate_draw_data (&d, &f, block_font);

      draw_data dd (draw_data_of (&d));

      const quad_instance* q (nullptr);
      for (uint32_t i (0); i != dd.instance_count; ++i)
        if ((dd.instances[i].flags & quad_glyph) != 0)
          q = dd.instances + i;

      assert (q != nullptr && (q->flags & quad_color) != 0);
      assert (q->border == texel (8, 16));

      // 200, 100, 50 at half alpha (128), premultiplied, as BGRA.
      //
      uint8_t color[16 * 16 * 4];
      for (uint32_t i (0); i != 16 * 16; ++i)
      {
        color[i * 4 + 0] = 25;
        color[i * 4 + 1] = 50;
        color[i * 4 + 2] = 100;
        color[i * 4 + 3] = 128;
      }

      surface_clear (&s, 0);
      rasterize (&s, dd, atlas {atlas_texels, atlas_w, atlas_h,
                                color, 16, 16});

      uint32_t p (surface_at (&s, 8, 12));
      uint32_t a (128 * color_alpha (ink) / 255);

      auto near = [] (uint32_t x, uint32_t y)
      {
        return x + 2 >= y && y + 2 >= x;
      };

      assert (near (color_red (p), 200));
      assert (near (color_green (p), 100));
      assert (near (color_blue (p), 50));
      assert (near (color_alpha (p), a));

      surface_destroy (&s);
      draw_list_destroy (&d);
      frame_destroy (&f);
    }
  }

  // A color stated in one order has to arrive in the same one all the way to
  // a pixel.
  //
  void
  test_color_reaches_the_pixel ()
  {
    scene t (64, 64);

    frame_begin (&t.f, 1);

    style s (style_none);
    s.background = rgba (10, 200, 30);
    push_style (&t.f, s);

    uint32_t a (emit (&t.f, "a"_k));
    set_size (&t.f, a, size_pixels (40.0f), size_pixels (40.0f));
    set_float_x (&t.f, a, 10.0f);
    set_float_y (&t.f, a, 10.0f);

    t.render ();

    uint32_t p (t.at (30, 30));

    assert (color_red (p) == 10);
    assert (color_green (p) == 200);
    assert (color_blue (p) == 30);
    assert (color_alpha (p) == 255);

    // Outside the rectangle nothing was drawn.
    //
    assert (t.at (5, 5) == 0);
    assert (t.at (55, 55) == 0);
  }

  // Alpha composites rather than replacing.
  //
  void
  test_alpha ()
  {
    scene t (64, 64);

    frame_begin (&t.f, 1);

    style under (style_none);
    under.background = rgba (0, 0, 0);
    push_style (&t.f, under);

    uint32_t a (emit (&t.f, "a"_k));
    set_size (&t.f, a, size_pixels (60.0f), size_pixels (60.0f));
    set_float_x (&t.f, a, 0.0f);
    set_float_y (&t.f, a, 0.0f);

    style over (style_none);
    over.background = rgba (255, 255, 255, 128);
    push_style (&t.f, over);

    uint32_t b (emit (&t.f, "b"_k));
    set_size (&t.f, b, size_pixels (60.0f), size_pixels (60.0f));
    set_float_x (&t.f, b, 0.0f);
    set_float_y (&t.f, b, 0.0f);

    t.render ();

    // Expect half of white over black, within rounding.
    //
    uint32_t p (t.at (30, 30));

    assert (color_red (p) >= 126 && color_red (p) <= 129);
    assert (color_alpha (p) == 255);

    // An element with no alpha contributes nothing at all.
    //
    scene u (32, 32);

    frame_begin (&u.f, 1);

    style clear (style_none);
    clear.background = rgba (255, 0, 0, 0);
    push_style (&u.f, clear);

    uint32_t c (emit (&u.f, "c"_k));
    set_size (&u.f, c, size_pixels (20.0f), size_pixels (20.0f));
    set_float_x (&u.f, c, 5.0f);
    set_float_y (&u.f, c, 5.0f);

    u.render (rgba (0, 0, 255));

    assert (u.at (15, 15) == rgba (0, 0, 255));
  }

  // Clipping bounds what reaches the surface, and it is the same rectangle
  // that bounds what can be reached by a pointer.
  //
  void
  test_clipping ()
  {
    scene t (128, 128);

    frame_begin (&t.f, 1);

    style s (style_none);
    s.background = rgba (200, 40, 40);
    push_style (&t.f, s);

    uint32_t view (open_scope (&t.f, "view"_k));
    t.f.flags[view] |= element_column | element_clip | element_overflow_y;
    set_size (&t.f, view, size_pixels (60.0f), size_pixels (40.0f));
    set_float_x (&t.f, view, 10.0f);
    set_float_y (&t.f, view, 10.0f);

    uint32_t row (emit (&t.f, "row"_k));
    set_size (&t.f, row, size_parent (1.0f), size_pixels (200.0f));

    close_scope (&t.f, view);

    t.render ();

    // Inside the container the row is painted.
    //
    assert (color_red (t.at (30, 30)) == 200);

    // Below it the row continues and is clipped away.
    //
    assert (t.at (30, 60) == 0);
    assert (t.at (30, 49) != 0);
    assert (t.at (30, 51) == 0);

    // So is the part to the right of it.
    //
    assert (t.at (75, 30) == 0);
  }

  // A border is the ring between the shape and the shape shrunk by its width.
  //
  void
  test_border ()
  {
    scene t (64, 64);

    frame_begin (&t.f, 1);

    style s (style_none);
    s.background   = rgba (20, 20, 20);
    s.border       = rgba (250, 250, 0);
    s.border_width = 4.0f;
    push_style (&t.f, s);

    uint32_t a (emit (&t.f, "a"_k));
    set_size (&t.f, a, size_pixels (40.0f), size_pixels (40.0f));
    set_float_x (&t.f, a, 12.0f);
    set_float_y (&t.f, a, 12.0f);

    t.render ();

    // The middle is the fill.
    //
    uint32_t mid (t.at (32, 32));
    assert (color_red (mid) == 20 && color_green (mid) == 20);

    // Two pixels in from the edge is the border.
    //
    uint32_t edge (t.at (14, 32));
    assert (color_red (edge) > 200 && color_green (edge) > 200);
    assert (color_blue (edge) < 40);

    // A border of no width leaves the fill reaching the edge.
    //
    scene u (64, 64);

    frame_begin (&u.f, 1);

    style n (s);
    n.border_width = 0.0f;
    push_style (&u.f, n);

    uint32_t b (emit (&u.f, "b"_k));
    set_size (&u.f, b, size_pixels (40.0f), size_pixels (40.0f));
    set_float_x (&u.f, b, 12.0f);
    set_float_y (&u.f, b, 12.0f);

    u.render ();

    assert (color_red (u.at (14, 32)) == 20);
  }

  // A corner radius removes the corner and leaves the edges alone.
  //
  void
  test_rounded_corners ()
  {
    scene t (64, 64);

    frame_begin (&t.f, 1);

    style s (style_none);
    s.background = rgba (255, 255, 255);
    s.corner     = corners (12);
    push_style (&t.f, s);

    uint32_t a (emit (&t.f, "a"_k));
    set_size (&t.f, a, size_pixels (40.0f), size_pixels (40.0f));
    set_float_x (&t.f, a, 12.0f);
    set_float_y (&t.f, a, 12.0f);

    t.render ();

    // The corner of the bounding rectangle is outside the shape.
    //
    assert (color_alpha (t.at (13, 13)) == 0);

    // The middle of each edge is inside it.
    //
    assert (color_alpha (t.at (32, 13)) == 255);
    assert (color_alpha (t.at (13, 32)) == 255);
    assert (color_alpha (t.at (32, 32)) == 255);

    // Radii are per corner, so one corner can be round and another square.
    //
    scene u (64, 64);

    frame_begin (&u.f, 1);

    style m (s);
    m.corner = corners (12, 0, 0, 0);
    push_style (&u.f, m);

    uint32_t b (emit (&u.f, "b"_k));
    set_size (&u.f, b, size_pixels (40.0f), size_pixels (40.0f));
    set_float_x (&u.f, b, 12.0f);
    set_float_y (&u.f, b, 12.0f);

    u.render ();

    assert (color_alpha (u.at (13, 13)) == 0);    // Rounded.
    assert (color_alpha (u.at (50, 13)) == 255);  // Square.
    assert (color_alpha (u.at (13, 50)) == 255);
  }

  // An element's shapes are drawn where they are on it: a segment as thick
  // as it is along its whole length (a diagonal one too) and not beyond its
  // square ends, and an ellipse inside its rectangle but not its corners,
  // with its border around its fill.
  //
  void
  test_shapes ()
  {
    scene t (64, 64);

    frame_begin (&t.f, 1);

    uint32_t a (emit (&t.f, "a"_k));
    set_size (&t.f, a, size_pixels (64.0f), size_pixels (64.0f));

    const uint32_t red   (rgba (255, 0, 0));
    const uint32_t green (rgba (0, 255, 0));
    const uint32_t blue  (rgba (0, 0, 255));

    shape_segment (&t.f, a, 4.0f, 8.0f, 40.0f, 8.0f, 4.0f, red);
    shape_segment (&t.f, a, 4.0f, 20.0f, 20.0f, 36.0f, 2.0f, red);
    shape_ellipse (&t.f, a, 40.0f, 40.0f, 60.0f, 60.0f, green, blue, 2.0f);

    t.render ();

    assert (t.at (20, 8) == red);              // Along it.
    assert (t.at (20, 9) == red);
    assert (color_alpha (t.at (20, 12)) == 0); // Not past its width.
    assert (color_alpha (t.at (41, 8)) == 0);  // Nor its end, square.
    assert (t.at (39, 6) == red);              // Up to its corner.
    assert (t.at (12, 28) == red);             // The diagonal one.
    assert (color_alpha (t.at (19, 21)) == 0);

    assert (t.at (50, 50) == green);           // The ellipse's middle.
    assert (t.at (50, 41) == blue);            // Its border.
    assert (color_alpha (t.at (41, 41)) == 0); // Not its corner.
  }

  // Text lands where layout put it, in the color the style says, and is
  // bounded by the same clipping region as everything else.
  //
  void
  test_text ()
  {
    scene t (128, 64);

    frame_begin (&t.f, 1);

    style s (style_none);
    s.text = rgba (0, 255, 255);
    push_style (&t.f, s);

    uint32_t a (emit (&t.f, "a"_k));
    set_size (&t.f, a, size_text (), size_text ());
    set_float_x (&t.f, a, 10.0f);
    set_float_y (&t.f, a, 20.0f);
    label (&t.f, a, "ab");

    t.render ();

    // Expect two characters of eight, on a line of sixteen, starting at the
    // origin layout gave the element.
    //
    assert (t.at (12, 24) == rgba (0, 255, 255));
    assert (t.at (20, 24) == rgba (0, 255, 255));

    // Past the end of the second character there is nothing.
    //
    assert (t.at (30, 24) == 0);
    assert (t.at (12, 10) == 0);

    // Text is clipped by its container.
    //
    scene u (128, 64);

    frame_begin (&u.f, 1);
    push_style (&u.f, s);

    uint32_t view (open_scope (&u.f, "view"_k));
    u.f.flags[view] |= element_clip | element_overflow_x;
    set_size (&u.f, view, size_pixels (20.0f), size_pixels (40.0f));
    set_float_x (&u.f, view, 10.0f);
    set_float_y (&u.f, view, 10.0f);

    uint32_t b (emit (&u.f, "b"_k));
    set_size (&u.f, b, size_text (), size_text ());
    label (&u.f, b, "abcdef");

    close_scope (&u.f, view);

    u.render ();

    assert (u.at (12, 14) == rgba (0, 255, 255));
    assert (u.at (35, 14) == 0);
  }

  // A gradient runs between the two colors the style names.
  //
  void
  test_gradient ()
  {
    scene t (64, 64);

    frame_begin (&t.f, 1);

    style s (style_none);
    s.background     = rgba (0, 0, 0);
    s.background_alt = rgba (255, 255, 255);
    s.flags          = style_gradient;
    push_style (&t.f, s);

    uint32_t a (emit (&t.f, "a"_k));
    set_size (&t.f, a, size_pixels (60.0f), size_pixels (60.0f));
    set_float_x (&t.f, a, 2.0f);
    set_float_y (&t.f, a, 2.0f);

    t.render ();

    uint32_t near (t.at (5, 5));
    uint32_t mid (t.at (32, 32));
    uint32_t far (t.at (58, 58));

    assert (color_red (near) < color_red (mid));
    assert (color_red (mid) < color_red (far));
  }

  // Order. What is described later is painted over what came before.
  //
  void
  test_paint_order ()
  {
    scene t (64, 64);

    frame_begin (&t.f, 1);

    style back (style_none);
    back.background = rgba (255, 0, 0);
    push_style (&t.f, back);

    uint32_t a (emit (&t.f, "a"_k));
    set_size (&t.f, a, size_pixels (40.0f), size_pixels (40.0f));
    set_float_x (&t.f, a, 10.0f);
    set_float_y (&t.f, a, 10.0f);

    style front (style_none);
    front.background = rgba (0, 0, 255);
    push_style (&t.f, front);

    uint32_t b (emit (&t.f, "b"_k));
    set_size (&t.f, b, size_pixels (20.0f), size_pixels (20.0f));
    set_float_x (&t.f, b, 20.0f);
    set_float_y (&t.f, b, 20.0f);

    t.render ();

    assert (t.at (25, 25) == rgba (0, 0, 255));
    assert (t.at (14, 14) == rgba (255, 0, 0));
  }

  // A quad in clip space, from x0 to x1 across and over the whole height, its
  // depth z0 at its left and z1 at its right, facing the viewer, and its
  // texture from (0, 0) at its top left to (u, v) at its bottom right. Its
  // first triangle is its top right half, its second its bottom left.
  //
  struct quad_mesh
  {
    float    position[12];
    float    normal[12];
    float    uv[8];
    uint32_t index[6];

    quad_mesh (float x0, float x1, float z0, float z1,
               float u = 1.0f, float v = 1.0f)
        : position {x0, -1.0f, z0,  x1, -1.0f, z1,
                    x1,  1.0f, z1,  x0,  1.0f, z0},
          normal {0.0f, 0.0f, 1.0f,  0.0f, 0.0f, 1.0f,
                  0.0f, 0.0f, 1.0f,  0.0f, 0.0f, 1.0f},
          uv {0.0f, 0.0f,  u, 0.0f,  u, v,  0.0f, v},
          index {0, 1, 2,  0, 2, 3}
    {
    }

    mesh_data
    data () const
    {
      return mesh_data {position, normal, uv, 4, index, 6};
    }
  };

  // Solids. A solid is drawn into its rectangle and no further, nearer over
  // further whatever the order they come in, lit by how much it faces the
  // light, and cut where it is nearer than the near plane or further than
  // the far one.
  //
  void
  test_solids ()
  {
    const quad_mesh whole (-1.0f, 1.0f, 0.5f, 0.5f);
    const quad_mesh near  (-1.0f, 0.0f, 0.25f, 0.25f);
    const quad_mesh far   (0.0f, 1.0f, 0.75f, 0.75f);
    const quad_mesh cut   (-1.0f, 1.0f, -1.0f, 2.0f);
    const quad_mesh small (-1.0f, 1.0f, 0.0f, 0.0f);

    const mesh_data ms[5] {whole.data (),
                           near.data (),
                           far.data (),
                           cut.data (),
                           small.data ()};

    const uint32_t gray  (rgba (20, 20, 20));
    const uint32_t red   (rgba (255, 0, 0));
    const uint32_t green (rgba (0, 255, 0));
    const vec3     front {0.0f, 0.0f, 1.0f};
    const vec3     side  {1.0f, 0.0f, 0.0f};

    auto draw = [&ms] (scene& t,
                       uint32_t m0, uint32_t m1, uint32_t m2,
                       const mat4& x, vec3 l)
    {
      t.source = solid_source {ms, 5, nullptr, 0};

      frame_begin (&t.f, 1);

      style back (style_none);
      back.background = rgba (20, 20, 20);
      push_style (&t.f, back);

      uint32_t a (emit (&t.f, "a"_k));
      set_size (&t.f, a, size_pixels (64.0f), size_pixels (64.0f));

      const uint32_t ink[3] {rgba (255, 0, 0),
                             rgba (0, 255, 0),
                             rgba (0, 0, 255)};
      const uint32_t m[3] {m0, m1, m2};

      for (uint32_t i (0); i != 3; ++i)
        if (m[i] != UINT32_MAX)
          shape_solid (&t.f, a, 8.0f, 8.0f, 56.0f, 56.0f,
                       solid {m[i], 0, 6, texture_none, ink[i], x, l});

      t.render ();
    };

    // Nearer over further, and only in the rectangle.
    //
    {
      scene t (64, 64);
      draw (t, 0, 1, 2, mat4_identity, front);

      assert (t.at (16, 32) == green); // Nearer, though drawn later.
      assert (t.at (48, 32) == red);   // Further and drawn later (blue).
      assert (t.at (4, 4) == gray);    // Not past the rectangle.
      assert (t.at (60, 32) == gray);
      assert (t.at (8, 8) == green);   // To its corner.
      assert (t.at (55, 55) == red);
    }

    // Lit by how much it faces the light.
    //
    {
      scene t (64, 64);
      draw (t, 0, UINT32_MAX, UINT32_MAX, mat4_identity, side);

      assert (t.at (32, 32) == rgba (89, 0, 0)); // solid_ambient of 255.
    }

    // Cut where it is nearer than the near plane (its left third) and
    // further than the far one (its right third).
    //
    {
      scene t (64, 64);
      draw (t, 3, UINT32_MAX, UINT32_MAX, mat4_identity, front);

      assert (t.at (22, 32) == gray);
      assert (t.at (26, 32) == red);
      assert (t.at (38, 32) == red);
      assert (t.at (42, 32) == gray);
    }

    // In perspective: a quad of two units five units away is a fifth of the
    // rectangle across with a right angle's field of view.
    //
    {
      scene t (64, 64);
      draw (t,
            4, UINT32_MAX, UINT32_MAX,
            mat4_perspective (1.5707964f, 1.0f, 1.0f, 100.0f) *
            mat4_translation (vec3 {0.0f, 0.0f, 5.0f}),
            front);

      assert (t.at (32, 32) == red);
      assert (t.at (36, 28) == red);
      assert (t.at (38, 32) == gray);
      assert (t.at (32, 26) == gray);
    }
  }

  // Return true if the colors a and b are within a few of each other in
  // each channel, as one sampled near a texture's pixel's middle is of the
  // pixel's.
  //
  bool
  near (uint32_t a, uint32_t b)
  {
    auto d = [] (uint32_t x, uint32_t y)
    {
      return x > y ? x - y : y - x;
    };

    return d (color_red (a), color_red (b)) <= 16     &&
           d (color_green (a), color_green (b)) <= 16 &&
           d (color_blue (a), color_blue (b)) <= 16   &&
           color_alpha (a) == color_alpha (b);
  }

  // Textures. A solid's color is by its texture's, sampled between its
  // nearest pixels and repeating past its edges, and a solid can be of some
  // of its mesh's triangles.
  //
  void
  test_textures ()
  {
    // Two by two: red, green, then blue, white.
    //
    const uint8_t px[16] {255, 0, 0, 255,      0, 255, 0, 255,
                          0, 0, 255, 255,      255, 255, 255, 255};

    const texture_data tx {px, 2, 2, 1};
    const quad_mesh    once  (-1.0f, 1.0f, 0.5f, 0.5f);
    const quad_mesh    twice (-1.0f, 1.0f, 0.5f, 0.5f, 2.0f, 2.0f);
    const mesh_data    ms[2] {once.data (), twice.data ()};
    const vec3         front {0.0f, 0.0f, 1.0f};
    const uint32_t     gray (rgba (20, 20, 20));

    auto draw = [&ms, &tx, front] (scene& t,
                                   uint32_t m,
                                   uint32_t first,
                                   uint32_t count,
                                   uint32_t color)
    {
      t.source = solid_source {ms, 2, &tx, 1};

      frame_begin (&t.f, 1);

      style back (style_none);
      back.background = rgba (20, 20, 20);
      push_style (&t.f, back);

      uint32_t a (emit (&t.f, "a"_k));
      set_size (&t.f, a, size_pixels (64.0f), size_pixels (64.0f));

      shape_solid (&t.f, a, 0.0f, 0.0f, 64.0f, 64.0f,
                   solid {m, first, count, 0, color, mat4_identity, front});

      t.render ();
    };

    // Each quarter its pixel's color about its middle (where a pixel is
    // sampled nearly alone), and by the solid's. Note that toward an edge it
    // is sampled with the opposite edge's, which repeats there.
    //
    {
      scene t (64, 64);
      draw (t, 0, 0, 6, rgba (255, 255, 255));

      assert (near (t.at (16, 16), rgba (255, 0, 0)));
      assert (near (t.at (48, 16), rgba (0, 255, 0)));
      assert (near (t.at (16, 48), rgba (0, 0, 255)));
      assert (near (t.at (48, 48), rgba (255, 255, 255)));

      // Halfway between red and green, between their middles.
      //
      const uint32_t c (t.at (32, 16));
      assert (color_red (c) > 100 && color_red (c) < 155);
      assert (color_green (c) > 100 && color_green (c) < 155);
    }

    {
      scene t (64, 64);
      draw (t, 0, 0, 6, rgba (255, 128, 255));

      assert (near (t.at (48, 48), rgba (255, 128, 255)));
    }

    // Repeating: twice across and down.
    //
    {
      scene t (64, 64);
      draw (t, 1, 0, 6, rgba (255, 255, 255));

      assert (near (t.at (8, 8), rgba (255, 0, 0)));
      assert (near (t.at (24, 24), rgba (255, 255, 255)));
      assert (t.at (40, 8) == t.at (8, 8));
      assert (t.at (40, 40) == t.at (8, 8));
      assert (t.at (56, 56) == t.at (24, 24));
    }

    // Its second triangle only (the bottom left half).
    //
    {
      scene t (64, 64);
      draw (t, 0, 3, 3, rgba (255, 255, 255));

      assert (near (t.at (16, 48), rgba (0, 0, 255)));
      assert (t.at (48, 16) == gray);
    }

    // Of levels: where a pixel covers two of its first level's pixels
    // across and down, the second, and where it covers less, the first.
    //
    {
      const uint8_t lv[20] {255, 0, 0, 255,      0, 255, 0, 255,
                            0, 0, 255, 255,      255, 255, 255, 255,
                            10, 200, 30, 255};

      const texture_data lt {lv, 2, 2, 2};
      const quad_mesh    many (-1.0f, 1.0f, 0.5f, 0.5f, 64.0f, 64.0f);
      const mesh_data    mm[2] {once.data (), many.data ()};

      auto level = [&mm, &lt, front] (scene& t, uint32_t m)
      {
        t.source = solid_source {mm, 2, &lt, 1};

        frame_begin (&t.f, 1);

        uint32_t a (emit (&t.f, "a"_k));
        set_size (&t.f, a, size_pixels (64.0f), size_pixels (64.0f));

        shape_solid (&t.f, a, 0.0f, 0.0f, 64.0f, 64.0f,
                     solid {m, 0, 6, 0, rgba (255, 255, 255),
                            mat4_identity, front});

        t.render ();
      };

      {
        scene t (64, 64);
        level (t, 1);

        for (uint32_t y (4); y < 64; y += 8)
          for (uint32_t x (4); x < 64; x += 8)
            assert (t.at (x, y) == rgba (10, 200, 30));
      }

      {
        scene t (64, 64);
        level (t, 0);

        assert (near (t.at (16, 16), rgba (255, 0, 0)));
        assert (near (t.at (48, 48), rgba (255, 255, 255)));
      }
    }
  }

  // Blending. A solid that covers ignores its texture's alpha; one that
  // doesn't is blended over what is under it, as the device would, and
  // leaves depth alone, so what is further but drawn after still covers it.
  // A pixel of alpha less than the cutoff isn't drawn at all.
  //
  void
  test_blends ()
  {
    // Half transparent red, a pixel.
    //
    const uint8_t      px[4] {100, 0, 0, 128};
    const texture_data tx {px, 1, 1, 1};
    const quad_mesh    nearer  (-1.0f, 1.0f, 0.25f, 0.25f);
    const quad_mesh    further (-1.0f, 1.0f, 0.75f, 0.75f);
    const mesh_data    ms[2] {nearer.data (), further.data ()};
    const vec3         front {0.0f, 0.0f, 1.0f};
    const uint32_t     gray (rgba (20, 20, 20));

    // Draw solids of the meshes, textures (texture_none for none), and
    // blends, each with a cutoff, into one rectangle.
    //
    struct one
    {
      uint32_t    mesh;
      uint32_t    texture;
      solid_blend blend;
      uint8_t     cutoff;
    };

    auto draw = [&ms, &tx, front] (scene& t, initializer_list<one> os)
    {
      t.source = solid_source {ms, 2, &tx, 1};

      frame_begin (&t.f, 1);

      style back (style_none);
      back.background = rgba (20, 20, 20);
      push_style (&t.f, back);

      uint32_t a (emit (&t.f, "a"_k));
      set_size (&t.f, a, size_pixels (16.0f), size_pixels (16.0f));

      for (const one& o: os)
      {
        solid sd {o.mesh, 0, 6, o.texture, rgba (255, 255, 255),
                  mat4_identity, front};

        sd.blend  = o.blend;
        sd.cutoff = o.cutoff;

        shape_solid (&t.f, a, 0.0f, 0.0f, 16.0f, 16.0f, sd);
      }

      t.render ();
    };

    auto at = [&draw] (solid_blend b, uint8_t c = 0)
    {
      scene t (16, 16);
      draw (t, {{0, 0, b, c}});
      return t.at (8, 8);
    };

    // 128 of 255 is 0.502 of the red and 0.498 of the gray.
    //
    assert (at (solid_blend::opaque)        == rgba (100, 0, 0));
    assert (at (solid_blend::alpha)         == rgba (60, 10, 10));
    assert (at (solid_blend::premultiplied) == rgba (110, 10, 10));
    assert (at (solid_blend::add)           == rgba (120, 20, 20));

    assert (at (solid_blend::opaque, 128) == rgba (100, 0, 0));
    assert (at (solid_blend::opaque, 129) == gray);
    assert (at (solid_blend::alpha, 129)  == gray);

    // Blended nearer, then further covering: the blend left no depth.
    //
    {
      scene t (16, 16);
      draw (t, {{0, 0, solid_blend::alpha, 0},
                {1, texture_none, solid_blend::opaque, 0}});

      assert (t.at (8, 8) == rgba (255, 255, 255));
    }

    // Covering nearer, then blended further: behind, so not drawn.
    //
    {
      scene t (16, 16);
      draw (t, {{0, texture_none, solid_blend::opaque, 0},
                {1, 0, solid_blend::add, 0}});

      assert (t.at (8, 8) == rgba (255, 255, 255));
    }
  }

  // Scale. Everything is stated in surface coordinates, so a frame laid out at
  // twice the size lands at twice the position.
  //
  void
  test_scale ()
  {
    for (uint32_t k (1); k != 3; ++k)
    {
      float f (static_cast<float> (k));

      scene t (128, 128);

      frame_begin (&t.f, 1);

      style s (style_none);
      s.background = rgba (255, 255, 255);
      push_style (&t.f, s);

      uint32_t a (emit (&t.f, "a"_k));
      set_size (&t.f, a, size_pixels (20.0f * f), size_pixels (20.0f * f));
      set_float_x (&t.f, a, 10.0f * f);
      set_float_y (&t.f, a, 10.0f * f);

      t.render ();

      assert (color_alpha (t.at (static_cast<uint32_t> (15.0f * f),
                                 static_cast<uint32_t> (15.0f * f))) == 255);
      assert (color_alpha (t.at (static_cast<uint32_t> (5.0f * f),
                                 static_cast<uint32_t> (5.0f * f))) == 0);
    }
  }

  // Write a frame worth looking at where the caller asks.
  //
  void
  write_scene (const char* path)
  {
    scene t (480, 200);

    frame_begin (&t.f, 1);

    style panel (style_none);
    panel.background     = rgba (28, 31, 38);
    panel.background_alt = rgba (44, 49, 60);
    panel.flags          = style_gradient;
    panel.corner         = corners (10);
    panel.border         = rgba (70, 78, 94);
    panel.border_width   = 1.0f;
    panel.text           = rgba (226, 230, 238);

    push_style (&t.f, panel);

    uint32_t bg (emit (&t.f, "bg"_k));
    set_size (&t.f, bg, size_parent (1.0f), size_parent (1.0f));
    set_float_x (&t.f, bg, 0.0f);
    set_float_y (&t.f, bg, 0.0f);

    style card (panel);
    card.background     = rgba (52, 120, 200);
    card.background_alt = rgba (86, 168, 236);
    card.corner         = corners (14, 14, 4, 4);
    card.border         = rgba (150, 200, 255);
    card.border_width   = 2.0f;

    for (uint64_t i (0); i != 4; ++i)
    {
      push_style (&t.f, card);

      uint32_t c (emit (&t.f, key {i}));
      set_size (&t.f, c, size_pixels (100.0f), size_pixels (72.0f));
      set_float_x (&t.f, c, 20.0f + static_cast<float> (i) * 112.0f);
      set_float_y (&t.f, c, 24.0f);
      label (&t.f, c, "card");
    }

    style bar (panel);
    bar.background   = rgba (200, 90, 60);
    bar.corner       = corners (6);
    bar.border_width = 0.0f;

    push_style (&t.f, bar);

    uint32_t clip (open_scope (&t.f, "clip"_k));
    t.f.flags[clip] |= element_clip | element_overflow_x;
    set_size (&t.f, clip, size_pixels (200.0f), size_pixels (40.0f));
    set_float_x (&t.f, clip, 20.0f);
    set_float_y (&t.f, clip, 128.0f);

    uint32_t wide (emit (&t.f, "wide"_k));
    set_size (&t.f, wide, size_pixels (400.0f), size_parent (1.0f));
    label (&t.f, wide, "clipped to the container");

    close_scope (&t.f, clip);

    t.render (rgba (16, 18, 22));

    if (!surface_write_png (&t.s, path))
    {
      fprintf (stderr, "driver: unable to write %s\n", path);
      exit (1);
    }

    printf ("%u commands, %u instances, %ux%u\n",
            t.d.command_count,
            t.d.instance_count,
            t.s.width,
            t.s.height);
  }
}

int
main (int argc, char* argv[])
{
  if (argc == 3 && strcmp (argv[1], "scene") == 0)
  {
    write_scene (argv[2]);
    return 0;
  }

  test_color_reaches_the_pixel ();
  test_color_glyph ();
  test_alpha ();
  test_clipping ();
  test_border ();
  test_rounded_corners ();
  test_shapes ();
  test_text ();
  test_gradient ();
  test_paint_order ();
  test_solids ();
  test_textures ();
  test_blends ();
  test_scale ();
}
