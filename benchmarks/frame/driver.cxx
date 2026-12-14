// Usage: driver [--quick]
//
// The representation measurements that are not about layout.
//
//   storage    a lazily committed reservation against an allocation that
//              keeps its capacity
//   identity   composing a key inside the append against composing every key
//              in one pass afterwards
//   rectangle  two corners against an origin and an extent, through the pass
//              that builds them and the scan that tests a point against them
//

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <common/bench.hxx>
#include <common/scene.hxx>

#include <libcanvas/buffer.hxx>
#include <libcanvas/frame.hxx>
#include <libcanvas/interaction.hxx>
#include <libcanvas/key.hxx>
#include <libcanvas/layout.hxx>

using namespace std;
using namespace canvas::benchmarks;
using namespace canvas;

namespace
{
  const float view_w (1600.0f);
  const float view_h (900.0f);

  // Storage
  //
  // The question is what a frame costs once it has warmed up, and what the
  // first frame costs before it has. A reservation faults its pages in on
  // first touch, so its first frame pays for them and every frame after that
  // does not.
  //
  void
  measure_storage ()
  {
    printf ("\nstorage\n");

    const uint32_t n (50000);

    // Measure the cost of taking the reservations.
    //
    {
      run r (run_start ("reserve and release", 1, 20, 15));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
        {
          frame f;
          frame_create (&f, frame_config {});
          frame_destroy (&f);
          keep_memory ();
        }
      printf ("  %-34s %8.1f us per create and destroy\n",
              "reserve and release",
              r.best / r.reps * 1e6);
    }

    // Measure the first frame against a warm one. The gap is the page faults.
    //
    {
      frame f;
      frame_create (&f, frame_config {});

      double t0 (now ());
      frame_begin (&f, 1);
      scene_cards (&f, n);
      frame_end (&f);
      layout (&f, view_w, view_h);
      double t1 (now ());

      double cold (t1 - t0);

      run r (run_start ("warm frame", f.element_count, 20, 15));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
        {
          frame_begin (&f, 1);
          scene_cards (&f, n);
          frame_end (&f);
          layout (&f, view_w, view_h);
          keep_memory ();
        }

      printf ("  %-34s %8.1f us\n", "first frame, faulting pages in",
              cold * 1e6);
      printf ("  %-34s %8.1f us\n", "warm frame, same work",
              r.best / r.reps * 1e6);
      printf ("  %-34s %8.1f us\n", "difference, paid once",
              (cold - r.best / r.reps) * 1e6);

      frame_destroy (&f);
    }

    // Measure touching a reservation for the first time, against touching an
    // allocation that has already been used.
    //
    {
      const size_t bytes (static_cast<size_t> (n) * 64);

      run r (run_start ("first touch of a reservation", n, 20, 15));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
        {
          void* p (buffer_reserve (bytes));
          memset (p, 1, bytes);
          keep_memory ();
          buffer_release (p, bytes);
        }
      printf ("  %-34s %8.3f ns/elem\n", "reserve, touch, release",
              run_ns_per_element (r));
    }
  }

  // Identity
  //
  // Composing a key is thirteen of the twenty eight instructions an append
  // costs. The alternative is to store what the application supplied and
  // compose every key in one pass once the frame is complete, where the work
  // is independent per element and the loop can vectorize.
  //
  __attribute__ ((noinline)) void
  keys_in_pass (const uint64_t* __restrict value,
                const uint32_t* __restrict parent,
                uint32_t n,
                key* __restrict out)
  {
    // The seed of an element is the key of its parent, and a parent always
    // precedes its children, so one forward sweep composes every key. The
    // dependency through the parent index is what decides whether this
    // vectorizes, and it is the reason this is measured rather than assumed.
    //
    for (uint32_t i (1); i != n; ++i)
      out[i] = key_mix (out[parent[i]], value[i]);
  }

  __attribute__ ((noinline)) void
  keys_flat (const uint64_t* __restrict value,
             const key* __restrict seed,
             uint32_t n,
             key* __restrict out)
  {
    // The same arithmetic with the dependency removed, which is the upper
    // bound the pass above could reach if a frame's seeds were known in
    // advance.
    //
    for (uint32_t i (0); i != n; ++i)
      out[i] = key_mix (seed[i], value[i]);
  }

