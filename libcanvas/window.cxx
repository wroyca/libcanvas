#include <libcanvas/window.hxx>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64)
#  include <emmintrin.h> // _mm_*()
#endif

#ifndef _WIN32
#  include <cerrno>
#  include <ctime>   // clock_gettime()

#  include <poll.h>
#  include <sys/mman.h>
#  include <unistd.h>

#  include <wayland-client.h>
#  include <xkbcommon/xkbcommon.h>

#  include <libcanvas/protocol.hxx>
#else
#  include <array>

#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <windowsx.h> // GET_X_LPARAM(), GET_Y_LPARAM()
#endif

using namespace std;

namespace canvas
{
  namespace
  {
    // Swap a pixel's red and blue.
    //
    // The rasterizer packs a pixel with red in the low byte, while both
    // Wayland's ARGB8888 and a Windows 32-bit DIB want blue there (they are
    // the same word). Alpha and green are already where they should be,
    // hence the perhaps less obvious mask below.
    //
    inline uint32_t
    swap_pixel (uint32_t c) noexcept
    {
      return (c & 0xff00ff00u) | ((c & 0xffu) << 16) | ((c >> 16) & 0xffu);
    }

    // Copy a frame into the memory the window system presents from,
    // swapping each pixel's red and blue on the way, which the copy that
    // has to happen anyway does for free.
    //
    // This is the one pass a frame makes over every pixel on its way out,
    // so it is written for the vector unit rather than left to the
    // compiler, which at -O2 leaves the plain loop scalar (GCC's cost model
    // then declines a loop that needs a tail). It also stores around the
    // cache: nothing of ours reads the destination again, and a store that
    // first has to bring the line it writes into the cache costs another
    // read of the frame's size. At 2560x1440 this is some 0.9ms against
    // 2.1ms for the scalar loop (and 0.6ms for a plain memcpy()), and at
    // 1280x720, 120us against 320us (and 140us).
    //
    // SSE2 is part of x86-64, so there is nothing to detect. Elsewhere the
    // scalar loop does the lot.
    //
    void
    copy_pixels (uint32_t* __restrict d,
                 const uint32_t* __restrict s,
                 size_t n) noexcept
    {
      size_t i (0);

#if defined(__SSE2__) || defined(_M_X64)
      // A streaming store has to be aligned, so go pixel by pixel up to
      // where the destination is. Note that a bitmap or a mapping starts
      // on a page, so this is normally nothing, but the second of the
      // Wayland buffers starts wherever the first ends.
      //
      for (; i != n && (reinterpret_cast<uintptr_t> (d + i) & 15) != 0; ++i)
        d[i] = swap_pixel (s[i]);

      const __m128i ag (_mm_set1_epi32 (static_cast<int> (0xff00ff00u)));

      auto swap = [&ag] (__m128i c)
      {
        __m128i rb (_mm_andnot_si128 (ag, c));

        return _mm_or_si128 (_mm_and_si128 (c, ag),
                             _mm_or_si128 (_mm_slli_epi32 (rb, 16),
                                           _mm_srli_epi32 (rb, 16)));
      };

      // Two registers at a time, which keeps two independent chains in
      // flight.
      //
      for (; n - i >= 8; i += 8)
      {
        const __m128i* p (reinterpret_cast<const __m128i*> (s + i));
        __m128i*       q (reinterpret_cast<__m128i*> (d + i));

        __m128i a (_mm_loadu_si128 (p));
        __m128i b (_mm_loadu_si128 (p + 1));

        _mm_stream_si128 (q,     swap (a));
        _mm_stream_si128 (q + 1, swap (b));
      }

      // Streaming stores are weakly ordered, so make sure they are all
      // visible before whoever presents the frame (the compositor or GDI)
      // is told about it.
      //
      _mm_sfence ();
#endif

      for (; i != n; ++i)
        d[i] = swap_pixel (s[i]);
    }
  }

#ifndef _WIN32
  namespace
  {
    // What a compositor advertises that this needs.
    //
    struct globals
    {
      wl_compositor* compositor;
      wl_shm*        shm;
      wl_seat*       seat;
      xdg_wm_base*   shell;

      // Neither of these is required of a compositor. Both are needed to draw
      // at a fraction of a pixel, so a compositor offering one without the
      // other is treated as offering neither.
      //
      wp_fractional_scale_manager_v1* scaler;
      wp_viewporter*                  viewporter;

      // Offered by a compositor that decides which window the user is looking
      // at. Absent, the window is mapped and whether it is focused is not
      // this process's business.
      //
      xdg_activation_v1* activation;

      // Offered by a compositor that draws the cursor from a shape we name.
      // Absent, the cursor is whatever the compositor leaves it as.
      //
      wp_cursor_shape_manager_v1* cursor_shapes;
    };
  }

  struct window
  {
    wl_display*    display;
    wl_registry*   registry;
    globals        g;

    wl_surface*    surface;
    xdg_surface*   shell_surface;
    xdg_toplevel*  toplevel;

    wl_pointer*  pointer;
    wl_keyboard* keyboard;

    // The cursor shape (see window_set_cursor()) and what applying it needs:
    // the pointer's cursor shape device and the serial of the most recent
    // pointer enter, which the request has to quote. pointer_inside says
    // whether that enter is current.
    //
    wp_cursor_shape_device_v1* cursor_device;
    uint32_t                   cursor;
    uint32_t                   enter_serial;
    uint32_t                   pointer_inside;

    xkb_context* xkb;
    xkb_keymap*  keymap;
    xkb_state*   xkb_state_;

    // The shared buffer the surface is presented from. Two of them, so the
    // compositor can be reading one while the next is drawn.
    //
    int        pool_fd;
    uint8_t*   pool;
    size_t     pool_size;
    wl_buffer* buffers[2];
    uint32_t   buffer_busy[2];
    uint32_t   next_buffer;

    wp_fractional_scale_v1* scale_object;
    wp_viewport*            viewport;

    // What the compositor asks for, in the units it speaks.
    //
    uint32_t logical_width;
    uint32_t logical_height;

    // What is drawn, which is the above taken to the scale the compositor
    // prefers. Everything above this layer works in these, so a frame is laid
    // out at the resolution it is presented at and text lands on the pixel
    // grid rather than between two of them.
    //
    uint32_t width;
    uint32_t height;

    // The preferred scale, in units of one hundred and twenty to the pixel,
    // which is how the protocol states a fraction without a float.
    //
    uint32_t scale_120;

    // The integer buffer scale, used when the compositor can't tell us a
    // fractional one (see on_preferred_buffer_scale()). The scale the
    // surface is told about lags behind the preferred one until a buffer of
    // the matching size is presented (see apply_buffer_scale()).
    //
    uint32_t buffer_scale;
    uint32_t buffer_scale_sent;

    uint32_t pending_width;
    uint32_t pending_height;

    uint32_t resized;
    uint32_t closed;

    // Set while the compositor owes a frame callback, which is what paces
    // motion to the display without a frame having to block on it.
    //
    wl_callback* frame_callback;

    // Set while the compositor owes an activation token, and cleared by the
    // reply that consumes it.
    //
    // The request outlives the call that made it, so a window closed before
    // the reply arrives is the one case where nothing else would ever destroy
    // it. Holding it here is what lets window_close() do so.
    //
    xdg_activation_token_v1* activation_token;

    // The most recent pointer button serial, which the compositor requires
    // before it will act on a request to move or resize.
    //
    uint32_t button_serial;

    // What the compositor says this window currently is.
    //
    uint32_t maximized;
    uint32_t fullscreen;
    uint32_t activated;
    uint32_t configured;

    // Where the pointer is, so that a button or a wheel record carries the
    // position it happened at rather than the position it is asked about.
    //
    float pointer_x;
    float pointer_y;

    // Where the scrolling of the pointer's current frame comes from (see
    // scroll_wheel), which the compositor says before the scrolling.
    //
    uint32_t axis_source;

    uint16_t modifiers;

    // Key repeat, which a Wayland client does itself, at the rate and after
    // the delay the compositor says (characters a second, of which zero is
    // none, and milliseconds): the key held (its Wayland code), what its
    // press reported, and when it next repeats (on the monotonic clock,
    // zero for nothing held that repeats). A repeat is reported as the
    // press was, a key press and its text again, stamped as long after the
    // press's stamp as it is after the press.
    //
    int32_t  repeat_rate;
    int32_t  repeat_delay;
    uint32_t repeat_key;
    uint32_t repeat_sym;
    uint32_t repeat_text; // Zero for none.
    uint64_t repeat_stamp;
    uint64_t repeat_start;
    uint64_t repeat_next;

    // The queue the current dispatch is appending to. The protocol reaches us
    // through callbacks that take no context of ours, so they find it here.
    // It is set for the duration of one dispatch and cleared after.
    //
    event_queue* queue;

    uint64_t time_ns;
  };

  namespace
  {
    inline void
    push (window* w, const event& e) noexcept
    {
      // We also dispatch while opening the window, in which case there is no
      // event queue yet. The callbacks still need to update their state so
      // just don't try to report anything in this case.
      //
      if (w->queue != nullptr)
        event_push (w->queue, e);
    }

    // The clock the records are stamped with.
    //
    // A compositor reports milliseconds from an unspecified origin, which is
    // enough to order events and to measure the interval between two of them.
    //
    inline uint64_t
    stamp (uint32_t ms) noexcept
    {
      return static_cast<uint64_t> (ms) * 1000000ull;
    }

    inline uint64_t
    monotonic () noexcept
    {
      timespec t;
      clock_gettime (CLOCK_MONOTONIC, &t);
      return static_cast<uint64_t> (t.tv_sec) * 1000000000ull +
             static_cast<uint64_t> (t.tv_nsec);
    }

    // A coordinate the compositor reports is in the units it speaks. Taking
    // it to the scale the surface is drawn at is what keeps a press landing
    // on what was drawn under the pointer.
    //
    inline float
    to_surface (const window* w, double v) noexcept
    {
      return static_cast<float> (
        v * static_cast<double> (w->scale_120) / 120.0);
    }

    // Apply the current fractional scale to the current logical size.
    //
    void
    apply_scale (window* w) noexcept
    {
      // We can get here because the size changed or because the preferred
      // scale changed. In either case calculate the buffer dimensions from
      // scratch instead of trying to adjust the old ones. Besides being
      // simpler, that puts the rounding in one place.
      //
      // Note that we round up. With fractional scaling the result will often
      // not be an integer and being a pixel short would leave the compositor
      // having to stretch what we give it.
      //
      uint32_t bw ((w->logical_width * w->scale_120 + 119) / 120);
      uint32_t bh ((w->logical_height * w->scale_120 + 119) / 120);

      // Both configure and preferred_scale can tell us something we already
      // know. Avoid turning that into a resize since that would cause us to
      // needlessly throw the shm pool away below.
      //
      if (bw == w->width && bh == w->height)
        return;

      w->width   = bw;
      w->height  = bh;
      w->resized = 1;

      // If we are doing fractional scaling, then the buffer size above and
      // the size of the surface differ. The viewport is what tells the
      // compositor that the larger buffer should still occupy the logical
      // size it requested.
      //
      if (w->viewport != nullptr)
        wp_viewport_set_destination (
          w->viewport,
          static_cast<int32_t> (w->logical_width),
          static_cast<int32_t> (w->logical_height));
    }

    void
    on_preferred_scale (void* data,
                        wp_fractional_scale_v1*,
                        uint32_t scale) noexcept
    {
      window* w (static_cast<window*> (data));

      // Presumably this should never be zero. If it is, however, the only
      // useful thing we can do is keep the previous scale.
      //
      if (scale == 0)
        return;

      // This is not necessarily an initialization event. It can be sent
      // again, for example, after moving the window to an output with another
      // scale. apply_scale() will figure out whether this actually changes
      // our buffer dimensions.
      //
      w->scale_120 = scale;
      apply_scale (w);
    }

    const wp_fractional_scale_v1_listener scale_listener {
      &on_preferred_scale};

    // Integer scale.
    //
    // A compositor that can't tell us a fractional scale (or can't let us
    // describe a larger buffer with a viewport) can still prefer an integer
    // buffer scale for the surface (wl_surface version 6). Use that then, so
    // that we still draw at the resolution of a high density output rather
    // than have the compositor stretch the window.
    //
    void
    on_surface_enter (void*, wl_surface*, wl_output*) noexcept
    {
    }

    void
    on_surface_leave (void*, wl_surface*, wl_output*) noexcept
    {
    }

    void
    on_preferred_buffer_scale (void* data,
                               wl_surface*,
                               int32_t factor) noexcept
    {
      window* w (static_cast<window*> (data));

      // With a fractional scale this only repeats, rounded, what that says.
      //
      if (w->viewport != nullptr || factor < 1)
        return;

      w->buffer_scale = static_cast<uint32_t> (factor);
      w->scale_120    = w->buffer_scale * 120;
      apply_scale (w);
    }

