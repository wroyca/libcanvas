#pragma once

#include <libcanvas/frame.hxx>
#include <libcanvas/input.hxx>
#include <libcanvas/key.hxx>
#include <libcanvas/types.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Interaction.
  //
  // The basic idea here is that input is resolved before we start
  // constructing the next frame and against the completed frame the user was
  // actually looking at:
  //
  //   previous frame geometry
  //             +
  //   input events, in order
  //             |
  //             v
  //   interaction state and signals
  //             |
  //             v
  //   next frame construction
  //
  // We need this distinction since several input events can arrive between
  // two frames. For example, the pointer can move onto a button and the
  // button can be pressed before the application gets a chance to draw again.
  // By replaying the events in order against the previous frame, the press
  // lands on the control the user moved onto.
  //
  // Note also that an element which was not present in the previous frame
  // cannot receive input during this resolution. And it shouldn't: there was
  // no such element on the screen when the events were generated.
  //

  // How close two presses have to be in time and position to belong to the
  // same repeat sequence.
  //
  // We keep this here with the rest of the interaction policy since both
  // values are interpreted by resolve_input() and, unlike platform event
  // timestamps, have no platform-specific meaning.
  //
  constexpr uint64_t double_click_ns (500000000ull);
  constexpr float    double_click_drift (10.0f);

  // What happened to an identity during input resolution.
  //
  // The per-button states are arranged in groups of button_count bits. This
  // means callers can test any button by shifting the base bit by its button
  // index, which is what the small helpers below do.
  //
  // Keep these groups adjacent. Besides making the encoding compact, a fair
  // amount of the interaction code relies on expressions such as
  // signal_pressed << button.
  //
  enum : uint32_t
  {
    signal_pressed  = 1u << 0,
    signal_released = 1u << 3,
    signal_clicked  = 1u << 6,
    signal_dragging = 1u << 9,

    // The identity under the pointer after the complete input batch has been
    // resolved. Since hit testing performs arbitration, at most one identity
    // carries this state in a frame.
    //
    signal_hovered = 1u << 12,

    // The identity that currently owns keyboard focus.
    //
    // Focus crosses frame boundaries and this bit is consequently produced
    // every frame for as long as that identity remains focused.
    //
    signal_focused = 1u << 13,

    // The identity to which wheel input was routed.
    //
    // The corresponding displacement is stored in signal::scroll_x and
    // signal::scroll_y. Several wheel events may be folded into the same
    // signal.
    //
    signal_scrolled = 1u << 14,

    // Some of that displacement was a wheel's steps (see scroll_wheel)
    // rather than a continuous device's.
    //
    signal_wheel = 1u << 16,

    // This press continued the repeat sequence for the same identity, or
    // this click completed one that did.
    //
    // Note that this supplements the ordinary button signal. In particular, a
    // double click is still a click, which means code interested only in
    // normal activation does not have to special-case repeated clicks.
    //
    signal_repeat = 1u << 15
  };

  // Pin down the bit layout above. If button_count or the button values
  // change, then silently allowing these groups to overlap would make one
  // interaction state look like another.
  //
  static_assert (signal_pressed << button_right == (1u << 2));
  static_assert (signal_released << button_right == (1u << 5));
  static_assert (signal_clicked << button_right == (1u << 8));
  static_assert (signal_dragging << button_right == (1u << 11));

  // Everything one identity received while resolving one input batch.
  //
  // There is one of these per identity that actually received something, not
  // one per element in the frame. So, for example, a press followed by a
  // release before the next frame still produces a single signal with both
  // bits set.
  //
  struct signal
  {
    key      k;
    uint32_t flags;

    // Wheel displacement accumulated for this identity.
    //
    // Platforms are free to produce several wheel events between frames and
    // there is no useful reason for construction to observe each one
    // separately, so resolve_input() adds them here.
    //
    float scroll_x;
    float scroll_y;
  };

  static_assert (sizeof (signal) == 24);

  // These helpers mirror the bit encoding above. Apart from keeping the call
  // sites readable, this means the shift is written in one place and all
  // users agree on how button state is represented.
  //
  inline bool
  pressed (const signal& s, uint32_t button = button_left) noexcept
  {
    return (s.flags & (signal_pressed << button)) != 0;
  }

  inline bool
  released (const signal& s, uint32_t button = button_left) noexcept
  {
    return (s.flags & (signal_released << button)) != 0;
  }

  inline bool
  clicked (const signal& s, uint32_t button = button_left) noexcept
  {
    return (s.flags & (signal_clicked << button)) != 0;
  }

  inline bool
  dragging (const signal& s, uint32_t button = button_left) noexcept
  {
    return (s.flags & (signal_dragging << button)) != 0;
  }

  inline bool
  hovered (const signal& s) noexcept
  {
    return (s.flags & signal_hovered) != 0;
  }

  inline bool
  focused (const signal& s) noexcept
  {
    return (s.flags & signal_focused) != 0;
  }

  inline bool
  scrolled (const signal& s) noexcept
  {
    return (s.flags & signal_scrolled) != 0;
  }

  inline bool
  wheeled (const signal& s) noexcept
  {
    return (s.flags & signal_wheel) != 0;
  }

  inline bool
  double_clicked (const signal& s,
                  uint32_t button = button_left) noexcept
  {
    // signal_repeat describes the sequence while signal_clicked tells us that
    // this particular press actually completed as a click. Require both since
    // a press which was later canceled should not be reported as a double
    // click.
    //
    return clicked (s, button) && (s.flags & signal_repeat) != 0;
  }

  // Interaction state that has to survive construction of a new frame.
  //
  // Most of a frame can simply be thrown away and rebuilt. These values
  // cannot since they describe an interaction which may have started several
  // frames ago. A button can still be held, keyboard focus can still belong
  // to an identity, and the previous press is needed to decide whether the
  // next one is a repeat.
  //
  // Identities are kept as keys since element indices only have meaning
  // inside one particular frame. Where useful we also keep the last resolved
  // index as a hint, which makes the common stable-frame case cheap without
  // making correctness depend on construction order staying unchanged.
  //
  struct interaction
  {
    // hot is the identity currently under the pointer after arbitration.
    //
    // active is the identity which accepted the current button press. Once
    // active, that identity keeps ownership until the corresponding release
    // so a drag can leave its bounds without transferring to another element.
    //
    // focus is the identity which receives keyboard input.
    //
    key hot;
    key active;
    key focus;

    // The button which established active. A release for another button does
    // not end the interaction.
    //
    uint32_t active_button;

    // Last pointer position seen while replaying the event queue.
    //
    // This is also the position used to resolve hot once the queue has been
    // consumed.
    //
    float pointer_x;
    float pointer_y;

    // Where the press which established active began.
    //
    // Keep this separately from pointer_x/pointer_y since those continue to
    // move during a drag. Code interpreting the drag can then measure from
    // the original press without having to preserve that position itself.
    //
    float press_x;
    float press_y;

    // Last frame indices for active and focus.
    //
    // locate() first checks these before scanning for the key. In practice
    // frame construction is usually stable while an interaction is in
    // progress, so this turns re-resolution into one key comparison in the
    // common case.
    //
    // A miss is harmless. It simply means the application moved the identity
    // and locate() falls back to finding it in the frame.
    //
    uint32_t active_index;
    uint32_t focus_index;

    // State of the current repeat sequence.
    //
    // repeat_key tells us which identity received the previous press and the
    // timestamp and position tell us whether the next press is sufficiently
    // close to continue the sequence. repeat_count is zero after cancellation
    // and otherwise counts presses in the current sequence.
    //
    key      repeat_key;
    uint64_t repeat_ns;
    float    repeat_x;
    float    repeat_y;
    uint32_t repeat_count;

    // Whether the platform has told us that the pointer left the surface.
    //
    // We retain pointer_x/pointer_y after a leave since they are still the
    // last known coordinates. This flag prevents those stale coordinates from
    // making an element hot until another pointer event puts the pointer back
    // inside.
    //
    uint32_t pointer_outside;
  };

  // Find an identity in a frame and return no_index if it is no longer there.
  //
  // hint is the index at which the identity was found last time. Since active
  // and focus are normally rebuilt at the same positions from frame to frame,
  // checking that index first usually answers the question immediately.
  //
  // Note that the hint is only an optimization. The key is always checked
  // before accepting it and a miss falls back to a scan. So the application
  // can insert, remove, or reorder elements while an interaction is alive.
  //
  // We only need this for identities that cross a frame boundary, currently
  // active and focus, so paying for a table containing every interactive
  // element would move work from two lookups to every element in every frame.
  // The table version was measured at 3.9ns per element; the usual hint path
  // is one comparison.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  locate (const frame*, key, uint32_t hint) noexcept;

  // Find the topmost element at (x,y) carrying every bit in accepts.
  //
  // Frame construction order is also paint order, so if several overlapping
  // elements contain the point then the last matching one wins. This gives
  // the same answer the user gets from looking at the rendered frame.
  //
  // Clipping also gives us a shortcut here. Elements are stored in preorder
  // and each clipping element knows where its subtree ends. If the point is
  // outside such an element, then it cannot be inside anything below it
  // either and the scan can jump directly to the next sibling.
  //
  // This makes the linear representation work well for the usual large
  // scrolled container: rows outside the clipping rectangle are skipped as a
  // subtree instead of being tested one by one.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  hit_test (const frame*, float x, float y, uint32_t accepts) noexcept;

  // Signals produced while resolving one frame's input.
  //
  // Only identities that actually received something are stored, so the set
  // grows with user activity, not with frame size; an interface with
  // thousands of elements still normally produces only a handful of entries.
  //
  // Construction then asks for the signal corresponding to its own identity.
  // Since the set is expected to be small, both insertion and lookup are
  // simple linear scans.
  //
  struct signal_set
  {
    signal*  data;
    uint32_t count;
    uint32_t capacity;
  };

  // Reserve storage for at most capacity identities receiving signals in one
  // resolution pass.
  //
  // The reservation is retained and reused between frames, so once this has
  // succeeded resolve_input() itself does not allocate.
  //
  LIBCANVAS_SYMEXPORT bool
  signal_set_create (signal_set*, uint32_t capacity) noexcept;

  // Release the reservation established by signal_set_create().
  //
  LIBCANVAS_SYMEXPORT void
  signal_set_destroy (signal_set*) noexcept;

  // Resolve all queued input against previous and update the interaction
  // state.
  //
  // previous is the completed frame which was visible while these events were
  // generated. The queue is consumed in order so a later event observes all
  // state changes made by earlier events in the same batch.
  //
  // The first frame naturally has an empty previous frame. Input resolution
  // then cannot find an element to receive anything, which is the correct
  // answer since the application had not displayed an interactive element
  // yet.
  //
  // Signals written to the supplied signal_set describe what construction of
  // the next frame should observe. Persistent state such as active and focus
  // is also updated here so it can be resolved again on the following frame.
  //
  LIBCANVAS_SYMEXPORT void
  resolve_input (interaction*,
                 signal_set*,
                 const frame* previous,
                 const event_queue*) noexcept;

  // Return what happened to this identity during the current resolution pass.
  //
  // An identity with no entry gets an empty signal instead of an optional
  // result. This is useful during frame construction where every element can
  // simply ask for its signal and test the bits it is interested in.
  //
  LIBCANVAS_SYMEXPORT signal
  signal_for (const signal_set*, key) noexcept;
}
