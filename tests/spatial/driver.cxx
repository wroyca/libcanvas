// Usage: argv[0] [scene <path>]
//
// Space and motion. The properties checked here are the ones that are easy to
// get wrong and impossible to see: that a composition is associative, that an
// inverse undoes what it inverts, that the default camera changes nothing,
// that an integrator conserves what it should and settles when it should.
//

#undef NDEBUG
#include <cassert>

#include <initializer_list>

#include <cmath>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <libcanvas/context.hxx>
#include <libcanvas/draw.hxx>
#include <libcanvas/frame.hxx>
#include <libcanvas/style.hxx>
#include <libcanvas/raster.hxx>
#include <libcanvas/layout.hxx>
#include <libcanvas/motion.hxx>
#include <libcanvas/camera.hxx>
#include <libcanvas/ray.hxx>
#include <libcanvas/scene.hxx>

using namespace std;
using namespace canvas;
using namespace canvas::literals;

namespace
{
  bool
  near (float a, float b, float e = 0.001f)
  {
    return fabsf (a - b) < e;
  }

  bool
  near (vec3 a, vec3 b, float e = 0.001f)
  {
    return near (a.x, b.x, e) && near (a.y, b.y, e) && near (a.z, b.z, e);
  }

  const float pi (3.14159265358979323846f);

  void
  test_algebra ()
  {
    // A rotation of a quarter turn about the depth axis takes the horizontal
    // axis onto the vertical one. With the vertical axis increasing downward
    // this is the direction a clock hand turns, which is what a designer means
    // by rotating clockwise.
    //
    quat q (quat_axis_angle (vec3 {0.0f, 0.0f, 1.0f}, pi * 0.5f));

    assert (near (rotate (q, vec3 {1.0f, 0.0f, 0.0f}),
                  vec3 {0.0f, 1.0f, 0.0f}));

    // Composing a rotation with the one that undoes it leaves nothing.
    //
    assert (near (rotate (q * conjugate (q), vec3 {3.0f, -2.0f, 1.0f}),
                  vec3 {3.0f, -2.0f, 1.0f}));

    // Four quarter turns are none.
    //
    quat f (q * q * q * q);

    assert (near (rotate (f, vec3 {1.0f, 2.0f, 3.0f}),
                  vec3 {1.0f, 2.0f, 3.0f}));

    // A rotation applied by matrix is the rotation applied directly. The two
    // are separate code paths and both are used.
    //
    quat r (quat_axis_angle (vec3 {1.0f, 2.0f, 3.0f}, 0.7f));
    vec3 v {0.3f, -1.2f, 2.5f};

    assert (near (transform_direction (mat4_rotation (r), v), rotate (r, v)));

    // Composition is associative, which is what lets a hierarchy be composed
    // in any grouping.
    //
    quat a (quat_axis_angle (vec3 {1.0f, 0.0f, 0.0f}, 0.4f));
    quat b (quat_axis_angle (vec3 {0.0f, 1.0f, 0.0f}, 0.9f));
    quat c (quat_axis_angle (vec3 {0.0f, 0.0f, 1.0f}, 1.3f));

    assert (near (rotate ((a * b) * c, v), rotate (a * (b * c), v)));

    // Interpolation reaches both ends and stays on the way.
    //
    assert (near (rotate (slerp (a, b, 0.0f), v), rotate (a, v)));
    assert (near (rotate (slerp (a, b, 1.0f), v), rotate (b, v)));

    // Normalizing nothing gives nothing rather than a value that compares
    // false against itself.
    //
    vec3 z (normalize (vec3 {0.0f, 0.0f, 0.0f}));

    assert (z.x == 0.0f && z.y == 0.0f && z.z == 0.0f);
  }

