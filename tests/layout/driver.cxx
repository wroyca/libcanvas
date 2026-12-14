// Usage: argv[0]
//
// Layout is checked against stated geometry rather than against recorded
// output, so a test says what the arrangement means and fails when the
// meaning changes.
//

#undef NDEBUG
#include <cassert>

#include <cmath>

#include <libcanvas/frame.hxx>
#include <libcanvas/layout.hxx>
#include <libcanvas/text.hxx>

using namespace std;
using namespace canvas;
using namespace canvas::literals;

namespace
{
  uint64_t clock_ns (0);

  void
  begin (frame* f)
  {
    clock_ns += 16666667ull;
    frame_begin (f, clock_ns);
  }

  void
  label (frame* f, uint32_t i, const char* s, uint32_t n)
  {
    equip_fixed_text (f, i, fixed_font_default, s, n,
                      texel (0, 0), texel (8, 16));
  }

  // Take an element out of the flow so that several independent subjects can
  // share one frame without competing for the space their parent hands out.
  //
  void
  detach (frame* f, uint32_t i)
  {
    set_float_x (f, i, 0.0f);
    set_float_y (f, i, 0.0f);
  }

  bool
  near (float a, float b)
  {
    return fabsf (a - b) < 0.01f;
  }

  // The viewport every test lays out in.
  //
  constexpr float view_w (1280.0f);
  constexpr float view_h (720.0f);