    void
    on_preferred_buffer_transform (void*, wl_surface*, uint32_t) noexcept
    {
      // We always draw untransformed, which the compositor handles.
    }

    const wl_surface_listener surface_scale_listener {
      &on_surface_enter,
      &on_surface_leave,
      &on_preferred_buffer_scale,
      &on_preferred_buffer_transform};

    // Tell the surface the integer buffer scale the buffers are now drawn
    // at.
    //
    // The scale is double-buffered surface state and a committed buffer has
    // to be a whole multiple of it, otherwise the compositor raises
    // invalid_size. So this is sent only when buffers of the new size are
    // about to be presented: right after they are made (window_open() and
    // window_take_resize()), at which point the next commit is the one that
    // presents at the new size.
    //
    void
    apply_buffer_scale (window* w) noexcept
    {
      if (w->viewport != nullptr || w->buffer_scale == w->buffer_scale_sent)
        return;

      if (wl_surface_get_version (w->surface) <
          WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
        return;

      wl_surface_set_buffer_scale (w->surface,
                                   static_cast<int32_t> (w->buffer_scale));
      w->buffer_scale_sent = w->buffer_scale;
    }

    // Cursor.
    //
    // Show the window's cursor shape, if the pointer is over the window and
    // the compositor draws shapes.
    //
    void
    apply_cursor (window* w) noexcept
    {
      if (w->cursor_device == nullptr || w->pointer_inside == 0)
        return;

      // The two shapes added in the second version of the protocol are an
      // error with the first, so show those as the default there.
      //
      uint32_t s (w->cursor);

      if (s > WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ZOOM_OUT &&
          wp_cursor_shape_device_v1_get_version (w->cursor_device) < 2)
        s = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT;

      wp_cursor_shape_device_v1_set_shape (w->cursor_device,
                                           w->enter_serial,
                                           s);
    }

    // The seat has to be listened to at the moment it is bound, which is
    // here, and what it is listened to with is stated further down beside the
    // handlers it names.
    //
    extern const wl_seat_listener seat_listener;

    // Activation.
    //

    void
    on_activation_token (void* data,
                         xdg_activation_token_v1* t,
                         const char* token) noexcept
    {
      window* w (static_cast<window*> (data));

      // We only ask for a token for this surface, so use it as soon as we get
      // it. There isn't anything useful to keep around from this request
      // after that.
      //
      if (w->g.activation != nullptr)
        xdg_activation_v1_activate (
          w->g.activation, token, w->surface);

      // Cleared before the destroy, so that a close arriving after this point
      // does not destroy the same proxy a second time.
      //
      w->activation_token = nullptr;

      xdg_activation_token_v1_destroy (t);
    }

    const xdg_activation_token_v1_listener activation_token_listener {
      &on_activation_token};

    // Registry.
    //

    void
    on_global (void* data,
               wl_registry* r,
               uint32_t name,
               const char* iface,
               uint32_t version) noexcept
    {
      window* w (static_cast<window*> (data));

      // Don't bind versions newer than the ones we use. A compositor is free
      // to advertise something newer and there is no reason for that to make
      // us opt into protocol additions we know nothing about.
      //
      // Note that version 6 of the compositor is what lets the surface tell
      // us its preferred integer scale (see on_preferred_buffer_scale()).
      //
      if (strcmp (iface, wl_compositor_interface.name) == 0)
        w->g.compositor = static_cast<wl_compositor*> (
          wl_registry_bind (
            r,
            name,
            &wl_compositor_interface,
            version < 6 ? version : 6));

      else if (strcmp (iface, wl_shm_interface.name) == 0)
        w->g.shm = static_cast<wl_shm*> (
          wl_registry_bind (
            r,
            name,
            &wl_shm_interface,
            1));

      else if (strcmp (iface, wl_seat_interface.name) == 0)
      {
        w->g.seat = static_cast<wl_seat*> (
          wl_registry_bind (
            r,
            name,
            &wl_seat_interface,
            version < 5 ? version : 5));

        // This one is slightly subtle. Binding the seat causes it to report
        // its capabilities and we want the listener installed before the
        // roundtrip that brings those events back. Otherwise we could end up
        // with a seat but never find out that it has a pointer or keyboard.
        //
        wl_seat_add_listener (w->g.seat, &seat_listener, w);
      }

      else if (strcmp (iface, xdg_wm_base_interface.name) == 0)
        w->g.shell = static_cast<xdg_wm_base*> (
          wl_registry_bind (
            r,
            name,
            &xdg_wm_base_interface,
            1));

      else if (strcmp (
                 iface,
                 wp_fractional_scale_manager_v1_interface.name) == 0)
        w->g.scaler = static_cast<wp_fractional_scale_manager_v1*> (
          wl_registry_bind (
            r,
            name,
            &wp_fractional_scale_manager_v1_interface,
            1));

      else if (strcmp (iface, xdg_activation_v1_interface.name) == 0)
        w->g.activation = static_cast<xdg_activation_v1*> (
          wl_registry_bind (
            r,
            name,
            &xdg_activation_v1_interface,
            1));

      else if (strcmp (iface, wp_viewporter_interface.name) == 0)
        w->g.viewporter = static_cast<wp_viewporter*> (
          wl_registry_bind (
            r,
            name,
            &wp_viewporter_interface,
            1));

      else if (strcmp (iface,
                       wp_cursor_shape_manager_v1_interface.name) == 0)
        w->g.cursor_shapes = static_cast<wp_cursor_shape_manager_v1*> (
          wl_registry_bind (
            r,
            name,
            &wp_cursor_shape_manager_v1_interface,
            version < 2 ? version : 2));
    }

    void
    on_global_remove (void*, wl_registry*, uint32_t) noexcept
    {
    }

    const wl_registry_listener registry_listener {
      &on_global,
      &on_global_remove};

    // The shell keeps asking whether we are alive, and a window that does not
    // answer is taken to have stopped responding.
    //
    void
    on_ping (void*, xdg_wm_base* b, uint32_t serial) noexcept
    {
      xdg_wm_base_pong (b, serial);
    }

    const xdg_wm_base_listener shell_listener {&on_ping};

    void
    on_surface_configure (void* data,
                          xdg_surface* s,
                          uint32_t serial) noexcept
    {
      window* w (static_cast<window*> (data));

      // xdg_toplevel gives us the proposed size but it is this configure that
      // makes the whole thing current. So keep the size pending until here
      // and only then let the rest of canvas see it.
      //
      xdg_surface_ack_configure (s, serial);

      if (w->pending_width != 0 && w->pending_height != 0)
      {
        w->logical_width  = w->pending_width;
        w->logical_height = w->pending_height;
      }

      // The preferred scale may also have changed while this configuration
      // was being put together, so derive the physical size from the state we
      // have now.
      //
      apply_scale (w);

      // In particular, this releases the wait in window_open(). Until the
      // first configure has been acknowledged xdg-shell does not let us
      // attach the first buffer.
      //
      w->configured = 1;
    }

    const xdg_surface_listener surface_listener {
      &on_surface_configure};

    void
    on_toplevel_configure (void* data,
                           xdg_toplevel*,
                           int32_t width,
                           int32_t height,
                           wl_array* states) noexcept
    {
      window* w (static_cast<window*> (data));

      // Unlike flags, this is an array containing the states that are true
      // for this configure. So clear everything first. Otherwise, for
      // example, we would remain maximized forever once the MAXIMIZED value
      // disappeared.
      //
      w->maximized  = 0;
      w->fullscreen = 0;
      w->activated  = 0;

      if (states != nullptr)
      {
        const uint32_t* s (
          static_cast<const uint32_t*> (states->data));

        uint32_t n (
          static_cast<uint32_t> (
            states->size / sizeof (uint32_t)));

        for (uint32_t i (0); i != n; ++i)
        {
          if (s[i] == XDG_TOPLEVEL_STATE_MAXIMIZED)
            w->maximized = 1;

          else if (s[i] == XDG_TOPLEVEL_STATE_FULLSCREEN)
            w->fullscreen = 1;

          else if (s[i] == XDG_TOPLEVEL_STATE_ACTIVATED)
            w->activated = 1;
        }
      }

      // Zero here means the compositor is leaving the size up to us.
      // Otherwise remember its suggestion until the xdg_surface configure
      // that follows.
      //
      if (width > 0 && height > 0)
      {
        w->pending_width  = static_cast<uint32_t> (width);
        w->pending_height = static_cast<uint32_t> (height);
      }
    }

    void
    on_toplevel_close (void* data, xdg_toplevel*) noexcept
    {
      // This is a request to close, not destruction by the compositor. Turn
      // it into the same state as window_request_close() and let the owner
      // unwind the window normally.
      //
      static_cast<window*> (data)->closed = 1;
    }

    const xdg_toplevel_listener toplevel_listener {
      &on_toplevel_configure,
      &on_toplevel_close,
      nullptr,
      nullptr};

    void
    on_frame_done (void* data,
                   wl_callback* cb,
                   uint32_t) noexcept
    {
      window* w (static_cast<window*> (data));

      // Frame callbacks are one-shot. Destroy this one and clear the pointer
      // so window_frame_request() can ask for the next.
      //
      // Note that this says nothing about whether the previous buffer is
      // free. That is a separate callback below and the compositor is allowed
      // to finish with the two at different times.
      //
      wl_callback_destroy (cb);
      w->frame_callback = nullptr;
    }

    const wl_callback_listener frame_listener {&on_frame_done};

    void
    on_buffer_release (void* data, wl_buffer* b) noexcept
    {
      window* w (static_cast<window*> (data));

      // Now the compositor is done reading this buffer and we can write into
      // its half of the mapping again.
      //
      // With two buffers there isn't much point carrying another little piece
      // of callback state just to remember which one this is, so find it
      // here.
      //
      for (uint32_t i (0); i != 2; ++i)
        if (w->buffers[i] == b)
          w->buffer_busy[i] = 0;
    }

    const wl_buffer_listener buffer_listener {&on_buffer_release};

    // Pointer.
    //

    void
    on_enter (void* data,
              wl_pointer*,
              uint32_t serial,
              wl_surface*,
              wl_fixed_t x,
              wl_fixed_t y) noexcept
    {
      window* w (static_cast<window*> (data));

      // The cursor is still whatever it was outside the window (the
      // compositor's resize arrow, say) until we set it, and setting it is
      // tied to this enter.
      //
      w->enter_serial   = serial;
      w->pointer_inside = 1;
      apply_cursor (w);

      // Convert once when the coordinate enters this layer. Everything that
      // consumes an event expects the same physical coordinate system that
      // the frame was laid out in.
      //
      w->pointer_x =
        to_surface (w, wl_fixed_to_double (x));

      w->pointer_y =
        to_surface (w, wl_fixed_to_double (y));

      // enter does not have a time. Reuse the latest one we have, which is
      // about all we can do without inventing another clock just for this
      // event.
      //
      push (w,
            event {
              w->time_ns,
              w->pointer_x,
              w->pointer_y,
              0.0f,
              0.0f,
              0,
              event_pointer_move,
              w->modifiers});
    }

    void
    on_leave (void* data,
              wl_pointer*,
              uint32_t,
              wl_surface*) noexcept
    {
      window* w (static_cast<window*> (data));

      w->pointer_inside = 0;

      // There is no position here either, so report the last one we saw while
      // the pointer was on the surface.
      //
      push (w,
            event {
              w->time_ns,
              w->pointer_x,
              w->pointer_y,
              0.0f,
              0.0f,
              0,
              event_pointer_leave,
              w->modifiers});
    }

    void
    on_motion (void* data,
               wl_pointer*,
               uint32_t time,
               wl_fixed_t x,
               wl_fixed_t y) noexcept
    {
      window* w (static_cast<window*> (data));

      // Keep this on the window as well since button and axis events only
      // tell us what happened, not where it happened.
      //
      w->time_ns   = stamp (time);
      w->pointer_x = to_surface (w, wl_fixed_to_double (x));
      w->pointer_y = to_surface (w, wl_fixed_to_double (y));

      push (w,
            event {
              w->time_ns,
              w->pointer_x,
              w->pointer_y,
              0.0f,
              0.0f,
              0,
              event_pointer_move,
              w->modifiers});
    }

    void
    on_button (void* data,
               wl_pointer*,
               uint32_t serial,
               uint32_t time,
               uint32_t button,
               uint32_t state) noexcept
    {
      window* w (static_cast<window*> (data));

      w->time_ns = stamp (time);

      // Save the serial even if this particular press is not used for a
      // window operation. If it turns out to have been on our title bar, the
      // code handling the resulting event can call window_move() or
      // window_resize() and use the serial Wayland requires.
      //
      w->button_serial = serial;

      // These are BTN_LEFT and BTN_MIDDLE from the Linux input codes. We only
      // expose three buttons for now, so everything else reaching this path
      // is the right button.
      //
      uint32_t b (
        button == 0x110
        ? uint32_t (button_left)
        : (button == 0x112
           ? uint32_t (button_middle)
           : uint32_t (button_right)));

      push (w,
            event {
              w->time_ns,
              w->pointer_x,
              w->pointer_y,
              0.0f,
              0.0f,
              b,
              state != 0
              ? uint16_t (event_button_press)
              : uint16_t (event_button_release),
              w->modifiers});
    }

    void
    on_axis (void* data,
             wl_pointer*,
             uint32_t time,
             uint32_t axis,
             wl_fixed_t value) noexcept
    {
      window* w (static_cast<window*> (data));

      w->time_ns = stamp (time);

      // This is a distance in logical surface coordinates just like x and y
      // above, so take it through the same conversion. Wayland already gives
      // the sign in terms of content movement which happens to be what we
      // want.
      //
      float d (
        to_surface (w, wl_fixed_to_double (value)));

      push (w,
            event {
              w->time_ns,
              w->pointer_x,
              w->pointer_y,
              axis == 1 ? d : 0.0f,
              axis == 0 ? d : 0.0f,
              w->axis_source,
              event_scroll,
              w->modifiers});
    }

    void
    on_frame (void* data, wl_pointer*) noexcept
    {
      // We currently report the events as they arrive and have nothing that
      // corresponds to a pointer frame as a whole. A frame's source is its
      // own, though, so the next one starts out not said.
      //
      static_cast<window*> (data)->axis_source = scroll_wheel;
    }

    void
    on_axis_source (void* data, wl_pointer*, uint32_t source) noexcept
    {
      // Wheel tilt is a wheel's steps sideways, and a source we don't know
      // is taken for a wheel (see scroll_wheel).
      //
      window* w (static_cast<window*> (data));

      w->axis_source =
        source == WL_POINTER_AXIS_SOURCE_FINGER     ? scroll_finger     :
        source == WL_POINTER_AXIS_SOURCE_CONTINUOUS ? scroll_continuous :
                                                      scroll_wheel;
    }

    void
    on_axis_stop (void*, wl_pointer*, uint32_t, uint32_t) noexcept
    {
      // There is no corresponding end-of-scroll event in our input model.
    }

    void
    on_axis_discrete (void*, wl_pointer*, uint32_t, int32_t) noexcept
    {
      // We already use the continuous value above. Consuming this as well
      // would amount to reporting the same wheel movement twice.
    }

    void
    on_axis_value120 (void*, wl_pointer*, uint32_t, int32_t) noexcept
    {
      // Not used with the pointer version we bind. Keep the listener member
      // explicit since newer wayland headers still put it in the structure.
    }

    void
    on_axis_direction (void*, wl_pointer*, uint32_t, uint32_t) noexcept
    {
      // Same story here. The signed axis value is all the event currently
      // carries.
    }

    // Every member is named rather than left to be filled in, because the
    // interface gains members over time and a listener that is short by one
    // is a call through whatever the next field happens to hold.
    //
    const wl_pointer_listener pointer_listener {
      &on_enter,
      &on_leave,
      &on_motion,
      &on_button,
      &on_axis,
      &on_frame,
      &on_axis_source,
      &on_axis_stop,
      &on_axis_discrete,
      &on_axis_value120,
      &on_axis_direction,

      // wl_pointer.warp is only sent to a seat bound at version 11 or later
      // and we bind it at 5 at most (see on_global()), so it never arrives.
      // Note that only newer libwayland headers have the member at all.
      //
#ifdef WL_POINTER_WARP_SINCE_VERSION
      nullptr
#endif
    };

    // Keyboard.
    //

    void
    on_keymap (void* data,
               wl_keyboard*,
               uint32_t format,
               int32_t fd,
               uint32_t size) noexcept
    {
      window* w (static_cast<window*> (data));

      // xkbcommon understands the XKB text format. If the compositor sends
      // something else then there isn't anything we can do with it here. Note
      // that the descriptor is ours even in this case.
      //
      if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1)
      {
        close (fd);
        return;
      }

      // The keymap is passed as a file. Map it while xkbcommon parses it
      // instead of copying it to another temporary buffer.
      //
      char* s (
        static_cast<char*> (
          mmap (
            nullptr,
            size,
            PROT_READ,
            MAP_PRIVATE,
            fd,
            0)));

      if (s != MAP_FAILED)
      {
        // Keymaps can change while the window is alive. Drop both pieces of
        // the old one before replacing it; keeping the state from the old
        // keymap with the new keymap would of course make the modifier
        // interpretation rather interesting.
        //
        if (w->keymap != nullptr)
          xkb_keymap_unref (w->keymap);

        if (w->xkb_state_ != nullptr)
          xkb_state_unref (w->xkb_state_);

        w->keymap =
          xkb_keymap_new_from_string (
            w->xkb,
            s,
            XKB_KEYMAP_FORMAT_TEXT_V1,
            XKB_KEYMAP_COMPILE_NO_FLAGS);

        w->xkb_state_ =
          w->keymap != nullptr
          ? xkb_state_new (w->keymap)
          : nullptr;

        munmap (s, size);
      }

      // The mapping and descriptor only carry the textual keymap. xkbcommon
      // has its own representation by now.
      //
      close (fd);
    }

