// Usage: argv[0] [--quiet]
//
// The workloads that are too large to state as a property.
//
// A test says that one thing holds. These say that everything still holds when
// the frame is a hundred times the size an interface has any business being,
// when the hierarchy is deeper than a stack would like, when a burst of input
// arrives faster than frames do, and when the numbers the application supplies
// are absurd. What each one checks is the same set of invariants, applied to a
// frame built to break a different one of them.
//
// Every workload reports what it cost, so a run of this is also the coarse
// measurement that says whether something has become slower by an order rather
// than by a percent.
//

#undef NDEBUG
#include <cassert>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <time.h>

// CLOCK_MONOTONIC_RAW is a Linux extension. It is preferred here because it is
// not disciplined by NTP and therefore cannot step underneath a measurement.
// Where the platform does not offer it, the ordinary monotonic clock is the
// closest equivalent available.
//
#ifndef CLOCK_MONOTONIC_RAW
#  define CLOCK_MONOTONIC_RAW CLOCK_MONOTONIC
#endif

#include <libcanvas/context.hxx>
#include <libcanvas/draw.hxx>
#include <libcanvas/frame.hxx>
#include <libcanvas/interaction.hxx>
#include <libcanvas/layout.hxx>
#include <libcanvas/text.hxx>

using namespace std;
using namespace canvas;
using namespace canvas::literals;

// The allocator, interposed.
//
// A frame in the steady state is meant to allocate nothing at all. The frame
// arrays are reservations taken once, and every count is reset rather than
// released, so the number below is expected to stand still however many frames
// run. It is checked rather than asserted in prose.
//
namespace
{
  unsigned long allocations (0);
}

void*
operator new (size_t n)
{
  ++allocations;

  void* p (malloc (n));

  if (p == nullptr)
    abort ();

  return p;
}

void*
operator new[] (size_t n)
{
  return operator new (n);
}

void
operator delete (void* p) noexcept
{
  free (p);
}

void
operator delete[] (void* p) noexcept
{
  free (p);
}

void
operator delete (void* p, size_t) noexcept
{
  free (p);
}

void
operator delete[] (void* p, size_t) noexcept
{
  free (p);
}

namespace
{
  bool quiet (false);

  double
  now () noexcept
  {
    timespec t;
    clock_gettime (CLOCK_MONOTONIC_RAW, &t);
    return static_cast<double> (t.tv_sec) +
           static_cast<double> (t.tv_nsec) * 1e-9;
  }

  void
  report (const char* what, uint32_t elements, double seconds)
  {
    if (quiet)
      return;

    printf ("  %-32s %9u elements  %8.2f ms  %7.1f ns/elem\n",
            what,
            elements,
            seconds * 1e3,
            elements != 0 ? seconds / elements * 1e9 : 0.0);
    fflush (stdout);
  }

  // A fixed generator, so a failing run is a run that can be repeated.
  //
  struct random
  {
    uint64_t s;

    explicit random (uint64_t seed) noexcept : s (seed) {}

    uint32_t
    next () noexcept
    {
      s ^= s << 13;
      s ^= s >> 7;
      s ^= s << 17;
      return static_cast<uint32_t> (s >> 32);
    }

    uint32_t
    below (uint32_t n) noexcept
    {
      return next () % n;
    }
  };

  // What every workload checks, whatever it was built to strain.
  //
  // The topology invariants are what the whole pipeline treats as given: a
  // parent precedes its children, a subtree is a contiguous range, and a range
  // lies inside its parent's. The geometry invariants are what a renderer and
  // a hit test both read: a rectangle is a number, and the region an element
  // is confined to is inside the region its parent was confined to.
  //
  void
  check (const frame* f)
  {
    assert (f->element_count != 0);
    assert (f->subtree_end[0] == f->element_count);

    for (uint32_t i (1); i != f->element_count; ++i)
    {
      uint32_t p (f->parent[i]);

      assert (p < i);
      assert (f->subtree_end[i] > i);
      assert (f->subtree_end[i] <= f->subtree_end[p]);

      const rect& b (f->bounds[i]);

      assert (isfinite (b.x0) && isfinite (b.y0));
      assert (isfinite (b.x1) && isfinite (b.y1));

      const rect& c (f->clip[i]);
      const rect& q (f->clip[p]);

      assert (c.x0 >= q.x0 && c.y0 >= q.y0);
      assert (c.x1 <= q.x1 || c.x1 <= c.x0);
      assert (c.y1 <= q.y1 || c.y1 <= c.y0);

      // Visibility is the one thing every later pass starts from, so it has to
      // agree with the two rectangles it was derived from.
      //
      rect v (rect_intersect (c, b));

      assert ((f->visible[i] != 0) == !rect_empty (v));
    }
  }

