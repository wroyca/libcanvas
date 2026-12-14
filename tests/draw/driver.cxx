// Usage: argv[0] [dump|shapes|solids]
//
// Draw data is checked as data. What a frame compiles into is inspected
// directly, which is the property the whole representation exists to have.
//
// With dump the frame is printed, and the testscript compares it against
// what is written there. A change to the compiler that alters the picture
// shows up as a difference in the dump rather than as a rendering that has to
// be looked at.
//

#undef NDEBUG
#include <cassert>

#include <cstdio>
#include <cstring>

#include <libcanvas/draw.hxx>
#include <libcanvas/frame.hxx>
#include <libcanvas/layout.hxx>
#include <libcanvas/style.hxx>
#include <libcanvas/text.hxx>

using namespace std;
using namespace canvas;
using namespace canvas::literals;

namespace
{
  constexpr float view_w (800.0f);
  constexpr float view_h (600.0f);

  // A font whose every character is eight wide on a sixteen pixel line, taken
  // from one region of a notional atlas.
  //
  const glyph_source test_font {7};

  void
  label (frame* f, uint32_t i, const char* s)
  {
    uint32_t n (static_cast<uint32_t> (strlen (s)));
    equip_fixed_text (f, i, fixed_font_default, s, n,
                      texel (0, 0), texel (8, 16));
  }

  const style plain {rgba (40, 44, 52),
                     color_transparent,
                     rgba (90, 96, 110),
                     rgba (220, 223, 228),
                     corners (6),
                     1.0f,
                     1.0f,
                     0};

  // Color is stated in one order and has to arrive in the same one. Getting
  // this wrong produces a plausible looking but wrong palette, so it is
  // checked against the bytes rather than against another expression.
  //
  void
  test_color_order ()
  {
    uint32_t c (rgba (0x11, 0x22, 0x33, 0x44));

    assert (color_red (c) == 0x11);
    assert (color_green (c) == 0x22);
    assert (color_blue (c) == 0x33);
    assert (color_alpha (c) == 0x44);

    uint8_t bytes[4];
    memcpy (bytes, &c, 4);

    assert (bytes[0] == 0x11);
    assert (bytes[1] == 0x22);
    assert (bytes[2] == 0x33);
    assert (bytes[3] == 0x44);

    // Fading scales the alpha and leaves the color alone.
    //
    uint32_t h (color_fade (c, 0.5f));

    assert (color_red (h) == 0x11);
    assert (color_alpha (h) == 0x22);
    assert (color_alpha (color_fade (c, 0.0f)) == 0);
    assert (color_alpha (color_fade (c, 1.0f)) == 0x44);

    assert (corners (1, 2, 3, 4) == 0x04030201u);
    assert (corners (5) == 0x05050505u);
  }

  // A run of elements sharing an appearance costs one entry.
  //
  void
  test_style_sharing ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    frame_begin (&f, 1);

    // Entry zero draws nothing, so an element that says nothing needs no
    // special case.
    //
    assert (f.style_count == 1);
    assert (f.current_style == 0);

    push_style (&f, plain);
    assert (f.style_count == 2);

    for (uint64_t i (0); i != 1000; ++i)
      emit (&f, key {i});

    // Describe a thousand elements wearing one appearance.
    //
    assert (f.style_count == 2);

    for (uint32_t i (1); i != f.element_count; ++i)
      assert (f.style_index[i] == 1);

    // A scope restores what it replaced by putting the index back.
    //
    style other (plain);
    other.background = rgba (200, 30, 30);

    uint16_t saved (push_style (&f, other));
    assert (f.style_count == 3);
    uint32_t a (emit (&f, "a"_k));
    f.current_style = saved;

    uint32_t b (emit (&f, "b"_k));

    assert (f.style_index[a] == 2);
    assert (f.style_index[b] == 1);