  void
  measure_identity ()
  {
    printf ("\nidentity\n");

    const uint32_t n (50000);

    frame f;
    frame_create (&f, frame_config {});
    frame_begin (&f, 1);
    scene_cards (&f, n);
    frame_end (&f);

    uint32_t m (f.element_count);

    uint64_t* value (static_cast<uint64_t*> (
      aligned (64, (m * 8 + 63) / 64 * 64)));
    key* out (static_cast<key*> (aligned (64, (m * 8 + 63) / 64 * 64)));
    key* seed (static_cast<key*> (aligned (64, (m * 8 + 63) / 64 * 64)));

    for (uint32_t i (0); i != m; ++i)
    {
      value[i] = i;
      seed[i]  = key_root;
    }

    {
      run r (run_start ("compose in a forward pass", m, 100));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
        {
          keys_in_pass (value, f.parent, m, out);
          keep_memory ();
        }
      run_report (r);
    }

    {
      run r (run_start ("compose with no dependency", m, 100));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
        {
          keys_flat (value, seed, m, out);
          keep_memory ();
        }
      run_report (r);
    }

    aligned_free (value);
    aligned_free (out);
    aligned_free (seed);
    frame_destroy (&f);
  }

  // Rectangles
  //
  // Two corners against an origin and an extent, measured through the pass
  // that builds them and the scan that tests a point against them. Clipping
  // wants corners and expansion wants an extent, so the question is which
  // costs less across the frame rather than in one kernel.
  //
  struct rect_xywh
  {
    float x;
    float y;
    float w;
    float h;
  };

  __attribute__ ((noinline)) void
  build_corners (const float* __restrict x,
                 const float* __restrict y,
                 const float* __restrict w,
                 const float* __restrict h,
                 const uint32_t* __restrict parent,
                 const uint32_t* __restrict flags,
                 uint32_t n,
                 rect* __restrict bounds,
                 rect* __restrict clip,
                 uint8_t* __restrict vis)
  {
    for (uint32_t i (0); i != n; ++i)
    {
      float x0 (__builtin_floorf (x[i]));
      float y0 (__builtin_floorf (y[i]));

      bounds[i] = rect {x0, y0,
                        __builtin_floorf (x0 + w[i]),
                        __builtin_floorf (y0 + h[i])};
    }

    clip[0] = bounds[0];
    vis[0]  = rect_empty (bounds[0]) ? 0u : 1u;

    for (uint32_t i (1); i != n; ++i)
    {
      uint32_t p (parent[i]);
      rect     c (clip[p]);

      if ((flags[p] & element_clip) != 0)
        c = rect_intersect (c, bounds[p]);

      clip[i] = c;

      rect v (rect_intersect (c, bounds[i]));
      vis[i] = rect_empty (v) ? 0u : 1u;
    }
  }

  __attribute__ ((noinline)) void
  build_extent (const float* __restrict x,
                const float* __restrict y,
                const float* __restrict w,
                const float* __restrict h,
                const uint32_t* __restrict parent,
                const uint32_t* __restrict flags,
                uint32_t n,
                rect_xywh* __restrict bounds,
                rect_xywh* __restrict clip,
                uint8_t* __restrict vis)
  {
    for (uint32_t i (0); i != n; ++i)
    {
      float x0 (__builtin_floorf (x[i]));
      float y0 (__builtin_floorf (y[i]));

      bounds[i] = rect_xywh {x0, y0,
                             __builtin_floorf (x0 + w[i]) - x0,
                             __builtin_floorf (y0 + h[i]) - y0};
    }

    clip[0] = bounds[0];
    vis[0]  = (bounds[0].w <= 0.0f || bounds[0].h <= 0.0f) ? 0u : 1u;

    for (uint32_t i (1); i != n; ++i)
    {
      uint32_t  p (parent[i]);
      rect_xywh c (clip[p]);

      // An intersection has to reach the far edge, so this form pays two
      // additions before it can take a minimum and two more to return.
      //
      if ((flags[p] & element_clip) != 0)
      {
        float ax0 (c.x > bounds[p].x ? c.x : bounds[p].x);
        float ay0 (c.y > bounds[p].y ? c.y : bounds[p].y);
        float ax1 (c.x + c.w < bounds[p].x + bounds[p].w
                   ? c.x + c.w : bounds[p].x + bounds[p].w);
        float ay1 (c.y + c.h < bounds[p].y + bounds[p].h
                   ? c.y + c.h : bounds[p].y + bounds[p].h);

        c = rect_xywh {ax0, ay0, ax1 - ax0, ay1 - ay0};
      }

      clip[i] = c;

      float vx0 (c.x > bounds[i].x ? c.x : bounds[i].x);
      float vy0 (c.y > bounds[i].y ? c.y : bounds[i].y);
      float vx1 (c.x + c.w < bounds[i].x + bounds[i].w
                 ? c.x + c.w : bounds[i].x + bounds[i].w);
      float vy1 (c.y + c.h < bounds[i].y + bounds[i].h
                 ? c.y + c.h : bounds[i].y + bounds[i].h);

      vis[i] = (vx1 <= vx0 || vy1 <= vy0) ? 0u : 1u;
    }
  }

