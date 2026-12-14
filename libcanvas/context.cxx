#include <libcanvas/context.hxx>

#include <cstring>

#include <libcanvas/layout.hxx>

using namespace std;

namespace canvas
{
  bool
  context_create (context* c, const context_config& cfg) noexcept
  {
    // Zero everything first so that we can use context_destroy() to clean up
    // if one of the allocations below fails. In particular, this means the
    // destroy functions have to be happy with a zero-initialized object. This
    // is also quite handy as we add more things to the context since there is
    // no separate partial-construction case to keep in sync.
    //
    memset (c, 0, sizeof (context));

    // Note that zero is a valid element index and so the zero initialization
    // above does not give us the initial interaction state that we want.
    //
    c->state.active_index = no_index;
    c->state.focus_index  = no_index;

    // Nor is the pointer anywhere until the platform reports it. Its
    // position is zero until then, which is a real point in the frame, and
    // without this whatever is there would be hovered before the pointer
    // ever entered.
    //
    c->state.pointer_outside = 1;

    // We keep two frames with one being built while the other describes what
    // is currently on screen. So input for the next frame can be resolved
    // against the elements from the previous one without having to copy that
    // description somewhere first.
    //
    // Create the input storage here as well. If anything fails, the context
    // is not useful and, thanks to the zero initialization above, we can
    // simply destroy whatever has been created so far.
    //
    if (!frame_create (c->frames + 0, cfg.frame) ||
        !frame_create (c->frames + 1, cfg.frame) ||
        !event_queue_create (&c->events, cfg.event_capacity) ||
        !signal_set_create (&c->signals, cfg.signal_capacity))
    {
      context_destroy (c);
      return false;
    }

    return true;
  }

  void
  context_destroy (context* c) noexcept
  {
    // These are unconditional since this function is also used to unwind
    // context_create(). A member that was not created is still in its zero
    // state and its destroy function treats that as empty.
    //
    frame_destroy (c->frames + 0);
    frame_destroy (c->frames + 1);
    event_queue_destroy (&c->events);
    signal_set_destroy (&c->signals);

    // Leave the context in the same empty representation that
    // context_create() starts with. Besides avoiding dangling state, it makes
    // another destroy harmless.
    //
    memset (c, 0, sizeof (context));
  }

  frame*
  context_begin (context* c, uint64_t time_ns, float scale) noexcept
  {
    // Resolve the pending input before we start describing the next frame.
    // At this point context_previous() is still the frame that is on screen
    // and so contains the elements that the input actually refers to.
    //
    // Doing this here also means the signals are ready by the time we hand
    // the new frame to the caller. Thus, while describing a button for
    // example, we can immediately tell whether that same button was clicked
    // based on the description from the previous frame.
    //
    resolve_input (&c->state,
                   &c->signals,
                   context_previous (c),
                   &c->events);

    // The events have now been consumed. Reset the queue here so anything
    // that arrives from this point on is kept for the next begin instead of
    // being resolved a second time.
    //
    event_queue_reset (&c->events);

    frame* f (context_frame (c));

    // There is a small wrinkle here because the frames alternate. The time
    // currently stored in f is from the last time this particular storage
    // was used, which was two frames ago. What frame_begin() needs is the
    // time of the immediately preceding frame.
    //
    // So carry that time over from the previous frame before beginning this
    // one. Note that we have to do this before frame_begin() replaces the
    // current time with time_ns.
    //
    f->time_ns = context_previous (c)->time_ns;

    frame_begin (f, time_ns, scale);

    return f;
  }

  void
  context_end (context* c, float width, float height) noexcept
  {
    frame* f (context_frame (c));

    // Finish collecting the description before laying it out. At this point
    // the whole frame is known and layout can resolve it against the actual
    // surface size.
    //
    frame_end (f);

    layout (f, width, height);

    // Only switch frames once we are completely done with the one being
    // built. After the flip this frame becomes context_previous(), and the
    // next context_begin() resolves its input against it. The other frame can
    // then be cleared and reused for the next description.
    //
    c->building ^= 1u;
  }
}
