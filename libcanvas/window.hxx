#pragma once

#include <libcanvas/context.hxx>
#include <libcanvas/input.hxx>
#include <libcanvas/types.hxx>

#include <libcanvas/raster.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // A window.
  //
  // Keep the window system behind this interface: Wayland everywhere but
  // Windows, and Win32 there. In particular, no type of either is mentioned
  // here, which means including window.hxx does not pull a window system
  // into the core or into a renderer that has no reason to know about it.
  //
  // The boundary is small. Events come out through window_pump() and a raster
  // surface goes back through window_present(). Everything concerned with
  // translating between the window system's view of the window and ours stays
  // on the other side of this declaration.
  //
  // The documentation below speaks Wayland's terms, which is where the
  // interface comes from. Where Windows differs, it says so.
  //
  struct window;

  struct window_config
  {
    // These are only the values we start the negotiation with. The compositor
    // can give us another size during the initial configure, so the caller
    // should use window_size() once the window has been opened.
    //
    const char* title = "canvas";

    // The application identifier, which a desktop uses to group the
    // application's windows and to find its desktop entry (and therefore
    // its name and icon). By convention it is the base name of the desktop
    // entry file.
    //
    // On Windows, which groups windows by their executable, it names the
    // window class.
    //
    const char* app_id = "canvas";

    uint32_t width  = 1280;
    uint32_t height = 720;
  };

  // Open and configure the window far enough that it has a size we can draw
  // at.
  //
  // This includes the initial xdg-shell configure (on Windows, showing the
  // window at its monitor's DPI), so a successful return means window_size()
  // is usable and the software presentation buffers have been created.
  // Return null if the display cannot be reached or the compositor is
  // missing something this implementation requires. The useful diagnostic
  // is printed here since there is no window object to carry it back.
  //
  LIBCANVAS_SYMEXPORT window*
  window_open (const window_config&) noexcept;

  // Destroy whatever was created by window_open().
  //
  // This also accepts null, which is useful because window_open() uses the
  // same cleanup path after partial construction.
  //
  LIBCANVAS_SYMEXPORT void
  window_close (window*) noexcept;

  // Dispatch compositor events and append the input ones to the supplied
  // queue.
  //
  // With wait set, stay in Wayland until something arrives. This is the form
  // a frame loop can use once it has nothing left to animate, since an idle
  // window then does not need a polling loop.
  //
  // Without wait, only deal with work Wayland already has pending and return.
  // In either case return false if the window should no longer be kept
  // alive.
  //
  // A key held down repeats as the compositor says it should, each repeat
  // appended as its press was (a key press and its text again), and a wait
  // ends when the next one is due. On Windows the system repeats it, in the
  // same form.
  //
  // A key event's code is an X keysym on every platform (on Windows,
  // translated from the virtual key or the character the key produces).
  //
  LIBCANVAS_SYMEXPORT bool
  window_pump (window*, event_queue*, bool wait) noexcept;

  // As window_pump() with wait set, but wait at most timeout milliseconds
  // (forever if negative, not at all if zero).
  //
  // This is the form for a frame loop with nothing to animate but
  // something due at a known time (a tooltip after a delay, say): it then
  // sleeps until that time rather than drawing frames to get there, or
  // until something arrives first.
  //
  LIBCANVAS_SYMEXPORT bool
  window_wait (window*, event_queue*, int timeout) noexcept;

  // Return the size canvas should draw at.
  //
  // Note that this is the physical buffer size. With fractional scaling it is
  // larger than the logical size xdg-shell talks about. Keeping the physical
  // size at this boundary means layout, rasterization, and input all use the
  // same coordinate space.
  //
  LIBCANVAS_SYMEXPORT void
  window_size (const window*, uint32_t* width, uint32_t* height) noexcept;

  // Show the window, if it isn't yet. Call once its first frame is
  // presented (or failed to be), so that it isn't shown before it has
  // anything to show.
  //
  // On Wayland this does nothing: a surface is shown with its first
  // frame. A Win32 window is created hidden and shown by this, as the
  // process was asked to show its first window (maximized, say).
  //
  LIBCANVAS_SYMEXPORT void
  window_show (window*) noexcept;

  // Ask for a callback when another frame would be useful.
  //
  // We use this to pace animation without making presentation itself wait for
  // the compositor. There can only be one request outstanding; asking again
  // before it completes has no useful effect.
  //
  // Call this before window_present(). The request is part of the pending
  // surface state and the following commit is what associates it with the
  // frame being presented.
  //
  // On Windows this does nothing: presenting is done when window_present()
  // returns, and there is nothing to pace against.
  //
  LIBCANVAS_SYMEXPORT void
  window_frame_request (window*) noexcept;

  // Window controls used by client-side decorations.
  //
  // Interactive move and resize requests need the serial of the pointer
  // action that started them. The implementation remembers the most recent
  // button serial for this purpose, so these functions are expected to be
  // called while handling the corresponding press.
  //
  // Once a move starts the compositor owns the drag. That gives a
  // client-drawn title bar the normal desktop behavior, including snapping
  // and whatever other placement policy the compositor applies.
  //
  // On Windows the drag is the system's move (or resize) loop, which needs
  // the left button held and runs inside the call until it is released.
  // That release is not reported. Rather, as under a compositor, the pointer
  // is reported as having left the window (at the next pump) and its next
  // motion as it entering again.
  //
  LIBCANVAS_SYMEXPORT void
  window_move (window*) noexcept;

  // How an interactive resize names the edge being dragged.
  //
  // The numbering is xdg-shell's, which lets the Wayland backend pass the
  // value straight through to xdg_toplevel.resize. That is a convenience for
  // one backend rather than a promise about the interface: these are canvas's
  // own edge values and a backend whose window system numbers them
  // differently translates.
  //
  // The bits are worth noticing. The four sides are one bit each and a corner
  // is the two sides it lies between, so a backend can decompose an edge
  // without a table.
  //
  enum window_edge: uint32_t
  {
    window_edge_top = 1,
    window_edge_bottom = 2,
    window_edge_left = 4,
    window_edge_top_left = 5,
    window_edge_bottom_left = 6,
    window_edge_right = 8,
    window_edge_top_right = 9,
    window_edge_bottom_right = 10
  };

  LIBCANVAS_SYMEXPORT void
  window_resize (window*, uint32_t edge) noexcept;

  // The cursor shape shown while the pointer is over the window.
  //
  // As with window_edge, the numbering is that of the protocol the Wayland
  // backend speaks (cursor-shape-v1), so the value is passed straight
  // through. The names are the CSS cursor names they correspond to.
  //
  enum window_cursor: uint32_t
  {
    window_cursor_default = 1,
    window_cursor_context_menu,
    window_cursor_help,
    window_cursor_pointer,
    window_cursor_progress,
    window_cursor_wait,
    window_cursor_cell,
    window_cursor_crosshair,
    window_cursor_text,
    window_cursor_vertical_text,
    window_cursor_alias,
    window_cursor_copy,
    window_cursor_move,
    window_cursor_no_drop,
    window_cursor_not_allowed,
    window_cursor_grab,
    window_cursor_grabbing,
    window_cursor_e_resize,
    window_cursor_n_resize,
    window_cursor_ne_resize,
    window_cursor_nw_resize,
    window_cursor_s_resize,
    window_cursor_se_resize,
    window_cursor_sw_resize,
    window_cursor_w_resize,
    window_cursor_ew_resize,
    window_cursor_ns_resize,
    window_cursor_nesw_resize,
    window_cursor_nwse_resize,
    window_cursor_col_resize,
    window_cursor_row_resize,
    window_cursor_all_scroll,
    window_cursor_zoom_in,
    window_cursor_zoom_out,
    window_cursor_dnd_ask,    // Not shown by all compositors (see below).
    window_cursor_all_resize  // Not shown by all compositors (see below).
  };

  // Set the cursor shape shown while the pointer is over the window.
  //
  // The shape is applied right away if the pointer is over the window and,
  // in any case, every time the pointer enters it. The latter is what keeps
  // the cursor from staying in whatever shape it had outside the window,
  // for example, the resize arrow of the compositor's window border. The
  // initial shape is window_cursor_default.
  //
  // The cursor is drawn by the compositor, which has to support
  // cursor-shape-v1 for this to have an effect. A compositor that only
  // supports the first version of the protocol shows window_cursor_dnd_ask
  // and window_cursor_all_resize as window_cursor_default.
  //
  // On Windows a shape is shown as the system cursor closest to it, and as
  // the arrow if there is none (the zooms, say).
  //
  LIBCANVAS_SYMEXPORT void
  window_set_cursor (window*, window_cursor) noexcept;

  // These are requests. The corresponding state queried below changes when
  // the compositor confirms it in a configure event.
  //
  LIBCANVAS_SYMEXPORT void
  window_set_maximized (window*, bool) noexcept;

  LIBCANVAS_SYMEXPORT void
  window_minimize (window*) noexcept;

  // Make the next window_pump() report that the window is finished.
  //
  // No Wayland request is needed here. Closing the application is our
  // decision; the compositor's close event is translated to the same local
  // state.
  //
  LIBCANVAS_SYMEXPORT void
  window_request_close (window*) noexcept;

  // Return the state from the most recent toplevel configure.
  //
  // In particular, window_set_maximized() does not make window_maximized()
  // immediately true. The compositor still gets to decide what state the
  // toplevel actually enters.
  //
  LIBCANVAS_SYMEXPORT bool
  window_maximized (const window*) noexcept;

  LIBCANVAS_SYMEXPORT bool
  window_activated (const window*) noexcept;

  // Return the preferred number of physical pixels per logical surface unit.
  //
  // Code that sizes controls in logical units can use this when it wants the
  // corresponding physical extent. Pointer coordinates reported through the
  // event queue have already been converted with the same scale.
  //
  LIBCANVAS_SYMEXPORT float
  window_scale (const window*) noexcept;

  // Consume a change to the physical window size.
  //
  // Return true if the size has changed since the previous call, in which
  // case the shm presentation buffers have already been rebuilt for the new
  // size. We make this an edge-triggered query so the frame loop can do its
  // own size-dependent work at the same point.
  //
  LIBCANVAS_SYMEXPORT bool
  window_take_resize (window*) noexcept;

  // Hand the native objects to a renderer that has to create a Wayland-backed
  // graphics surface.
  //
  // Keep them untyped here so this header still does not expose Wayland. The
  // backend that asked for them already knows which native type to cast back
  // to: wl_display and wl_surface, or on Windows, the HINSTANCE and HWND a
  // Win32 surface is made from.
  //
  LIBCANVAS_SYMEXPORT void*
  window_native_display (const window*) noexcept;

  LIBCANVAS_SYMEXPORT void*
  window_native_surface (const window*) noexcept;

  // Present one software-rendered frame.
  //
  // The surface is expected to have exactly the dimensions returned by
  // window_size(). A mismatch means the caller missed a resize or rendered
  // with stale dimensions, so this is treated as a programming error.
  //
  LIBCANVAS_SYMEXPORT void
  window_present (window*, const surface*) noexcept;
}
