// Usage: argv[0] [invalid]
//
// Test describing a frame at a display scale. The application describes in
// logical units and everything the frame keeps is in physical pixels, so each
// test describes in round logical numbers and checks the physical result.
//
// With the invalid argument, describe a frame at a scale of zero, which
// violates frame_begin()'s precondition. The violation is reported to stderr
// and the driver exits with status 1, which is driven from the testscript.
//

#undef NDEBUG
#include <cassert>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <libcanvas/contract.hxx>

#include <libcanvas/draw.hxx>
#include <libcanvas/frame.hxx>
#include <libcanvas/layout.hxx>
#include <libcanvas/scene.hxx>
#include <libcanvas/style.hxx>
#include <libcanvas/text.hxx>

using namespace std;
using namespace canvas;

namespace
{
  uint64_t clock_ns (0);

  void
  begin (frame* f, float k)
  {
    clock_ns += 16666667ull;
    frame_begin (f, clock_ns, k);
  }

  bool
  near (float a, float b)
  {
    return fabsf (a - b) < 0.01f;
  }

  bool
  near (vec3 a, vec3 b)
  {
    return near (a.x, b.x) && near (a.y, b.y) && near (a.z, b.z);
  }

  constexpr float view_w (1280.0f);
  constexpr float view_h (720.0f);