    void
    on_keyboard_enter (void*,
                       wl_keyboard*,
                       uint32_t,
                       wl_surface*,
                       wl_array*) noexcept
    {
    }

    void
    on_keyboard_leave (void* data,
                       wl_keyboard*,
                       uint32_t,
                       wl_surface*) noexcept
    {
      // The key held is no longer ours to repeat (nor is its release).
      //
      static_cast<window*> (data)->repeat_next = 0;
    }

    void
    on_key (void* data,
            wl_keyboard*,
            uint32_t,
            uint32_t time,
            uint32_t key,
            uint32_t state) noexcept
    {
      window* w (static_cast<window*> (data));

      w->time_ns = stamp (time);

      // Wayland uses the kernel key code while xkbcommon wants the XKB code,
      // which is offset by eight.
      //
      xkb_keycode_t code (key + 8);

      // There are really two things we want out of a key press. First is the
      // key itself, which is what shortcuts and other key handling use.
      //
      uint32_t sym (
        w->xkb_state_ != nullptr
        ? xkb_state_key_get_one_sym (w->xkb_state_, code)
        : 0);

      push (w,
            event {
              w->time_ns,
              w->pointer_x,
              w->pointer_y,
              0.0f,
              0.0f,
              sym,
              state != 0
              ? uint16_t (event_key_press)
              : uint16_t (event_key_release),
              w->modifiers});

      // Releasing the key being repeated stops it.
      //
      if (state == 0 && key == w->repeat_key)
        w->repeat_next = 0;

      // The other is the text this press produces under the current layout.
      // Only do this for the press; producing the same character again on
      // release would be surprising to say the least.
      //
      if (state == 0 || w->xkb_state_ == nullptr)
        return;

      uint32_t c (
        xkb_state_key_get_utf32 (w->xkb_state_, code));

      // Leave the control range as key events. Text input starts with
      // printable characters here.
      //
      bool text (c >= 0x20 && c != 0x7f);

      // A press of a key that repeats (which the keymap says: a modifier
      // doesn't) starts repeating it, in place of whichever key was.
      //
      if (w->repeat_rate > 0 && xkb_keymap_key_repeats (w->keymap, code))
      {
        uint64_t now (monotonic ());

        w->repeat_key   = key;
        w->repeat_sym   = sym;
        w->repeat_text  = text ? c : 0;
        w->repeat_stamp = w->time_ns;
        w->repeat_start = now;
        w->repeat_next  = now + static_cast<uint64_t> (w->repeat_delay) *
                                1000000ull;
      }

      if (text)
        push (w,
              event {
                w->time_ns,
                w->pointer_x,
                w->pointer_y,
                0.0f,
                0.0f,
                c,
                event_text,
                w->modifiers});
    }

    void
    on_modifiers (void* data,
                  wl_keyboard*,
                  uint32_t,
                  uint32_t depressed,
                  uint32_t latched,
                  uint32_t locked,
                  uint32_t group) noexcept
    {
      window* w (static_cast<window*> (data));

      // We may get here before a usable keymap. There is no sensible modifier
      // interpretation without it, so wait for the next update.
      //
      if (w->xkb_state_ == nullptr)
        return;

      // Feed the complete state to xkbcommon first. Besides keeping its key
      // translation correct this means the EFFECTIVE checks below naturally
      // include latched and locked modifiers.
      //
      xkb_state_update_mask (
        w->xkb_state_,
        depressed,
        latched,
        locked,
        0,
        0,
        group);

      uint16_t m (0);

      if (xkb_state_mod_name_is_active (
            w->xkb_state_,
            XKB_MOD_NAME_SHIFT,
            XKB_STATE_MODS_EFFECTIVE) > 0)
        m |= modifier_shift;

      if (xkb_state_mod_name_is_active (
            w->xkb_state_,
            XKB_MOD_NAME_CTRL,
            XKB_STATE_MODS_EFFECTIVE) > 0)
        m |= modifier_control;

      if (xkb_state_mod_name_is_active (
            w->xkb_state_,
            XKB_MOD_NAME_ALT,
            XKB_STATE_MODS_EFFECTIVE) > 0)
        m |= modifier_alt;

      if (xkb_state_mod_name_is_active (
            w->xkb_state_,
            XKB_MOD_NAME_LOGO,
            XKB_STATE_MODS_EFFECTIVE) > 0)
        m |= modifier_super;

      w->modifiers = m;
    }

    void
    on_repeat_info (void* data,
                    wl_keyboard*,
                    int32_t rate,
                    int32_t delay) noexcept
    {
      window* w (static_cast<window*> (data));

      w->repeat_rate  = rate > 0 ? rate : 0;
      w->repeat_delay = delay > 0 ? delay : 0;

      if (w->repeat_rate == 0)
        w->repeat_next = 0;
    }

    const wl_keyboard_listener keyboard_listener {
      &on_keymap,
      &on_keyboard_enter,
      &on_keyboard_leave,
      &on_key,
      &on_modifiers,
      &on_repeat_info};

    void
    on_capabilities (void* data,
                     wl_seat* s,
                     uint32_t caps) noexcept
    {
      window* w (static_cast<window*> (data));

      // The seat only tells us which devices exist. We need the corresponding
      // object before any of its actual events can arrive.
      //
      if ((caps & WL_SEAT_CAPABILITY_POINTER) != 0 &&
          w->pointer == nullptr)
      {
        w->pointer = wl_seat_get_pointer (s);

        wl_pointer_add_listener (
          w->pointer,
          &pointer_listener,
          w);

        // The registry is dispatched in full before the seat reports its
        // capabilities (see window_open()), so the manager, if there is one,
        // is already bound here.
        //
        if (w->g.cursor_shapes != nullptr)
          w->cursor_device =
            wp_cursor_shape_manager_v1_get_pointer (w->g.cursor_shapes,
                                                    w->pointer);
      }

      if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) != 0 &&
          w->keyboard == nullptr)
      {
        w->keyboard = wl_seat_get_keyboard (s);

        wl_keyboard_add_listener (
          w->keyboard,
          &keyboard_listener,
          w);
      }

