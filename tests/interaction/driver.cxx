// Usage: argv[0]
//
// Interaction is driven through synthetic input records against a described
// frame, which is the whole of what the platform supplies. No compositor and
// no pointer are involved.
//

#undef NDEBUG
#include <cassert>

#include <libcanvas/context.hxx>
#include <libcanvas/frame.hxx>
#include <libcanvas/interaction.hxx>
#include <libcanvas/layout.hxx>

using namespace std;
using namespace canvas;
using namespace canvas::literals;

namespace
{
  constexpr float view_w (800.0f);
  constexpr float view_h (600.0f);

  uint64_t clock_ns (1000000000ull);

  // The identity an element carries once it has been composed against the
  // scope it was described in. A test that names an element by its identity
  // rather than by its position has to compose the same way an append does.
  //
  key
  top (key k)
  {
    return key_mix (key_root, k.v);
  }

  key
  under (key scope, key k)
  {
    return key_mix (key_mix (key_root, scope.v), k.v);
  }

  void
  tick ()
  {
    clock_ns += 16666667ull;
  }

  void
  move (context* c, float x, float y)
  {
    push_event (c,
                event {clock_ns, x, y, 0.0f, 0.0f, 0, event_pointer_move, 0});
  }

  void
  press (context* c, float x, float y, uint32_t b = button_left)
  {
    push_event (c,
                event {clock_ns, x, y, 0.0f, 0.0f, b, event_button_press, 0});
  }

  void
  release (context* c, float x, float y, uint32_t b = button_left)
  {
    push_event (c,
                event {clock_ns, x, y, 0.0f, 0.0f, b, event_button_release, 0});
  }

  void
  wheel (context* c, float x, float y, float dy)
  {
    push_event (c,
                event {clock_ns, x, y, 0.0f, dy, scroll_wheel, event_scroll,
                       0});
  }

  void
  swipe (context* c, float x, float y, float dy)
  {
    push_event (c,
                event {clock_ns, x, y, 0.0f, dy, scroll_finger, event_scroll,
                       0});
  }

  // Two buttons side by side, each 100 by 40, at y 0 and y 50.
  //
  //   a  x in [0,100)   y in [0,40)
  //   b  x in [0,100)   y in [50,90)
  //
  void
  two_buttons (context* c)
  {
    frame* f (context_frame (c));

    uint32_t a (emit (f, "a"_k));
    set_size (f, a, size_pixels (100.0f), size_pixels (40.0f));
    set_float_x (f, a, 0.0f);
    set_float_y (f, a, 0.0f);
    set_accepts (f, a, element_clickable | element_focusable);

    uint32_t b (emit (f, "b"_k));
    set_size (f, b, size_pixels (100.0f), size_pixels (40.0f));
    set_float_x (f, b, 0.0f);
    set_float_y (f, b, 50.0f);
    set_accepts (f, b, element_clickable | element_focusable);
  }

  void
  frame_of (context* c, void (*build) (context*))
  {
    tick ();
    context_begin (c, clock_ns);
    build (c);
    context_end (c, view_w, view_h);
  }

  // The property the whole design exists for.
  //
  // A user reaches a control and presses it with no rendered frame in between.
  // Requiring the control to have won hot arbitration in an earlier frame
  // would make this sequence produce nothing.
  //
  void
  test_move_and_press_in_one_frame ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    // Describe one frame so that something exists to aim at.
    //
    frame_of (&c, &two_buttons);

    assert (!clicked (signal_of (&c, top ("a"_k))));

    // Both the movement onto the control and the press arrive between two
    // frames.
    //
    move (&c, 50.0f, 20.0f);
    press (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);

    assert (pressed (signal_of (&c, top ("a"_k))));
    assert (dragging (signal_of (&c, top ("a"_k))));
    assert (hovered (signal_of (&c, top ("a"_k))));
    assert (!pressed (signal_of (&c, top ("b"_k))));

    release (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);

    assert (clicked (signal_of (&c, top ("a"_k))));
    assert (released (signal_of (&c, top ("a"_k))));

    // Press with no movement at all, which is what a touch produces.
    //
    press (&c, 50.0f, 70.0f);
    release (&c, 50.0f, 70.0f);
    frame_of (&c, &two_buttons);

