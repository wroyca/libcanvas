#pragma once

#include <libcanvas/frame.hxx>
#include <libcanvas/geometry.hxx>
#include <libcanvas/types.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Layout.
  //
  // The layout code takes the size specifications recorded while the frame is
  // being built and resolves them into the final geometry of each element.
  // Most of the work is done one axis at a time. So, for example, the same
  // sizing pass sees widths on its first invocation and heights on its second
  // without having to carry two-dimensional state through the inner loops.
  //
  // There is a useful consequence of the way elements are stored in frame.
  // They are in preorder, which means a parent always precedes everything in
  // its subtree. Thus a forward pass can carry information from an ancestor
  // down to its descendants and a reverse pass can collect information from
  // descendants back into their parent.
  //
  // The layout pipeline is built around this:
  //
  //   forward  resolve sizes that need no other element
  //   forward  resolve sizes against an ancestor
  //   reverse  resolve sizes from children
  //   forward  apply constraints and place children
  //   forward  form rectangles and propagate clipping
  //
  // In particular, none of these passes needs to recurse through the element
  // tree. Nor does a parent-relative element have to walk the ancestor chain
  // looking for something it can resolve against. The traversal direction
  // gives each pass the dependency ordering it needs.
  //

  // Set both size specifications of an element.
  //
  // Keep this as the two-axis convenience form. The layout itself works on
  // one axis at a time and set_size_axis() is the primitive operation, but
  // callers normally know the width and height together while describing an
  // element.
  //
  // The lengths are in logical units (see frame::scale).
  //
  inline void
  set_size (frame* f, uint32_t i, size_spec x, size_spec y) noexcept
  {
    LIBCANVAS_PRE (i < f->element_count);

    // Read the scale once: a store through the specification array could
    // otherwise alias it and make the compiler read it again.
    //
    const float k (f->scale);

    set_size_axis (f, axis_x, i, size_scaled (x, k));
    set_size_axis (f, axis_y, i, size_scaled (y, k));
  }

  // Place an element at an explicit position supplied by its parent.
  //
  // Floating is recorded independently for the two axes since an element may,
  // for example, have an explicit x coordinate while still taking its normal
  // place in a vertical flow.
  //
  // Note that fixed_position[] is only meaningful on an axis whose floating
  // bit is set. Keeping the value and the bit separate lets the frame storage
  // stay as the same flat arrays used by the rest of layout.
  //
  // The position is in logical units (see frame::scale).
  //
  inline void
  set_float_x (frame* f, uint32_t i, float x) noexcept
  {
    LIBCANVAS_PRE (i < f->element_count);

    f->fixed_position[axis_x][i] = x * f->scale;
    f->flags[i] |= element_float_x;
  }

  inline void
  set_float_y (frame* f, uint32_t i, float y) noexcept
  {
    LIBCANVAS_PRE (i < f->element_count);

    f->fixed_position[axis_y][i] = y * f->scale;
    f->flags[i] |= element_float_y;
  }

  // Set the displacement applied to an element's children.
  //
  // The offset is kept on the parent since it describes the parent's view of
  // its contents. layout_place() applies it while turning each child's local
  // placement into an absolute position.
  //
  // Positive offsets move the view towards increasing content coordinates.
  // Thus increasing the vertical offset of a list advances the view towards
  // rows that occur later in the list.
  //
  // The one flag covers both axes because scrolling is a property of the
  // container. The individual offsets may of course be zero independently.
  //
  // The offsets are in logical units (see frame::scale).
  //
  inline void
  set_scroll (frame* f, uint32_t i, float x, float y) noexcept
  {
    LIBCANVAS_PRE (i < f->element_count);

    const float k (f->scale); // See set_size().

    f->view_off[axis_x][i] = x * k;
    f->view_off[axis_y][i] = y * k;
    f->flags[i] |= element_scroll;
  }

  // Run layout over a completed frame.
  //
  // width and height become the size of the root element and therefore the
  // initial definite size from which parent-relative dimensions can resolve.
  // The rest of the frame is then laid out below that root.
  //
  // Positions produced by layout are absolute frame coordinates. These are
  // the same coordinates used later for drawing and for resolving input, so
  // there is no separate transformation of element geometry after this point.
  //
  LIBCANVAS_SYMEXPORT void
  layout (frame*, float width, float height) noexcept;

  // The individual layout passes.
  //
  // These are part of the interface primarily because layout is much easier
  // to test and measure as a sequence of small kernels. A test can seed only
  // the arrays needed by one pass, run it, and inspect the resulting storage
  // without constructing an otherwise complete frame.
  //
  // layout() calls them in dependency order. Calling one directly therefore
  // means its input arrays must already satisfy the same conditions that the
  // preceding passes would normally establish.
  //

  // Resolve pixel and text sizes.
  //
  // Entries whose size depends on an ancestor or on descendants are left for
  // the corresponding later pass.
  //
  LIBCANVAS_SYMEXPORT void
  layout_sizes_independent (const size_spec* LIBCANVAS_RESTRICT spec,
                            const float* LIBCANVAS_RESTRICT text_axis,
                            const uint32_t* LIBCANVAS_RESTRICT flags,
                            uint32_t count,
                            float* LIBCANVAS_RESTRICT size) noexcept;

  // Resolve parent-relative sizes while carrying the nearest usable ancestor
  // size forward through the preorder array.
  //
  // anchor is scratch storage with one entry per element. On return it
  // contains the propagated anchor values, though callers normally only care
  // about the sizes written into size.
  //
  LIBCANVAS_SYMEXPORT void
  layout_sizes_from_ancestor (const size_spec* LIBCANVAS_RESTRICT spec,
                              const uint32_t* LIBCANVAS_RESTRICT parent,
                              const uint32_t* LIBCANVAS_RESTRICT flags,
                              uint32_t count,
                              uint32_t axis,
                              float* LIBCANVAS_RESTRICT size,
                              float* LIBCANVAS_RESTRICT anchor) noexcept;

  // Resolve child-sized elements by walking the preorder array backwards.
  //
  // accumulator is scratch storage with one entry per element. Each child
  // contributes to its parent after its own size is final, which is what
  // makes nested child-sized elements resolve in the same reverse sweep.
  //
  LIBCANVAS_SYMEXPORT void
  layout_sizes_from_children (
    const size_spec* LIBCANVAS_RESTRICT spec,
    const uint32_t* LIBCANVAS_RESTRICT parent,
    const uint32_t* LIBCANVAS_RESTRICT flags,
    uint32_t count,
    uint32_t axis,
    float* LIBCANVAS_RESTRICT size,
    float* LIBCANVAS_RESTRICT accumulator) noexcept;

  // Apply the parent's constraints and place every child on one axis.
  //
  // This also records the content extent used by scrolling. Sizes may be
  // reduced here, so descendants observe the constrained size when they are
  // subsequently visited as parents.
  //
  LIBCANVAS_SYMEXPORT void
  layout_place (frame*, uint32_t axis) noexcept;

  // Combine the two resolved axes into rectangles and propagate the inherited
  // clip through the element hierarchy.
  //
  // Visibility is derived here as well since both the final bounds and the
  // applicable clip are available at this point.
  //
  LIBCANVAS_SYMEXPORT void
  layout_rects (frame*) noexcept;
}