      // We don't currently tear these objects down if a capability
      // disappears. If we ever care about hot-plugged seat capabilities then
      // this is also where that half of the lifetime will have to be handled.
      //
    }

    void
    on_seat_name (void*, wl_seat*, const char*) noexcept
    {
    }

    const wl_seat_listener seat_listener {
      &on_capabilities,
      &on_seat_name};

    // Shared memory.
    //

    // Two buffers in one pool, so a frame can be drawn while the compositor
    // still holds the one before it.
    //
    bool
    pool_make (window* w,
               uint32_t width,
               uint32_t height) noexcept
    {
      // One buffer is a tightly packed ARGB image and we keep two of them in
      // the same file. Besides saving another mapping this makes choosing the
      // buffer just a matter of adding either zero or one to the base offset.
      //
      size_t one (
        static_cast<size_t> (width) * height * 4);

      size_t all (one * 2);

      // Use a memfd since Wayland wants a file descriptor for shm and we have
      // no need for the file to have a name anywhere else. Also make sure it
      // cannot escape through exec.
      //
      int fd (memfd_create ("canvas", MFD_CLOEXEC));

      // ftruncate has to happen before the mapping. Otherwise the address
      // range may exist but touching pages beyond the end of the file will
      // not end particularly well.
      //
      if (fd < 0 ||
          ftruncate (fd, static_cast<off_t> (all)) != 0)
      {
        if (fd >= 0)
          close (fd);

        return false;
      }

      void* p (
        mmap (
          nullptr,
          all,
          PROT_READ | PROT_WRITE,
          MAP_SHARED,
          fd,
          0));

      if (p == MAP_FAILED)
      {
        close (fd);
        return false;
      }

      wl_shm_pool* pool (
        wl_shm_create_pool (
          w->g.shm,
          fd,
          static_cast<int32_t> (all)));

      // The two wl_buffers describe the same shape with adjacent backing
      // storage. Note that destroying the wl_shm_pool afterwards is fine; the
      // buffers keep referring to the storage from which they were created.
      //
      for (uint32_t i (0); i != 2; ++i)
      {
        w->buffers[i] =
          wl_shm_pool_create_buffer (
            pool,
            static_cast<int32_t> (one * i),
            static_cast<int32_t> (width),
            static_cast<int32_t> (height),
            static_cast<int32_t> (width * 4),
            WL_SHM_FORMAT_ARGB8888);

        wl_buffer_add_listener (
          w->buffers[i],
          &buffer_listener,
          w);

        w->buffer_busy[i] = 0;
      }

      wl_shm_pool_destroy (pool);

      w->pool_fd   = fd;
      w->pool      = static_cast<uint8_t*> (p);
      w->pool_size = all;

      return true;
    }

    void
    pool_drop (window* w) noexcept
    {
      // Destroy the buffer objects while their backing mapping still exists.
      // This is called both for a resize and while unwinding window_open(),
      // so assume any individual piece may already be absent.
      //
      for (uint32_t i (0); i != 2; ++i)
      {
        if (w->buffers[i] != nullptr)
          wl_buffer_destroy (w->buffers[i]);

        w->buffers[i] = nullptr;
      }

      if (w->pool != nullptr)
        munmap (w->pool, w->pool_size);

      if (w->pool_fd >= 0)
        close (w->pool_fd);

      w->pool      = nullptr;
      w->pool_fd   = -1;
      w->pool_size = 0;
    }
  }

  window*
  window_open (const window_config& c) noexcept
  {
    // There are enough things below that can fail independently that having
    // everything start as zero makes the error handling considerably simpler.
    // window_close() can then clean up however far we got.
    //
    window* w (
      static_cast<window*> (
        calloc (1, sizeof (window))));

    if (w == nullptr)
      return nullptr;

    // Except for the descriptor, since zero is a valid one.
    //
    w->pool_fd = -1;

    // And for key repeat, which until the compositor says otherwise (which
    // a compositor of wl_seat version 4 or later does) is what X has long
    // defaulted to.
    //
    w->repeat_rate  = 25;
    w->repeat_delay = 660;

    // Assume 1:1 until fractional-scale (or the surface's preferred integer
    // scale) tells us otherwise.
    //
    w->scale_120         = 120;
    w->buffer_scale      = 1;
    w->buffer_scale_sent = 1;
    w->cursor            = window_cursor_default;
    w->logical_width     = c.width;
    w->logical_height    = c.height;
    w->width             = c.width;
    w->height            = c.height;

    w->display = wl_display_connect (nullptr);

    if (w->display == nullptr)
    {
      fprintf (
        stderr,
        "canvas: no compositor on WAYLAND_DISPLAY\n");

      free (w);
      return nullptr;
    }

    // Start by finding out what this compositor actually supports.
    //
    w->registry =
      wl_display_get_registry (w->display);

    wl_registry_add_listener (
      w->registry,
      &registry_listener,
      w);

    // We need two rounds here. The first gets the globals and binds them.
    // Some of those bindings then generate their own initial events, with the
    // seat capabilities being the interesting one for us, and the second
    // round gets those.
    //
    wl_display_roundtrip (w->display);
    wl_display_roundtrip (w->display);

    // These are the minimum we need for this implementation. Fractional
    // scale, input, and activation can all be absent without preventing us
    // from showing a window.
    //
    if (w->g.compositor == nullptr ||
        w->g.shm == nullptr ||
        w->g.shell == nullptr)
    {
      fprintf (
        stderr,
        "canvas: compositor lacks wl_compositor, wl_shm"
        " or xdg_wm_base\n");

      window_close (w);
      return nullptr;
    }

    xdg_wm_base_add_listener (
      w->g.shell,
      &shell_listener,
      w);

    // Prepare XKB now even though the keymap itself comes from the keyboard
    // later. That keeps the keyboard callback down to replacing the current
    // keymap and state.
    //
    w->xkb =
      xkb_context_new (XKB_CONTEXT_NO_FLAGS);

    w->surface =
      wl_compositor_create_surface (w->g.compositor);

    wl_surface_add_listener (
      w->surface,
      &surface_scale_listener,
      w);

    w->shell_surface =
      xdg_wm_base_get_xdg_surface (
        w->g.shell,
        w->surface);

    xdg_surface_add_listener (
      w->shell_surface,
      &surface_listener,
      w);

    // Fractional scale is only useful to us together with viewporter. The
    // first tells us how large a buffer the compositor wants and the second
    // lets that larger buffer still describe the logical size of the window.
    //
    // So if either half is missing, just stay with the 1:1 path above.
    //
    if (w->g.scaler != nullptr &&
        w->g.viewporter != nullptr)
    {
      w->viewport =
        wp_viewporter_get_viewport (
          w->g.viewporter,
          w->surface);

      w->scale_object =
        wp_fractional_scale_manager_v1_get_fractional_scale (
          w->g.scaler,
          w->surface);

      wp_fractional_scale_v1_add_listener (
        w->scale_object,
        &scale_listener,
        w);
    }

    w->toplevel =
      xdg_surface_get_toplevel (w->shell_surface);

    xdg_toplevel_add_listener (
      w->toplevel,
      &toplevel_listener,
      w);

    xdg_toplevel_set_title (w->toplevel, c.title);
    xdg_toplevel_set_app_id (w->toplevel, c.app_id);

    // Commit once without a buffer to ask xdg-shell for the initial
    // configure. In particular, we cannot attach the first buffer before
    // acknowledging that configure.
    //
    wl_surface_commit (w->surface);

    // We also don't really want to allocate the shm buffers before this
    // point. The compositor may choose another logical size and
    // fractional-scale may give us another physical size while the initial
    // configure is happening.
    //
    // So drive the display here until we know what we are opening. After this
    // the caller takes over dispatching through window_pump().
    //
    while (w->configured == 0 && w->closed == 0)
      if (wl_display_dispatch (w->display) < 0)
        break;

    // If the process was launched with an activation token, then that's the
    // one we want. It represents the action that launched us and avoids
    // having to manufacture another activation request.
    //
    if (w->g.activation != nullptr)
    {
      const char* token (
        getenv ("XDG_ACTIVATION_TOKEN"));

      if (token != nullptr)
      {
        xdg_activation_v1_activate (
          w->g.activation,
          token,
          w->surface);

        // This token is for this startup. Don't leave it around for something
        // we execute later to inherit and reuse.
        //
        unsetenv ("XDG_ACTIVATION_TOKEN");
      }
      else
      {
        // Otherwise ask for one. This part is asynchronous and the callback
        // above will activate the surface when the compositor replies.
        //
        xdg_activation_token_v1* r (
          xdg_activation_v1_get_activation_token (
            w->g.activation));

        w->activation_token = r;

        xdg_activation_token_v1_add_listener (
          r,
          &activation_token_listener,
          w);

        xdg_activation_token_v1_set_surface (
          r,
          w->surface);

        xdg_activation_token_v1_commit (r);
      }
    }

    // By now the initial configure has settled the size, so make the buffers
    // once at the dimensions we are actually going to use.
    //
    if (!pool_make (w, w->width, w->height))
    {
      fprintf (
        stderr,
        "canvas: unable to make a shared buffer\n");

      window_close (w);
      return nullptr;
    }

    // The first buffers are what the next commit presents, so this is when
    // the surface can learn their scale.
    //
    apply_buffer_scale (w);

    return w;
  }

  void
  window_close (window* w) noexcept
  {
    // Note that this is also used to unwind a partially-opened window.
    //
    if (w == nullptr)
      return;

    if (w->frame_callback != nullptr)
      wl_callback_destroy (w->frame_callback);

    // Do this while the Wayland connection is still around since the pool
    // owns wl_buffer objects as well as our mapping.
    //
    pool_drop (w);

    if (w->xkb_state_ != nullptr)
      xkb_state_unref (w->xkb_state_);

    if (w->keymap != nullptr)
      xkb_keymap_unref (w->keymap);

    if (w->xkb != nullptr)
      xkb_context_unref (w->xkb);

    if (w->cursor_device != nullptr)
      wp_cursor_shape_device_v1_destroy (w->cursor_device);

    if (w->pointer != nullptr)
      wl_pointer_destroy (w->pointer);

    if (w->keyboard != nullptr)
      wl_keyboard_destroy (w->keyboard);

    if (w->scale_object != nullptr)
      wp_fractional_scale_v1_destroy (w->scale_object);

    if (w->viewport != nullptr)
      wp_viewport_destroy (w->viewport);

    if (w->toplevel != nullptr)
      xdg_toplevel_destroy (w->toplevel);

    if (w->shell_surface != nullptr)
      xdg_surface_destroy (w->shell_surface);

    if (w->surface != nullptr)
      wl_surface_destroy (w->surface);

    // A token the compositor never replied to. The reply is what would have
    // destroyed it, and it is not coming.
    //
    if (w->activation_token != nullptr)
      xdg_activation_token_v1_destroy (w->activation_token);

    // The globals and the registry that produced them. Disconnecting releases
    // the object map rather than the proxies in it, so a proxy this window
    // created is a proxy this window destroys.
    //
    if (w->g.activation != nullptr)
      xdg_activation_v1_destroy (w->g.activation);

    if (w->g.cursor_shapes != nullptr)
      wp_cursor_shape_manager_v1_destroy (w->g.cursor_shapes);

    if (w->g.viewporter != nullptr)
      wp_viewporter_destroy (w->g.viewporter);

    if (w->g.scaler != nullptr)
      wp_fractional_scale_manager_v1_destroy (w->g.scaler);

    if (w->g.shell != nullptr)
      xdg_wm_base_destroy (w->g.shell);

    // The seat gained a release request at version five, which tells the
    // compositor the seat is going away rather than only dropping our side of
    // it. Binding settles for whatever the compositor offers, so which of the
    // two applies is a property of this connection.
    //
    if (w->g.seat != nullptr)
    {
      if (wl_seat_get_version (w->g.seat) >= WL_SEAT_RELEASE_SINCE_VERSION)
        wl_seat_release (w->g.seat);
      else
        wl_seat_destroy (w->g.seat);
    }

    if (w->g.shm != nullptr)
      wl_shm_destroy (w->g.shm);

    if (w->g.compositor != nullptr)
      wl_compositor_destroy (w->g.compositor);

    if (w->registry != nullptr)
      wl_registry_destroy (w->registry);

    // Leave the display until last. Anything above that still had a protocol
    // request to send was created from this connection.
    //
    if (w->display != nullptr)
      wl_display_disconnect (w->display);

    free (w);
  }

  namespace
  {
    // Report the repeat of the key held if it is due, and schedule the
    // next. Note that only one is reported however late we are, which
    // keeps a stall from turning into a burst.
    //
    void
    repeat (window* w) noexcept
    {
      if (w->repeat_next == 0)
        return;

      uint64_t now (monotonic ());

      if (now < w->repeat_next)
        return;

      uint64_t t (w->repeat_stamp + (now - w->repeat_start));

      push (w,
            event {t,
                   w->pointer_x,
                   w->pointer_y,
                   0.0f,
                   0.0f,
                   w->repeat_sym,
                   event_key_press,
                   w->modifiers});

      if (w->repeat_text != 0)
        push (w,
              event {t,
                     w->pointer_x,
                     w->pointer_y,
                     0.0f,
                     0.0f,
                     w->repeat_text,
                     event_text,
                     w->modifiers});

      uint64_t period (1000000000ull /
                       static_cast<uint64_t> (w->repeat_rate));

      w->repeat_next += period;

      if (w->repeat_next <= now)
        w->repeat_next = now + period;
    }

    // Pump with a timeout in milliseconds: wait for at most that long
    // (forever if negative), or not at all if zero.
    //
    bool
    pump (window* w, event_queue* q, int timeout) noexcept
    {
      // The callbacks only get window as their data pointer, so make the
      // caller's queue temporarily reachable through it while we dispatch.
      //
      w->queue = q;

      // Wait no longer than until the key held next repeats.
      //
      if (timeout != 0 && w->repeat_next != 0)
      {
        uint64_t now (monotonic ());
        uint64_t ms (w->repeat_next > now
                     ? (w->repeat_next - now + 999999) / 1000000
                     : 0);

        if (timeout < 0 || ms < static_cast<uint64_t> (timeout))
          timeout = static_cast<int> (ms);
      }

      if (timeout != 0)
      {
        // Wait for the compositor or the timeout, whichever comes first.
        //
        // This is libwayland's protocol for reading from a descriptor it
        // doesn't poll itself: dispatch whatever is already queued (a read
        // can't be prepared while there is), announce the read, flush our
        // requests, wait, and then either read or cancel the announcement.
        // If the connection is gone then there isn't anything useful left
        // to pump, so treat it like a close request.
        //
        wl_display* d (w->display);

        while (wl_display_prepare_read (d) != 0)
          wl_display_dispatch_pending (d);

        wl_display_flush (d);

        pollfd p {wl_display_get_fd (d), POLLIN, 0};

        int n;
        do
          n = poll (&p, 1, timeout);
        while (n < 0 && errno == EINTR);

        if (n > 0 && p.revents != 0)
        {
          if (wl_display_read_events (d) < 0)
            w->closed = 1;
        }
        else
          wl_display_cancel_read (d);

        if (wl_display_dispatch_pending (d) < 0)
          w->closed = 1;
      }
      else
      {
        // Only deal with what libwayland already has buffered. In
        // particular, do not accidentally turn the supposedly non-blocking
        // pump into a read from the compositor.
        //
        wl_display_dispatch_pending (w->display);
        wl_display_flush (w->display);
      }

      repeat (w);

      // Don't keep a pointer to a queue owned by the caller. There can be
      // other dispatches while opening or doing protocol work and those
      // should only update window state.
      //
      w->queue = nullptr;

      return w->closed == 0;
    }
  }

  bool
  window_pump (window* w, event_queue* q, bool wait) noexcept
  {
    return pump (w, q, wait ? -1 : 0);
  }

  bool
  window_wait (window* w, event_queue* q, int timeout) noexcept
  {
    return pump (w, q, timeout);
  }

  void
  window_frame_request (window* w) noexcept
  {
    // One request is enough. If the compositor already owes us a callback
    // then asking for more would only give us multiple notifications for what
    // we treat as the same opportunity to draw.
    //
    if (w->frame_callback != nullptr)
      return;

    // This request becomes part of the surface state on the next commit. So
    // it has to be made before window_present(), which is where that commit
    // happens.
    //
    w->frame_callback =
      wl_surface_frame (w->surface);

    wl_callback_add_listener (
      w->frame_callback,
      &frame_listener,
      w);
  }

  void
  window_move (window* w) noexcept
  {
    // We need a serial proving that this is in response to a user action. No
    // button event yet means there is no valid move request to make.
    //
    if (w->button_serial != 0)
      xdg_toplevel_move (
        w->toplevel,
        w->g.seat,
        w->button_serial);
  }

  void
  window_resize (window* w, uint32_t edge) noexcept
  {
    // Same requirement as move above.
    //
    if (w->button_serial != 0)
      xdg_toplevel_resize (
        w->toplevel,
        w->g.seat,
        w->button_serial,
        edge);
  }

  void
  window_set_maximized (window* w, bool on) noexcept
  {
    // Don't update w->maximized here. This is only our request; the configure
    // event tells us what state the compositor actually chose.
    //
    if (on)
      xdg_toplevel_set_maximized (w->toplevel);
    else
      xdg_toplevel_unset_maximized (w->toplevel);
  }

  void
  window_minimize (window* w) noexcept
  {
    xdg_toplevel_set_minimized (w->toplevel);
  }

  void
  window_request_close (window* w) noexcept
  {
    w->closed = 1;
  }

  bool
  window_maximized (const window* w) noexcept
  {
    return w->maximized != 0;
  }

  bool
  window_activated (const window* w) noexcept
  {
    return w->activated != 0;
  }

  void
  window_size (const window* w,
               uint32_t* width,
               uint32_t* height) noexcept
  {
    *width  = w->width;
    *height = w->height;
  }

  float
  window_scale (const window* w) noexcept
  {
    return static_cast<float> (w->scale_120) / 120.0f;
  }

  bool
  window_take_resize (window* w) noexcept
  {
    if (w->resized == 0)
      return false;

    w->resized = 0;

    // A wl_buffer keeps the dimensions it was created with, so there isn't
    // anything to resize in place here. Make a new pair for the new physical
    // size.
    //
    // Note that pool_make() cannot currently report its failure through this
    // interface. For now we assume that if making the replacement fails,
    // presentation simply has no pool (see window_present()).
    //
    pool_drop (w);
    pool_make (w, w->width, w->height);

    // The caller draws at the new size before the next commit, so the
    // surface can now learn the scale that size was derived from.
    //
    apply_buffer_scale (w);

    return true;
  }

  void
  window_set_cursor (window* w, window_cursor c) noexcept
  {
    w->cursor = c;
    apply_cursor (w);
  }

  void*
  window_native_display (const window* w) noexcept
  {
    return w->display;
  }

  void*
  window_native_surface (const window* w) noexcept
  {
    return w->surface;
  }

  void
  window_show (window*) noexcept
  {
    // A surface is shown with the first buffer committed to it, which is
    // the first frame.
    //
  }

  void
  window_present (window* w, const surface* s) noexcept
  {
    LIBCANVAS_PRE (
      s->width == w->width &&
      s->height == w->height);

    if (w->pool == nullptr)
      return;

    // Normally next_buffer is the one the compositor is no longer using. If
    // it still has it then try the other one.
    //
    // The slightly unpleasant case is when it still has both. We reuse one
    // anyway instead of dropping the frame. This can technically let the
    // compositor read while we are writing, but with the frame callback doing
    // the pacing we shouldn't normally get here. If that assumption turns out
    // not to hold then this should probably become a third buffer or a
    // dropped frame instead.
    //
    uint32_t i (w->next_buffer);

    if (w->buffer_busy[i] != 0)
      i ^= 1u;

    size_t n (static_cast<size_t> (w->width) * w->height);

    copy_pixels (reinterpret_cast<uint32_t*> (w->pool + n * 4 * i),
                 s->pixels,
                 n);

    // From the commit below until wl_buffer.release the compositor may be
    // reading this memory. Mark it before sending anything so our bookkeeping
    // already agrees if a release is dispatched immediately afterwards.
    //
    w->buffer_busy[i] = 1;
    w->next_buffer    = i ^ 1u;

    wl_surface_attach (
      w->surface,
      w->buffers[i],
      0,
      0);

    // We replaced the entire image, so trying to keep damage rectangles here
    // would only add work. Also note that these are buffer coordinates, hence
    // the scaled width and height.
    //
    wl_surface_damage_buffer (
      w->surface,
      0,
      0,
      static_cast<int32_t> (w->width),
      static_cast<int32_t> (w->height));

    // This also commits a frame callback if window_frame_request() installed
    // one before we got here.
    //
    wl_surface_commit (w->surface);

    // Just push the request out. Waiting for either presentation or buffer
    // release here would defeat the asynchronous path above; both come back
    // through the normal dispatch.
    //
    wl_display_flush (w->display);
  }