  // The lengths of a size specification are scaled while a fraction of the
  // parent and the strictness are not.
  //
  void
  test_sizes ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f, 1.5f);

    uint32_t a (emit (&f, key {1}));
    set_size (&f, a, size_pixels (100.0f, 1.0f, 20.0f), size_pixels (30.0f));

    uint32_t b (emit (&f, key {2}));
    set_size (&f, b, size_parent (0.5f, 0.0f, 10.0f), size_pixels (30.0f));

    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.size[axis_x][a], 150.0f));
    assert (near (f.size[axis_y][a], 45.0f));
    assert (near (f.spec[axis_x][a].min_size, 30.0f));
    assert (near (f.spec[axis_x][a].strictness, 1.0f));

    assert (near (f.spec[axis_x][b].value, 0.5f));
    assert (near (f.spec[axis_x][b].min_size, 15.0f));
    assert (near (f.size[axis_x][b], view_w * 0.5f));

    frame_destroy (&f);
  }

  // The built-in font's metrics are scaled, and so is a text element's
  // padding.
  //
  void
  test_fixed_text ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f, 1.5f);

    uint32_t a (emit (&f, key {1}));
    set_size (&f, a, size_text (16.0f), size_text (4.0f));
    equip_fixed_text (&f, a, fixed_font_default, "OK", 2,
                      texel (0, 0), texel (8, 16));

    frame_end (&f);
    layout (&f, view_w, view_h);

    // Expect two characters of eight, plus sixteen, all at one and a half.
    //
    assert (near (f.size[axis_x][a], (2.0f * 8.0f + 16.0f) * 1.5f));
    assert (near (f.size[axis_y][a], (16.0f + 4.0f) * 1.5f));

    // The glyphs themselves are drawn at the scaled advance and height.
    //
    const text_ref& r (f.text_run[a]);
    assert (r.size == 2);

    const shaped_glyph& g0 (f.shaped[r.offset]);
    const shaped_glyph& g1 (f.shaped[r.offset + 1]);

    assert (near (g1.x - g0.x, 8.0f * 1.5f));
    assert (near (g0.h, 16.0f * 1.5f));

    frame_destroy (&f);
  }

  // Floating positions and scroll offsets are scaled.
  //
  void
  test_positions ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f, 2.0f);

    uint32_t a (emit (&f, key {1}));
    set_size (&f, a, size_pixels (10.0f), size_pixels (10.0f));
    set_float_x (&f, a, 10.0f);
    set_float_y (&f, a, 20.0f);

    uint32_t view (open_scope (&f, key {2}));
    f.flags[view] |= element_column | element_overflow_y | element_clip;
    set_size (&f, view, size_pixels (100.0f), size_pixels (50.0f));
    set_float_x (&f, view, 0.0f);
    set_float_y (&f, view, 100.0f);
    set_scroll (&f, view, 0.0f, 30.0f);

    uint32_t row (emit (&f, key {3}));
    set_size (&f, row, size_parent (1.0f), size_pixels (40.0f));

    close_scope (&f, view);
    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.bounds[a].x0, 20.0f));
    assert (near (f.bounds[a].y0, 40.0f));

    // The row starts at the top of the view, moved up by the offset.
    //
    assert (near (f.bounds[row].y0, (100.0f - 30.0f) * 2.0f));

    frame_destroy (&f);
  }

  // A style's corner radii and border width are drawn scaled, and pushing the
  // same style again still folds into the one already appended.
  //
  void
  test_style ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f, 1.5f);

    style s (style_none);
    s.background   = rgba (1, 2, 3);
    s.corner       = corners (4);
    s.border_width = 2.0f;

    push_style (&f, s);
    uint32_t n (f.style_count);
    push_style (&f, s);
    assert (f.style_count == n);

    uint32_t a (emit (&f, key {1}));
    set_size (&f, a, size_pixels (10.0f), size_pixels (10.0f));

    frame_end (&f);
    layout (&f, view_w, view_h);

    draw_list d;
    assert (draw_list_create (&d, draw_config {}));

    generate_draw_data (&d, &f, glyph_source {0});

    draw_data dd (draw_data_of (&d));
    assert (dd.instance_count == 1);
    assert (dd.instances[0].corner == corners (6));
    assert (near (dd.instances[0].border_width, 3.0f));

    draw_list_destroy (&d);
    frame_destroy (&f);

    // Each radius is rounded to the nearest pixel and clamped to a byte.
    //
    assert (corners_scaled (corners (200, 1, 2, 0), 1.5f) ==
            corners (255, 2, 3, 0));
    assert (corners_scaled (corners (7), 1.0f) == corners (7));
  }

  // A placement's position is scaled, its rotation and magnification are not.
  //
  void
  test_scene ()
  {
    frame f;
    scene s;

    assert (frame_create (&f, frame_config {}));
    assert (scene_create (&s, 1024));

    begin (&f, 2.0f);
    scene_begin (&s);

    uint32_t a (open_scope (&f, key {1}));
    set_size (&f, a, size_pixels (100.0f), size_pixels (100.0f));

    uint32_t b (emit (&f, key {2}));
    set_size (&f, b, size_pixels (10.0f), size_pixels (10.0f));

    close_scope (&f, a);
    frame_end (&f);
    layout (&f, view_w, view_h);

    set_transform (&s,
                   a,
                   transform {{50.0f, 0.0f, 0.0f}, quat_identity, 2.0f});
    set_transform (&s,
                   b,
                   transform {{10.0f, 0.0f, 0.0f}, quat_identity, 0.5f});

    scene_resolve (&s, &f);

    // The outer moves by fifty logical units, a hundred pixels. The inner
    // moves by ten (twenty pixels) in its parent's frame, which magnifies by
    // two.
    //
    assert (near (s.world[a].position, vec3 {100.0f, 0.0f, 0.0f}));
    assert (near (s.world[a].scale, 2.0f));
    assert (near (s.world[b].position, vec3 {140.0f, 0.0f, 0.0f}));
    assert (near (s.world[b].scale, 1.0f));

    scene_destroy (&s);
    frame_destroy (&f);
  }

  // At a fractional scale lengths rarely land on a pixel, and layout still
  // snaps to the physical pixel grid without leaving gaps between
  // neighbors.
  //
  void
  test_pixel_grid ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f, 1.25f);

    uint32_t col (open_scope (&f, key {1}));
    f.flags[col] |= element_column;
    set_size (&f, col, size_pixels (100.0f), size_pixels (100.0f));

    uint32_t r[3];
    for (uint64_t i (0); i != 3; ++i)
    {
      r[i] = emit (&f, key {i + 2});
      set_size (&f, r[i], size_parent (1.0f), size_pixels (10.0f));
    }

    close_scope (&f, col);
    frame_end (&f);
    layout (&f, view_w, view_h);

    for (uint32_t i (0); i != 3; ++i)
    {
      const rect& b (f.bounds[r[i]]);

      assert (b.x0 == floorf (b.x0) && b.x1 == floorf (b.x1));
      assert (b.y0 == floorf (b.y0) && b.y1 == floorf (b.y1));

      if (i != 0)
        assert (b.y0 == f.bounds[r[i - 1]].y1);
    }

    // Three rows of twelve and a half pixels span thirty seven of them.
    //
    assert (f.bounds[r[2]].y1 - f.bounds[r[0]].y0 == 37.0f);

    frame_destroy (&f);
  }

  // Report a contract violation and exit with a status the testscript can
  // check (see the foundation test for the reason).
  //
  [[noreturn]] void
  exit_handler (const canvas::contract_violation& v)
  {
    fprintf (stderr,
             "%s violated: %s\n",
             canvas::contract_kind_name (v.kind),
             v.expression);

    exit (1);
  }
}

int
main (int argc, char* argv[])
{
  if (argc == 2)
  {
    if (strcmp (argv[1], "invalid") != 0)
      return 2;

    canvas::set_contract_handler (&exit_handler);

    frame f;
    assert (frame_create (&f, frame_config {}));
    frame_begin (&f, 1, 0.0f);

    // The handler exits. Reaching here means the precondition was not
    // checked.
    //
    return 3;
  }

  test_sizes ();
  test_fixed_text ();
  test_positions ();
  test_style ();
  test_scene ();
  test_pixel_grid ();
}
