#pragma once

#include <libcanvas/frame.hxx>
#include <libcanvas/input.hxx>
#include <libcanvas/interaction.hxx>
#include <libcanvas/types.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // The context.
  //
  // This is the state that survives from one frame to the next. We keep it in
  // an object supplied by the caller, so there is no implicit current context
  // and nothing prevents an application from driving several independent
  // interfaces in the same process.
  //
  // Note that we keep two complete frames. While one is being described, the
  // other still represents what the user last saw and is therefore the frame
  // against which newly arrived input has to be interpreted. Once the new
  // frame is complete the two simply exchange roles.
  //
  // In other words, the usual sequence is:
  //
  //   context_begin    resolve input against the previous frame
  //   ...              describe the new frame
  //   context_end      finish it and make it the previous frame
  //
  // Keeping both descriptions around also means that crossing the frame
  // boundary amounts to changing an index. There is no frame copy hidden in
  // context_end().
  //
  struct context
  {
    frame       frames[2];
    uint32_t    building;
    interaction state;
    event_queue events;
    signal_set  signals;
  };

  struct context_config
  {
    frame_config frame;

    // Number of input records that may accumulate between two calls to
    // context_begin(). Note that pointer movement is coalesced before it
    // occupies the queue, so this is primarily a bound on discrete input
    // arriving faster than the application produces frames.
    //
    // If the queue does fill, the oldest record is discarded, so a stalled
    // producer can't turn an input burst into unbounded retained state.
    //
    uint32_t event_capacity = 4096;

    // Maximum number of identities for which signals can be retained during
    // one input resolution pass.
    //
    // Note that this is a bound on interactions produced between two frames,
    // not on the number of elements that may be described in a frame. Most
    // elements produce no signal at all.
    //
    uint32_t signal_capacity = 256;
  };

  LIBCANVAS_SYMEXPORT bool
  context_create (context*, const context_config&) noexcept;

  LIBCANVAS_SYMEXPORT void
  context_destroy (context*) noexcept;

  // Return the frame currently being described.
  //
  // building is only changed by context_end(), so this continues to name
  // the same storage from context_begin() until that frame has been
  // completely laid out.
  //
  inline frame*
  context_frame (context* c) noexcept
  {
    return c->frames + c->building;
  }

  // Return the frame that was completed most recently.
  //
  // Since building selects the other entry, toggling its low bit gives us
  // the previous frame without storing another index. Before the first frame
  // completes this frame is empty, which is also the description against
  // which the first batch of input is resolved.
  //
  inline const frame*
  context_previous (const context* c) noexcept
  {
    return c->frames + (c->building ^ 1u);
  }

  // Begin describing a frame.
  //
  // First resolve everything collected in the event queue against
  // context_previous(). This has to happen before the application starts
  // describing the new frame since the identities and bounds needed to
  // interpret that input belong to the frame the user actually interacted
  // with.
  //
  // The resulting signals are available when this function returns. Thus a
  // control can describe itself and immediately ask what happened to that
  // identity during the preceding frame without requiring a second traversal
  // of the interface.
  //
  // The returned frame remains the current frame until context_end().
  //
  // scale is the display scale the frame is described for (see
  // frame::scale), normally window_scale().
  //
  LIBCANVAS_SYMEXPORT frame*
  context_begin (context*, uint64_t time_ns, float scale = 1.0f) noexcept;

  // Finish the frame currently being described.
  //
  // This closes the description and performs layout while the previous frame
  // is still available. Once that work is complete, the two frame slots are
  // exchanged and this frame becomes the one against which the next batch of
  // input is resolved.
  //
  LIBCANVAS_SYMEXPORT void
  context_end (context*, float width, float height) noexcept;

  // Return the signal produced for an element in the frame being described.
  //
  // The element index is normally the value returned when that element was
  // appended to the frame. Use the key stored with the element instead of
  // asking the caller to reconstruct it since that key already includes the
  // scope in which the element was described.
  //
  // For example:
  //
  //   uint32_t b (emit (f, key {item.id}));
  //   set_accepts (f, b, element_clickable);
  //
  //   if (clicked (signal_of (c, f, b)))
  //     erase (item);
  //
  inline signal
  signal_of (const context* c, const frame* f, uint32_t i) noexcept
  {
    LIBCANVAS_PRE (i < f->element_count);

    return signal_for (&c->signals, f->element_key[i]);
  }

  // Return the signal produced for an already composed identity.
  //
  // This form is useful for state that crosses a frame boundary and therefore
  // already carries the complete key. In that case there is no corresponding
  // element index that needs to be looked up first.
  //
  inline signal
  signal_of (const context* c, key k) noexcept
  {
    return signal_for (&c->signals, k);
  }

  // Declare which kinds of input an element accepts.
  //
  // This information becomes relevant when this frame is the previous frame
  // on the next call to context_begin(). In particular, describing an element
  // as clickable does not retroactively make it eligible for input that was
  // resolved before the element existed.
  //
  // Note also that accepts is accumulated. This lets the code that
  // describes an element add capabilities independently as long as they all
  // refer to the same frame entry.
  //
  inline void
  set_accepts (frame* f, uint32_t i, uint32_t accepts) noexcept
  {
    LIBCANVAS_PRE (i < f->element_count);

    f->flags[i] |= accepts;
  }

  // Append an input event collected by the platform layer.
  //
  // The event remains queued until the next context_begin(), at which point
  // it is interpreted against the frame that was visible while the event was
  // generated. Keeping collection this small also means the platform side
  // does not need to know anything about interaction state or frame
  // identities.
  //
  inline void
  push_event (context* c, const event& e) noexcept
  {
    event_push (&c->events, e);
  }
}