  void
  test_matrix ()
  {
    // The inverse of a rigid transform undoes it.
    //
    transform t {{10.0f, -4.0f, 3.0f},
                 quat_axis_angle (vec3 {0.3f, 1.0f, -0.2f}, 1.1f),
                 2.5f};

    mat4 m (transform_matrix (t));
    mat4 n (mat4_inverse_rigid (m));

    vec3 p {4.0f, 5.0f, -6.0f};

    assert (near (transform_point (n, transform_point (m, p)), p, 0.01f));

    // Composing a transform and applying its matrix agree.
    //
    transform u {{-2.0f, 7.0f, 1.0f},
                 quat_axis_angle (vec3 {0.0f, 0.0f, 1.0f}, -0.6f),
                 0.5f};

    transform w (transform_compose (t, u));

    vec3 q (transform_point (transform_matrix (u), p));

    assert (near (transform_point (transform_matrix (w), p),
                  transform_point (m, q),
                  0.01f));

    // The inverse of a placement undoes it.
    //
    transform i (transform_inverse (t));

    assert (near (transform_point (transform_matrix (i),
                                   transform_point (m, p)),
                  p, 0.01f));

    // A projection puts depth in zero to one, which is the range that is
    // clipped against.
    //
    mat4 pr (mat4_perspective (1.0f, 1.6f, 1.0f, 100.0f));

    vec4 near_p (pr * vec4 {0.0f, 0.0f, 1.0f, 1.0f});
    vec4 far_p (pr * vec4 {0.0f, 0.0f, 100.0f, 1.0f});

    assert (near (near_p.z / near_p.w, 0.0f, 0.01f));
    assert (near (far_p.z / far_p.w, 1.0f, 0.01f));

    // An orthographic projection maps the rectangle it spans onto the whole
    // of the clip volume, with the top edge at the smaller coordinate.
    //
    mat4 o (mat4_orthographic (0.0f, 0.0f, 800.0f, 600.0f, -1.0f, 1.0f));

    vec4 tl (o * vec4 {0.0f, 0.0f, 0.0f, 1.0f});
    vec4 br (o * vec4 {800.0f, 600.0f, 0.0f, 1.0f});

    assert (near (tl.x, -1.0f) && near (tl.y, -1.0f));
    assert (near (br.x, 1.0f) && near (br.y, 1.0f));
  }

  // A frame in which nothing is placed composes to the sheet of rectangles it
  // was. This is the property that makes the whole layer optional.
  //
  void
  test_scene_is_transparent ()
  {
    frame f;
    scene s;

    assert (frame_create (&f, frame_config {}));
    assert (scene_create (&s, 1024));

    frame_begin (&f, 1);
    scene_begin (&s);

    uint32_t box (open_scope (&f, "box"_k));
    set_size (&f, box, size_pixels (200.0f), size_pixels (100.0f));
    set_float_x (&f, box, 30.0f);
    set_float_y (&f, box, 40.0f);

    uint32_t leaf (emit (&f, "leaf"_k));
    set_size (&f, leaf, size_pixels (50.0f), size_pixels (20.0f));

    close_scope (&f, box);
    frame_end (&f);
    layout (&f, 800.0f, 600.0f);
    scene_resolve (&s, &f);

    // Every element stands where it always stood.
    //
    for (uint32_t i (0); i != f.element_count; ++i)
    {
      assert (near (s.world[i].position, vec3 {0.0f, 0.0f, 0.0f}));
      assert (near (s.world[i].scale, 1.0f));
    }

    // Its quad is its rectangle.
    //
    vec3 q[4];

    element_quad (&s, &f, box, q);

    assert (near (q[0].x, 30.0f) && near (q[0].y, 40.0f));
    assert (near (q[3].x, 230.0f) && near (q[3].y, 140.0f));
    assert (near (q[0].z, 0.0f));

    scene_destroy (&s);
    frame_destroy (&f);
  }

