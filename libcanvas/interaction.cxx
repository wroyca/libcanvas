#include <libcanvas/interaction.hxx>

#include <cmath>
#include <cstring>

#include <libcanvas/buffer.hxx>
#include <libcanvas/geometry.hxx>
#include <libcanvas/layout.hxx>

using namespace std;

namespace canvas
{
  namespace
  {
    // Return the part of the element that can actually receive input.
    //
    // Note that bounds is the element's own rectangle while clip already
    // contains the clipping imposed by its ancestors. So their intersection
    // is the rectangle the user can actually see and, consequently, interact
    // with.
    //
    // Keep this the same as what drawing uses. Otherwise we could, for
    // example, draw only half of a button while still accepting a click in
    // the clipped half.
    //
    inline rect
    reachable (const frame* f, uint32_t i) noexcept
    {
      return rect_intersect (f->bounds[i], f->clip[i]);
    }

    // Find the signal for this identity, creating it if this is the first
    // thing that happened to the identity in this frame.
    //
    // The idea here is that signal_set only contains identities that actually
    // received something. Normally that is going to be one or two entries,
    // and even a busy input frame is still going to have very few compared to
    // the number of elements in the frame. So a linear search does fine here.
    //
    // Note also that several events can contribute to the same signal. For
    // example, a press and release can both arrive before we get to build the
    // next frame, and several scroll events should have their deltas added
    // together.
    //
    signal*
    signal_slot (signal_set* s, key k) noexcept
    {
      // First see if we already have a slot for this identity.
      //
      for (uint32_t i (0); i != s->count; ++i)
        if (key_equal (s->data[i].k, k))
          return s->data + i;

      // If we get here, then this is the first signal for this identity.
      //
      // Running out of slots means the application configured the context for
      // fewer simultaneously-signaled identities than this frame produced.
      // There isn't a sensible way to recover from that since dropping one of
      // these entries makes input disappear silently. Make it a precondition
      // so this is caught where the context is sized, and still bail out in
      // case contracts are not checked.
      //
      LIBCANVAS_PRE (s->count != s->capacity);

      if (s->count == s->capacity)
        return nullptr;

      // Append an empty signal and let the caller fill in the part it owns.
      //
      signal* r (s->data + s->count);

      *r = signal {k, 0, 0.0f, 0.0f};

      s->count += 1;

      return r;
    }

    // Add these bits to the signal for k.
    //
    // key_none is used for the absence of hot/active/focus throughout the
    // interaction state, so accepting it here makes the callers below quite a
    // bit simpler.
    //
    inline void
    flag (signal_set* s, key k, uint32_t bits) noexcept
    {
      if (key_zero (k))
        return;

      if (signal* r = signal_slot (s, k))
        r->flags |= bits;
    }
  }

  uint32_t
  locate (const frame* f, key k, uint32_t hint) noexcept
  {
    // There is nothing to locate for the empty identity.
    //
    if (key_zero (k))
      return no_index;

    // We keep the previous index as a hint because frame construction tends
    // to be stable. In the usual case the element is rebuilt at the same
    // place and this is all the work we have to do.
    //
    // Still compare the key since the index itself has no identity semantics.
    // An element inserted before this one can move it while leaving the old
    // index occupied by something else.
    //
    if (hint < f->element_count && key_equal (f->element_key[hint], k))
      return hint;

    // The hint missed, so find the identity in the frame.
    //
    // Start at one since element zero is the frame root. Interaction
    // identities belong to actual elements below it.
    //
    for (uint32_t i (1); i != f->element_count; ++i)
      if (key_equal (f->element_key[i], k))
        return i;

    // This is expected when the application removed an element while it had
    // some persistent interaction state. The caller will clear that state.
    //
    return no_index;
  }