  const char* const words[16]
  {
    "amber", "brisk", "candid", "dapper", "eager", "fluent", "gilded",
    "hardy", "ivory", "jaunty", "keen", "lucid", "mellow", "nimble",
    "opal", "prime"
  };

  void
  label (frame* f, uint32_t i, const char* s)
  {
    equip_fixed_text (f, i, fixed_font_default, s,
                      static_cast<uint32_t> (strlen (s)),
                      texel (0, 0), texel (8, 16));
  }

  // One container with more children than an interface would ever put in one.
  //
  // The children of an element are the contiguous range that follows it, so
  // this is the arrangement where that range is longest and where a per parent
  // sweep is closest to a plain linear scan.
  //
  void
  stress_wide ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    const uint32_t n (200000);

    double t0 (now ());

    frame_begin (&f, 1);

    uint32_t view (open_scope (&f, "view"_k));
    f.flags[view] |= element_column | element_clip | element_overflow_y;
    set_size (&f, view, size_parent (1.0f), size_parent (1.0f));

    for (uint64_t i (0); i != n; ++i)
    {
      uint32_t row (emit (&f, key {i + 1}));
      set_size (&f, row, size_parent (1.0f), size_pixels (18.0f));
    }

    close_scope (&f, view);
    frame_end (&f);
    layout (&f, 1600.0f, 900.0f);

    double t1 (now ());

    check (&f);

    // The rows below the container are outside what it allows, so almost all
    // of them are gone before anything reads them again.
    //
    uint32_t seen (0);

    for (uint32_t i (0); i != f.element_count; ++i)
      seen += f.visible[i];

    assert (seen < 100);

    report ("one container, wide", f.element_count, t1 - t0);