  // A placement composes down the hierarchy the same way clipping does.
  //
  void
  test_scene_composes ()
  {
    frame f;
    scene s;

    assert (frame_create (&f, frame_config {}));
    assert (scene_create (&s, 1024));

    frame_begin (&f, 1);
    scene_begin (&s);

    uint32_t a (open_scope (&f, "a"_k));
    set_size (&f, a, size_pixels (100.0f), size_pixels (100.0f));
    set_float_x (&f, a, 0.0f);
    set_float_y (&f, a, 0.0f);

    uint32_t b (open_scope (&f, "b"_k));
    set_size (&f, b, size_pixels (50.0f), size_pixels (50.0f));

    uint32_t c (emit (&f, "c"_k));
    set_size (&f, c, size_pixels (10.0f), size_pixels (10.0f));

    close_scope (&f, b);
    close_scope (&f, a);
    frame_end (&f);
    layout (&f, 800.0f, 600.0f);

    // Place two elements, one under the other.
    //
    set_transform (&s,
                   a,
                   transform {{100.0f, 0.0f, 0.0f}, quat_identity, 2.0f});
    set_transform (&s, b, transform {{10.0f, 0.0f, 0.0f}, quat_identity, 0.5f});

    scene_resolve (&s, &f);

    // The outer moves by a hundred and doubles.
    //
    assert (near (s.world[a].position, vec3 {100.0f, 0.0f, 0.0f}));
    assert (near (s.world[a].scale, 2.0f));

    // The inner moves by ten in its parent's frame, which is twenty, and its
    // scale is the product.
    //
    assert (near (s.world[b].position, vec3 {120.0f, 0.0f, 0.0f}));
    assert (near (s.world[b].scale, 1.0f));

    // What said nothing stands where its parent stands.
    //
    assert (near (s.world[c].position, s.world[b].position));
    assert (near (s.world[c].scale, s.world[b].scale));

    scene_destroy (&s);
    frame_destroy (&f);
  }

  // A ray from the default camera answers the same question the flat
  // comparison did.
  //
  void
  test_ray ()
  {
    frame f;
    scene s;

    assert (frame_create (&f, frame_config {}));
    assert (scene_create (&s, 1024));

    frame_begin (&f, 1);
    scene_begin (&s);

    uint32_t a (emit (&f, "a"_k));
    set_size (&f, a, size_pixels (100.0f), size_pixels (60.0f));
    set_float_x (&f, a, 50.0f);
    set_float_y (&f, a, 40.0f);
    set_accepts (&f, a, element_clickable);

    frame_end (&f);
    layout (&f, 800.0f, 600.0f);
    scene_resolve (&s, &f);

    camera cam (camera_default (800.0f, 600.0f));

    float u (0.0f), v (0.0f);

    // Aim at a point inside the rectangle.
    //
    ray r (camera_ray (cam, 100.0f, 70.0f, 800.0f, 600.0f));

    assert (scene_hit_test (&s, &f, r, element_clickable, &u, &v) == a);

    // Check the position within it, which a flat comparison cannot report.
    //
    assert (near (u, 0.5f, 0.02f));
    assert (near (v, 0.5f, 0.02f));

    // Aim at a point outside it.
    //
    ray o (camera_ray (cam, 500.0f, 500.0f, 800.0f, 600.0f));

    assert (scene_hit_test (&s, &f, o, element_clickable, &u, &v) == no_index);

    // Turned a quarter about the vertical axis, the rectangle is edge on and
    // the ray that met it no longer does.
    //
    set_transform (&s, a,
                   transform {{0.0f, 0.0f, 0.0f},
                              quat_axis_angle (vec3 {0.0f, 1.0f, 0.0f},
                                               pi * 0.5f),
                              1.0f});
    scene_resolve (&s, &f);

    assert (scene_hit_test (&s, &f, r, element_clickable, &u, &v) == no_index);

    scene_destroy (&s);
    frame_destroy (&f);
  }

