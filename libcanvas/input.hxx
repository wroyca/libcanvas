#pragma once

#include <libcanvas/types.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Input.
  //
  // The platform side turns whatever its native event mechanism gives us into
  // this small stream of records. From this point on we don't ask the
  // platform about input state and just replay the stream in the order in
  // which it was received.
  //
  // The order counts. Consider the ordinary case where the pointer moves onto
  // a button and is pressed before another frame gets a chance to run. If we
  // only remembered the final pointer position and the fact that a press
  // happened, then there would be no way to tell where the pointer was when
  // the press actually occurred. With both events in order, interaction
  // knows.
  //
  enum : uint16_t
  {
    event_pointer_move = 0,
    event_button_press = 1,
    event_button_release = 2,
    event_scroll = 3,
    event_key_press = 4,
    event_key_release = 5,

    // Text input is already translated by the platform into a Unicode code
    // point. In particular, don't try to derive this from event_key_press.
    // The character produced by a key depends on such things as the active
    // keyboard layout and composition state, and by the time we get here that
    // work should already have been done by the platform input machinery.
    //
    // Keeping text and keys separate also lets key presses remain useful for
    // commands while text input follows the user's actual layout.
    //
    event_text = 6,

    // The pointer has left the surface altogether. There may be no later move
    // inside the surface to clear whatever is currently hot, so represent the
    // departure explicitly in the event stream.
    //
    event_pointer_leave = 7
  };

  // Pointer buttons.
  //
  // These are indices rather than masks since the interaction state keeps
  // per-button data and uses the value directly to select the corresponding
  // entry. Keep button_count last for the same reason.
  //
  enum : uint16_t
  {
    button_left = 0,
    button_middle = 1,
    button_right = 2,
    button_count = 3
  };

  // Where scrolling comes from, which is a scroll event's code.
  //
  // A wheel turns in steps, of a distance the platform chooses (ten units
  // on Wayland's usual compositors), which an application may want to make
  // further (a few lines a step, say), while a touchpad's distance is the
  // finger's, which is what it should scroll by. A source the platform
  // doesn't say is taken for a wheel, which is what most are.
  //
  enum : uint32_t
  {
    scroll_wheel      = 0,
    scroll_finger     = 1,
    scroll_continuous = 2  // Another continuous device (a trackpoint).
  };

  // Keyboard modifiers.
  //
  // Unlike buttons these describe a set that accompanies an event, so use one
  // bit per modifier and allow the values to be combined directly in the
  // event::modifiers field.
  //
  enum : uint16_t
  {
    modifier_shift   = 1u << 0,
    modifier_control = 1u << 1,
    modifier_alt     = 1u << 2,
    modifier_super   = 1u << 3
  };

  // One input record.
  //
  // An event is intended to contain everything needed to interpret that point
  // in the input stream. In particular, every event carries the pointer
  // position that was current when the event happened.
  //
  // Note that reading some global "current pointer" value while processing
  // the queue would be subtly wrong. The platform can easily deliver a move,
  // a button press, and another move before the next frame starts. By then
  // the current position is the one from the second move, while the press
  // belongs to the first. Capturing the coordinates here preserves that
  // distinction.
  //
  struct event
  {
    // Platform timestamp in nanoseconds. This is kept with the event instead
    // of being reconstructed from the frame time since several events may
    // have happened between two frames.
    //
    uint64_t time_ns;

    // Pointer position at the time of the event. These fields are meaningful
    // for more than pointer movement; a button transition, for example, needs
    // to resolve against the control that was under the pointer when it
    // happened.
    //
    float x;
    float y;

    // Relative displacement. For scroll events this is expressed in the same
    // coordinate units as x and y. This gives a wheel and a continuous
    // scrolling device the same representation once the platform has
    // translated their native input.
    //
    float dx;
    float dy;

    // The payload whose meaning is selected by kind. For a button event this
    // is one of button_*, for a key event it is the platform-normalized key
    // code, and for event_text it is the Unicode code point.
    //
    // Keeping this as one field is useful here since only one interpretation
    // can be valid for any particular event.
    //
    uint32_t code;

    // Event kind and the modifier state that accompanied it. The latter is a
    // snapshot for this event, not a request to consult some later keyboard
    // state while processing it.
    //
    uint16_t kind;
    uint16_t modifiers;
  };

  // Keep this representation small and fixed. Event queues reserve arrays of
  // these records upfront and input can be high frequency, so changing the
  // layout is something we want to notice rather than acquire accidentally
  // through padding.
  //
  static_assert (sizeof (event) == 32);

  // The pending input stream.
  //
  // This is fixed-capacity storage owned by the queue for its entire
  // lifetime. A frame consumes what has accumulated and then resets count
  // back to zero; the reservation itself stays in place. Thus once the queue
  // has been created, the ordinary input path does not need to allocate.
  //
  // Note that the queue is kept as a flat array on purpose. Consumption is in
  // arrival order and the common append is simply a store at data[count].
  // Overflow is handled explicitly by event_push() and is expected to be an
  // exceptional condition.
  //
  struct event_queue
  {
    event*   data;
    uint32_t count;
    uint32_t capacity;

    // Number of events discarded because the queue ran out of room since the
    // last reset. Pointer moves that were coalesced are not drops; replacing
    // one move with a newer move is the normal representation of consecutive
    // movement.
    //
    // A non-zero value therefore means the platform managed to produce useful
    // input faster than frames consumed it. That is worth surfacing in
    // development builds since it normally points either at an undersized
    // reservation or at frame processing having stopped for too long.
    //
    uint32_t dropped;
  };

  // Create a queue with room for capacity events. The reservation is made
  // here and remains fixed until event_queue_destroy().
  //
  // On failure the queue is left empty, with zero capacity, so it is still
  // safe to destroy and cannot accidentally be used by event_push().
  //
  LIBCANVAS_SYMEXPORT bool
  event_queue_create (event_queue*, uint32_t capacity) noexcept;

  // Release the reservation made by event_queue_create() and return the
  // object to its empty state.
  //
  LIBCANVAS_SYMEXPORT void
  event_queue_destroy (event_queue*) noexcept;

  inline void
  event_queue_reset (event_queue* q) noexcept
  {
    // The frame is finished with the records, not with their storage. Keep
    // the reservation and simply make the first slot the next append position
    // again.
    //
    // dropped describes the same interval as the queued events, so clear it
    // at the frame boundary as well. A later non-zero value then always
    // reports overflow that happened while collecting the current frame's
    // input.
    //
    q->count   = 0;
    q->dropped = 0;
  }

  // Append an event.
  //
  // Consecutive pointer moves are coalesced. Say the platform gives us
  // several moves before a frame runs and there is no button, key, or other
  // event between them. Interaction only needs the position reached by the
  // last one, so event_push() replaces the move already at the end of the
  // queue.
  //
  // Note that this only applies while the moves are adjacent. If a button
  // press sits between two moves, then both positions matter: the first tells
  // us where the press happened and the second tells us where the pointer
  // went afterwards. The intervening event therefore prevents coalescing.
  //
  // If the queue is already full, discard its oldest record and keep the
  // incoming one. With ordinary pointer traffic being collapsed as described
  // above, reaching capacity means frame processing has fallen behind a
  // stream of events whose ordering carries useful state. Keeping the tail of
  // that stream gives the next frame the most recent state available.
  //
  // The overflow path moves the remaining records down by one slot. This is
  // slow but simple: filling the queue should be exceptional, while the
  // normal append path runs for every event and has to stay cheap.
  //
  LIBCANVAS_SYMEXPORT void
  event_push (event_queue*, const event&) noexcept;
}