    assert (clicked (signal_of (&c, top ("b"_k))));
    assert (!clicked (signal_of (&c, top ("a"_k))));

    context_destroy (&c);
  }

  // Ordering. A press and a release resolve against where the pointer was when
  // each of them happened, rather than against where it ended up.
  //
  void
  test_ordering ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    frame_of (&c, &two_buttons);

    // Press on the first control, then move onto the second and release
    // there. The press belongs to the first and the release cancels.
    //
    press (&c, 50.0f, 20.0f);
    move (&c, 50.0f, 70.0f);
    release (&c, 50.0f, 70.0f);
    frame_of (&c, &two_buttons);

    assert (pressed (signal_of (&c, top ("a"_k))));
    assert (released (signal_of (&c, top ("a"_k))));
    assert (!clicked (signal_of (&c, top ("a"_k))));
    assert (!pressed (signal_of (&c, top ("b"_k))));
    assert (!clicked (signal_of (&c, top ("b"_k))));

    context_destroy (&c);
  }

  // A press claims the interaction until it is released, wherever the pointer
  // goes in between.
  //
  void
  test_drag ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    frame_of (&c, &two_buttons);

    press (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);
    assert (dragging (signal_of (&c, top ("a"_k))));

    // Move far outside every control. The press still owns the interaction, and
    // nothing else becomes hot behind it.
    //
    move (&c, 700.0f, 500.0f);
    frame_of (&c, &two_buttons);
    assert (dragging (signal_of (&c, top ("a"_k))));
    assert (!hovered (signal_of (&c, top ("b"_k))));

    // Move over the other control. It is still the first one's interaction.
    //
    move (&c, 50.0f, 70.0f);
    frame_of (&c, &two_buttons);
    assert (dragging (signal_of (&c, top ("a"_k))));
    assert (!dragging (signal_of (&c, top ("b"_k))));
    assert (!hovered (signal_of (&c, top ("b"_k))));

    // Release outside, so there is no click.
    //
    release (&c, 700.0f, 500.0f);
    frame_of (&c, &two_buttons);
    assert (released (signal_of (&c, top ("a"_k))));
    assert (!clicked (signal_of (&c, top ("a"_k))));
    assert (!dragging (signal_of (&c, top ("a"_k))));

    context_destroy (&c);
  }

  // The element holding a press stops being described, because the application
  // removed what it stood for. The interaction ends rather than being handed
  // to whatever takes its place.
  //
  void
  test_active_disappears ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    frame_of (&c, &two_buttons);

    press (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);
    assert (dragging (signal_of (&c, top ("a"_k))));

    // Describe only the second control from now on.
    //
    frame_of (&c, [] (context* x)
    {
      frame* f (context_frame (x));

      uint32_t b (emit (f, "b"_k));
      set_size (f, b, size_pixels (100.0f), size_pixels (40.0f));
      set_float_x (f, b, 0.0f);
      set_float_y (f, b, 50.0f);
      set_accepts (f, b, element_clickable);
    });

    frame_of (&c, &two_buttons);

    assert (!dragging (signal_of (&c, top ("a"_k))));
    assert (key_zero (c.state.active));

    // A release that arrives afterwards belongs to nobody.
    //
    release (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);
    assert (!released (signal_of (&c, top ("a"_k))));
    assert (!clicked (signal_of (&c, top ("a"_k))));

    context_destroy (&c);
  }

  // Exactly one element is hot, and it is the one drawn on top.
  //
  void
  test_topmost_wins ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    // Describe two overlapping controls, the second after the first and
    // therefore drawn over it.
    //
    auto build ([] (context* x)
    {
      frame* f (context_frame (x));

      uint32_t back (emit (f, "back"_k));
      set_size (f, back, size_pixels (200.0f), size_pixels (200.0f));
      set_float_x (f, back, 0.0f);
      set_float_y (f, back, 0.0f);
      set_accepts (f, back, element_clickable);

      uint32_t front (emit (f, "front"_k));
      set_size (f, front, size_pixels (100.0f), size_pixels (100.0f));
      set_float_x (f, front, 50.0f);
      set_float_y (f, front, 50.0f);
      set_accepts (f, front, element_clickable);
    });

    frame_of (&c, build);

    move (&c, 100.0f, 100.0f);
    press (&c, 100.0f, 100.0f);
    release (&c, 100.0f, 100.0f);
    frame_of (&c, build);

    assert (clicked (signal_of (&c, top ("front"_k))));
    assert (hovered (signal_of (&c, top ("front"_k))));
    assert (!clicked (signal_of (&c, top ("back"_k))));
    assert (!hovered (signal_of (&c, top ("back"_k))));

    // Where only the lower one is, it receives the press.
    //
    move (&c, 20.0f, 20.0f);
    press (&c, 20.0f, 20.0f);
    release (&c, 20.0f, 20.0f);
    frame_of (&c, build);

    assert (clicked (signal_of (&c, top ("back"_k))));
    assert (!clicked (signal_of (&c, top ("front"_k))));

    context_destroy (&c);
  }

  // The wheel goes to the topmost element that accepts it. Giving it to
  // whichever scrolling element was described first would let an outer
  // container take what the user aimed at an inner one.
  //
  void
  test_wheel_goes_to_the_inner_container ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    auto build ([] (context* x)
    {
      frame* f (context_frame (x));

      uint32_t outer (open_scope (f, "outer"_k));
      f->flags[outer] |= element_column | element_clip | element_overflow_y;
      set_size (f, outer, size_pixels (400.0f), size_pixels (400.0f));
      set_accepts (f, outer, element_scrollable);

      uint32_t inner (open_scope (f, "inner"_k));
      f->flags[inner] |= element_column | element_clip | element_overflow_y;
      set_size (f, inner, size_pixels (200.0f), size_pixels (200.0f));
      set_accepts (f, inner, element_scrollable);

      uint32_t row (emit (f, "row"_k));
      set_size (f, row, size_parent (1.0f), size_pixels (1000.0f));

      close_scope (f, inner);
      close_scope (f, outer);
    });

    frame_of (&c, build);

    // Scroll inside the inner container.
    //
    wheel (&c, 100.0f, 100.0f, 60.0f);
    frame_of (&c, build);

    assert (scrolled (signal_of (&c, under ("outer"_k, "inner"_k))));
    assert (!scrolled (signal_of (&c, top ("outer"_k))));
    assert (signal_of (&c, under ("outer"_k, "inner"_k)).scroll_y == 60.0f);

    // Scroll outside the inner one and inside the outer one.
    //
    wheel (&c, 300.0f, 300.0f, 60.0f);
    frame_of (&c, build);

    assert (scrolled (signal_of (&c, top ("outer"_k))));
    assert (!scrolled (signal_of (&c, under ("outer"_k, "inner"_k))));

    // Several notches in one frame are summed rather than replacing each
    // other.
    //
    wheel (&c, 100.0f, 100.0f, 60.0f);
    wheel (&c, 100.0f, 100.0f, 40.0f);
    frame_of (&c, build);

    assert (signal_of (&c, under ("outer"_k, "inner"_k)).scroll_y == 100.0f);

    // A wheel's steps say so, and a touchpad's distance doesn't, which is
    // what an application scrolls further by a step than by a finger's
    // travel by (see scroll_wheel).
    //
    assert (wheeled (signal_of (&c, under ("outer"_k, "inner"_k))));

    swipe (&c, 100.0f, 100.0f, 7.5f);
    frame_of (&c, build);

    assert (scrolled (signal_of (&c, under ("outer"_k, "inner"_k))));
    assert (!wheeled (signal_of (&c, under ("outer"_k, "inner"_k))));
    assert (signal_of (&c, under ("outer"_k, "inner"_k)).scroll_y == 7.5f);

    context_destroy (&c);
  }

  // Clipping bounds what can be reached, and what is drawn and what is hit
  // read the same rectangles.
  //
  void
  test_clipping_bounds_reach ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    auto build ([] (context* x)
    {
      frame* f (context_frame (x));

      uint32_t view (open_scope (f, "view"_k));
      f->flags[view] |= element_column | element_clip | element_overflow_y;
      set_size (f, view, size_pixels (200.0f), size_pixels (100.0f));

      uint32_t row (emit (f, "row"_k));
      set_size (f, row, size_parent (1.0f), size_pixels (400.0f));
      set_accepts (f, row, element_clickable);

      close_scope (f, view);
    });

    frame_of (&c, build);

    // Press inside the container, which is within reach.
    //
    press (&c, 100.0f, 50.0f);
    release (&c, 100.0f, 50.0f);
    frame_of (&c, build);
    assert (clicked (signal_of (&c, under ("view"_k, "row"_k))));

    // Press below the container. The row extends there and is clipped away, so
    // nothing is reachable.
    //
    press (&c, 100.0f, 300.0f);
    release (&c, 100.0f, 300.0f);
    frame_of (&c, build);
    assert (!clicked (signal_of (&c, under ("view"_k, "row"_k))));

    context_destroy (&c);
  }

  // A repeat is a press on the same identity, soon enough and close enough.
  //
  void
  test_repeat ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    frame_of (&c, &two_buttons);

    press (&c, 50.0f, 20.0f);
    release (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);
    assert (clicked (signal_of (&c, top ("a"_k))));
    assert (!double_clicked (signal_of (&c, top ("a"_k))));

    press (&c, 51.0f, 21.0f);
    release (&c, 51.0f, 21.0f);
    frame_of (&c, &two_buttons);

    // The repeat comes with the ordinary click rather than instead of it, so a
    // control that acts on a single click still acts.
    //
    assert (clicked (signal_of (&c, top ("a"_k))));
    assert (double_clicked (signal_of (&c, top ("a"_k))));

    // Press too far away to be the same gesture.
    //
    press (&c, 90.0f, 35.0f);
    release (&c, 90.0f, 35.0f);
    frame_of (&c, &two_buttons);
    assert (clicked (signal_of (&c, top ("a"_k))));
    assert (!double_clicked (signal_of (&c, top ("a"_k))));

    // Press too long afterwards.
    //
    press (&c, 90.0f, 35.0f);
    release (&c, 90.0f, 35.0f);
    frame_of (&c, &two_buttons);
    assert (double_clicked (signal_of (&c, top ("a"_k))));

    clock_ns += double_click_ns;

    press (&c, 90.0f, 35.0f);
    release (&c, 90.0f, 35.0f);
    frame_of (&c, &two_buttons);
    assert (clicked (signal_of (&c, top ("a"_k))));
    assert (!double_clicked (signal_of (&c, top ("a"_k))));

    // A press and its release a frame apart, as a click usually is, is
    // still a double click once it is released.
    //
    press (&c, 90.0f, 35.0f);
    release (&c, 90.0f, 35.0f);
    frame_of (&c, &two_buttons);

    press (&c, 90.0f, 35.0f);
    frame_of (&c, &two_buttons);
    assert (!double_clicked (signal_of (&c, top ("a"_k))));

    release (&c, 90.0f, 35.0f);
    frame_of (&c, &two_buttons);
    assert (clicked (signal_of (&c, top ("a"_k))));
    assert (double_clicked (signal_of (&c, top ("a"_k))));

    context_destroy (&c);
  }

  // Focus follows a press, and a press on nothing takes it away.
  //
  void
  test_focus ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    frame_of (&c, &two_buttons);

    press (&c, 50.0f, 20.0f);
    release (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);
    assert (focused (signal_of (&c, top ("a"_k))));
    assert (!focused (signal_of (&c, top ("b"_k))));

    press (&c, 50.0f, 70.0f);
    release (&c, 50.0f, 70.0f);
    frame_of (&c, &two_buttons);
    assert (focused (signal_of (&c, top ("b"_k))));
    assert (!focused (signal_of (&c, top ("a"_k))));

    // Pressing where nothing is closes whatever held focus.
    //
    press (&c, 700.0f, 500.0f);
    release (&c, 700.0f, 500.0f);
    frame_of (&c, &two_buttons);
    assert (!focused (signal_of (&c, top ("b"_k))));
    assert (key_zero (c.state.focus));

    context_destroy (&c);
  }

  // Buttons other than the first, and one button at a time.
  //
  void
  test_buttons ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    frame_of (&c, &two_buttons);

    press (&c, 50.0f, 20.0f, button_right);
    release (&c, 50.0f, 20.0f, button_right);
    frame_of (&c, &two_buttons);

    assert (clicked (signal_of (&c, top ("a"_k)), button_right));
    assert (!clicked (signal_of (&c, top ("a"_k)), button_left));

    // A second button pressed while the first is held does not take the
    // interaction from it.
    //
    press (&c, 50.0f, 20.0f, button_left);
    frame_of (&c, &two_buttons);
    assert (dragging (signal_of (&c, top ("a"_k)), button_left));

    press (&c, 50.0f, 70.0f, button_right);
    frame_of (&c, &two_buttons);
    assert (dragging (signal_of (&c, top ("a"_k)), button_left));
    assert (!pressed (signal_of (&c, top ("b"_k)), button_right));

    release (&c, 50.0f, 20.0f, button_left);
    frame_of (&c, &two_buttons);
    assert (clicked (signal_of (&c, top ("a"_k)), button_left));

    context_destroy (&c);
  }

  // The events of a frame are the ones that arrived since the last frame, and
  // a frame in which nothing arrived reports nothing new.
  //
  void
  test_events_do_not_carry_over ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    frame_of (&c, &two_buttons);

    press (&c, 50.0f, 20.0f);
    release (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);
    assert (clicked (signal_of (&c, top ("a"_k))));

    frame_of (&c, &two_buttons);
    assert (!clicked (signal_of (&c, top ("a"_k))));
    assert (!pressed (signal_of (&c, top ("a"_k))));

    // Hovering survives, because it is a statement about where the pointer is
    // rather than about something that happened.
    //
    assert (hovered (signal_of (&c, top ("a"_k))));

    context_destroy (&c);
  }

  // Movement is coalesced, and a burst of it cannot push a transition out of
  // the queue.
  //
  void
  test_movement_does_not_crowd_out_a_press ()
  {
    context c;
    context_config cfg;

    cfg.event_capacity = 8;
    assert (context_create (&c, cfg));

    frame_of (&c, &two_buttons);

    for (uint32_t i (0); i != 10000; ++i)
      move (&c, 50.0f + static_cast<float> (i % 3), 20.0f);

    press (&c, 50.0f, 20.0f);
    release (&c, 50.0f, 20.0f);

    // Ten thousand movements and two transitions fit in a queue of eight,
    // because a movement replaces the movement before it.
    //
    assert (c.events.count == 3);
    assert (c.events.dropped == 0);

    frame_of (&c, &two_buttons);
    assert (clicked (signal_of (&c, top ("a"_k))));

    context_destroy (&c);
  }

  // An element that appears for the first time receives nothing, and receives
  // input from the frame after that.
  //
  void
  test_a_new_element_waits_one_frame ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    press (&c, 50.0f, 20.0f);
    release (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);

    // The very first frame had nothing on the screen to press.
    //
    assert (!clicked (signal_of (&c, top ("a"_k))));

    press (&c, 50.0f, 20.0f);
    release (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);

    assert (clicked (signal_of (&c, top ("a"_k))));

    context_destroy (&c);
  }

  // Hover follows what is under the pointer, not what the pointer last
  // reached.
  //
  // A list that scrolls, an item that is removed and a panel that opens all
  // move an interface underneath a pointer that is standing still. Resolving
  // what is hot from the movement records alone answers the question only
  // when the user moves, so the element they are no longer pointing at stays
  // lit until they do.
  //
  void
  test_hover_follows_the_interface ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    // The same two elements, moved up by fifty. What was under the pointer
    // leaves it and the one below arrives.
    //
    auto shifted ([] (context* x)
    {
      frame* f (context_frame (x));

      uint32_t a (emit (f, "a"_k));
      set_size (f, a, size_pixels (100.0f), size_pixels (40.0f));
      set_float_x (f, a, 0.0f);
      set_float_y (f, a, -50.0f);
      set_accepts (f, a, element_clickable);

      uint32_t b (emit (f, "b"_k));
      set_size (f, b, size_pixels (100.0f), size_pixels (40.0f));
      set_float_x (f, b, 0.0f);
      set_float_y (f, b, 0.0f);
      set_accepts (f, b, element_clickable);
    });

    frame_of (&c, &two_buttons);

    move (&c, 50.0f, 20.0f);
    frame_of (&c, &two_buttons);

    assert (hovered (signal_of (&c, top ("a"_k))));
    assert (!hovered (signal_of (&c, top ("b"_k))));

    // The interface moves and the pointer does not, so no record arrives at
    // all. The frame after the one the user saw is where it resolves, which
    // is the same one frame every other interaction takes.
    //
    frame_of (&c, shifted);
    frame_of (&c, shifted);

    assert (!hovered (signal_of (&c, top ("a"_k))));
    assert (hovered (signal_of (&c, top ("b"_k))));

    context_destroy (&c);
  }

  // What a frame reports as elapsed is the interval since the frame before it.
  //
  // Two frames alternate between two reservations, so the instant a frame's
  // storage carries when it is begun again is the one it was given two frames
  // ago. Measuring against that reports twice the interval that passed and
  // carries every animation at twice the rate it was asked for.
  //
  void
  test_interval_is_one_frame ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    frame* f (context_begin (&c, 1000000000ull));
    two_buttons (&c);
    context_end (&c, view_w, view_h);

    assert (f->delta_ns == 0);

    for (uint32_t i (1); i != 6; ++i)
    {
      f = context_begin (&c, 1000000000ull + i * 16666667ull);
      two_buttons (&c);
      context_end (&c, view_w, view_h);

      assert (f->delta_ns == 16666667ull);
    }

    // A stall reports the bound rather than the gap, so an animation slows
    // down across it rather than arriving finished.
    //
    f = context_begin (&c, 3000000000ull);
    two_buttons (&c);
    context_end (&c, view_w, view_h);

    assert (f->delta_ns == frame_delta_max_ns);

    context_destroy (&c);
  }

  // Describe a large frame to exercise the subtree rejection that keeps a
  // scrolled list from costing a scan of everything it contains.
  //
  void
  test_large_frame ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    auto build ([] (context* x)
    {
      frame* f (context_frame (x));

      uint32_t view (open_scope (f, "view"_k));
      f->flags[view] |= element_column | element_clip | element_overflow_y;
      set_size (f, view, size_pixels (400.0f), size_pixels (300.0f));
      set_accepts (f, view, element_scrollable);

      for (uint64_t i (0); i != 20000; ++i)
      {
        uint32_t row (emit (f, key {i}));
        set_size (f, row, size_parent (1.0f), size_pixels (20.0f));
        set_accepts (f, row, element_clickable);
      }

      close_scope (f, view);
    });

    frame_of (&c, build);

    // Press the eighth row, which is at y in [140, 160).
    //
    press (&c, 100.0f, 150.0f);
    release (&c, 100.0f, 150.0f);
    frame_of (&c, build);

    assert (clicked (signal_of (&c, under ("view"_k, key {7}))));

    // Press outside the container, where the rows continue but are clipped
    // away.
    //
    press (&c, 100.0f, 500.0f);
    release (&c, 100.0f, 500.0f);
    frame_of (&c, build);

    for (uint64_t i (0); i != 4; ++i)
      assert (!clicked (signal_of (&c, under ("view"_k, key {i}))));

    context_destroy (&c);
  }
  // Nothing is hovered until the platform reports where the pointer is,
  // even what lies at the origin, where the pointer's position starts out.
  //
  void
  test_no_hover_before_the_pointer ()
  {
    context c;
    assert (context_create (&c, context_config {}));

    frame_of (&c, &two_buttons);
    frame_of (&c, &two_buttons);

    assert (!hovered (signal_of (&c, top ("a"_k))));

    move (&c, 10.0f, 10.0f);
    frame_of (&c, &two_buttons);

    assert (hovered (signal_of (&c, top ("a"_k))));

    context_destroy (&c);
  }
}

int
main ()
{
  test_move_and_press_in_one_frame ();
  test_ordering ();
  test_drag ();
  test_active_disappears ();
  test_topmost_wins ();
  test_wheel_goes_to_the_inner_container ();
  test_clipping_bounds_reach ();
  test_repeat ();
  test_focus ();
  test_buttons ();
  test_events_do_not_carry_over ();
  test_movement_does_not_crowd_out_a_press ();
  test_a_new_element_waits_one_frame ();
  test_hover_follows_the_interface ();
  test_interval_is_one_frame ();
  test_large_frame ();
  test_no_hover_before_the_pointer ();
}