  // What the integrators promise.
  //
  void
  test_integrators ()
  {
    // A constant acceleration over one second gives the velocity and the
    // distance the equations of motion say it does. Semi-implicit Euler is one
    // step ahead on position, so the distance is within one step of the exact
    // answer rather than equal to it.
    //
    {
      float p (0.0f), v (0.0f), a (10.0f);
      float dt (1.0f / 240.0f);

      for (uint32_t i (0); i != 240; ++i)
        integrate_euler (&p, &v, &a, 1, dt);

      assert (near (v, 10.0f, 0.01f));
      assert (near (p, 5.0f, 0.1f));
    }

    // Drag stated as the fraction kept over a second leaves velocity the same
    // at any frame rate. Raising it to the power of the interval is what makes
    // that exact rather than approximate.
    //
    // Position is a different matter. It is the integral of that velocity
    // taken one step at a time, so its error falls with the first power of the
    // interval rather than vanishing. What is checked is that it converges on
    // the exact answer, because a tolerance picked to pass is not a
    // statement about anything.
    //
    // The exact distance traveled is v0 (k - 1) / ln k, which for a hundred
    // and a tenth is 39.0865.
    //
    {
      const float exact (39.0865f);

      float previous (1e30f);

      for (uint32_t hz : {15u, 30u, 60u, 120u, 240u})
      {
        float p (0.0f), v (100.0f), a (0.0f);
        float dt (1.0f / static_cast<float> (hz));

        for (uint32_t i (0); i != hz; ++i)
          integrate_euler_damped (&p, &v, &a, 1, 0.1f, dt);

        // Velocity is the same however the second was divided.
        //
        assert (near (v, 10.0f, 0.001f));

        // Position is closer than it was at half the rate.
        //
        float error (fabsf (p - exact));

        assert (error < previous);
        previous = error;
      }

      // It is also close enough at a rate an interface actually runs at.
      //
      assert (previous < 0.25f);
    }

    // A spring under classical Runge-Kutta settles at its target and stays
    // there.
    //
    {
      float x (0.0f), v (0.0f), t (100.0f);

      for (uint32_t i (0); i != 600; ++i)
        integrate_rk4_spring (&x, &v, &t, 1, 60.0f, 12.0f, 1.0f / 60.0f);

      assert (near (x, 100.0f, 0.01f));
      assert (near (v, 0.0f, 0.01f));
    }

    // An undamped spring conserves its energy. Classical Runge-Kutta loses a
    // little and should lose very little, which is the reason to pay for it.
    //
    {
      float x (1.0f), v (0.0f), t (0.0f);
      float k (40.0f);

      float e0 (0.5f * k * x * x);

      for (uint32_t i (0); i != 600; ++i)
        integrate_rk4_spring (&x, &v, &t, 1, k, 0.0f, 1.0f / 60.0f);

      float e1 (0.5f * k * x * x + 0.5f * v * v);

      assert (fabsf (e1 - e0) / e0 < 0.01f);
    }
  }

