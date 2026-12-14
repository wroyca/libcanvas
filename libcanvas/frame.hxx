#pragma once

#include <libcanvas/algebra.hxx>
#include <libcanvas/geometry.hxx>
#include <libcanvas/key.hxx>
#include <libcanvas/style.hxx>
#include <libcanvas/text.hxx>
#include <libcanvas/types.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // The frame.
  //
  // A frame is the description of the interface at one instant. The
  // application walks whatever data it owns and appends elements in that
  // order. Once it is done, the rest of the core only sees the arrays below
  // and their counts.
  //
  // Note that there is no retained tree hiding behind this structure. The
  // tree exists in the order in which the elements were appended and in two
  // integers per element: its parent and the index just past its subtree.
  //
  // Storage itself survives the frame. frame_begin() rewinds the counts and
  // starts writing into the same reservations again. So after frame_create()
  // the steady-state path is stores into already reserved memory.
  //
  // Elements are emitted in preorder. This gives us the two traversals used
  // throughout layout. Walking forward sees a parent before anything below
  // it, which is what we need for values inherited from the parent. Walking
  // backwards sees every descendant before its parent, which is what we need
  // for values accumulated from children.
  //
  // It also means a subtree is the contiguous range
  //
  //   [i, subtree_end[i])
  //
  // and its proper descendants are
  //
  //   [i + 1, subtree_end[i]).
  //
  // Note that quite a few apparently tree-shaped operations reduce to this
  // property. Skipping a subtree means assigning subtree_end[i] to the loop
  // counter and testing ancestry means comparing two indices.
  //

  // Element flags.
  //
  enum : uint32_t
  {
    // This element introduces an application identity.
    //
    // A keyed element can be correlated with the element carrying the same
    // identity in another frame. An unkeyed element is only structural and
    // inherits its parent's key. Its children therefore continue composing
    // against the nearest keyed ancestor.
    //
    // Wrapping a group of elements in an otherwise invisible container should
    // not, by itself, change their identities.
    //
    element_keyed = 1u << 0,

    // This element carries text.
    //
    // text[i] and text_run[i] are only live when this bit is set. emit() does
    // not clear those arrays, so without the flag the slot can contain data
    // left there by an earlier frame.
    //
    // Most elements have no text, so the stores would be wasted on nearly
    // every append.
    //
    element_text = 1u << 1,

    // Arrange children along the vertical axis. With this bit clear they are
    // arranged horizontally.
    //
    element_column = 1u << 2,

    // Clip descendants to this element.
    //
    // Note that clipping does not change the descendant's layout rectangle.
    // It only changes the region through which the descendant can be seen and
    // hit. Drawing and interaction consequently consume the same clip.
    //
    element_clip = 1u << 3,

    // Take this element out of its parent's flow on the corresponding axis.
    //
    // A floating child gets its position from fixed_position[] and neither
    // contributes to the parent's content extent nor participates in space
    // distributed among the normal children.
    //
    element_float_x = 1u << 4,
    element_float_y = 1u << 5,

    // Allow the children to extend beyond this element on the corresponding
    // axis.
    //
    // In particular, sizing to the children does not force those children
    // back inside the resulting size. Fractions still resolve against this
    // element, which is useful for view-like elements whose content can be
    // larger than the viewport.
    //
    element_overflow_x = 1u << 6,
    element_overflow_y = 1u << 7,

    // Ignore the parent's view offset on this axis.
    //
    // This is the bit used for things such as a heading that stays put while
    // the contents of the same scrolling element move underneath it.
    //
    element_fixed_x = 1u << 8,
    element_fixed_y = 1u << 9,

    // This element supplies a view offset to its descendants.
    //
    // As with text above, view_off[] is only live when this bit is present.
    // emit() doesn't clear the old value.
    //
    element_scroll = 1u << 10,

    // Interaction accepted by this element.
    //
    // These bits are interesting because interaction is resolved against the
    // completed frame that was actually shown to the user, not against the
    // frame currently being built. So an element that first appears in the
    // new frame cannot receive input from the old one. There was nothing
    // there for the user to point at.
    //
    element_clickable  = 1u << 11,
    element_scrollable = 1u << 12,
    element_focusable  = 1u << 13,

    // Alignment of text within the element.
    //
    // We don't turn this into a text position while the element is being
    // described because its final rectangle is not known yet. By the time
    // draw data is compiled both the rectangle and the measured text extent
    // are available, so centering or end-aligning is just an offset
    // calculation there.
    //
    // With neither bit set on an axis, text starts at that axis' beginning.
    //
    element_text_center_x = 1u << 14,
    element_text_end_x    = 1u << 15,
    element_text_center_y = 1u << 16,
    element_text_end_y    = 1u << 17,

    // Set when the element has shapes (see shape_segment()), which is what
    // says that its shape_first and shape_last are meaningful. So an element
    // without them (which is nearly all of them) costs nothing more to
    // append.
    //
    element_shaped = 1u << 18
  };

  // Text alignment consumes two bits per axis while the other per-axis flags
  // consume one. Keep the x value here as the base used by the axis-generic
  // code.
  //
  constexpr uint32_t element_text_center_axis (element_text_center_x);
  constexpr uint32_t element_text_end_axis (element_text_end_x);

  // A fair amount of the layout code selects an axis-specific flag with a
  // shift. Pin the bit layout down here since an accidental reordering above
  // would otherwise compile cleanly and result in one axis quietly testing
  // the other axis' bit.
  //
  static_assert (element_float_y ==
                 (element_float_x << axis_y));

  static_assert (element_overflow_y ==
                 (element_overflow_x << axis_y));

  static_assert (element_fixed_y ==
                 (element_fixed_x << axis_y));

  static_assert (element_text_center_y ==
                 (element_text_center_x << (axis_y * 2)));

  static_assert (element_text_end_y ==
                 (element_text_end_x << (axis_y * 2)));

  // Write one axis of the size specification.
  //
  // Note that the specification is stored as is, so its lengths are in
  // physical pixels. The frame's own code (and layout, for the root) writes
  // it in that form. An application describing in logical units uses
  // set_size() (see layout.hxx), which takes them to physical pixels first.
  //
  // This is declared before frame because emit() below uses it to install the
  // default specification and we want that code to use the same path as the
  // callers that subsequently change it.
  //
  struct frame;

  inline void
  set_size_axis (frame*, uint32_t axis, uint32_t i, size_spec) noexcept;

  // A range in one of the frame's variable-sized text streams.
  //
  // The same representation is used for UTF-8 bytes and shaped glyphs. What
  // the range refers to is determined by the array alongside which it is
  // stored.
  //
  struct text_ref
  {
    uint32_t offset;
    uint32_t size;
  };

  static_assert (sizeof (text_ref) == 8);

  // Frame reservation sizes.
  //
  // These are limits on the largest description that can be built with one
  // frame storage object. buffer_reserve_array() reserves address space and
  // pages only become resident when written, so making these comfortably
  // large does not mean committing the corresponding amount of physical
  // memory.
  //
  // Reaching one of these limits is therefore treated as the application
  // producing an unexpectedly large frame, not as a request to grow an array
  // in the middle of construction.
  //
  struct frame_config
  {
    uint32_t element_capacity    = 1u << 20;
    uint32_t text_byte_capacity  = 1u << 22;

    // A code point needs at least one UTF-8 byte and shaping cannot require
    // more input characters than the byte stream contains. Keep the glyph
    // reservation at least as large as the byte reservation so text has one
    // useful configured ceiling.
    //
    // In normal UTF-8 text this is quite conservative, which is fine. The
    // unused part remains address space until touched.
    //
    uint32_t shaped_capacity = 1u << 22;

    // Styles are shared by runs of elements. An ordinary interface should use
    // very few compared with the number of elements, so reaching this limit
    // is more likely to indicate that style sharing has been defeated
    // somewhere.
    //
    uint32_t style_capacity = 1u << 12;

    // Shapes are drawn things that layout knows nothing about (a graph's
    // lines, say), so how many there are has nothing to do with the
    // elements. A plot of a few thousand points is far below this.
    //
    uint32_t shape_capacity = 1u << 18;
  };

  // What a shape is (see frame::shape_first).
  //
  enum class shape_kind: uint8_t
  {
    segment,
    ellipse,
    solid
  };

  // What a solid has no texture as.
  //
  constexpr uint32_t texture_none (UINT32_MAX);

  // How a solid's pixels are put over what is drawn under them: covering
  // it (and the solids drawn into its rectangle after it, as nearer), or,
  // without covering, over it by their alpha, added to it, or over it by
  // their alpha with their color already multiplied by it. A solid that
  // doesn't cover should be drawn after those that do.
  //
  enum class solid_blend: uint8_t
  {
    opaque,
    alpha,
    add,
    premultiplied
  };

  // A solid of a frame (see shape_solid() and solid_instance): count of
  // mesh's indices from first (three to a triangle), through transform, in
  // color (by texture's, if it has one), lit from light (towards it, in the
  // mesh's space, of unit length), blended as blend has it, and without its
  // pixels whose alpha (of 255, its color's by its texture's) is less than
  // cutoff.
  //
  struct solid
  {
    uint32_t mesh;
    uint32_t first;
    uint32_t count;
    uint32_t texture;
    uint32_t color;

    mat4 transform;
    vec3 light;

    solid_blend blend  = solid_blend::opaque;
    uint8_t     cutoff = 0;
  };

  // Frame storage.
  //
  // All element arrays are parallel: slot i in each array belongs to element
  // i. This is also why the representation is exposed as arrays instead of
  // wrapped in an element object. A pass normally needs only a subset of the
  // fields and can walk only those arrays.
  //
  // Note that all reservations are separate and their ranges do not alias. We
  // tried spelling that out with __restrict__ on these members, but GCC 16 at
  // -O2 -march=native generated instruction-for-instruction identical append
  // loops. Keep the structure honest and put restrict qualifications on the
  // pass parameters where the compiler can make use of the exact ranges being
  // walked.
  //
  struct frame
  {
    // The flattened tree.
    //
    // parent[0] is zero: the artificial root is its own parent. This saves a
    // sentinel parent value and lets a forward pass start at element one with
    // the root state already available at index zero.
    //
    // subtree_end[i] is the first element after i's subtree. For a leaf this
    // is i + 1. For an open scope we only know the value when the scope
    // closes.
    //
    uint32_t* parent;
    uint32_t* subtree_end;

    // Identity.
    //
    // element_key[i] is the key inherited by the children of i. For a keyed
    // element this is also its own identity. For an unkeyed element emit()
    // simply copies the parent's key here.
    //
    key*      element_key;
    uint32_t* flags;

    // Original text bytes.
    //
    // text[i] refers into text_bytes and is live only with element_text set.
    // We don't initialize this slot for elements without text; every reader
    // already has to test the flag and the skipped store is useful on the
    // append path.
    //
    text_ref* text;

    // Intrinsic text extent, split by axis.
    //
    // The layer that owns the font measures the text once and gives us the
    // result when attaching it. Layout can then remain completely outside the
    // shaping implementation.
    //
    // We also keep one float array per axis. A layout pass solving one axis
    // gets a contiguous stream of values instead of reading every other
    // member of an array of pairs.
    //
    float* text_size[2];

    uint32_t element_count;
    uint32_t element_capacity;

    // The UTF-8 stream for all text in the frame. Individual elements refer
    // to ranges in this array through text[].
    //
    uint8_t* text_bytes;

    uint32_t text_byte_count;
    uint32_t text_byte_capacity;

    // Shaped text.
    //
    // text_run[i] refers into shaped the same way text[i] refers into
    // text_bytes. Keeping the shaped result in the frame means rendering
    // never needs to call back into the font implementation.
    //
    // This is also what makes shaping a construction-time operation. Once the
    // frame is complete, shaped[] is just another flat input stream.
    //
    text_ref*     text_run;
    shaped_glyph* shaped;

    uint32_t shaped_count;
    uint32_t shaped_capacity;

    // The innermost scope that is currently open.
    //
    // There is no separate construction stack. Opening a scope stores its
    // element index here and closing it follows parent[] back to the
    // enclosing scope. Since parent[] is already the authoritative hierarchy,
    // keeping another stack would only give us another piece of state that
    // could get out of sync.
    //
    uint32_t open_element;

    // Duplicate-key table.
    //
    // In checking builds this is an open-addressed table containing every
    // keyed identity emitted so far in the frame. We keep these members in
    // the structure in all builds so the structure itself does not acquire
    // a layout that depends on the checking level.
    //
    // seen_key is null when the table was not reserved. seen_mask is one less
    // than its power-of-two capacity and is used both to choose the first
    // slot and to wrap a linear probe.
    //
    key*      seen_key;
    uint32_t  seen_mask;

    // Layout data, split by axis.
    //
    // Layout is written so the same pass can solve x and y. Selecting an axis
    // gives it one of each of these arrays and there is generally no axis
    // branch left in the inner loop.
    //

    // Requested size.
    //
    // We did try splitting size_spec into separate arrays for its individual
    // fields. This helps the pass that resolves the subset of sizes which has
    // no dependency on neighboring elements: that pass reads fewer bytes and
    // GCC can vectorize the resulting packed streams.
    //
    // It is still the wrong trade here. The application writes a size_spec
    // once while constructing the frame and layout reads it a handful of
    // times. On GCC 16, replacing the single sixteen-byte store with four
    // stores to separate arrays took emission from 2.52ns to 5.18ns per
    // element. The pass it improved accounts for roughly 0.5ns out of about
    // 12ns of layout, with a measured saving around 0.3ns. So keep the
    // specification together.
    //
    size_spec* spec[2];

    // Position supplied directly for an element that is out of normal flow.
    //
    float* fixed_position[2];

    // Scroll displacement supplied by an element to its descendants.
    //
    float* view_off[2];

    // Resolved size and position.
    //
    float* size[2];
    float* position[2];

    // Per-axis working storage used by the layout passes. Its meaning belongs
    // to the pass using it and does not survive as frame output.
    //
    float* scratch[2];

    // Furthest extent reached by the descendants on each axis.
    //
    // Scroll handling uses this to determine how far an element's view may be
    // displaced.
    //
    float* view_bounds[2];

    // The resolved two-dimensional view of the element.
    //
    // bounds is the element's rectangle. clip is the portion allowed through
    // by clipping ancestors. visible says whether those two intersect and is
    // therefore the cheap first test for the later visual and interaction
    // passes.
    //
    rect*     bounds;
    rect*     clip;
    uint8_t*  visible;

    // Appearance.
    //
    // styles contains the style stream for this frame and style_index[i]
    // selects the style worn by element i. Keeping the index on the element
    // makes the common representation two bytes instead of copying the whole
    // style into every element.
    //
    style*     styles;
    uint16_t*  style_index;

    uint32_t style_count;
    uint32_t style_capacity;

    // Style recorded by the next emit().
    //
    // push_style() returns the previous value and the application restores it
    // when leaving the corresponding scope. As with open_element above, this
    // means we don't need another stack in the frame.
    //
    uint16_t current_style;

    // Shapes.
    //
    // Lines and ellipses an element draws over its own rectangle, in its
    // coordinates (physical pixels from its top left corner), which move,
    // scroll, and clip with it. They are what a rectangle can't be: a
    // segment between any two points, and an ellipse of any size.
    //
    // An element's shapes are a list through shape_next, from its
    // shape_first to its shape_last (see element_shaped), in the order
    // they were added, which is the order they are drawn in. A segment is
    // from (x0, y0) to (x1, y1) and as thick as width; an ellipse is in the
    // rectangle they make, with a border that wide (if any); and a solid
    // (see solid_instance) is drawn into that rectangle, as shape_solids
    // has it, which means nothing for the others.
    //
    uint32_t* shape_first; // By element.
    uint32_t* shape_last;

    uint32_t*   shape_next;
    shape_kind* shape_kinds;
    float*      shape_x0;
    float*      shape_y0;
    float*      shape_x1;
    float*      shape_y1;
    float*      shape_width;
    uint32_t*   shape_color;
    uint32_t*   shape_border;
    solid*      shape_solids;

    uint32_t shape_count;
    uint32_t shape_capacity;


    // Frame time supplied by the host.
    //
    // Nothing in the core asks the operating system for time. Besides keeping
    // this code independent of a particular clock, that lets tests run a
    // frame sequence at exact instants.
    //
    // delta_ns is the interval from the previous frame after clamping. A long
    // pause should slow time-dependent behavior for a frame, not advance all
    // of it in one enormous step.
    //
    uint64_t time_ns;
    uint64_t delta_ns;

    // Display scale: physical pixels per logical unit.
    //
    // The application describes the interface in logical units, and the
    // functions through which it stores a length (set_size(), set_float_x()
    // and set_float_y(), set_scroll(), the text equip functions, and so on)
    // take it to physical pixels with this. So the frame's geometry is all
    // in the physical pixels the frame is presented at, and layout, hit
    // testing, and rasterization never see a logical unit. In particular,
    // layout snaps to the physical pixel grid whatever the scale.
    //
    // The exception is styles, which are kept as pushed: their lengths
    // (corner radii and border width) are taken to physical pixels when the
    // frame is drawn (see generate_draw_data()). Most styled elements of a
    // large frame are never drawn, so this scales only those that are.
    //
    float scale;
  };

  // Largest frame interval that time-dependent core code observes.
  //
  // This is approximately one fifteenth of a second. Anything larger is
  // reported as this value, so stopping in the debugger or suspending the
  // process does not turn the next frame into a correspondingly large
  // simulation step.
  //
  constexpr uint64_t frame_delta_max_ns (66666667ull);

  // Reserve the storage described by frame_config.
  //
  // The reservations themselves do not commit all of the requested storage.
  // Return false if the underlying buffer reservation fails, in which case
  // the frame is left destroyed.
  //
  LIBCANVAS_SYMEXPORT bool
  frame_create (frame*, const frame_config&) noexcept;

  // Release all reservations held by the frame.
  //
  // This is also used by frame_create() to unwind partial construction, so it
  // accepts a frame for which only some of the arrays were reserved.
  //
  LIBCANVAS_SYMEXPORT void
  frame_destroy (frame*) noexcept;

  // Start describing a new frame.
  //
  // This rewinds the streams, installs style zero, and appends the artificial
  // root at element zero. The root scope remains open, so anything
  // subsequently emitted by the application begins as its child.
  //
  // time_ns is the instant represented by the frame and must come from a
  // clock that does not run backwards. The first call has no preceding
  // instant and therefore records a zero delta.
  //
  // scale is the display scale the frame is described for (see
  // frame::scale), normally the one the window reports. It must be positive
  // and finite.
  //
  LIBCANVAS_SYMEXPORT void
  frame_begin (frame*, uint64_t time_ns, float scale = 1.0f) noexcept;

  // Finish construction of the frame.
  //
  // All application scopes must have been closed by this point. This closes
  // the artificial root over the final element range and, in checking
  // builds, verifies the subtree representation before any later pass sees
  // it.
  //
  LIBCANVAS_SYMEXPORT void
  frame_end (frame*) noexcept;

  // Report exhaustion of one of the fixed frame reservations as a violated
  // precondition (see contract.hxx), whatever the checking level.
  //
  [[noreturn]] LIBCANVAS_SYMEXPORT void
  frame_overflow (const char* what) noexcept;

  // Report that two elements in the same frame acquired the same identity,
  // as a violated precondition.
  //
  LIBCANVAS_SYMEXPORT void
  frame_duplicate_key (const frame*, key, uint32_t) noexcept;

  // Add an identity to the duplicate table, which only exists when
  // contracts are checked. Do nothing if the library was built without
  // checking.
  //
  LIBCANVAS_SYMEXPORT void
  frame_note_key (frame*, key, uint32_t) noexcept;

  inline void
  set_size_axis (frame* f, uint32_t axis, uint32_t i, size_spec s) noexcept
  {
    f->spec[axis][i] = s;
  }

  // Append a keyed leaf.
  //
  // A leaf's subtree is known immediately: it contains only itself and so
  // ends at i + 1. So emit() can leave the scope closed and needs no later
  // fixup.
  //
  inline uint32_t
  emit (frame* f, key k) noexcept
  {
    uint32_t i (f->element_count);

    // The element arrays all share this capacity, so checking it once before
    // writing any of them is sufficient.
    //
    if (i == f->element_capacity)
      frame_overflow ("elements");

    uint32_t p (f->open_element);

    // Append in preorder below the currently open element. Since this is a
    // leaf, subtree_end can be completed immediately.
    //
    f->parent[i]       = p;
    f->subtree_end[i]  = i + 1;

    // Mix the supplied local key with the parent's effective key. Unkeyed
    // containers copy their parent's key, so inserting one between this
    // element and its keyed ancestor does not disturb the result.
    //
    f->element_key[i] = key_mix (f->element_key[p], k.v);
    f->flags[i]       = element_keyed;

    // Capture the style that is current at the time of emission. Later
    // changes to current_style only affect elements appended after this one.
    //
    f->style_index[i] = f->current_style;

    // Publish the element before installing its defaults below. Those stores
    // address i directly and no operation there appends another element.
    //
    f->element_count = i + 1;

    set_size_axis (f, 0, i, size_default);
    set_size_axis (f, 1, i, size_default);

    // Keep duplicate detection completely out of builds without contract
    // checking.
    //
    // Checking seen_key for null here looks innocuous but leaves a load and a
    // branch on every keyed append. Worse, the out-of-line call on that path
    // can prevent the compiler from keeping some of the frame array bases
    // live in registers across the append. Since this is strictly a checking
    // facility, compile the whole thing away.
    //
#if LIBCANVAS_CONTRACT >= LIBCANVAS_CONTRACT_DEFAULT
    frame_note_key (f, f->element_key[i], i);
#endif

    return i;
  }

  // Append an unkeyed leaf.
  //
  // This is normally used for structure whose existence should have no effect
  // on application identity. Give it the parent's effective key and leave
  // element_keyed clear. Any keyed child below it will consequently compose
  // as if this element were not in the hierarchy.
  //
  inline uint32_t
  emit (frame* f) noexcept
  {
    uint32_t i (f->element_count);

    if (i == f->element_capacity)
      frame_overflow ("elements");

    uint32_t p (f->open_element);

    f->parent[i]       = p;
    f->subtree_end[i]  = i + 1;
    f->element_key[i]  = f->element_key[p];
    f->flags[i]        = 0;
    f->style_index[i]  = f->current_style;
    f->element_count   = i + 1;

    set_size_axis (f, 0, i, size_default);
    set_size_axis (f, 1, i, size_default);

    return i;
  }

  // Append a keyed element and make it the current scope.
  //
  // Everything emitted until close_scope() is called for the returned index
  // becomes part of this element's contiguous subtree.
  //
  // Note the somewhat verbose name. Calling these open()/close() would
  // collide rather spectacularly with the POSIX functions in translation
  // units that use this namespace.
  //
  inline uint32_t
  open_scope (frame* f, key k) noexcept
  {
    uint32_t i (emit (f, k));

    f->open_element = i;

    return i;
  }

  // Same as above but unkeyed: the scope takes its parent's key (see
  // emit()), so keyed elements inside it compose as if it weren't there.
  //
  inline uint32_t
  open_scope (frame* f) noexcept
  {
    uint32_t i (emit (f));

    f->open_element = i;

    return i;
  }

  // Close the currently open element.
  //
  // This is the first point at which we know its subtree end. Every element
  // appended since open_scope() belongs to it and element_count is therefore
  // the first index after the subtree.
  //
  inline void
  close_scope (frame* f, uint32_t i) noexcept
  {
    // Require the scope named by the caller to be the one currently open. If
    // these differ then the application has crossed its scope nesting and
    // recording element_count here would manufacture a perfectly plausible
    // but incorrect subtree range.
    //
    LIBCANVAS_PRE (i == f->open_element);
    LIBCANVAS_PRE (i < f->element_count);

    f->subtree_end[i] = f->element_count;

    // parent[] doubles as the construction stack, so closing a scope simply
    // restores its parent as the current one.
    //
    f->open_element = f->parent[i];
  }

  // Attach shaped text to an existing element.
  //
  // The original bytes are copied into text_bytes and the shaped run is
  // copied into shaped. Once this returns the frame owns everything the later
  // passes need and the caller can discard its temporary text and shaping
  // storage.
  //
  // The caller also supplies the measured extent, so the font layer stays at
  // the edge of the core: layout receives two floats and never has to call
  // through a font object merely to ask how large a string is.
  //
  LIBCANVAS_SYMEXPORT void
  equip_text (frame*,
              uint32_t,
              const char*,
              uint32_t size,
              text_extent,
              const shaped_glyph*,
              uint32_t glyph_count) noexcept;

  // Make s current and return the style that was current before it.
  //
  // The intended use is the usual save/restore around an application scope:
  //
  //   uint16_t saved (push_style (f, highlighted));
  //   ...
  //   f->current_style = saved;
  //
  // Style nesting then lives in the application call stack and frame needs no
  // style stack.
  //
  // push_style() also folds a style equal to the last appended style into the
  // existing entry. This catches the usual run of identical appearances
  // without turning a style change into a search through all earlier styles.
  //
  LIBCANVAS_SYMEXPORT uint16_t
  push_style (frame*, const style&) noexcept;

  // Attach text using the fixed-advance font implementation.
  //
  // This is primarily the convenient path for tests. It performs the same
  // shaping, measurement, and frame attachment that a real font layer
  // performs, only with deterministic metrics and placement.
  //
  LIBCANVAS_SYMEXPORT void
  equip_fixed_text (frame*,
                    uint32_t,
                    const fixed_font&,
                    const char*,
                    uint32_t size,
                    uint32_t uv0,
                    uint32_t uv1) noexcept;

  // Return true if d lies in the subtree rooted at a.
  //
  // An element belongs to its own subtree. Since the subtree is contiguous,
  // there is no hierarchy walk involved here.
  //
  inline bool
  contains (const frame* f, uint32_t a, uint32_t d) noexcept
  {
    return d >= a && d < f->subtree_end[a];
  }

  // Add a segment to element i, from (x0, y0) to (x1, y1), in logical units
  // from its top left corner, width wide, its ends square.
  //
  LIBCANVAS_SYMEXPORT void
  shape_segment (frame*,
                 uint32_t i,
                 float x0, float y0,
                 float x1, float y1,
                 float width,
                 uint32_t color) noexcept;

  // Add an ellipse to element i, in the rectangle from (x0, y0) to (x1, y1)
  // in logical units from its top left corner, filled with fill and with a
  // border of border_width in border (none if zero). A ring is an ellipse
  // with a transparent fill.
  //
  LIBCANVAS_SYMEXPORT void
  shape_ellipse (frame*,
                 uint32_t i,
                 float x0, float y0,
                 float x1, float y1,
                 uint32_t fill,
                 uint32_t border = 0,
                 float border_width = 0.0f) noexcept;

  // Add a solid to element i (see solid_instance), drawn into the rectangle
  // from (x0, y0) to (x1, y1) in logical units from its top left corner.
  //
  // The solid is depth tested against those added to the element before it
  // into the same rectangle, the first clearing it.
  //
  LIBCANVAS_SYMEXPORT void
  shape_solid (frame*,
               uint32_t i,
               float x0, float y0,
               float x1, float y1,
               const solid&) noexcept;

  // Return the index at which the next sibling would begin.
  //
  // subtree_end[i] is the first index after i and all of its descendants. If
  // i has another sibling, preorder puts that sibling there. If it does not,
  // the same value is the end of the parent's subtree.
  //
  inline uint32_t
  next_sibling (const frame* f, uint32_t i) noexcept
  {
    return f->subtree_end[i];
  }

  // Return true if the index after i's subtree is still inside its parent's
  // subtree.
  //
  // If it is, that index is the next sibling. If it is equal to the parent's
  // end then i was the last child.
  //
  inline bool
  has_next_sibling (const frame* f, uint32_t i) noexcept
  {
    return f->subtree_end[i] < f->subtree_end[f->parent[i]];
  }
}