  // A point against every rectangle, topmost first, which is the shape hit
  // testing takes.
  //
  __attribute__ ((noinline)) uint32_t
  hit_corners (const rect* __restrict b,
               const uint8_t* __restrict vis,
               uint32_t n,
               float px,
               float py)
  {
    for (uint32_t i (n); i-- != 0;)
      if (vis[i] != 0 &&
          px >= b[i].x0 && px < b[i].x1 && py >= b[i].y0 && py < b[i].y1)
        return i;

    return no_index;
  }

  __attribute__ ((noinline)) uint32_t
  hit_extent (const rect_xywh* __restrict b,
              const uint8_t* __restrict vis,
              uint32_t n,
              float px,
              float py)
  {
    for (uint32_t i (n); i-- != 0;)
    {
      float dx (px - b[i].x);
      float dy (py - b[i].y);

      if (vis[i] != 0 && dx >= 0.0f && dx < b[i].w && dy >= 0.0f && dy < b[i].h)
        return i;
    }

    return no_index;
  }

  void
  measure_rects ()
  {
    printf ("\nrectangle representation\n");

    const uint32_t n (50000);

    frame f;
    frame_create (&f, frame_config {});
    frame_begin (&f, 1);
    scene_cards (&f, n);
    frame_end (&f);
    layout (&f, view_w, view_h);

    uint32_t m (f.element_count);

    rect_xywh* eb (static_cast<rect_xywh*> (
      aligned (64, (m * 16 + 63) / 64 * 64)));
    rect_xywh* ec (static_cast<rect_xywh*> (
      aligned (64, (m * 16 + 63) / 64 * 64)));
    uint8_t* ev (static_cast<uint8_t*> (
      aligned (64, (m + 63) / 64 * 64)));

    {
      run r (run_start ("build, two corners", m, 100));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
        {
          build_corners (f.position[axis_x], f.position[axis_y],
                         f.size[axis_x], f.size[axis_y],
                         f.parent, f.flags, m, f.bounds, f.clip, f.visible);
          keep_memory ();
        }
      run_report (r);
    }

    {
      run r (run_start ("build, origin and extent", m, 100));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
        {
          build_extent (f.position[axis_x], f.position[axis_y],
                        f.size[axis_x], f.size[axis_y],
                        f.parent, f.flags, m, eb, ec, ev);
          keep_memory ();
        }
      run_report (r);
    }

    // Test a point that nothing contains, so the scan runs to the end and
    // measures the whole array rather than wherever the first hit happens to
    // be.
    //
    {
      run r (run_start ("hit test, two corners", m, 100));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
          keep (hit_corners (f.bounds, f.visible, m, -1.0f, -1.0f));
      run_report (r);
    }

    {
      run r (run_start ("hit test, origin and extent", m, 100));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
          keep (hit_extent (eb, ev, m, -1.0f, -1.0f));
      run_report (r);
    }

    aligned_free (eb);
    aligned_free (ec);
    aligned_free (ev);
    frame_destroy (&f);
  }

  // Hit testing
  //
  // A point is tested against the frame the user saw. A clipping element
  // confines everything under it, so a point outside one skips its whole
  // subtree, which is what a scrolled container is for.
  //
  void
  measure_hit ()
  {
    printf ("\nhit testing\n");

    const uint32_t n (50000);

    frame f;
    frame_create (&f, frame_config {});
    frame_begin (&f, 1);
    scene_cards (&f, n);
    frame_end (&f);
    layout (&f, view_w, view_h);

    uint32_t m (f.element_count);

    // Test inside the viewport, where the scan reaches the cards.
    //
    {
      run r (run_start ("point inside the viewport", m, 200));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
          keep (hit_test (&f, 400.0f, 300.0f, element_clickable));
      run_report (r);
    }

    // Test outside it, where the whole subtree is skipped at its root.
    //
    {
      run r (run_start ("point outside the viewport", m, 200));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
          keep (hit_test (&f, 1590.0f, 20.0f, element_clickable));
      run_report (r);
    }

    // Measure finding an identity that crosses a frame boundary, with the
    // position it had last time as a hint and with a wrong hint that falls
    // back to a scan.
    //
    {
      key k (f.element_key[m / 2]);

      run r (run_start ("locate, hint correct", 1, 20000));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
          keep (locate (&f, k, m / 2));
      printf ("  %-34s %8.3f ns per lookup\n", "locate, hint correct",
              r.best / r.reps * 1e9);
    }

    {
      key k (f.element_key[m / 2]);

      run r (run_start ("locate, hint wrong", 1, 200));
      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
          keep (locate (&f, k, no_index));
      printf ("  %-34s %8.3f ns per lookup\n", "locate, hint wrong",
              r.best / r.reps * 1e9);
    }

    frame_destroy (&f);
  }
}

int
main (int argc, char* argv[])
{
  parse_options (argc, argv);

  measure_storage ();
  measure_hit ();
  measure_identity ();
  measure_rects ();
}