  // What the second order system promises.
  //
  void
  test_second_order ()
  {
    // It reaches its target and stops.
    //
    {
      second_order_coefficients c (second_order_prepare (motion_smooth));

      float x (0.0f), v (0.0f);

      for (uint32_t i (0); i != 300; ++i)
        second_order_step (c, &x, &v, 100.0f, 1.0f / 60.0f);

      assert (near (x, 100.0f, 0.5f));
      assert (near (v, 0.0f, 1.0f));
    }

    // Fully damped, it does not pass its target on the way.
    //
    {
      second_order_coefficients c (second_order_prepare (motion_smooth));

      float x (0.0f), v (0.0f), most (0.0f);

      for (uint32_t i (0); i != 300; ++i)
      {
        second_order_step (c, &x, &v, 100.0f, 1.0f / 60.0f);

        if (x > most)
          most = x;
      }

      assert (most <= 100.5f);
    }

    // Lightly damped, it does.
    //
    {
      second_order_coefficients c (second_order_prepare (motion_springy));

      float x (0.0f), v (0.0f), most (0.0f);

      for (uint32_t i (0); i != 300; ++i)
      {
        second_order_step (c, &x, &v, 100.0f, 1.0f / 60.0f);

        if (x > most)
          most = x;
      }

      assert (most > 105.0f);
      assert (near (x, 100.0f, 1.0f));
    }

    // A step far longer than the motion's own period settles rather than
    // diverging. An implicit solution buys us that, and a machine that is
    // already late needs it most.
    //
    {
      second_order_coefficients c (second_order_prepare (motion_snappy));

      float x (0.0f), v (0.0f);

      for (uint32_t i (0); i != 100; ++i)
        second_order_step (c, &x, &v, 100.0f, 0.5f);

      assert (x > 50.0f && x < 200.0f);
      assert (fabsf (v) < 1000.0f);
    }

    // Many at once give the same answer as one at a time, which is what makes
    // the array form usable.
    //
    {
      second_order_coefficients c (second_order_prepare (motion_snappy));

      float xs[4] {0.0f, 0.0f, 0.0f, 0.0f};
      float vs[4] {0.0f, 0.0f, 0.0f, 0.0f};
      float ts[4] {10.0f, 20.0f, 30.0f, 40.0f};

      float x1 (0.0f), v1 (0.0f);

      for (uint32_t i (0); i != 60; ++i)
      {
        second_order_step (c, xs, vs, ts, nullptr, 4, 1.0f / 60.0f);
        second_order_step (c, &x1, &v1, 30.0f, 1.0f / 60.0f);
      }

      assert (near (xs[2], x1, 0.001f));
    }
  }

