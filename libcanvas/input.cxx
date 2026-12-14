#include <libcanvas/input.hxx>

#include <cstring>

#include <libcanvas/buffer.hxx>

using namespace std;

namespace canvas
{
  bool
  event_queue_create (event_queue* q, uint32_t capacity) noexcept
  {
    // Clear everything first so that we also leave the queue in a sensible
    // state if the reservation below fails. In particular, capacity remains
    // zero which is what event_push() uses to catch an uninitialized queue.
    //
    memset (q, 0, sizeof (event_queue));

    // Reserve the whole queue upfront. Input can arrive at inconvenient times
    // and event_push() is not a place where we want to discover that we need
    // to grow some storage. So the queue is fixed-size and dealing with
    // running out of room is part of event_push() below.
    //
    q->data = buffer_reserve_array<event> (capacity);

    if (q->data == nullptr)
      return false;

    // Set this last since a non-zero capacity means that the queue has usable
    // storage behind data.
    //
    q->capacity = capacity;

    return true;
  }

  void
  event_queue_destroy (event_queue* q) noexcept
  {
    // The reservation size is the capacity with which the queue was created,
    // not the number of events currently in it.
    //
    buffer_release_array (q->data, q->capacity);

    // And put it back into the same state as before event_queue_create().
    // This also makes using the queue after destruction trip the precondition
    // in event_push() instead of continuing with stale state.
    //
    memset (q, 0, sizeof (event_queue));
  }

  void
  event_push (event_queue* q, const event& e) noexcept
  {
    // A queue with zero capacity has either not been created or has already
    // been destroyed. There isn't anything useful event_push() can do in
    // either case.
    //
    LIBCANVAS_PRE (q->capacity != 0);

    // Pointer movement is a little special. Say the platform gives us five
    // move events before we get around to processing the queue. If nothing
    // happened between them, then all we really care about is where the
    // pointer ended up. Processing the four intermediate positions would just
    // make us walk through positions that are already stale.
    //
    // So if the event at the end of the queue is also a move, replace it with
    // the new one. Note that we only do this for adjacent move events. If
    // there is, say, a button event between two moves, then that ordering is
    // significant since the button belongs to the pointer position at that
    // point in the stream.
    //
    if (e.kind == event_pointer_move &&
        q->count != 0 &&
        q->data[q->count - 1].kind == event_pointer_move)
    {
      q->data[q->count - 1] = e;
      return;
    }

    // If we have filled the queue, then frame processing has fallen behind
    // input far enough that something has to go. Keep the most recent events
    // by throwing away the oldest one.
    //
    // This does mean moving the whole queue down by one element. Normally
    // this would be a rather unattractive way of implementing a queue. Here
    // it is the overflow path, though, and getting into it means we already
    // have a much bigger problem than the cost of this memmove(). Keeping the
    // normal push path to a couple of stores is more useful.
    //
    if (q->count == q->capacity)
    {
      memmove (q->data,
               q->data + 1,
               static_cast<size_t> (q->capacity - 1) * sizeof (event));

      // We have just made the last slot free, so make count point at it and
      // let the normal append below put the new event there.
      //
      q->count = q->capacity - 1;

      // Keep track of this since overflowing the input queue is useful
      // information even though we can recover by dropping an event.
      //
      q->dropped += 1;
    }

    // At this point count always names the next free slot. This is either the
    // slot after the last queued event or the one we made above by dropping
    // the oldest event.
    //
    q->data[q->count] = e;
    q->count += 1;
  }
}