  uint32_t
  hit_test (const frame* f, float x, float y, uint32_t accepts) noexcept
  {
    uint32_t best (no_index);
    uint32_t n (f->element_count);

    // Pull these out of the frame before entering the loop.
    //
    // This is a hot scan and almost all of its work is loading a few values
    // from the frame arrays. Naming the bases here also gives the compiler a
    // much simpler aliasing picture than repeatedly going through f for every
    // element.
    //
    const uint32_t* LIBCANVAS_RESTRICT flags        (f->flags);
    const uint32_t* LIBCANVAS_RESTRICT subtree_end  (f->subtree_end);
    const uint8_t*  LIBCANVAS_RESTRICT vis          (f->visible);
    const rect*     LIBCANVAS_RESTRICT bounds       (f->bounds);
    const rect*     LIBCANVAS_RESTRICT clip         (f->clip);

    // Again, zero is the root. We increment i ourselves since clipping can
    // skip a complete subtree.
    //
    for (uint32_t i (1); i < n;)
    {
      uint32_t fl (flags[i]);

      // A clipping element is also a clipping boundary for everything below
      // it. So if the point is outside its reachable rectangle, then there is
      // nothing in this subtree that can possibly hit.
      //
      // subtree_end is the first element after the subtree, which lets us
      // jump over the whole thing. A large scrolled list, where nearly all
      // rows may be outside the viewport, is then mostly skipped.
      //
      if ((fl & element_clip) != 0 &&
          !rect_contains (rect_intersect (bounds[i], clip[i]), x, y))
      {
        i = subtree_end[i];
        continue;
      }

      // Do the cheap tests first. Most elements either are invisible or don't
      // accept the kind of interaction we are looking for, in which case
      // there is no reason to touch their geometry.
      //
      if (vis[i] != 0 &&
          (fl & accepts) == accepts &&
          rect_contains (rect_intersect (bounds[i], clip[i]), x, y))
      {
        // Keep going after a hit. Elements are stored in construction order
        // and later elements are on top of earlier ones, so the last matching
        // element is the one that should receive the input.
        //
        best = i;
      }

      ++i;
    }

    return best;
  }

  bool
  signal_set_create (signal_set* s, uint32_t capacity) noexcept
  {
    // Start with a completely empty object. Besides setting count to zero
    // this also means signal_set_destroy() can always expect the unused
    // fields to have their normal empty values.
    //
    memset (s, 0, sizeof (signal_set));

    // Reserve the complete signal array up front. A signal set is reused
    // every frame, so once this succeeds input resolution itself doesn't
    // allocate.
    //
    s->data = buffer_reserve_array<signal> (capacity);

    if (s->data == nullptr)
      return false;

    s->capacity = capacity;

    return true;
  }

  void
  signal_set_destroy (signal_set* s) noexcept
  {
    // Release the reservation using the same capacity with which it was made.
    //
    buffer_release_array (s->data, s->capacity);

    // And leave the object empty. This is also useful for catching accidental
    // use after destroy since the old reservation and counts are gone.
    //
    memset (s, 0, sizeof (signal_set));
  }

  signal
  signal_for (const signal_set* s, key k) noexcept
  {
    // signal_set only contains identities that received something, so use the
    // same small linear lookup as signal_slot().
    //
    for (uint32_t i (0); i != s->count; ++i)
      if (key_equal (s->data[i].k, k))
        return s->data[i];

    // Returning an empty signal means application code can ask about an
    // identity unconditionally. All the flags and deltas naturally read as
    // zero when nothing happened to it.
    //
    return signal {k, 0, 0.0f, 0.0f};
  }