  // Check sizes that resolve without looking at anything else.
  //
  void
  test_independent_sizes ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);

    uint32_t a (emit (&f, key {1}));
    set_size (&f, a, size_pixels (100.0f), size_pixels (30.0f));

    uint32_t b (emit (&f, key {2}));
    set_size (&f, b, size_text (), size_text ());
    label (&f, b, "Delete", 6);

    // Padding is added to what the text occupies.
    //
    uint32_t c (emit (&f, key {3}));
    set_size (&f, c, size_text (16.0f), size_text (4.0f));
    label (&f, c, "OK", 2);

    // The text kind on an element with no text measures as its padding alone.
    //
    uint32_t d (emit (&f, key {4}));
    set_size (&f, d, size_text (12.0f), size_text ());

    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.size[axis_x][a], 100.0f));
    assert (near (f.size[axis_y][a], 30.0f));

    assert (near (f.size[axis_x][b], 48.0f));  // Six characters at eight.
    assert (near (f.size[axis_y][b], 16.0f));  // One line.

    assert (near (f.size[axis_x][c], 32.0f));  // Two at eight, plus sixteen.
    assert (near (f.size[axis_y][c], 20.0f));

    assert (near (f.size[axis_x][d], 12.0f));
    assert (near (f.size[axis_y][d], 0.0f));

    frame_destroy (&f);
  }

  // A fraction resolves against the nearest ancestor that is definite, and an
  // ancestor that sizes to its children is passed over.
  //
  void
  test_fraction_of_ancestor ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);

    // Put one directly under the root.
    //
    uint32_t half (emit (&f, key {1}));
    set_size (&f, half, size_parent (0.5f), size_parent (0.25f));
    detach (&f, half);

    // Put one under a container that hugs its children. That container cannot
    // say how wide it is until its children are sized, so the fraction resolves
    // against the root instead.
    //
    uint32_t hug (open_scope (&f, key {2}));
    set_size (&f, hug, size_children (), size_children ());
    detach (&f, hug);
    uint32_t under_hug (emit (&f, key {3}));
    set_size (&f, under_hug, size_parent (0.25f), size_pixels (10.0f));
    close_scope (&f, hug);

    // Put one under a container with an exact size, which does anchor.
    //
    uint32_t fixed (open_scope (&f, key {4}));
    set_size (&f, fixed, size_pixels (400.0f), size_pixels (200.0f));
    detach (&f, fixed);
    uint32_t under_fixed (emit (&f, key {5}));
    set_size (&f, under_fixed, size_parent (0.5f), size_parent (0.5f));
    close_scope (&f, fixed);

    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.size[axis_x][half], 640.0f));
    assert (near (f.size[axis_y][half], 180.0f));

    assert (near (f.size[axis_x][under_hug], 320.0f));
    assert (near (f.size[axis_x][under_fixed], 200.0f));
    assert (near (f.size[axis_y][under_fixed], 100.0f));

    // The container that hugs took the width of the child that resolved
    // against the root.
    //
    assert (near (f.size[axis_x][hug], 320.0f));
    assert (near (f.size[axis_y][hug], 10.0f));

    frame_destroy (&f);
  }

  // An element that sizes to its children sums them along the axis it lays
  // them out on and takes the largest across it.
  //
  void
  test_size_from_children ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);

    uint32_t row (open_scope (&f, key {1}));
    set_size (&f, row, size_children (), size_children ());
    for (uint64_t i (0); i != 3; ++i)
    {
      uint32_t c (emit (&f, key {i}));
      set_size (&f, c, size_pixels (25.0f), size_pixels (10.0f + i * 5.0f));
    }
    close_scope (&f, row);

    uint32_t col (open_scope (&f, key {2}));
    f.flags[col] |= element_column;
    set_size (&f, col, size_children (), size_children ());
    for (uint64_t i (0); i != 3; ++i)
    {
      uint32_t c (emit (&f, key {i}));
      set_size (&f, c, size_pixels (25.0f + i * 5.0f), size_pixels (10.0f));
    }
    close_scope (&f, col);

    // Nest them. The outer container sums what the inner ones report, and the
    // reverse sweep has each inner total finished before the outer reads it.
    //
    uint32_t outer (open_scope (&f, key {3}));
    set_size (&f, outer, size_children (), size_children ());
    for (uint64_t g (0); g != 2; ++g)
    {
      uint32_t inner (open_scope (&f, key {g}));
      f.flags[inner] |= element_column;
      set_size (&f, inner, size_children (), size_children ());
      for (uint64_t i (0); i != 2; ++i)
      {
        uint32_t c (emit (&f, key {i}));
        set_size (&f, c, size_pixels (20.0f), size_pixels (15.0f));
      }
      close_scope (&f, inner);
    }
    close_scope (&f, outer);

    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.size[axis_x][row], 75.0f));  // Summed along.
    assert (near (f.size[axis_y][row], 20.0f));  // Largest across.

    assert (near (f.size[axis_x][col], 35.0f));
    assert (near (f.size[axis_y][col], 30.0f));

    assert (near (f.size[axis_x][outer], 40.0f));  // Two columns of twenty.
    assert (near (f.size[axis_y][outer], 30.0f));  // Two rows of fifteen.

    frame_destroy (&f);
  }

  // Children sit end to end along the layout axis with no gap and no overlap,
  // and fill the container across it.
  //
  void
  test_flow ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);

    uint32_t col (open_scope (&f, key {1}));
    f.flags[col] |= element_column;
    set_size (&f, col, size_pixels (300.0f), size_pixels (400.0f));

    uint32_t r[4];
    for (uint64_t i (0); i != 4; ++i)
    {
      r[i] = emit (&f, key {i});
      set_size (&f, r[i], size_parent (1.0f), size_pixels (50.0f));
    }
    close_scope (&f, col);

    frame_end (&f);
    layout (&f, view_w, view_h);

    for (uint32_t i (0); i != 4; ++i)
    {
      assert (near (f.bounds[r[i]].y0, static_cast<float> (i) * 50.0f));
      assert (near (rect_height (f.bounds[r[i]]), 50.0f));
      assert (near (rect_width (f.bounds[r[i]]), 300.0f));

      if (i != 0)
        assert (near (f.bounds[r[i - 1]].y1, f.bounds[r[i]].y0));
    }

    frame_destroy (&f);
  }

  // Check what happens when the children do not fit.
  //
  void
  test_overflow_resolution ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    // Have two children ask for eighty in a hundred. One will not move and the
    // other gives up everything it has to.
    //
    begin (&f);
    uint32_t box (open_scope (&f, key {1}));
    set_size (&f, box, size_pixels (100.0f), size_pixels (50.0f));
    uint32_t strict (emit (&f, key {2}));
    set_size (&f, strict, size_pixels (80.0f, 1.0f), size_pixels (50.0f));
    uint32_t soft (emit (&f, key {3}));
    set_size (&f, soft, size_pixels (80.0f, 0.0f), size_pixels (50.0f));
    close_scope (&f, box);
    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.size[axis_x][strict], 80.0f));
    assert (near (f.size[axis_x][soft], 20.0f));
    assert (near (f.size[axis_x][box], 100.0f));

    // Add a floor that shrinking respects. The soft child cannot go below
    // thirty, so it stops there and the overflow that remains is real.
    //
    begin (&f);
    box = open_scope (&f, key {1});
    set_size (&f, box, size_pixels (100.0f), size_pixels (50.0f));
    strict = emit (&f, key {2});
    set_size (&f, strict, size_pixels (80.0f, 1.0f), size_pixels (50.0f));
    soft = emit (&f, key {3});
    set_size (&f, soft, size_pixels (80.0f, 0.0f, 30.0f), size_pixels (50.0f));
    close_scope (&f, box);
    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.size[axis_x][strict], 80.0f));
    assert (near (f.size[axis_x][soft], 30.0f));

    // Make every child immovable. Here the sizes are kept and the extent
    // reports the overflow rather than leaving it unresolved and silent.
    //
    begin (&f);
    box = open_scope (&f, key {1});
    set_size (&f, box, size_pixels (100.0f), size_pixels (50.0f));
    uint32_t a (emit (&f, key {2}));
    set_size (&f, a, size_pixels (80.0f, 1.0f), size_pixels (50.0f));
    uint32_t b (emit (&f, key {3}));
    set_size (&f, b, size_pixels (80.0f, 1.0f), size_pixels (50.0f));
    close_scope (&f, box);
    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.size[axis_x][a], 80.0f));
    assert (near (f.size[axis_x][b], 80.0f));
    assert (near (f.view_bounds[axis_x][box], 160.0f));

    // Two children giving equally share the shortfall in proportion to what
    // each has to give.
    //
    begin (&f);
    box = open_scope (&f, key {1});
    set_size (&f, box, size_pixels (100.0f), size_pixels (50.0f));
    a = emit (&f, key {2});
    set_size (&f, a, size_pixels (100.0f, 0.0f), size_pixels (50.0f));
    b = emit (&f, key {3});
    set_size (&f, b, size_pixels (100.0f, 0.0f), size_pixels (50.0f));
    close_scope (&f, box);
    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.size[axis_x][a], 50.0f));
    assert (near (f.size[axis_x][b], 50.0f));

    frame_destroy (&f);
  }

  // An element takes the space its siblings leave by asking for more of its
  // parent than is left and refusing nothing. There is no growth pass, so this
  // is the arrangement that expresses filling.
  //
  void
  test_fill_remaining ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);
    uint32_t bar (open_scope (&f, key {1}));
    set_size (&f, bar, size_pixels (500.0f), size_pixels (40.0f));

    uint32_t left (emit (&f, key {2}));
    set_size (&f, left, size_pixels (120.0f, 1.0f), size_parent (1.0f));

    uint32_t fill (emit (&f, key {3}));
    set_size (&f, fill, size_parent (1.0f, 0.0f), size_parent (1.0f));

    uint32_t right (emit (&f, key {4}));
    set_size (&f, right, size_pixels (80.0f, 1.0f), size_parent (1.0f));

    close_scope (&f, bar);
    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.size[axis_x][left], 120.0f));
    assert (near (f.size[axis_x][fill], 300.0f));
    assert (near (f.size[axis_x][right], 80.0f));
    assert (near (f.bounds[right].x1, 500.0f));

    frame_destroy (&f);
  }

  // A container that allows its children to exceed it leaves their sizes
  // alone, and a fraction beneath it resolves against the container.
  //
  void
  test_overflow_allowed ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);
    uint32_t view (open_scope (&f, key {1}));
    f.flags[view] |= element_column | element_overflow_y | element_clip;
    set_size (&f, view, size_pixels (200.0f), size_pixels (100.0f));

    uint32_t rows[6];
    for (uint64_t i (0); i != 6; ++i)
    {
      rows[i] = emit (&f, key {i});
      set_size (&f, rows[i], size_parent (1.0f), size_pixels (50.0f));
    }
    close_scope (&f, view);
    frame_end (&f);
    layout (&f, view_w, view_h);

    // Expect six rows of fifty in a hundred, none of them shrunk.
    //
    for (uint32_t i (0); i != 6; ++i)
      assert (near (f.size[axis_y][rows[i]], 50.0f));

    assert (near (f.view_bounds[axis_y][view], 300.0f));

    // The width resolved against the container rather than against the root.
    //
    assert (near (f.size[axis_x][rows[0]], 200.0f));

    frame_destroy (&f);
  }

  // Scrolling displaces the children of one element and nothing else.
  //
  void
  test_scroll ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);
    uint32_t view (open_scope (&f, key {1}));
    f.flags[view] |= element_column | element_overflow_y | element_clip;
    set_size (&f, view, size_pixels (200.0f), size_pixels (100.0f));
    set_scroll (&f, view, 0.0f, 60.0f);

    uint32_t head (emit (&f, key {99}));
    f.flags[head] |= element_fixed_y;
    set_size (&f, head, size_parent (1.0f), size_pixels (20.0f));

    uint32_t rows[6];
    for (uint64_t i (0); i != 6; ++i)
    {
      rows[i] = emit (&f, key {i});
      set_size (&f, rows[i], size_parent (1.0f), size_pixels (50.0f));
    }
    close_scope (&f, view);
    frame_end (&f);
    layout (&f, view_w, view_h);

    // The heading is pinned and stays where it was placed.
    //
    assert (near (f.bounds[head].y0, 0.0f));

    // The rows moved up by the offset. The first row follows the heading, so
    // it starts at twenty less the offset.
    //
    assert (near (f.bounds[rows[0]].y0, 20.0f - 60.0f));
    assert (near (f.bounds[rows[1]].y0, 70.0f - 60.0f));

    // Clipping bounds what is seen without moving anything.
    //
    assert (near (f.clip[rows[0]].y1, 100.0f));
    assert (f.visible[rows[1]] != 0);
    assert (f.visible[rows[5]] == 0);   // Starts at 270, clipped away.

    frame_destroy (&f);
  }

  // A floating element sits where its parent puts it, takes no part in the
  // flow and receives none of the space its parent distributes.
  //
  void
  test_floating ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);
    uint32_t box (open_scope (&f, key {1}));
    f.flags[box] |= element_column;
    set_size (&f, box, size_pixels (200.0f), size_children ());

    uint32_t a (emit (&f, key {2}));
    set_size (&f, a, size_pixels (100.0f), size_pixels (30.0f));

    uint32_t over (emit (&f, key {3}));
    set_size (&f, over, size_pixels (40.0f), size_pixels (40.0f));
    set_float_x (&f, over, 150.0f);
    set_float_y (&f, over, 5.0f);

    uint32_t b (emit (&f, key {4}));
    set_size (&f, b, size_pixels (100.0f), size_pixels (30.0f));

    close_scope (&f, box);
    frame_end (&f);
    layout (&f, view_w, view_h);

    // The flow ignored the floating element, so the two rows are adjacent.
    //
    assert (near (f.bounds[a].y0, 0.0f));
    assert (near (f.bounds[b].y0, 30.0f));

    // The container sized to the flow alone.
    //
    assert (near (f.size[axis_y][box], 60.0f));

    assert (near (f.bounds[over].x0, 150.0f));
    assert (near (f.bounds[over].y0, 5.0f));

    // Float on one axis and flow on the other.
    //
    begin (&f);
    box = open_scope (&f, key {1});
    f.flags[box] |= element_column;
    set_size (&f, box, size_pixels (200.0f), size_pixels (200.0f));
    uint32_t half (emit (&f, key {2}));
    set_size (&f, half, size_pixels (50.0f), size_pixels (20.0f));
    set_float_x (&f, half, 70.0f);
    close_scope (&f, box);
    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.bounds[half].x0, 70.0f));
    assert (near (f.bounds[half].y0, 0.0f));

    // A floating child adds nothing to what its parent sizes to and everything
    // to how far the parent's content reaches. A canvas that places its items
    // at absolute offsets has no flow at all, so the extent that bounds its
    // scroll comes from nowhere else.
    //
    begin (&f);
    box = open_scope (&f, key {1});
    f.flags[box] |= element_clip | element_overflow_x | element_overflow_y;
    set_size (&f, box, size_pixels (200.0f), size_pixels (100.0f));
    set_scroll (&f, box, 0.0f, 0.0f);

    uint32_t item[3];

    for (uint64_t i (0); i != 3; ++i)
    {
      item[i] = emit (&f, key {i + 2});
      set_size (&f, item[i], size_pixels (60.0f), size_pixels (40.0f));
      set_float_x (&f, item[i], static_cast<float> (i) * 90.0f);
      set_float_y (&f, item[i], static_cast<float> (i) * 70.0f);
    }

    // A heading pinned against the scroll stays where it is however far the
    // content moves, so it bounds nothing.
    //
    uint32_t pinned (emit (&f, key {9}));
    set_size (&f, pinned, size_pixels (600.0f), size_pixels (600.0f));
    set_float_x (&f, pinned, 0.0f);
    set_float_y (&f, pinned, 0.0f);
    f.flags[pinned] |= element_fixed_x | element_fixed_y;

    close_scope (&f, box);
    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.view_bounds[axis_x][box], 240.0f));
    assert (near (f.view_bounds[axis_y][box], 180.0f));

    frame_destroy (&f);
  }

  // Clipping narrows what descendants are allowed without moving them, and it
  // accumulates through nesting.
  //
  void
  test_nested_clipping ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);

    uint32_t outer (open_scope (&f, key {1}));
    f.flags[outer] |= element_clip | element_overflow_x | element_overflow_y;
    set_size (&f, outer, size_pixels (200.0f), size_pixels (200.0f));

    uint32_t inner (open_scope (&f, key {2}));
    f.flags[inner] |= element_clip | element_overflow_x | element_overflow_y;
    set_size (&f, inner, size_pixels (400.0f), size_pixels (100.0f));

    uint32_t leaf (emit (&f, key {3}));
    set_size (&f, leaf, size_pixels (500.0f), size_pixels (500.0f));

    close_scope (&f, inner);
    close_scope (&f, outer);
    frame_end (&f);
    layout (&f, view_w, view_h);

    // The inner container is not clipped by itself, so its own rectangle is
    // the four hundred it asked for, bounded only by the outer one.
    //
    assert (near (f.clip[inner].x1, 200.0f));
    assert (near (f.clip[inner].y1, 200.0f));

    // The leaf is bounded by both. The narrower edge of each pair wins.
    //
    assert (near (f.clip[leaf].x1, 200.0f));
    assert (near (f.clip[leaf].y1, 100.0f));

    assert (f.visible[leaf] != 0);

    frame_destroy (&f);
  }

  // Arrangements that have no sensible answer still have a defined one.
  //
  void
  test_degenerate ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    // Lay out a frame with nothing in it.
    //
    begin (&f);
    frame_end (&f);
    layout (&f, view_w, view_h);
    assert (near (rect_width (f.bounds[0]), view_w));
    assert (near (rect_height (f.bounds[0]), view_h));

    // Lay out a viewport with no area. Everything collapses and nothing is
    // visible.
    //
    begin (&f);
    uint32_t a (emit (&f, key {1}));
    set_size (&f, a, size_parent (1.0f), size_parent (1.0f));
    frame_end (&f);
    layout (&f, 0.0f, 0.0f);
    assert (near (f.size[axis_x][a], 0.0f));
    assert (f.visible[a] == 0);

    // Lay out a parent with no area and children that want some.
    //
    begin (&f);
    uint32_t box (open_scope (&f, key {1}));
    set_size (&f, box, size_pixels (0.0f), size_pixels (0.0f));
    uint32_t c (emit (&f, key {2}));
    set_size (&f, c, size_pixels (50.0f, 0.0f), size_pixels (50.0f, 0.0f));
    close_scope (&f, box);
    frame_end (&f);
    layout (&f, view_w, view_h);
    assert (near (f.size[axis_x][c], 0.0f));
    assert (f.visible[c] == 0);

    // An element with no size still has a defined rectangle.
    //
    begin (&f);
    uint32_t z (emit (&f, key {1}));
    set_size (&f, z, size_pixels (0.0f), size_pixels (0.0f));
    frame_end (&f);
    layout (&f, view_w, view_h);
    assert (rect_empty (f.bounds[z]));
    assert (f.visible[z] == 0);

    // Ask for a fraction of a container that hugs its children, where the chain
    // reaches the root without meeting anything definite in between.
    //
    begin (&f);
    uint32_t h1 (open_scope (&f, key {1}));
    set_size (&f, h1, size_children (), size_children ());
    uint32_t h2 (open_scope (&f, key {2}));
    set_size (&f, h2, size_children (), size_children ());
    uint32_t frac (emit (&f, key {3}));
    set_size (&f, frac, size_parent (0.5f), size_pixels (10.0f));
    close_scope (&f, h2);
    close_scope (&f, h1);
    frame_end (&f);
    layout (&f, view_w, view_h);
    assert (near (f.size[axis_x][frac], view_w * 0.5f));

    frame_destroy (&f);
  }

  // Check the arrangement a card grid produces. A wide run of leaves under one
  // parent is the shape the passes are built around, so it is checked at a
  // size where an arithmetic mistake shows.
  //
  void
  test_wide_grid ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    const uint32_t n (10000);
    const float    w (110.0f);
    const float    h (72.0f);
    const float    gap (10.0f);
    const uint32_t columns (11);

    begin (&f);

    uint32_t view (open_scope (&f, key {1}));
    f.flags[view] |= element_clip | element_overflow_y;
    set_size (&f, view, size_pixels (1280.0f), size_pixels (600.0f));
    set_scroll (&f, view, 0.0f, 500.0f);

    uint32_t canvas (open_scope (&f, key {2}));
    f.flags[canvas] |= element_overflow_y;
    set_size (&f,
              canvas,
              size_parent (1.0f),
              size_pixels (static_cast<float> (n / columns + 1u) * (h + gap)));

    for (uint32_t i (0); i != n; ++i)
    {
      uint32_t c (emit (&f, key {i}));
      set_size (&f, c, size_pixels (w), size_pixels (h));
      uint32_t cx (i % columns);
      uint32_t cy (i / columns);

      set_float_x (&f, c, static_cast<float> (cx) * (w + gap));
      set_float_y (&f, c, static_cast<float> (cy) * (h + gap));
    }

    close_scope (&f, canvas);
    close_scope (&f, view);
    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (f.element_count == n + 3);

    // Every card is where the application put it, moved by the scroll.
    //
    // A stride never lands on the bound, so this compares rather than
    // testing for inequality.
    //
    for (uint32_t i (0); i < n; i += 617)
    {
      uint32_t c (view + 2 + i);
      uint32_t cx (i % columns);
      uint32_t cy (i / columns);
      float    x (static_cast<float> (cx) * (w + gap));
      float    y (static_cast<float> (cy) * (h + gap) - 500.0f);

      assert (near (f.bounds[c].x0, x));
      assert (near (f.bounds[c].y0, y));
      assert (near (rect_width (f.bounds[c]), w));
    }

    // The scroll brought a band of them into view and left the rest out.
    //
    uint32_t seen (0);
    for (uint32_t i (0); i != n; ++i)
      seen += f.visible[view + 2 + i];

    assert (seen > 0 && seen < n);

    frame_destroy (&f);
  }

  // Deep nesting reaches the same answer as the equivalent flat arrangement,
  // and neither pass recurses to get there.
  //
  void
  test_deep_nesting ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    const uint32_t depth (2048);
    uint32_t       stack[depth];

    begin (&f);

    for (uint32_t i (0); i != depth; ++i)
    {
      stack[i] = open_scope (&f, key {i});
      f.flags[stack[i]] |= element_column;
      set_size (&f, stack[i], size_children (), size_children ());
    }

    uint32_t leaf (emit (&f, key {9999}));
    set_size (&f, leaf, size_pixels (40.0f), size_pixels (25.0f));

    for (uint32_t i (depth); i-- != 0;)
      close_scope (&f, stack[i]);

    frame_end (&f);
    layout (&f, view_w, view_h);

    // Every container took the size of the one leaf at the bottom.
    //
    for (uint32_t i (0); i != depth; ++i)
    {
      assert (near (f.size[axis_x][stack[i]], 40.0f));
      assert (near (f.size[axis_y][stack[i]], 25.0f));
      assert (near (f.bounds[stack[i]].x0, 0.0f));
    }

    assert (near (f.bounds[leaf].x1, 40.0f));

    frame_destroy (&f);
  }

  // Layout is a pure function of the frame. The same description laid out
  // twice gives the same answer, and nothing carries over from the frame
  // before it.
  //
  void
  test_no_carry_over ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    // Describe a frame that leaves sizes large.
    //
    begin (&f);
    uint32_t big (open_scope (&f, key {1}));
    set_size (&f, big, size_pixels (900.0f), size_pixels (600.0f));
    uint32_t c1 (emit (&f, key {2}));
    set_size (&f, c1, size_pixels (800.0f), size_pixels (500.0f));
    close_scope (&f, big);
    frame_end (&f);
    layout (&f, view_w, view_h);
    assert (near (f.size[axis_x][c1], 800.0f));

    // Describe the same indices, saying nothing about size. An element that
    // says nothing hugs its children, so a leaf is empty rather than inheriting
    // what the frame before it left.
    //
    begin (&f);
    uint32_t box (open_scope (&f, key {1}));
    uint32_t c2 (emit (&f, key {2}));
    close_scope (&f, box);
    frame_end (&f);
    layout (&f, view_w, view_h);

    assert (near (f.size[axis_x][c2], 0.0f));
    assert (near (f.size[axis_y][c2], 0.0f));
    assert (near (f.size[axis_x][box], 0.0f));

    // Lay out the same description twice.
    //
    for (int pass (0); pass != 2; ++pass)
    {
      begin (&f);
      uint32_t r (open_scope (&f, key {1}));
      set_size (&f, r, size_pixels (300.0f), size_pixels (100.0f));
      uint32_t a (emit (&f, key {2}));
      set_size (&f, a, size_parent (0.5f), size_parent (1.0f));
      close_scope (&f, r);
      frame_end (&f);
      layout (&f, view_w, view_h);

      assert (near (f.size[axis_x][a], 150.0f));
      assert (near (f.size[axis_y][a], 100.0f));
    }

    frame_destroy (&f);
  }

  // Edges land on whole pixels, so what is drawn and what is hit round the
  // same way.
  //
  void
  test_pixel_grid ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);
    uint32_t col (open_scope (&f, key {1}));
    f.flags[col] |= element_column;
    set_size (&f, col, size_pixels (100.0f), size_pixels (100.0f));

    uint32_t r[3];
    for (uint64_t i (0); i != 3; ++i)
    {
      r[i] = emit (&f, key {i});
      set_size (&f, r[i], size_parent (1.0f), size_pixels (33.3f));
    }
    close_scope (&f, col);
    frame_end (&f);
    layout (&f, view_w, view_h);

    for (uint32_t i (0); i != 3; ++i)
    {
      const rect& b (f.bounds[r[i]]);

      assert (b.x0 == floorf (b.x0));
      assert (b.y0 == floorf (b.y0));
      assert (b.x1 == floorf (b.x1));
      assert (b.y1 == floorf (b.y1));
    }

    frame_destroy (&f);
  }

  // Neighbors meet on the pixel grid: snapping leaves neither a gap nor an
  // overlap between them, even when their sizes are fractional.
  //
  // Note that rows of twelve and a half pixels are what catches snapping each
  // origin and then adding the size, which leaves a pixel of gap between the
  // second row and the third.
  //
  void
  test_neighbors_meet ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);
    uint32_t col (open_scope (&f, key {1}));
    f.flags[col] |= element_column;
    set_size (&f, col, size_pixels (100.0f), size_pixels (100.0f));

    uint32_t r[4];
    for (uint64_t i (0); i != 4; ++i)
    {
      r[i] = emit (&f, key {i + 2});
      set_size (&f, r[i], size_parent (1.0f), size_pixels (12.5f));
    }
    close_scope (&f, col);
    frame_end (&f);
    layout (&f, view_w, view_h);

    for (uint32_t i (1); i != 4; ++i)
      assert (f.bounds[r[i]].y0 == f.bounds[r[i - 1]].y1);

    assert (f.bounds[r[3]].y1 - f.bounds[r[0]].y0 == 50.0f);

    frame_destroy (&f);
  }
}

int
main ()
{
  test_independent_sizes ();
  test_fraction_of_ancestor ();
  test_size_from_children ();
  test_flow ();
  test_overflow_resolution ();
  test_fill_remaining ();
  test_overflow_allowed ();
  test_scroll ();
  test_floating ();
  test_nested_clipping ();
  test_degenerate ();
  test_wide_grid ();
  test_deep_nesting ();
  test_no_carry_over ();
  test_pixel_grid ();
  test_neighbors_meet ();
}
