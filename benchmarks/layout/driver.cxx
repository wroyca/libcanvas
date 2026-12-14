// Usage: driver [--quick] [scene] [count] [filter]
//
// Per pass cost of layout, on the three arrangements an interface produces.
//
// The storage these passes read was chosen by measurement (see
// layout_sizes_independent() for the comparison). What this reports now is
// what each pass costs, so that a change which moves one of them is visible.
//
// A filter runs one measurement, which lets a counter session attribute its
// events to a single kernel instead of to the whole sweep.
//

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <common/bench.hxx>
#include <common/scene.hxx>

#include <libcanvas/draw.hxx>
#include <libcanvas/frame.hxx>
#include <libcanvas/layout.hxx>
#include <libcanvas/text.hxx>

using namespace std;
using namespace canvas::benchmarks;
using namespace canvas;

namespace
{
  const char* only (nullptr);

  bool
  wanted (const char* name)
  {
    return only == nullptr || strstr (name, only) != nullptr;
  }

  const float view_w (1600.0f);
  const float view_h (900.0f);

#define CANVAS_BENCH(NAME, CALL)                       \
  do                                                    \
  {                                                     \
    if (!wanted (NAME))                                 \
      break;                                            \
                                                        \
    run r (run_start (NAME, n, reps));                  \
                                                        \
    while (run_round (r))                               \
      for (int q (0); q != r.reps; ++q)                 \
      {                                                 \
        CALL;                                           \
        keep_memory ();                                 \
      }                                                 \
                                                        \
    run_report (r);                                     \
  } while (false)

  void
  measure (const char* scene_name,
           void (*build) (frame*, uint32_t),
           uint32_t count,
           int reps)
  {
    frame f;

    if (!frame_create (&f, frame_config {}))
    {
      fprintf (stderr, "driver: unable to reserve frame storage\n");
      exit (1);
    }

    frame_begin (&f, 1);
    build (&f, count);
    frame_end (&f);

    uint32_t n (f.element_count);

    // Run one complete layout, so that the culled fraction reported below
    // describes the frame the passes are measured on, and so that each pass
    // meets the state the pass before it leaves.
    //
    layout (&f, view_w, view_h);

    printf ("\n%s, %u described, %u emitted, %.0f%% visible\n",
            scene_name,
            count,
            n,
            visible_fraction (&f) * 100.0);

    CANVAS_BENCH ("pass 1  sizes from nothing",
                  layout_sizes_independent (f.spec[axis_x],
                                            f.text_size[axis_x],
                                            f.flags,
                                            n,
                                            f.size[axis_x]));

    CANVAS_BENCH ("pass 2  sizes from an ancestor",
                  layout_sizes_from_ancestor (f.spec[axis_x],
                                              f.parent,
                                              f.flags,
                                              n,
                                              axis_x,
                                              f.size[axis_x],
                                              f.scratch[axis_x]));

    CANVAS_BENCH ("pass 3  sizes from descendants",
                  layout_sizes_from_children (f.spec[axis_x],
                                              f.parent,
                                              f.flags,
                                              n,
                                              axis_x,
                                              f.size[axis_x],
                                              f.scratch[axis_x]));

    CANVAS_BENCH ("pass 4  constraints and placement",
                  layout_place (&f, axis_x));

    CANVAS_BENCH ("pass 5  rects, clip and visibility", layout_rects (&f));

    CANVAS_BENCH ("layout, both axes", layout (&f, view_w, view_h));

    CANVAS_BENCH ("emission",
                  (frame_begin (&f, 1), build (&f, count), frame_end (&f)));

    // Measure compiling the resolved frame into what a renderer reads.
    //
    {
      draw_list d;

      if (!draw_list_create (&d, draw_config {}))
      {
        fprintf (stderr, "driver: unable to reserve draw storage\n");
        exit (1);
      }

      const glyph_source font {1};

      frame_begin (&f, 1);
      build (&f, count);
      frame_end (&f);
      layout (&f, view_w, view_h);

      CANVAS_BENCH ("draw generation",
                    generate_draw_data (&d, &f, font));

      generate_draw_data (&d, &f, font);

      printf ("  %-34s %8u commands  %8u instances\n",
              "produced",
              d.command_count,
              d.instance_count);

      draw_list_destroy (&d);
    }

    frame_destroy (&f);
  }

#undef CANVAS_BENCH
}

int
main (int argc, char* argv[])
{
  parse_options (argc, argv);

  const char* scene (argc > 1 ? argv[1] : "all");
  uint32_t    count (argc > 2 ? static_cast<uint32_t> (atoi (argv[2])) : 0);

  if (argc > 3)
    only = argv[3];

  const uint32_t sizes[4] {1000, 5000, 10000, 50000};

  for (uint32_t s (0); s != 4; ++s)
  {
    uint32_t c (count != 0 ? count : sizes[s]);

    // A large frame reaches a stable measurement in fewer repetitions, and a
    // small one needs more of them for the clock to resolve it.
    //
    int reps (c >= 20000 ? 20 : c >= 5000 ? 60 : 200);

    if (strcmp (scene, "all") == 0 || strcmp (scene, "cards") == 0)
      measure ("cards", &scene_cards, c, reps);

    if (strcmp (scene, "all") == 0 || strcmp (scene, "list") == 0)
      measure ("list", &scene_list, c, reps);

    if (strcmp (scene, "all") == 0 || strcmp (scene, "nested") == 0)
      measure ("nested", &scene_nested, c, reps);

    if (count != 0)
      break;
  }
}