  // What kinetics promise.
  //
  void
  test_kinetics ()
  {
    vec3  p[2] {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
    vec3  v[2] {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
    vec3  fo[2] {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
    float im[2] {1.0f, 0.25f};   // Masses of one and four.

    bodies b {p, v, fo, im, 2};

    // An acceleration moves a heavy thing and a light one alike.
    //
    for (uint32_t i (0); i != 60; ++i)
    {
      apply_acceleration (b, vec3 {0.0f, 100.0f, 0.0f});
      integrate_bodies (b, 1.0f, 1.0f / 60.0f);
    }

    assert (near (p[0].y, p[1].y, 0.001f));

    // A force does not.
    //
    v[0] = v[1] = vec3 {0.0f, 0.0f, 0.0f};
    p[0] = p[1] = vec3 {0.0f, 0.0f, 0.0f};

    for (uint32_t i (0); i != 60; ++i)
    {
      apply_force (b, vec3 {0.0f, 100.0f, 0.0f});
      integrate_bodies (b, 1.0f, 1.0f / 60.0f);
    }

    assert (p[0].y > p[1].y * 3.5f);

    // What was applied is accounted for once. A body pushed in one frame and
    // left alone in the next keeps its speed rather than gaining more.
    //
    v[0] = vec3 {0.0f, 0.0f, 0.0f};
    fo[0] = vec3 {0.0f, 0.0f, 0.0f};

    apply_force (b, 0, vec3 {60.0f, 0.0f, 0.0f});
    integrate_bodies (b, 1.0f, 1.0f / 60.0f);

    float after (v[0].x);

    integrate_bodies (b, 1.0f, 1.0f / 60.0f);

    assert (near (v[0].x, after, 0.001f));

    // An impulse changes velocity by itself over mass, at once.
    //
    v[1] = vec3 {0.0f, 0.0f, 0.0f};
    apply_impulse (b, 1, vec3 {8.0f, 0.0f, 0.0f});

    assert (near (v[1].x, 2.0f));
    assert (near (momentum (b, 1).x, 8.0f));

    // Energy falls under drag and stays put without it.
    //
    v[0] = vec3 {10.0f, 0.0f, 0.0f};
    v[1] = vec3 {0.0f, 0.0f, 0.0f};

    float e0 (kinetic_energy (b));

    for (uint32_t i (0); i != 60; ++i)
      integrate_bodies (b, 1.0f, 1.0f / 60.0f);

    assert (near (kinetic_energy (b), e0, 0.01f));

    for (uint32_t i (0); i != 60; ++i)
      integrate_bodies (b, 0.1f, 1.0f / 60.0f);

    assert (kinetic_energy (b) < e0 * 0.05f);
  }

  // A scene worth looking at: cards that sprang out from nothing and settled,
  // driven by a second order system the application owns.
  //
  void
  write_scene (const char* path)
  {
    frame     f;
    scene     s;
    draw_list d;
    surface   surf;

    frame_create (&f, frame_config {});
    scene_create (&s, 1024);
    draw_list_create (&d, draw_config {});
    surface_create (&surf, 640, 240);

    // The motion state belongs to the application. Nothing about it is known
    // to the library, and nothing about it is keyed.
    //
    const uint32_t n (5);

    float scale[n] {};
    float scale_velocity[n] {};
    float drop[n] {};
    float drop_velocity[n] {};

    float one[n];
    float rest[n] {};

    for (uint32_t i (0); i != n; ++i)
      one[i] = 1.0f;

    second_order_coefficients springy (second_order_prepare (motion_springy));
    second_order_coefficients smooth (second_order_prepare (motion_smooth));

    // Stop a quarter of a second in, which is where the overshoot is.
    //
    for (uint32_t k (0); k != 15; ++k)
    {
      second_order_step (springy, scale, scale_velocity, one, nullptr, n,
                         1.0f / 60.0f);
      second_order_step (smooth, drop, drop_velocity, rest, nullptr, n,
                         1.0f / 60.0f);
    }

    frame_begin (&f, 1);
    scene_begin (&s);

    style panel (style_none);
    panel.background = rgba (26, 29, 36);
    panel.corner     = corners (10);
    push_style (&f, panel);

    uint32_t bg (emit (&f, "bg"_k));
    set_size (&f, bg, size_parent (1.0f), size_parent (1.0f));
    set_float_x (&f, bg, 0.0f);
    set_float_y (&f, bg, 0.0f);

    style card (style_none);
    card.background     = rgba (58, 122, 196);
    card.background_alt = rgba (104, 176, 236);
    card.flags          = style_gradient;
    card.corner         = corners (12);
    card.border         = rgba (170, 210, 250);
    card.border_width   = 2.0f;

    for (uint32_t i (0); i != n; ++i)
    {
      // Each card starts a little later than the one before it, which is what
      // makes a row arrive rather than appear.
      //
      float lag (1.0f - static_cast<float> (i) * 0.13f);

      push_style (&f, card);

      uint32_t e (emit (&f, key {i}));
      set_size (&f, e, size_pixels (96.0f), size_pixels (130.0f));
      set_float_x (&f, e, 34.0f + static_cast<float> (i) * 116.0f);
      set_float_y (&f, e, 55.0f);

      set_transform (&s, e,
                     transform {{0.0f, 0.0f, 0.0f},
                                quat_identity,
                                scale[i] * lag});
    }

    frame_end (&f);
    layout (&f, 640.0f, 240.0f);
    scene_resolve (&s, &f);

    // Draw through the placements, which is the path the device takes. The
    // rasterizer undoes the part of a placement that keeps a rectangle a
    // rectangle, which is what this scene uses.
    //
    generate_draw_data (&d, &f, glyph_source {1}, scene_placements (&s));

    uint32_t turned (0);

    surface_clear (&surf, rgba (16, 18, 22));
    rasterize (&surf, draw_data_of (&d), atlas {nullptr, 0, 0, nullptr, 0, 0});

    if (!surface_write_png (&surf, path))
    {
      fprintf (stderr, "driver: unable to write %s\n", path);
      exit (1);
    }

    printf ("%u commands, %u instances, %u rotated\n",
            d.command_count, d.instance_count, turned);

    surface_destroy (&surf);
    draw_list_destroy (&d);
    scene_destroy (&s);
    frame_destroy (&f);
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

  test_algebra ();
  test_matrix ();
  test_scene_is_transparent ();
  test_scene_composes ();
  test_ray ();
  test_integrators ();
  test_second_order ();
  test_kinetics ();
}