#else
  // The Win32 window.
  //
  // The shape is the Wayland one's: a window whose title bar the
  // application draws, presented from memory the CPU fills, and an event
  // stream in the same units and with the same key codes. Where Windows
  // differs underneath (it repeats keys itself, scales by DPI rather than
  // by a fraction a compositor hands out, and presents synchronously) the
  // difference stops here.
  //
  // Note that this needs Windows 10 version 1703 or later, which is where
  // per-monitor DPI awareness (the second version, which also scales what
  // the system draws of the frame) and the DPI-aware metrics first are.
  //
  struct window
  {
    HWND      handle;
    HDC       dc;       // The window's own (CS_OWNDC), kept for its life.
    HINSTANCE instance;
    ATOM      atom;     // Zero if the class was registered before us.

    // What a wait with a timeout ends on (see pump()), or null where the
    // system has no high-resolution timer (before Windows 10 1803).
    //
    // A wait's own timeout is rounded up to the system timer's tick,
    // 15.6 milliseconds unless something raised its resolution, so that a
    // frame waited for would come at most some 64 times a second, and
    // unevenly. A high-resolution waitable timer ends the wait when asked,
    // without raising the resolution for the whole system.
    //
    HANDLE    timer;

    // The frame presented, which is a DIB section selected into a memory DC
    // so that presenting it is one blit. It is also what a repaint the
    // system asks for between frames (uncovering the window, say) is done
    // from, which is why it is not just a buffer of the frame on its way to
    // the screen.
    //
    // Unlike the shm buffers there is only one: the blit copies the frame
    // into the window's own surface before it returns, so there is never a
    // second reader to wait for.
    //
    HDC       memory;
    HBITMAP   bitmap;
    HGDIOBJ   bitmap_old; // What the memory DC was made with.
    uint32_t* pixels;
    uint32_t  bitmap_width;
    uint32_t  bitmap_height;

    // The client area in physical pixels, which is what is drawn, and the
    // DPI of the monitor the window is on, which is how many of those make
    // an inch (96 being the logical unit's).
    //
    uint32_t width;
    uint32_t height;
    uint32_t dpi;

    HCURSOR cursor;

    // Whether the pointer is over the client area (which is when Windows
    // reports its leaving, once asked to each time), whether a leave is
    // owed for a press the system's move loop took (see window_move()),
    // and the buttons held, one bit each.
    //
    uint32_t pointer_inside;
    uint32_t leave_owed;
    uint32_t buttons;

    // The high half of a surrogate pair of WM_CHAR, waiting for the low.
    //
    uint32_t surrogate;

    // Whether it is shown yet (see window_show()).
    //
    uint32_t shown;

    uint32_t resized;
    uint32_t closed;
    uint32_t maximized;
    uint32_t activated;

    float pointer_x;
    float pointer_y;

    // As with Wayland, the queue the current dispatch appends to, which the
    // window procedure has no other way to find.
    //
    event_queue* queue;
  };

  namespace
  {
    inline void
    push (window* w, const event& e) noexcept
    {
      // A message also arrives outside a pump (one sent while opening, or
      // during the system's move loop, say), when there is no queue to
      // report to. Its state is still updated.
      //
      if (w->queue != nullptr)
        event_push (w->queue, e);
    }

    // The clock the records are stamped with.
    //
    // The message time is milliseconds since the system started (the tick
    // count, wrapping every 49 days), which, as a compositor's, is enough to
    // order events and to measure the interval between two of them.
    //
    inline uint64_t
    stamp (DWORD ms) noexcept
    {
      return static_cast<uint64_t> (ms) * 1000000ull;
    }

    // The modifiers as they were when the message being handled was
    // posted. Note that GetKeyState() is the input state in step with the
    // queue rather than with the keyboard, which is what that needs.
    //
    // @@ AltGr is reported as Control and Alt, which is how Windows itself
    //    sees it, rather than as neither, which is how XKB does.
    //
    uint16_t
    modifiers () noexcept
    {
      static const struct
      {
        uint8_t  key;
        uint16_t modifier;
      } keys[] {
        {VK_SHIFT,   modifier_shift},
        {VK_CONTROL, modifier_control},
        {VK_MENU,    modifier_alt},
        {VK_LWIN,    modifier_super},
        {VK_RWIN,    modifier_super}};

      uint16_t r (0);

      for (const auto& k: keys)
        if (GetKeyState (k.key) < 0)
          r |= k.modifier;

      return r;
    }

    // Report what the message being handled says, where the pointer is.
    //
    void
    record (window* w,
            uint16_t kind,
            uint32_t code,
            float dx = 0.0f,
            float dy = 0.0f) noexcept
    {
      push (w,
            event {
              stamp (static_cast<DWORD> (GetMessageTime ())),
              w->pointer_x,
              w->pointer_y,
              dx,
              dy,
              code,
              kind,
              modifiers ()});
    }

    // Keys.
    //
    // A key event's code is an X keysym whatever the platform (see event),
    // so translate. Those of the keys that produce no character are in the
    // table below, by virtual key, and the rest are the character the key
    // produces (see keysym()).
    //
    // Note that the keypad's navigation keys share their virtual keys with
    // the dedicated ones, which are told apart by being extended. So the
    // table has a column for each, which also covers Enter, Control, and
    // Alt (the right one of which is extended), and the keypad's Divide
    // (which is only ever extended).
    //
    struct keysym_row
    {
      uint8_t  key;      // Virtual key.
      uint16_t plain;    // Its keysym.
      uint16_t extended; // Its keysym when extended.
    };

    constexpr keysym_row keysym_rows[] {
      {VK_BACK,      0xff08, 0xff08},  // BackSpace
      {VK_TAB,       0xff09, 0xff09},  // Tab
      {VK_CLEAR,     0xff9d, 0xff0b},  // KP_Begin, Clear
      {VK_RETURN,    0xff0d, 0xff8d},  // Return, KP_Enter
      {VK_SHIFT,     0xffe1, 0xffe1},  // Shift_L (see keysym())
      {VK_CONTROL,   0xffe3, 0xffe4},  // Control_L, Control_R
      {VK_MENU,      0xffe9, 0xffea},  // Alt_L, Alt_R
      {VK_PAUSE,     0xff13, 0xff13},  // Pause
      {VK_CAPITAL,   0xffe5, 0xffe5},  // Caps_Lock
      {VK_ESCAPE,    0xff1b, 0xff1b},  // Escape
      {VK_SPACE,     0x0020, 0x0020},  // space
      {VK_PRIOR,     0xff9a, 0xff55},  // KP_Prior, Prior
      {VK_NEXT,      0xff9b, 0xff56},  // KP_Next, Next
      {VK_END,       0xff9c, 0xff57},  // KP_End, End
      {VK_HOME,      0xff95, 0xff50},  // KP_Home, Home
      {VK_LEFT,      0xff96, 0xff51},  // KP_Left, Left
      {VK_UP,        0xff97, 0xff52},  // KP_Up, Up
      {VK_RIGHT,     0xff98, 0xff53},  // KP_Right, Right
      {VK_DOWN,      0xff99, 0xff54},  // KP_Down, Down
      {VK_SELECT,    0xff60, 0xff60},  // Select
      {VK_PRINT,     0xff61, 0xff61},  // Print
      {VK_EXECUTE,   0xff62, 0xff62},  // Execute
      {VK_SNAPSHOT,  0xff61, 0xff61},  // Print
      {VK_INSERT,    0xff9e, 0xff63},  // KP_Insert, Insert
      {VK_DELETE,    0xff9f, 0xffff},  // KP_Delete, Delete
      {VK_HELP,      0xff6a, 0xff6a},  // Help
      {VK_LWIN,      0xffeb, 0xffeb},  // Super_L
      {VK_RWIN,      0xffec, 0xffec},  // Super_R
      {VK_APPS,      0xff67, 0xff67},  // Menu
      {VK_MULTIPLY,  0xffaa, 0xffaa},  // KP_Multiply
      {VK_ADD,       0xffab, 0xffab},  // KP_Add
      {VK_SEPARATOR, 0xffac, 0xffac},  // KP_Separator
      {VK_SUBTRACT,  0xffad, 0xffad},  // KP_Subtract
      {VK_DECIMAL,   0xffae, 0xffae},  // KP_Decimal
      {VK_DIVIDE,    0xffaf, 0xffaf},  // KP_Divide
      {VK_NUMLOCK,   0xff7f, 0xff7f},  // Num_Lock
      {VK_SCROLL,    0xff14, 0xff14},  // Scroll_Lock
      {VK_LSHIFT,    0xffe1, 0xffe1},  // Shift_L
      {VK_RSHIFT,    0xffe2, 0xffe2},  // Shift_R
      {VK_LCONTROL,  0xffe3, 0xffe3},  // Control_L
      {VK_RCONTROL,  0xffe4, 0xffe4},  // Control_R
      {VK_LMENU,     0xffe9, 0xffe9},  // Alt_L
      {VK_RMENU,     0xffea, 0xffea}}; // Alt_R

    // The table by virtual key, zero for a key that produces a character.
    // Built at compile time from the rows above, which leaves a lookup of
    // one load.
    //
    constexpr auto keysyms = [] ()
    {
      array<array<uint16_t, 2>, 256> r {};

      for (const keysym_row& k: keysym_rows)
        r[k.key] = {k.plain, k.extended};

      // F1 to F24 and the keypad's digits, which are consecutive in both.
      //
      for (uint16_t i (0); i != 24; ++i)
        r[VK_F1 + i] = {static_cast<uint16_t> (0xffbe + i),
                        static_cast<uint16_t> (0xffbe + i)};

      for (uint16_t i (0); i != 10; ++i)
        r[VK_NUMPAD0 + i] = {static_cast<uint16_t> (0xffb0 + i),
                             static_cast<uint16_t> (0xffb0 + i)};

      return r;
    } ();

    // Return the keysym of a key message's key (its wParam and lParam).
    //
    uint32_t
    keysym (WPARAM key, LPARAM l) noexcept
    {
      const UINT vk (static_cast<UINT> (key) & 0xff);
      const UINT scan ((static_cast<UINT> (l) >> 16) & 0xff);
      const bool extended (
        (static_cast<UINT> (l) & (KF_EXTENDED << 16)) != 0);

      // Two that XKB tells apart and the table can't: the right Shift,
      // which is neither extended nor its own virtual key in a message (only
      // its scan code says), and Tab with Shift held, which is ISO_Left_Tab.
      //
      if (vk == VK_SHIFT &&
          MapVirtualKeyW (scan, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT)
        return 0xffe2;

      if (vk == VK_TAB && GetKeyState (VK_SHIFT) < 0)
        return 0xfe20;

      if (uint16_t s = keysyms[vk][extended ? 1 : 0])
        return s;

      // Otherwise it is the character the key produces under the current
      // layout, with Shift, Caps Lock, and AltGr applied but not Control,
      // which is how XKB gets 'q' for Control+Q (and 'Q' with Shift as
      // well). AltGr is Control with Alt, so Control is only taken out when
      // Alt is not held.
      //
      BYTE k[256];
      if (!GetKeyboardState (k))
        return 0;

      if ((k[VK_MENU] & 0x80) == 0)
        k[VK_CONTROL] = k[VK_LCONTROL] = k[VK_RCONTROL] = 0;

      // Note that asking for the character is not normally without effect:
      // it consumes a pending dead key, which would then never compose
      // with the next. Bit 2 of the flags (Windows 10 version 1607 and
      // later) is what keeps the keyboard's state as it was.
      //
      // @@ A dead key itself gives its spacing character here (U+00B4 for
      //    the acute), where XKB gives a dead_* keysym (dead_acute).
      //
      wchar_t b[4];
      int n (ToUnicodeEx (vk, scan, k, b, 4, 1u << 2, GetKeyboardLayout (0)));

      uint32_t c;

      if (n == 1 || n == -1)
        c = b[0];
      else if (n == 2 && IS_HIGH_SURROGATE (b[0]) && IS_LOW_SURROGATE (b[1]))
        c = 0x10000 + ((static_cast<uint32_t> (b[0]) - 0xd800) << 10) +
            (static_cast<uint32_t> (b[1]) - 0xdc00);
      else
        return 0;

      // A Latin-1 code point is its keysym as is, and the rest of Unicode
      // goes into the keysym range from 0x01000000.
      //
      if (c < 0x20 || c == 0x7f || (c >= 0xd800 && c < 0xe000))
        return 0;

      return c < 0x100 ? c : 0x01000000u | c;
    }

    // Cursors.
    //
    // The system cursor for each window_cursor, by its value less one. A
    // shape the system has no cursor for (the zooms, say) shows the arrow,
    // as an unsupported shape does on Wayland.
    //
    // These are the IDC_* resources' numbers since the macros are pointers,
    // which a constant table cannot hold.
    //
    constexpr uint16_t cursors[] {
      32512, // default        IDC_ARROW
      32512, // context_menu   IDC_ARROW
      32651, // help           IDC_HELP
      32649, // pointer        IDC_HAND
      32650, // progress       IDC_APPSTARTING
      32514, // wait           IDC_WAIT
      32515, // cell           IDC_CROSS
      32515, // crosshair      IDC_CROSS
      32513, // text           IDC_IBEAM
      32513, // vertical_text  IDC_IBEAM
      32512, // alias          IDC_ARROW
      32512, // copy           IDC_ARROW
      32646, // move           IDC_SIZEALL
      32648, // no_drop        IDC_NO
      32648, // not_allowed    IDC_NO
      32649, // grab           IDC_HAND
      32646, // grabbing       IDC_SIZEALL
      32644, // e_resize       IDC_SIZEWE
      32645, // n_resize       IDC_SIZENS
      32643, // ne_resize      IDC_SIZENESW
      32642, // nw_resize      IDC_SIZENWSE
      32645, // s_resize       IDC_SIZENS
      32642, // se_resize      IDC_SIZENWSE
      32643, // sw_resize      IDC_SIZENESW
      32644, // w_resize       IDC_SIZEWE
      32644, // ew_resize      IDC_SIZEWE
      32645, // ns_resize      IDC_SIZENS
      32643, // nesw_resize    IDC_SIZENESW
      32642, // nwse_resize    IDC_SIZENWSE
      32644, // col_resize     IDC_SIZEWE
      32645, // row_resize     IDC_SIZENS
      32646, // all_scroll     IDC_SIZEALL
      32512, // zoom_in        IDC_ARROW
      32512, // zoom_out       IDC_ARROW
      32512, // dnd_ask        IDC_ARROW
      32646  // all_resize     IDC_SIZEALL
    };

    static_assert (sizeof (cursors) / sizeof (cursors[0]) ==
                   window_cursor_all_resize);

    // The hit test code the system's resize loop is started with for each
    // window_edge, by its value. The holes are combinations that are not an
    // edge (top and bottom, say).
    //
    constexpr uint8_t edge_hits[] {
      HTNOWHERE,
      HTTOP,              // top
      HTBOTTOM,           // bottom
      HTNOWHERE,
      HTLEFT,             // left
      HTTOPLEFT,          // top_left
      HTBOTTOMLEFT,       // bottom_left
      HTNOWHERE,
      HTRIGHT,            // right
      HTTOPRIGHT,         // top_right
      HTBOTTOMRIGHT};     // bottom_right

    // The height of the resizing border at the window's top, which is the
    // system's resizing border at the window's DPI.
    //
    // The border is there on the other three sides as the system's frame,
    // outside the client area. At the top it is inside, since the client
    // area takes the caption's place (see WM_NCCALCSIZE below).
    //
    int
    frame_height (HWND h) noexcept
    {
      UINT d (GetDpiForWindow (h));

      return GetSystemMetricsForDpi (SM_CYFRAME, d) +
             GetSystemMetricsForDpi (SM_CXPADDEDBORDER, d);
    }

    // Presentation.
    //

    bool
    bitmap_make (window* w, uint32_t width, uint32_t height) noexcept
    {
      // Top-down (hence the negative height), so that the rows are in the
      // order the rasterizer writes them.
      //
      BITMAPINFO bi {};
      bi.bmiHeader.biSize        = sizeof (BITMAPINFOHEADER);
      bi.bmiHeader.biWidth       = static_cast<LONG> (width);
      bi.bmiHeader.biHeight      = -static_cast<LONG> (height);
      bi.bmiHeader.biPlanes      = 1;
      bi.bmiHeader.biBitCount    = 32;
      bi.bmiHeader.biCompression = BI_RGB;

      void* p;
      HBITMAP b (
        CreateDIBSection (nullptr, &bi, DIB_RGB_COLORS, &p, nullptr, 0));

      if (b == nullptr)
        return false;

      HDC dc (CreateCompatibleDC (nullptr));

      if (dc == nullptr)
      {
        DeleteObject (b);
        return false;
      }

      w->memory        = dc;
      w->bitmap        = b;
      w->bitmap_old    = SelectObject (dc, b);
      w->pixels        = static_cast<uint32_t*> (p);
      w->bitmap_width  = width;
      w->bitmap_height = height;

      return true;
    }

    void
    bitmap_drop (window* w) noexcept
    {
      // A bitmap can't be deleted while it is selected into a DC, so put
      // back what the DC was made with first.
      //
      if (w->memory != nullptr)
      {
        SelectObject (w->memory, w->bitmap_old);
        DeleteDC (w->memory);
      }

      if (w->bitmap != nullptr)
        DeleteObject (w->bitmap);

      w->memory        = nullptr;
      w->bitmap        = nullptr;
      w->bitmap_old    = nullptr;
      w->pixels        = nullptr;
      w->bitmap_width  = 0;
      w->bitmap_height = 0;
    }

    // Repaint what the system says needs it from the last frame.
    //
    void
    paint (window* w) noexcept
    {
      PAINTSTRUCT ps;
      HDC dc (BeginPaint (w->handle, &ps));

      if (w->memory != nullptr)
      {
        const int bw (static_cast<int> (w->bitmap_width));
        const int bh (static_cast<int> (w->bitmap_height));

        BitBlt (dc, 0, 0, bw, bh, w->memory, 0, 0, SRCCOPY);

        // While the window is being resized by its border the system runs
        // a modal loop (see below), so no frame at the new size is
        // drawn until the button is released, and the window can be larger
        // than the last frame. Rather than leave what the frame doesn't
        // cover to whatever the surface held, fill it with the frame's
        // bottom right pixel, which is normally the chrome around the
        // content and so is what that part of the window will be closest
        // to.
        //
        // @@ Drawing at the new size during the loop would need the frame
        //    loop to run from inside the window procedure.
        //
        RECT r;
        GetClientRect (w->handle, &r);

        if (r.right > bw || r.bottom > bh)
        {
          uint32_t c (w->pixels[w->bitmap_width * w->bitmap_height - 1]);

          HBRUSH b (CreateSolidBrush (
                      RGB ((c >> 16) & 0xff, (c >> 8) & 0xff, c & 0xff)));

          RECT right {bw, 0, r.right, r.bottom};
          RECT below {0, bh, bw, r.bottom};

          FillRect (dc, &right, b);
          FillRect (dc, &below, b);
          DeleteObject (b);
        }
      }

      EndPaint (w->handle, &ps);
    }

    // Note a new client size, which is what is drawn.
    //
    void
    resize (window* w, uint32_t width, uint32_t height) noexcept
    {
      // A window can be made small enough to have no client area at all,
      // which nothing can be drawn at.
      //
      if (width == 0)
        width = 1;

      if (height == 0)
        height = 1;

      if (width == w->width && height == w->height)
        return;

      w->width   = width;
      w->height  = height;
      w->resized = 1;
    }

    // Pointer.
    //

    void
    button (window* w, uint32_t b, bool press, LPARAM l) noexcept
    {
      w->pointer_x = static_cast<float> (GET_X_LPARAM (l));
      w->pointer_y = static_cast<float> (GET_Y_LPARAM (l));

      // Hold on to the pointer while a button is held, so that a drag that
      // leaves the window still reports its motion and its release, as it
      // does under a compositor.
      //
      if (press)
      {
        if (w->buttons == 0)
          SetCapture (w->handle);

        w->buttons |= 1u << b;
      }
      else
      {
        w->buttons &= ~(1u << b);

        if (w->buttons == 0)
          ReleaseCapture ();
      }

      record (w, press ? event_button_press : event_button_release, b);
    }

    // Start one of the system's loops for moving or resizing the window,
    // the latter by an edge's hit test code (see edge_hits).
    //
    // A press on a caption or a border would start the same loop, so the
    // window moves with the system's snapping and the rest of its placement
    // policy, as a move a compositor runs does. The loop runs inside the call
    // until the button is released.
    //
    void
    drag (window* w, WPARAM hit) noexcept
    {
      // As a compositor wants the serial of a press, the loop wants the
      // left button held, and it ends right away without.
      //
      if ((w->buttons & (1u << button_left)) == 0)
        return;

      // The loop takes the pointer (and with it the release), so let go
      // of it first.
      //
      w->buttons = 0;
      ReleaseCapture ();

      POINT p;
      GetCursorPos (&p);

      SendMessageW (w->handle, WM_NCLBUTTONDOWN, hit, MAKELPARAM (p.x, p.y));

      // The release went to the loop. Report the pointer as having left
      // the window, which is what a compositor's move does (and what keeps
      // interaction from taking a release that never happened for one that
      // did), and the next motion as it entering again.
      //
      // Note that this is outside a pump, so there is no queue to report
      // to, and the leave is owed to the next one.
      //
      w->pointer_inside = 0;
      w->leave_owed     = 1;
    }

    // The window procedure.
    //
    LRESULT CALLBACK
    procedure (HWND h, UINT m, WPARAM wp, LPARAM lp) noexcept
    {
      window* w (
        reinterpret_cast<window*> (GetWindowLongPtrW (h, GWLP_USERDATA)));

      // The first message to know about the window is one the creation
      // sends, before CreateWindowExW() returns. Note that there are a few
      // before it, which the system handles.
      //
      if (m == WM_NCCREATE)
      {
        w = static_cast<window*> (
          reinterpret_cast<CREATESTRUCTW*> (lp)->lpCreateParams);

        w->handle = h;
        SetWindowLongPtrW (h, GWLP_USERDATA, reinterpret_cast<LONG_PTR> (w));
      }

      if (w == nullptr)
        return DefWindowProcW (h, m, wp, lp);

      switch (m)
      {
        // Frame.
        //
        case WM_NCCALCSIZE:
        {
          // Keep the system's frame on the left, right, and bottom, which
          // is invisible but for its edge and shadow and is where the
          // window is resized from, and take back the caption at the top,
          // which the application draws.
          //
          // Note that a maximized window's frame is outside the monitor, on
          // all four sides. So when maximized, leave the top's thickness to
          // it as well, which keeps the top row on the screen.
          //
          if (wp == FALSE)
            break;

          NCCALCSIZE_PARAMS* p (reinterpret_cast<NCCALCSIZE_PARAMS*> (lp));
          const LONG top (p->rgrc[0].top);

          DefWindowProcW (h, m, wp, lp);

          p->rgrc[0].top = top + (IsZoomed (h) ? frame_height (h) : 0);
          return 0;
        }
        case WM_NCHITTEST:
        {
          // The frame's three sides are the system's to hit test. The top's
          // border is ours, inside the client area, except when maximized,
          // when there is nothing to resize.
          //
          LRESULT r (DefWindowProcW (h, m, wp, lp));

          if (r != HTCLIENT || IsZoomed (h))
            return r;

          POINT p {GET_X_LPARAM (lp), GET_Y_LPARAM (lp)};
          ScreenToClient (h, &p);

          return p.y < frame_height (h) ? HTTOP : HTCLIENT;
        }
        case WM_SIZE:
        {
          // A minimized window reports no client area. Keep the size it had,
          // which is what it will be restored to, rather than draw at none.
          //
          if (wp == SIZE_MINIMIZED)
            return 0;

          w->maximized = wp == SIZE_MAXIMIZED ? 1 : 0;
          resize (w, LOWORD (lp), HIWORD (lp));
          return 0;
        }
        case WM_DPICHANGED:
        {
          // The window has moved to a monitor of another DPI (or the
          // monitor's has changed). Take the size the system suggests,
          // which is the window scaled to the new DPI, and whose WM_SIZE is
          // what tells the frame loop.
          //
          const RECT* r (reinterpret_cast<const RECT*> (lp));

          w->dpi = HIWORD (wp);

          SetWindowPos (h,
                        nullptr,
                        r->left,
                        r->top,
                        r->right - r->left,
                        r->bottom - r->top,
                        SWP_NOZORDER | SWP_NOACTIVATE);
          return 0;
        }
        case WM_ACTIVATE:
        {
          w->activated = LOWORD (wp) != WA_INACTIVE ? 1 : 0;
          break;
        }
        case WM_CLOSE:
        {
          // As with the compositor's close, a request: the owner unwinds
          // the window (see window_request_close()).
          //
          w->closed = 1;
          return 0;
        }
        case WM_SYSCOMMAND:
        {
          // Alt on its own, or F10, would enter the menu mode of a window
          // with no menu to show, which then takes the next key for itself.
          // Note that Alt with Space (the window menu) is a character, and
          // still gets there.
          //
          if ((wp & 0xfff0) == SC_KEYMENU && lp == 0)
            return 0;

          break;
        }

        // Presentation.
        //
        case WM_ERASEBKGND:
        {
          // Every pixel is ours to paint. Erasing first would only show as
          // a flash of the class's background.
          //
          return 1;
        }
        case WM_PAINT:
        {
          paint (w);
          return 0;
        }

        // Pointer.
        //
        case WM_SETCURSOR:
        {
          // The client area's cursor is ours, and the frame's (the resize
          // arrows) the system's.
          //
          if (LOWORD (lp) != HTCLIENT)
            break;

          SetCursor (w->cursor);
          return TRUE;
        }
        case WM_MOUSEMOVE:
        {
          w->pointer_x = static_cast<float> (GET_X_LPARAM (lp));
          w->pointer_y = static_cast<float> (GET_Y_LPARAM (lp));

          // Windows has no enter, only a leave that has to be asked for
          // again each time, so the first motion is the enter.
          //
          if (w->pointer_inside == 0)
          {
            TRACKMOUSEEVENT t {
              static_cast<DWORD> (sizeof (t)), TME_LEAVE, h, 0};
            TrackMouseEvent (&t);

            w->pointer_inside = 1;
          }

          record (w, event_pointer_move, 0);
          return 0;
        }
        case WM_MOUSELEAVE:
        {
          w->pointer_inside = 0;
          record (w, event_pointer_leave, 0);
          return 0;
        }
        case WM_CAPTURECHANGED:
        {
          // Something else has taken the pointer (another window's loop,
          // say), and with it the releases of the buttons held.
          //
          if (reinterpret_cast<HWND> (lp) != h)
            w->buttons = 0;

          break;
        }
        case WM_LBUTTONDOWN: button (w, button_left,   true,  lp); return 0;
        case WM_LBUTTONUP:   button (w, button_left,   false, lp); return 0;
        case WM_MBUTTONDOWN: button (w, button_middle, true,  lp); return 0;
        case WM_MBUTTONUP:   button (w, button_middle, false, lp); return 0;
        case WM_RBUTTONDOWN: button (w, button_right,  true,  lp); return 0;
        case WM_RBUTTONUP:   button (w, button_right,  false, lp); return 0;

        // Every other button is the right one, as it is on Wayland. Note
        // that these, unlike the rest, are handled by returning true.
        //
        case WM_XBUTTONDOWN: button (w, button_right, true,  lp); return 1;
        case WM_XBUTTONUP:   button (w, button_right, false, lp); return 1;

        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        {
          // A wheel's step is a delta of 120 and is reported as ten logical
          // units, as Wayland's usual compositors do, at the window's scale.
          // A delta that is not a whole step is from a device that scrolls
          // by distance (a precision touchpad, a free-spinning wheel).
          //
          // Note that the sign is Windows's for the vertical wheel (away
          // from the user is positive) and the content's for the
          // horizontal one, and the content's is ours.
          //
          const int d (GET_WHEEL_DELTA_WPARAM (wp));
          const float v (static_cast<float> (d) * (10.0f / 120.0f) *
                         (static_cast<float> (w->dpi) / 96.0f));

          const uint32_t source (d % WHEEL_DELTA == 0
                                 ? scroll_wheel
                                 : scroll_continuous);

          if (m == WM_MOUSEWHEEL)
            record (w, event_scroll, source, 0.0f, -v);
          else
            record (w, event_scroll, source, v, 0.0f);

          return 0;
        }

        // Keyboard.
        //
        // Note that Windows repeats a held key itself, as another key
        // message (and its character) each time, which is how a repeat is
        // reported anyway.
        //
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP:
        {
          record (w,
                  m == WM_KEYDOWN || m == WM_SYSKEYDOWN
                  ? event_key_press
                  : event_key_release,
                  keysym (wp, lp));

          // The system keys (those with Alt held, and F10) still go to the
          // system, which is what makes Alt+F4 close the window.
          //
          if (m == WM_SYSKEYDOWN || m == WM_SYSKEYUP)
            break;

          return 0;
        }
        case WM_CHAR:
        case WM_SYSCHAR:
        {
          // The character comes in UTF-16, so one outside the basic plane
          // is two messages.
          //
          uint32_t c (static_cast<uint32_t> (wp));

          if (c >= 0xd800 && c < 0xdc00)
          {
            w->surrogate = c;
            return 0;
          }

          if (c >= 0xdc00 && c < 0xe000)
          {
            if (w->surrogate == 0)
              return 0;

            c = 0x10000 + ((w->surrogate - 0xd800) << 10) + (c - 0xdc00);
          }

          w->surrogate = 0;

          // As on Wayland, the control range stays key events. Note that a
          // character with Alt held is text there too.
          //
          if (c >= 0x20 && c != 0x7f)
            record (w, event_text, c);

          // Alt with Space is the window menu.
          //
          if (m == WM_SYSCHAR && c == ' ')
            break;

          return 0;
        }

        case WM_NCDESTROY:
        {
          // The window object is freed right after the window is destroyed,
          // so make sure nothing finds it afterwards.
          //
          SetWindowLongPtrW (h, GWLP_USERDATA, 0);
          break;
        }
      }

      return DefWindowProcW (h, m, wp, lp);
    }

    // Return the UTF-16 of a UTF-8 string, allocated with malloc(), or null
    // if it is not valid UTF-8 or there is no memory.
    //
    wchar_t*
    widen (const char* s) noexcept
    {
      int n (MultiByteToWideChar (CP_UTF8,
                                  MB_ERR_INVALID_CHARS,
                                  s,
                                  -1,
                                  nullptr,
                                  0));
      if (n <= 0)
        return nullptr;

      wchar_t* r (
        static_cast<wchar_t*> (malloc (static_cast<size_t> (n) *
                                       sizeof (wchar_t))));

      if (r != nullptr &&
          MultiByteToWideChar (CP_UTF8,
                               MB_ERR_INVALID_CHARS,
                               s,
                               -1,
                               r,
                               n) != n)
      {
        free (r);
        r = nullptr;
      }

      return r;
    }

    // Print what failed, with the system's description of the last error.
    //
    void
    print_error (const char* what) noexcept
    {
      DWORD e (GetLastError ());

      char m[256];
      DWORD n (FormatMessageA (FORMAT_MESSAGE_FROM_SYSTEM |
                               FORMAT_MESSAGE_IGNORE_INSERTS |
                               FORMAT_MESSAGE_MAX_WIDTH_MASK,
                               nullptr,
                               e,
                               MAKELANGID (LANG_NEUTRAL, SUBLANG_DEFAULT),
                               m,
                               sizeof (m),
                               nullptr));

      // The description is a sentence, which a diagnostic is not.
      //
      while (n != 0 &&
             (m[n - 1] == ' ' || m[n - 1] == '.' ||
              m[n - 1] == '\r' || m[n - 1] == '\n'))
        --n;

      if (n == 0)
        fprintf (stderr,
                 "canvas: unable to %s: error %lu\n",
                 what,
                 static_cast<unsigned long> (e));
      else
        fprintf (stderr,
                 "canvas: unable to %s: %.*s\n",
                 what,
                 static_cast<int> (n),
                 m);
    }
  }

  window*
  window_open (const window_config& c) noexcept
  {
    // As with Wayland, everything starts as zero so that window_close()
    // can clean up however far we got.
    //
    window* w (static_cast<window*> (calloc (1, sizeof (window))));

    if (w == nullptr)
      return nullptr;

    w->instance = GetModuleHandleW (nullptr);
    w->dpi      = USER_DEFAULT_SCREEN_DPI;
    w->cursor   = LoadCursorW (nullptr, MAKEINTRESOURCEW (cursors[0]));

    // The class is named after the application, which is as close as a
    // window comes to Wayland's application identifier. Another window of
    // the same application may have registered it already, which is fine.
    //
    // The window's own DC (CS_OWNDC) is what saves presenting a frame
    // having to get one and give it back each time.
    //
    wchar_t* name (widen (c.app_id));
    wchar_t* title (widen (c.title));

    if (name == nullptr || title == nullptr)
    {
      fprintf (stderr, "canvas: invalid window title or application id\n");

      free (name);
      free (title);
      free (w);
      return nullptr;
    }

    WNDCLASSEXW wc {};
    wc.cbSize        = sizeof (wc);
    wc.style         = CS_OWNDC;
    wc.lpfnWndProc   = &procedure;
    wc.hInstance     = w->instance;
    wc.lpszClassName = name;

    w->atom = RegisterClassExW (&wc);

    if (w->atom == 0 && GetLastError () != ERROR_CLASS_ALREADY_EXISTS)
    {
      print_error ("register window class");

      free (name);
      free (title);
      free (w);
      return nullptr;
    }

    // Make the window per-monitor DPI aware, which is what has the system
    // leave the scaling to us (and tell us of a change, see
    // WM_DPICHANGED) rather than stretch what we draw. A window keeps the
    // awareness of the thread that created it, so this is done for the
    // creation only rather than for the whole process, which is not ours to
    // decide.
    //
    DPI_AWARENESS_CONTEXT pc (
      SetThreadDpiAwarenessContext (
        DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));

    // Created hidden at the size asked for, which is only right on a
    // monitor of 96 DPI. Which monitor the window is on, and so its DPI, is
    // only known once it exists.
    //
    HWND h (CreateWindowExW (0,
                             name,
                             title,
                             WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT,
                             CW_USEDEFAULT,
                             static_cast<int> (c.width),
                             static_cast<int> (c.height),
                             nullptr,
                             nullptr,
                             w->instance,
                             w));

    if (pc != nullptr)
      SetThreadDpiAwarenessContext (pc);

    free (name);
    free (title);

    if (h == nullptr)
    {
      print_error ("create window");

      window_close (w);
      return nullptr;
    }

    w->dc  = GetDC (h);
    w->dpi = GetDpiForWindow (h);

    w->timer = CreateWaitableTimerExW (nullptr,
                                       nullptr,
                                       CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_ALL_ACCESS);

    // Now size it for its monitor, in physical pixels as Wayland's size
    // is, rounded up as there. The window is the client area with the
    // frame around it, except at the top (see WM_NCCALCSIZE), and changing
    // the frame is what SWP_FRAMECHANGED has the system recalculate.
    //
    {
      RECT r {0,
              0,
              static_cast<LONG> ((c.width * w->dpi + 95) / 96),
              static_cast<LONG> ((c.height * w->dpi + 95) / 96)};

      AdjustWindowRectExForDpi (&r, WS_OVERLAPPEDWINDOW, FALSE, 0, w->dpi);

      SetWindowPos (h,
                    nullptr,
                    0,
                    0,
                    r.right - r.left,
                    r.bottom,
                    SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE |
                    SWP_FRAMECHANGED);
    }

    // Note that it isn't shown until it has a frame to show (see
    // window_show()), as a Wayland surface isn't: shown now, it would be
    // black for as long as the first frame takes (opening the renderer,
    // say).
    //
    if (!bitmap_make (w, w->width, w->height))
    {
      print_error ("make bitmap");

      window_close (w);
      return nullptr;
    }

    // The bitmap is already at the size, so there is nothing for the
    // owner to resize to.
    //
    w->resized = 0;

    return w;
  }

  void
  window_close (window* w) noexcept
  {
    // Note that this is also used to unwind a partially-opened window.
    //
    if (w == nullptr)
      return;

    bitmap_drop (w);

    if (w->timer != nullptr)
      CloseHandle (w->timer);

    if (w->handle != nullptr)
      DestroyWindow (w->handle);

    // Only if we registered the class. Note that this fails, harmlessly,
    // while another window of the class is still around.
    //
    // The class can be named by its atom in the low word of the name,
    // which is what MAKEINTATOM() does, but only in the narrow character
    // type that is not what the wide function takes.
    //
    if (w->atom != 0)
      UnregisterClassW (
        reinterpret_cast<LPCWSTR> (static_cast<ULONG_PTR> (w->atom)),
        w->instance);

    free (w);
  }

  namespace
  {
    // Pump with a timeout in milliseconds: wait for at most that long
    // (forever if negative), or not at all if zero.
    //
    bool
    pump (window* w, event_queue* q, int timeout) noexcept
    {
      // The window procedure only finds the window from the handle, so
      // make the caller's queue reachable through it while we dispatch.
      //
      w->queue = q;

      // The leave a move or resize loop left us owing (see drag()).
      //
      if (w->leave_owed != 0)
      {
        w->leave_owed = 0;

        push (w,
              event {
                stamp (GetTickCount ()),
                w->pointer_x,
                w->pointer_y,
                0.0f,
                0.0f,
                0,
                event_pointer_leave,
                modifiers ()});
      }

      // Wait for a message, or the timeout, whichever comes first. Note
      // that without MWMO_INPUTAVAILABLE a message already in the queue
      // that an earlier peek has seen would not end the wait.
      //
      // A timeout is the high-resolution timer's, where there is one (see
      // window::timer). Its due time is relative, in 100 nanoseconds.
      //
      if (timeout > 0 && w->timer != nullptr)
      {
        LARGE_INTEGER t;
        t.QuadPart = -static_cast<LONGLONG> (timeout) * 10000;

        // Note that setting it makes it unsignaled again, whatever a wait
        // that a message ended left it as.
        //
        if (SetWaitableTimerEx (w->timer, &t, 0,
                                nullptr, nullptr, nullptr, 0))
          MsgWaitForMultipleObjectsEx (1,
                                       &w->timer,
                                       INFINITE,
                                       QS_ALLINPUT,
                                       MWMO_INPUTAVAILABLE);
        else
          MsgWaitForMultipleObjectsEx (0,
                                       nullptr,
                                       static_cast<DWORD> (timeout),
                                       QS_ALLINPUT,
                                       MWMO_INPUTAVAILABLE);
      }
      else if (timeout != 0)
        MsgWaitForMultipleObjectsEx (0,
                                     nullptr,
                                     timeout < 0
                                     ? INFINITE
                                     : static_cast<DWORD> (timeout),
                                     QS_ALLINPUT,
                                     MWMO_INPUTAVAILABLE);

      // Then dispatch whatever there is, for every window of this thread
      // (a dialog's, say), as a message loop does. TranslateMessage() is
      // what turns a key message into the character it produces.
      //
      MSG m;
      while (PeekMessageW (&m, nullptr, 0, 0, PM_REMOVE))
      {
        if (m.message == WM_QUIT)
        {
          w->closed = 1;
          break;
        }

        TranslateMessage (&m);
        DispatchMessageW (&m);
      }

      w->queue = nullptr;

      return w->closed == 0;
    }
  }

  bool
  window_pump (window* w, event_queue* q, bool wait) noexcept
  {
    return pump (w, q, wait ? -1 : 0);
  }

  bool
  window_wait (window* w, event_queue* q, int timeout) noexcept
  {
    return pump (w, q, timeout);
  }

  void
  window_frame_request (window*) noexcept
  {
    // A blit to the window is done when it returns and the system has no
    // frame callback, so there is nothing here to pace against.
    //
  }

  void
  window_move (window* w) noexcept
  {
    drag (w, HTCAPTION);
  }

  void
  window_resize (window* w, uint32_t edge) noexcept
  {
    LIBCANVAS_PRE (edge < sizeof (edge_hits) &&
                    edge_hits[edge] != HTNOWHERE);

    drag (w, edge_hits[edge]);
  }

  void
  window_set_maximized (window* w, bool on) noexcept
  {
    // The state itself is what WM_SIZE says, as it is what the configure
    // says on Wayland, which here is before this returns.
    //
    ShowWindow (w->handle, on ? SW_MAXIMIZE : SW_RESTORE);
  }

  void
  window_minimize (window* w) noexcept
  {
    ShowWindow (w->handle, SW_MINIMIZE);
  }

  void
  window_request_close (window* w) noexcept
  {
    w->closed = 1;
  }

  bool
  window_maximized (const window* w) noexcept
  {
    return w->maximized != 0;
  }

  bool
  window_activated (const window* w) noexcept
  {
    return w->activated != 0;
  }

  void
  window_size (const window* w,
               uint32_t* width,
               uint32_t* height) noexcept
  {
    *width  = w->width;
    *height = w->height;
  }

  float
  window_scale (const window* w) noexcept
  {
    return static_cast<float> (w->dpi) / 96.0f;
  }

  bool
  window_take_resize (window* w) noexcept
  {
    if (w->resized == 0)
      return false;

    w->resized = 0;

    // As with the shm buffers, if making the replacement fails then
    // presentation simply has no bitmap (see window_present()).
    //
    bitmap_drop (w);
    bitmap_make (w, w->width, w->height);

    return true;
  }

  void
  window_set_cursor (window* w, window_cursor c) noexcept
  {
    LIBCANVAS_PRE (c >= window_cursor_default &&
                    c <= window_cursor_all_resize);

    // The system's cursors are shared, so loading one is only a lookup and
    // there is nothing to release.
    //
    w->cursor = LoadCursorW (nullptr, MAKEINTRESOURCEW (cursors[c - 1]));

    if (w->pointer_inside != 0)
      SetCursor (w->cursor);
  }

  void*
  window_native_display (const window* w) noexcept
  {
    return w->instance;
  }

  void*
  window_native_surface (const window* w) noexcept
  {
    return w->handle;
  }

  void
  window_show (window* w) noexcept
  {
    // Shown as the process was asked to show its first window (which may
    // be maximized, say), which also gives it the focus. A maximized one
    // is then resized, and redrawn at that size.
    //
    if (w->shown == 0)
    {
      w->shown = 1;
      ShowWindow (w->handle, SW_SHOWDEFAULT);
    }
  }

  void
  window_present (window* w, const surface* s) noexcept
  {
    LIBCANVAS_PRE (
      s->width == w->width &&
      s->height == w->height);

    if (w->pixels == nullptr)
      return;

    // GDI batches its calls, so the blit of the previous frame may not
    // have happened yet. Writing to the bitmap is only safe once it has.
    //
    GdiFlush ();

    copy_pixels (w->pixels,
                 s->pixels,
                 static_cast<size_t> (w->width) * w->height);

    BitBlt (w->dc,
            0,
            0,
            static_cast<int> (w->width),
            static_cast<int> (w->height),
            w->memory,
            0,
            0,
            SRCCOPY);

    // The whole window is now this frame, so a repaint the system still
    // has pending would only blit it again.
    //
    ValidateRect (w->handle, nullptr);
  }
#endif
}