    frame_end (&f);
    frame_destroy (&f);
  }

  // Check what a frame compiles into.
  //
  void
  test_generation ()
  {
    frame f;
    draw_list d;

    assert (frame_create (&f, frame_config {}));
    assert (draw_list_create (&d, draw_config {}));

    frame_begin (&f, 1);
    push_style (&f, plain);

    uint32_t a (emit (&f, "a"_k));
    set_size (&f, a, size_pixels (100.0f), size_pixels (40.0f));
    set_float_x (&f, a, 10.0f);
    set_float_y (&f, a, 20.0f);

    uint32_t b (emit (&f, "b"_k));
    set_size (&f, b, size_pixels (100.0f), size_pixels (40.0f));
    set_float_x (&f, b, 10.0f);
    set_float_y (&f, b, 80.0f);
    label (&f, b, "Save");

    frame_end (&f);
    layout (&f, view_w, view_h);
    generate_draw_data (&d, &f, test_font);

    // Two rectangles and four glyphs, in one command, because rectangles and
    // glyphs share a stream and both share a clipping region. Separate
    // streams put a command break between every background and its label.
    //
    assert (d.instance_count == 6);
    assert (d.command_count == 1);
    assert (d.commands[0].count == 6);
    assert (d.commands[0].texture == 7);

    // Geometry comes through unchanged from layout.
    //
    assert (d.instances[0].x0 == 10.0f);
    assert (d.instances[0].y0 == 20.0f);
    assert (d.instances[0].x1 == 110.0f);
    assert (d.instances[0].y1 == 60.0f);
    assert (d.instances[0].color == plain.background);
    assert (d.instances[0].corner == corners (6));
    assert (d.instances[0].border_width == 1.0f);

    // Glyphs follow the rectangle of the element that carries them, advancing
    // from its left edge on a baseline under the ascent.
    //
    for (uint32_t i (0); i != 4; ++i)
    {
      const quad_instance& q (d.instances[2 + i]);

      assert ((q.flags & quad_glyph) != 0);
      assert (q.x0 == 10.0f + static_cast<float> (i) * 8.0f);
      assert (q.x1 == q.x0 + 8.0f);
      assert (q.y0 == 80.0f);
      assert (q.color == plain.text);
      assert (q.color_alt == texel (0, 0));
      assert (q.border == texel (8, 16));
    }

    assert ((d.instances[0].flags & quad_glyph) == 0);

    // An element that says nothing about its appearance contributes nothing.
    //
    frame_begin (&f, 2);
    uint32_t c (emit (&f, "c"_k));
    set_size (&f, c, size_pixels (50.0f), size_pixels (50.0f));
    frame_end (&f);
    layout (&f, view_w, view_h);
    generate_draw_data (&d, &f, test_font);

    assert (d.instance_count == 0);
    assert (d.command_count == 0);

    draw_list_destroy (&d);
    frame_destroy (&f);
  }

  // Clipping starts a new command, and what layout culled contributes nothing.
  //
  void
  test_commands_and_culling ()
  {
    frame f;
    draw_list d;

    assert (frame_create (&f, frame_config {}));
    assert (draw_list_create (&d, draw_config {}));

    frame_begin (&f, 1);
    push_style (&f, plain);

    // This one is outside every container, so it shares the root's region.
    //
    uint32_t head (emit (&f, "head"_k));
    set_size (&f, head, size_pixels (200.0f), size_pixels (30.0f));
    set_float_x (&f, head, 0.0f);
    set_float_y (&f, head, 0.0f);

    uint32_t view (open_scope (&f, "view"_k));
    f.flags[view] |= element_column | element_clip | element_overflow_y;
    set_size (&f, view, size_pixels (200.0f), size_pixels (100.0f));
    set_float_x (&f, view, 0.0f);
    set_float_y (&f, view, 50.0f);

    // Describe twenty rows of twenty in a container a hundred tall. Five are
    // seen.
    //
    for (uint64_t i (0); i != 20; ++i)
    {
      uint32_t row (emit (&f, key {i}));
      set_size (&f, row, size_parent (1.0f), size_pixels (20.0f));
    }

    close_scope (&f, view);

    uint32_t foot (emit (&f, "foot"_k));
    set_size (&f, foot, size_pixels (200.0f), size_pixels (30.0f));
    set_float_x (&f, foot, 0.0f);
    set_float_y (&f, foot, 200.0f);

    frame_end (&f);
    layout (&f, view_w, view_h);
    generate_draw_data (&d, &f, test_font);

    // Expect the heading, the container, five rows, and the footing.
    //
    assert (d.instance_count == 8);

    // Expect three commands: the heading and the container share the root's
    // region, the rows are confined to the container, and the footing returns
    // to the root's region.
    //
    assert (d.command_count == 3);
    assert (d.commands[0].count == 2);
    assert (d.commands[1].count == 5);
    assert (d.commands[2].count == 1);

    assert (d.commands[1].clip.y1 == 150.0f);
    assert (d.commands[2].clip.y1 == view_h);

    // Instances run in order, so a command names a contiguous range.
    //
    assert (d.commands[0].first == 0);
    assert (d.commands[1].first == 2);
    assert (d.commands[2].first == 7);

    draw_list_destroy (&d);
    frame_destroy (&f);
  }

  // Storage is reused, and a frame produces the same data every time.
  //
  void
  test_repeatable ()
  {
    frame f;
    draw_list d;

    assert (frame_create (&f, frame_config {}));
    assert (draw_list_create (&d, draw_config {}));

    const quad_instance* base (d.instances);

    uint32_t first_count (0);

    for (int pass (0); pass != 4; ++pass)
    {
      frame_begin (&f, static_cast<uint64_t> (pass) + 1);
      push_style (&f, plain);

      for (uint64_t i (0); i != 200; ++i)
      {
        uint32_t e (emit (&f, key {i}));
        set_size (&f, e, size_pixels (40.0f), size_pixels (20.0f));
        set_float_x (&f, e, static_cast<float> (i % 10) * 45.0f);
        set_float_y (&f, e, static_cast<float> (i / 10) * 25.0f);
        label (&f, e, "item");
      }

      frame_end (&f);
      layout (&f, view_w, view_h);
      generate_draw_data (&d, &f, test_font);

      if (pass == 0)
        first_count = d.instance_count;

      assert (d.instance_count == first_count);
      assert (d.instances == base);

      // Expect two hundred elements, each a rectangle and four glyphs.
      //
      assert (d.instance_count == 200 * 5);
    }

    draw_list_destroy (&d);
    frame_destroy (&f);
  }

  // Return what an instance is, as printed.
  //
  const char*
  kind (uint32_t flags)
  {
    return (flags & quad_glyph)   != 0 ? "glyph"   :
           (flags & quad_segment) != 0 ? "segment" :
           (flags & quad_ellipse) != 0 ? "ellipse" : "rect ";
  }

  // Print the draw data, a line for each command and for each instance.
  //
  void
  print (const draw_list& d)
  {
    printf ("commands %u instances %u solids %u\n",
            d.command_count,
            d.instance_count,
            d.solid_count);

    for (uint32_t i (0); i != d.command_count; ++i)
    {
      const draw_command& c (d.commands[i]);

      if (c.solid != UINT32_MAX)
        printf ("command %u solid %u", i, c.solid);
      else
        printf ("command %u texture %u first %u count %u",
                i, c.texture, c.first, c.count);

      printf (" clip %g %g %g %g\n",
              static_cast<double> (c.clip.x0),
              static_cast<double> (c.clip.y0),
              static_cast<double> (c.clip.x1),
              static_cast<double> (c.clip.y1));
    }

    for (uint32_t i (0); i != d.solid_count; ++i)
    {
      const solid_instance& o (d.solids[i]);

      printf ("solid %u %g %g %g %g mesh %u first %u count %u texture %d"
              " color %08x light %g %g %g translation %g %g %g%s\n",
              i,
              static_cast<double> (o.x0),
              static_cast<double> (o.y0),
              static_cast<double> (o.x1),
              static_cast<double> (o.y1),
              o.mesh,
              o.first,
              o.count,
              static_cast<int32_t> (o.texture),
              o.color,
              static_cast<double> (o.lx),
              static_cast<double> (o.ly),
              static_cast<double> (o.lz),
              static_cast<double> (o.transform[12]),
              static_cast<double> (o.transform[13]),
              static_cast<double> (o.transform[14]),
              (o.flags & solid_clear) != 0 ? " clear" : "");
    }

    for (uint32_t i (0); i != d.instance_count; ++i)
    {
      const quad_instance& q (d.instances[i]);

      printf ("%s %u %g %g %g %g color %08x alt %08x border %08x"
              " corner %08x width %g\n",
              kind (q.flags),
              i,
              static_cast<double> (q.x0),
              static_cast<double> (q.y0),
              static_cast<double> (q.x1),
              static_cast<double> (q.y1),
              q.color,
              q.color_alt,
              q.border,
              q.corner,
              static_cast<double> (q.border_width));
    }
  }

  // Print the frame as data, which is what a golden comparison reads.
  //
  void
  dump ()
  {
    frame f;
    draw_list d;

    assert (frame_create (&f, frame_config {}));
    assert (draw_list_create (&d, draw_config {}));

    frame_begin (&f, 1);
    push_style (&f, plain);

    uint32_t bar (open_scope (&f, "bar"_k));
    f.flags[bar] |= element_clip;
    set_size (&f, bar, size_pixels (240.0f), size_pixels (32.0f));
    set_float_x (&f, bar, 8.0f);
    set_float_y (&f, bar, 8.0f);

    uint32_t save (emit (&f, "save"_k));
    set_size (&f, save, size_text (12.0f), size_parent (1.0f));
    label (&f, save, "Save");

    uint32_t quit (emit (&f, "quit"_k));
    set_size (&f, quit, size_text (12.0f), size_parent (1.0f));
    label (&f, quit, "Quit");

    close_scope (&f, bar);

    frame_end (&f);
    layout (&f, view_w, view_h);
    generate_draw_data (&d, &f, test_font);

    print (d);

    draw_list_destroy (&d);
    frame_destroy (&f);
  }

  // Print a frame of solids: a view's, at twice the scale, where its
  // rectangle is, between its rectangle and its text, and splitting its
  // shapes' run, the first into each rectangle clearing it.
  //
  void
  solids ()
  {
    frame f;
    draw_list d;

    assert (frame_create (&f, frame_config {}));
    assert (draw_list_create (&d, draw_config {}));

    frame_begin (&f, 1, 2.0f);
    push_style (&f, plain);

    const vec3 l {0.0f, 0.0f, 1.0f};

    uint32_t view (emit (&f, "view"_k));
    set_size (&f, view, size_pixels (100.0f), size_pixels (50.0f));
    set_float_x (&f, view, 8.0f);
    set_float_y (&f, view, 8.0f);

    shape_solid (&f, view, 0.0f, 0.0f, 100.0f, 50.0f,
                 solid {3, 0, 36, texture_none, rgba (255, 0, 0),
                        mat4_translation (vec3 {1.0f, 2.0f, 3.0f}), l});
    shape_solid (&f, view, 0.0f, 0.0f, 100.0f, 50.0f,
                 solid {4, 6, 12, 7, rgba (0, 255, 0), mat4_identity, l});
    shape_segment (&f, view, 0.0f, 0.0f, 50.0f, 25.0f, 2.0f,
                   rgba (255, 0, 0));
    shape_solid (&f, view, 50.0f, 0.0f, 100.0f, 25.0f,
                 solid {5, 0, 3, texture_none, rgba (0, 0, 255),
                        mat4_identity, l});
    label (&f, view, "a");

    frame_end (&f);
    layout (&f, view_w, view_h);
    generate_draw_data (&d, &f, test_font);

    print (d);

    draw_list_destroy (&d);
    frame_destroy (&f);
  }

  // Print a frame of shapes: a plot's, at twice the scale, drawn after its
  // rectangle and before its text, where it is, and those of an element
  // clipped out of view, which aren't.
  //
  void
  shapes ()
  {
    frame f;
    draw_list d;

    assert (frame_create (&f, frame_config {}));
    assert (draw_list_create (&d, draw_config {}));

    frame_begin (&f, 1, 2.0f);
    push_style (&f, plain);

    uint32_t panel (open_scope (&f, "panel"_k));
    f.flags[panel] |= element_clip | element_column;
    set_size (&f, panel, size_pixels (100.0f), size_pixels (50.0f));
    set_float_x (&f, panel, 8.0f);
    set_float_y (&f, panel, 8.0f);

    uint32_t plot (emit (&f, "plot"_k));
    set_size (&f, plot, size_parent (1.0f), size_pixels (50.0f));
    shape_segment (&f, plot, 0.0f, 0.0f, 50.0f, 25.0f, 2.0f,
                   rgba (255, 0, 0));
    shape_ellipse (&f, plot, 10.0f, 10.0f, 30.0f, 20.0f, rgba (0, 255, 0),
                   rgba (0, 0, 255), 1.0f);
    label (&f, plot, "a");

    uint32_t out (emit (&f, "out"_k));
    set_size (&f, out, size_parent (1.0f), size_pixels (50.0f));
    shape_segment (&f, out, 0.0f, 0.0f, 10.0f, 10.0f, 1.0f,
                   rgba (255, 0, 0));

    close_scope (&f, panel);

    frame_end (&f);
    layout (&f, view_w, view_h);
    generate_draw_data (&d, &f, test_font);

    print (d);

    draw_list_destroy (&d);
    frame_destroy (&f);
  }
}

int
main (int argc, char* argv[])
{
  if (argc == 2 && strcmp (argv[1], "dump") == 0)
  {
    dump ();
    return 0;
  }

  if (argc == 2 && strcmp (argv[1], "shapes") == 0)
  {
    shapes ();
    return 0;
  }

  if (argc == 2 && strcmp (argv[1], "solids") == 0)
  {
    solids ();
    return 0;
  }

  test_color_order ();
  test_style_sharing ();
  test_generation ();
  test_commands_and_culling ();
  test_repeatable ();
}