  void
  resolve_input (interaction* in,
                 signal_set* out,
                 const frame* prev,
                 const event_queue* q) noexcept
  {
    // The storage is retained between frames. We only need to forget the
    // signals produced by the previous call.
    //
    out->count = 0;

    // First re-resolve the persistent identities against the frame the user
    // saw.
    //
    // Note that active and focus are stored as keys. Their indices are only
    // hints into a particular frame. The application may have inserted or
    // removed elements since these identities were acquired, so using the
    // cached index without checking it could transfer an interaction to an
    // unrelated element.
    //
    in->active_index = locate (prev, in->active, in->active_index);
    in->focus_index  = locate (prev, in->focus, in->focus_index);

    // An active or focused element can disappear between frames. In that case
    // its interaction ends here. In particular, we don't try to hand it over
    // to whatever happens to occupy the old index.
    //
    if (in->active_index == no_index)
      in->active = key_none;

    if (in->focus_index == no_index)
      in->focus = key_none;

    const uint32_t n (prev->element_count);

    // Now replay the events in the order in which the platform gave them to
    // us.
    //
    // The order counts here. The user can move onto a button and press it
    // between two rendered frames, for example. Processing the move first
    // puts the pointer where the following press expects it to be. More
    // generally, every event below sees the interaction state left by the
    // preceding one.
    //
    for (uint32_t e (0); e != q->count; ++e)
    {
      const event& v (q->data[e]);

      switch (v.kind)
      {
        case event_pointer_move:
        {
          // Keep the last position from the event stream. We resolve hot
          // after consuming the queue, so this will eventually become the
          // position used for hover.
          //
          in->pointer_x = v.x;
          in->pointer_y = v.y;
          in->pointer_outside = 0;

          break;
        }

        case event_pointer_leave:
        {
          // Keep the coordinates themselves unchanged. They are still the
          // last known position, while this bit tells the final hover
          // resolution that the position is currently outside the surface.
          //
          in->pointer_outside = 1;

          break;
        }

        case event_button_press:
        {
          // Use the coordinates carried by the button event itself. This
          // avoids depending on a separate pointer move having arrived
          // immediately before the press.
          //
          in->pointer_x = v.x;
          in->pointer_y = v.y;
          in->pointer_outside = 0;

          // Keep an invalid platform button from escaping into the bit
          // shifting below. Treat it as the primary button, which is also the
          // useful fallback for platforms with a smaller button vocabulary.
          //
          uint32_t b (v.code < button_count ? v.code
                                            : uint32_t (button_left));

          // Find the clickable element at the point where the press happened.
          //
          // Note that this is done against prev, which is the frame the user
          // actually saw. We don't need an earlier hover calculation to agree
          // with this either. A move followed by a press can happen entirely
          // between two frames and the event itself contains the position we
          // need.
          //
          uint32_t i (n > 1
                      ? hit_test (prev, v.x, v.y, element_clickable)
                      : no_index);

          if (i == no_index)
          {
            // A press on empty space drops focus, which gives us the usual
            // click-outside behavior for things such as menus.
            //
            in->focus = key_none;
            break;
          }

          key k (prev->element_key[i]);

          // We currently have one active pointer interaction. If something
          // already owns it, then another button press cannot replace that
          // owner.
          //
          if (!key_zero (in->active))
            break;

          // Capture the press.
          //
          // From this point until the matching release, k owns the
          // interaction even if the pointer moves outside it. active_index is
          // its location in prev and active_button tells us which release
          // ends the capture.
          //
          in->hot           = k;
          in->active        = k;
          in->active_index  = i;
          in->active_button = b;
          in->press_x       = v.x;
          in->press_y       = v.y;

          // Clicking a focusable element gives it focus. Clicking any other
          // clickable element clears the old focus.
          //
          if ((prev->flags[i] & element_focusable) != 0)
          {
            in->focus       = k;
            in->focus_index = i;
          }
          else
            in->focus = key_none;

          // See if this press continues the previous click sequence.
          //
          // It has to be the same identity, close enough in time, and close
          // enough in position. Use squared distance here since all we need
          // is a threshold comparison.
          //
          float dx (v.x - in->repeat_x);
          float dy (v.y - in->repeat_y);

          bool repeat (
            key_equal (in->repeat_key, k) &&
            in->repeat_count != 0 &&
            v.time_ns - in->repeat_ns < double_click_ns &&
            dx * dx + dy * dy <
              double_click_drift * double_click_drift);

          // In either case this press becomes the reference for the next one.
          //
          in->repeat_count = repeat ? in->repeat_count + 1 : 1;
          in->repeat_key   = k;
          in->repeat_ns    = v.time_ns;
          in->repeat_x     = v.x;
          in->repeat_y     = v.y;

          flag (out, k, signal_pressed << b);

          if (in->repeat_count > 1)
            flag (out, k, signal_repeat);

          break;
        }

        case event_button_release:
        {
          // As with a press, use the position attached to the event. There
          // may have been pointer movement since the last pointer_move event
          // we received.
          //
          in->pointer_x = v.x;
          in->pointer_y = v.y;

          uint32_t b (v.code < button_count ? v.code
                                            : uint32_t (button_left));

          // Only the button that established the active interaction can
          // release it. Ignore stray releases and releases for other buttons.
          //
          if (key_zero (in->active) || b != in->active_button)
            break;

          key k (in->active);

          flag (out, k, signal_released << b);

          // A click is the matching release landing back inside the element
          // that took the press.
          //
          // Note that we check the active element directly instead of doing
          // another hit test. The active identity owns the pointer until this
          // release, so an element underneath it must not steal the click.
          //
          // reachable() also includes ancestor clipping, which means
          // releasing over a clipped-away part of the active element cancels
          // the click as expected.
          //
          uint32_t i (in->active_index);

          if (i != no_index &&
              rect_contains (reachable (prev, i), v.x, v.y))
          {
            flag (out, k, signal_clicked << b);

            // The click completes the repeat its press continued, which
            // says so again since the press may have been resolved in an
            // earlier batch (it usually is, a frame being shorter than a
            // click).
            //
            if (in->repeat_count > 1)
              flag (out, k, signal_repeat);
          }
          else
          {
            // Also break the repeat sequence when the press was canceled.
            // Otherwise a later press could become a repeat of an interaction
            // that never completed as a click.
            //
            in->repeat_count = 0;
          }

          // The matching release always ends capture. hot will be resolved
          // below from the final pointer position now that nothing is active.
          //
          in->active        = key_none;
          in->active_index  = no_index;

          break;
        }

        case event_scroll:
        {
          // Scroll events carry their own pointer position as well. Keep it
          // so the hover calculation below agrees with where this event
          // happened.
          //
          in->pointer_x = v.x;
          in->pointer_y = v.y;

          if (n <= 1)
            break;

          // Give the wheel to the topmost scrollable element under the
          // pointer.
          //
          // Nested scrollable elements rely on this. Since hit_test() keeps
          // the last matching element, the inner container gets the event
          // when the pointer is over it.
          //
          uint32_t i (hit_test (prev, v.x, v.y, element_scrollable));

          if (i == no_index)
            break;

          key k (prev->element_key[i]);

          // Several wheel events can arrive before the next frame. Fold them
          // into the same signal so the application sees the total movement
          // that occurred during this batch.
          //
          if (signal* r = signal_slot (out, k))
          {
            r->flags |= signal_scrolled;
            r->flags |= v.code == scroll_wheel ? signal_wheel : 0u;
            r->scroll_x += v.dx;
            r->scroll_y += v.dy;
          }

          break;
        }

        default:
          break;
      }
    }

    // Finally work out what is hot at the position where the event stream
    // left the pointer.
    //
    // We do this once here because hot is state for the next frame.
    // Individual button events above have already been resolved at their own
    // positions, so repeating hit tests after every pointer move would only
    // compute intermediate hover states that nobody can observe.
    //
    // There is one special case while a button is held. The active element
    // keeps hot for the duration of the capture. So a drag can leave the
    // element without lighting up whatever happens to be underneath it.
    //
    if (key_zero (in->active))
    {
      uint32_t i (
        in->pointer_outside == 0 && n > 1
        ? hit_test (prev,
                    in->pointer_x,
                    in->pointer_y,
                    element_clickable)
        : no_index);

      in->hot = i == no_index ? key_none : prev->element_key[i];
    }

    // Report dragging for every frame in which the press remains active.
    //
    // In particular, a drag does not require a pointer move. Holding the
    // button still leaves the element active and applications commonly need
    // to observe that state continuously.
    //
    if (!key_zero (in->active))
      flag (out, in->active, signal_dragging << in->active_button);

    // hot is retained as interaction state, while hovered describes what the
    // application should observe for this frame. Suppress it after a leave
    // event since the retained pointer coordinates are outside the surface at
    // that point.
    //
    if (!key_zero (in->hot) && in->pointer_outside == 0)
      flag (out, in->hot, signal_hovered);

    // Focus is persistent as well, so publish it every frame for as long as
    // the identity remains focused.
    //
    if (!key_zero (in->focus))
      flag (out, in->focus, signal_focused);
  }
}