    frame_destroy (&f);
  }

  // A hierarchy deeper than a recursive pass would survive.
  //
  // Nothing in the pipeline recurses, so the depth to test here is the one a
  // walk of the ancestor chain per element would have made quadratic.
  //
  void
  stress_deep ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    const uint32_t depth (30000);

    static uint32_t open[depth];

    double t0 (now ());

    frame_begin (&f, 1);

    for (uint64_t i (0); i != depth; ++i)
    {
      open[i] = open_scope (&f, key {i + 1});

      // Alternate between a fraction and an exact size, so the pass that
      // carries an anchor down meets a chain that changes what anchors it at
      // every level.
      //
      if ((i & 1) == 0)
        set_size (&f, open[i], size_parent (1.0f), size_children ());
      else
        set_size (&f, open[i], size_pixels (400.0f), size_children ());

      f.flags[open[i]] |= element_column;
    }

    uint32_t leaf (emit (&f, "leaf"_k));
    set_size (&f, leaf, size_pixels (20.0f), size_pixels (20.0f));

    for (uint32_t i (depth); i-- != 0;)
      close_scope (&f, open[i]);

    frame_end (&f);
    layout (&f, 1600.0f, 900.0f);

    double t1 (now ());

    check (&f);

    // The leaf is at the bottom of the chain and the chain sizes to it, so
    // every element above it reports the height of one element.
    //
    assert (f.size[axis_y][open[0]] == 20.0f);
    assert (f.size[axis_x][open[1]] == 400.0f);

    report ("one chain, deep", f.element_count, t1 - t0);

    frame_destroy (&f);
  }

  // Text, unique and repeated.
  //
  // A string is copied into the frame when it is attached, so a frame of
  // distinct strings and a frame of one string repeated cost the same per
  // element and differ only in what the byte buffer holds.
  //
  void
  stress_text ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    const uint32_t n (60000);

    char unique[n][12];

    for (uint32_t i (0); i != n; ++i)
      snprintf (unique[i], sizeof (unique[i]), "%s%u", words[i & 15], i);

    double t0 (now ());

    frame_begin (&f, 1);

    uint32_t view (open_scope (&f, "view"_k));
    f.flags[view] |= element_column;
    set_size (&f, view, size_parent (1.0f), size_parent (1.0f));

    for (uint64_t i (0); i != n; ++i)
    {
      uint32_t row (emit (&f, key {i + 1}));
      set_size (&f, row, size_text (), size_pixels (18.0f));
      label (&f, row, unique[i]);
    }

    close_scope (&f, view);
    frame_end (&f);
    layout (&f, 1600.0f, 900.0f);

    double t1 (now ());

    check (&f);

    uint32_t distinct_bytes (f.text_byte_count);

    // Every row is sized to what its own string measures.
    //
    for (uint32_t i (2); i != f.element_count; ++i)
      assert (f.size[axis_x][i] == f.text_size[axis_x][i]);

    double t2 (now ());

    frame_begin (&f, 2);

    view = open_scope (&f, "view"_k);
    f.flags[view] |= element_column;
    set_size (&f, view, size_parent (1.0f), size_parent (1.0f));

    for (uint64_t i (0); i != n; ++i)
    {
      uint32_t row (emit (&f, key {i + 1}));
      set_size (&f, row, size_text (), size_pixels (18.0f));
      label (&f, row, "the same string every time");
    }

    close_scope (&f, view);
    frame_end (&f);
    layout (&f, 1600.0f, 900.0f);

    double t3 (now ());

    check (&f);

    assert (f.text_byte_count != distinct_bytes);

    report ("text, every string distinct", f.element_count, t1 - t0);
    report ("text, one string repeated", f.element_count, t3 - t2);

    frame_destroy (&f);
  }

  // The order of a list changes every frame and its identities do not.
  //
  // Position is what an index means and identity is what a key means. A frame
  // that permutes its rows moves every index and no key, so a press lands on
  // the row the user pressed however far it has traveled since.
  //
  void
  stress_reorder ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    const uint32_t n (4000);
    const uint32_t frames (240);

    static uint32_t order[n];

    for (uint32_t i (0); i != n; ++i)
      order[i] = i;

    random   r (0x243f6a8885a308d3ull);
    uint64_t clock (1000000000ull);

    double t0 (now ());

    uint32_t landed (0);

    // Press the eleventh row from the top, which is at y in [200, 220). The
    // position is fixed and what occupies it is a different row every frame, so
    // a press there asks whether the identity the user pressed is the identity
    // that hears about it.
    //
    const uint32_t slot (10);

    uint64_t aimed_at (0);

    for (uint32_t pass (0); pass != frames; ++pass)
    {
      if (pass != 0)
      {
        push_event (&c, event {clock, 40.0f, 210.0f, 0.0f, 0.0f, 0,
                               event_button_press, 0});
        push_event (&c, event {clock, 40.0f, 210.0f, 0.0f, 0.0f, 0,
                               event_button_release, 0});
      }

      clock += 16666667ull;

      frame* f (context_begin (&c, clock));

      // Draw the permutation fresh after the press has been resolved.
      // Nothing about it is told to the library, which has only the keys to go
      // on.
      //
      for (uint32_t i (n); i-- != 1;)
      {
        uint32_t j (r.below (i + 1));
        uint32_t t (order[i]);

        order[i] = order[j];
        order[j] = t;
      }

      uint32_t view (open_scope (f, "view"_k));
      f->flags[view] |= element_column | element_clip | element_overflow_y;
      set_size (f, view, size_parent (1.0f), size_parent (1.0f));

      for (uint32_t i (0); i != n; ++i)
      {
        uint32_t row (emit (f, key {order[i] + 1ull}));
        set_size (f, row, size_parent (1.0f), size_pixels (20.0f));
        set_accepts (f, row, element_clickable);
      }

      close_scope (f, view);
      context_end (&c, 1600.0f, 900.0f);

      check (context_previous (&c));

      // The press was resolved against the frame the user saw, so what it
      // reached is the row that stood there while it did.
      //
      if (pass != 0)
      {
        assert (clicked (signal_of (&c, key_mix (key_mix (key_root,
                                                          "view"_k.v),
                                                 aimed_at))));
        ++landed;
      }

      aimed_at = order[slot] + 1ull;
    }

    double t1 (now ());

    assert (landed == frames - 1);

    report ("reorder, identity held", n * frames, t1 - t0);

    context_destroy (&c);
  }

  // Input arriving faster than frames do.
  //
  // The queue holds what happened between two frames. A burst past its
  // capacity drops the oldest record, and movement is coalesced before it can
  // contribute, so what a burst cannot do is push out a transition.
  //
  void
  stress_input ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    auto build ([] (context* x)
    {
      frame* f (context_frame (x));

      for (uint64_t i (0); i != 64; ++i)
      {
        uint32_t e (emit (f, key {i + 1}));
        set_size (f, e, size_pixels (100.0f), size_pixels (40.0f));
        set_float_x (f, e, 0.0f);
        set_float_y (f, e, static_cast<float> (i) * 40.0f);
        set_accepts (f, e, element_clickable | element_scrollable);
      }
    });

    uint64_t clock (1000000000ull);

    auto tick ([&clock, &c, &build] ()
    {
      clock += 16666667ull;
      context_begin (&c, clock);
      build (&c);
      context_end (&c, 1600.0f, 900.0f);
      check (context_previous (&c));
    });

    tick ();

    double t0 (now ());

    const uint32_t frames (400);
    const uint32_t moves (20000);

    random r (0xb7e151628aed2a6bull);

    for (uint32_t pass (0); pass != frames; ++pass)
    {
      // Move the pointer as fast as the hardware can report it. Each record
      // replaces the one before it, so the queue holds one however many
      // arrive.
      //
      for (uint32_t i (0); i != moves; ++i)
      {
        float x (static_cast<float> (r.below (1600)));
        float y (static_cast<float> (r.below (900)));

        push_event (&c, event {clock, x, y, 0.0f, 0.0f, 0,
                               event_pointer_move, 0});
      }

      // The pointer ends up on the third element, and a press and a release
      // arrive behind the burst.
      //
      push_event (&c, event {clock, 50.0f, 100.0f, 0.0f, 0.0f, 0,
                             event_pointer_move, 0});
      push_event (&c, event {clock, 50.0f, 100.0f, 0.0f, 0.0f, 0,
                             event_button_press, 0});
      push_event (&c, event {clock, 50.0f, 100.0f, 0.0f, 0.0f, 0,
                             event_button_release, 0});

      assert (c.events.count < 8);

      tick ();

      assert (clicked (signal_of (&c, key_mix (key_root, 3ull))));
      assert (hovered (signal_of (&c, key_mix (key_root, 3ull))));
    }

    double t1 (now ());

    assert (c.events.dropped == 0);

    // Send a burst of transitions rather than of movement, which is the one a
    // queue can genuinely overrun.
    //
    for (uint32_t i (0); i != c.events.capacity + 64; ++i)
    {
      push_event (&c, event {clock, 50.0f, 20.0f, 0.0f, 0.0f, 0,
                             event_button_press, 0});
      push_event (&c, event {clock, 50.0f, 20.0f, 0.0f, 0.0f, 0,
                             event_button_release, 0});
    }

    assert (c.events.dropped != 0);
    assert (c.events.count == c.events.capacity);

    tick ();

    // The queue kept the newest records, so the last thing the user did is
    // what the frame reports.
    //
    assert (clicked (signal_of (&c, key_mix (key_root, 1ull))));

    report ("input burst", frames * moves, t1 - t0);

    context_destroy (&c);
  }

  // Scroll offsets no interface would ask for.
  //
  // The offset is a number the application owns, so the library is handed
  // whatever the application computed, including what it computed wrongly. A
  // rectangle stays a number and clipping still holds.
  //
  void
  stress_scroll ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    const float offsets[]
    {
      0.0f, 1.0f, -1.0f, 1e6f, -1e6f, 1e30f, -1e30f, 1e38f
    };

    double t0 (now ());

    for (float off: offsets)
    {
      frame_begin (&f, 1);

      uint32_t view (open_scope (&f, "view"_k));
      f.flags[view] |= element_column | element_clip | element_overflow_y;
      set_size (&f, view, size_pixels (400.0f), size_pixels (300.0f));
      set_scroll (&f, view, off, off);

      for (uint64_t i (0); i != 2000; ++i)
      {
        uint32_t row (emit (&f, key {i + 1}));
        set_size (&f, row, size_parent (1.0f), size_pixels (20.0f));
      }

      close_scope (&f, view);
      frame_end (&f);
      layout (&f, 1600.0f, 900.0f);

      check (&f);

      // Nothing reaches past what the container allows, however far the
      // content was pushed.
      //
      for (uint32_t i (2); i != f.element_count; ++i)
        if (f.visible[i] != 0)
        {
          assert (f.bounds[i].x1 > f.clip[i].x0);
          assert (f.bounds[i].x0 < f.clip[i].x1);
          assert (f.bounds[i].y1 > f.clip[i].y0);
          assert (f.bounds[i].y0 < f.clip[i].y1);
        }
    }

    double t1 (now ());

    report ("extreme scroll", 2000 * 8, t1 - t0);

    frame_destroy (&f);
  }

  // The viewport changing every frame, including to sizes a compositor reports
  // while a window is being dragged and to ones it never would.
  //
  void
  stress_resize ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    const float sizes[][2]
    {
      {1600.0f, 900.0f}, {0.0f, 0.0f},   {1.0f, 1.0f},
      {3.0f, 4000.0f},   {16384.0f, 16384.0f}, {320.0f, 240.0f},
      {1.0f, 0.0f},      {0.0f, 1.0f},   {7680.0f, 2160.0f}
    };

    uint64_t clock (1000000000ull);

    double t0 (now ());

    const uint32_t rounds (60);

    for (uint32_t pass (0); pass != rounds; ++pass)
      for (const auto& s: sizes)
      {
        clock += 16666667ull;

        frame* f (context_begin (&c, clock));

        uint32_t page (open_scope (f, "page"_k));
        f->flags[page] |= element_column | element_clip;
        set_size (f, page, size_parent (1.0f), size_parent (1.0f));

        for (uint64_t i (0); i != 400; ++i)
        {
          uint32_t row (open_scope (f, key {i + 1}));
          set_size (f, row, size_parent (1.0f), size_pixels (24.0f));

          uint32_t icon (emit (f, "icon"_k));
          set_size (f, icon, size_pixels (24.0f), size_parent (1.0f));

          uint32_t text (emit (f, "text"_k));
          set_size (f, text, size_parent (0.5f), size_parent (1.0f));
          label (f, text, words[i & 15]);

          close_scope (f, row);
        }

        close_scope (f, page);
        context_end (&c, s[0], s[1]);

        const frame* p (context_previous (&c));

        check (p);

        assert (p->bounds[0].x1 - p->bounds[0].x0 == floorf (s[0]));
        assert (p->bounds[0].y1 - p->bounds[0].y0 == floorf (s[1]));
      }

    double t1 (now ());

    report ("resize", rounds * 9 * 1201, t1 - t0);

    context_destroy (&c);
  }

  // A whole frame, end to end, at the size the budget is stated for.
  //
  // The passes above each strain one thing. This one is the shape of a real
  // interface and reports what the pipeline costs from an empty frame to draw
  // data a renderer would consume.
  //
  void
  stress_pipeline ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    draw_list d;
    assert (draw_list_create (&d, draw_config {}));

    const uint32_t rows (10000);
    const uint32_t frames (200);

    uint64_t clock (1000000000ull);

    unsigned long settled (0);

    double t0 (now ());

    for (uint32_t pass (0); pass != frames; ++pass)
    {
      clock += 16666667ull;

      frame* f (context_begin (&c, clock));

      uint32_t view (open_scope (f, "view"_k));
      f->flags[view] |= element_column | element_clip | element_overflow_y;
      set_size (f, view, size_parent (1.0f), size_parent (1.0f));
      set_scroll (f, view, 0.0f, static_cast<float> (pass) * 13.0f);
      set_accepts (f, view, element_scrollable);

      for (uint64_t i (0); i != rows; ++i)
      {
        uint32_t row (open_scope (f, key {i + 1}));
        set_size (f, row, size_parent (1.0f), size_pixels (22.0f));
        set_accepts (f, row, element_clickable);

        uint32_t name (emit (f, "name"_k));
        set_size (f, name, size_text (), size_parent (1.0f));
        label (f, name, words[i & 15]);

        close_scope (f, row);
      }

      close_scope (f, view);
      context_end (&c, 1600.0f, 900.0f);

      generate_draw_data (&d, context_previous (&c), glyph_source {1}, nullptr);

      // Nothing was allocated to describe this frame, lay it out, or compile
      // it. The first frame is where the reservations are taken, so the count
      // is read after it and compared against every frame that follows.
      //
      if (pass == 0)
        settled = allocations;
      else
        assert (allocations == settled);
    }

    double t1 (now ());

    check (context_previous (&c));

    assert (d.instance_count != 0);
    assert (d.command_count != 0);

    if (!quiet)
      printf ("  %-32s %9u elements  %8.3f ms/frame  %6u commands\n",
              "whole pipeline",
              context_previous (&c)->element_count,
              (t1 - t0) / frames * 1e3,
              d.command_count);

    draw_list_destroy (&d);
    context_destroy (&c);
  }
}

int
main (int argc, char* argv[])
{
  for (int i (1); i != argc; ++i)
    if (strcmp (argv[i], "--quiet") == 0)
      quiet = true;

  if (!quiet)
    printf ("stress\n");

  stress_wide ();
  stress_deep ();
  stress_text ();
  stress_reorder ();
  stress_input ();
  stress_scroll ();
  stress_resize ();
  stress_pipeline ();
}
