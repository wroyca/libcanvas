#include <libcanvas/layout.hxx>

#include <cmath>

using namespace std;

namespace canvas
{
  namespace
  {
    inline float
    min_f (float a, float b) noexcept
    {
      return a < b ? a : b;
    }

    inline float
    max_f (float a, float b) noexcept
    {
      return a > b ? a : b;
    }
  }

  // Resolve the sizes that depend on nothing.
  //
  // Every element is visited and the two kinds that resolve here are written.
  // The other two are left for the passes that can resolve them, which read
  // this array and overwrite the entry.
  //
  // The extent of an element's text sits next to its width in memory as two
  // floats, so the axis selects between them by indexing rather than by
  // branching.
  //
  void
  layout_sizes_independent (const size_spec* LIBCANVAS_RESTRICT spec,
                            const float* LIBCANVAS_RESTRICT text_axis,
                            const uint32_t* LIBCANVAS_RESTRICT flags,
                            uint32_t count,
                            float* LIBCANVAS_RESTRICT size) noexcept
  {
    // There are a couple of slightly non-obvious things going on in this
    // otherwise boring loop.
    //
    // First, we write this as selections over values that are already loaded
    // instead of switching on the size kind. In particular, there is no
    // useful work to skip for one kind versus another and so a branch here
    // just gives us four possible control paths through a loop that is
    // otherwise very easy to vectorize.
    //
    // The less ideal part is size_spec. We only need kind and value here but
    // they live in a record with a sixteen byte stride. GCC 16 still manages
    // to vectorize this four elements at a time by loading the records and
    // shuffling the fields into place. We did try splitting these into packed
    // arrays and this pass became between two and four times faster. The
    // catch is that filling those arrays while building the frame became
    // about five times more expensive than what we saved here. So keep the
    // records together.
    //
    // Note also that size_kind_text does not imply element_text. An empty
    // label is perfectly legitimate and in that case its text extent is zero
    // and the value is, effectively, just its padding.
    //
    for (uint32_t i (0); i != count; ++i)
    {
      uint32_t k (spec[i].kind);
      float    v (spec[i].value);
      float    t ((flags[i] & element_text) != 0 ? text_axis[i] : 0.0f);

      // Parent- and children-sized elements get zero for now. Both values are
      // placeholders and will be replaced before we get to placement.
      //
      size[i] = k == size_kind_pixels ? v
                                      : (k == size_kind_text ? t + v : 0.0f);
    }
  }

  // Resolve the sizes that depend on an ancestor.
  //
  // A fraction resolves against the nearest ancestor whose size does not
  // depend on its descendants. Rather than walking up from each element, the
  // pass carries that size down: an element that is definite offers itself,
  // and an element that sizes to its children offers whatever its own parent
  // offered.
  //
  // Ascending index order reaches a parent before any of its descendants, so
  // one sweep establishes the value every element needs before it is read.
  // That turns a walk of the ancestor chain per element into a single load.
  //
  void
  layout_sizes_from_ancestor (const size_spec* LIBCANVAS_RESTRICT spec,
                              const uint32_t* LIBCANVAS_RESTRICT parent,
                              const uint32_t* LIBCANVAS_RESTRICT flags,
                              uint32_t count,
                              uint32_t axis,
                              float* LIBCANVAS_RESTRICT size,
                              float* LIBCANVAS_RESTRICT anchor) noexcept
  {
    LIBCANVAS_PRE (axis < axis_count);

    if (count == 0)
      return;

    // There is always one definite size to start with. layout() replaces the
    // root specification with the viewport size before getting here, so the
    // root can anchor everything below it regardless of what the application
    // happened to specify for it.
    //
    anchor[0] = size[0];

    // The x/y variants of these flags are adjacent, so select the flag once
    // instead of doing the axis test for every element.
    //
    const uint32_t overflow (element_overflow_x << axis);

    for (uint32_t i (1); i != count; ++i)
    {
      // Since this is preorder, the parent's anchor has already been decided.
      // So we never have to go looking for an ancestor here, and the whole
      // pass depends on that.
      //
      float    a (anchor[parent[i]]);
      uint32_t k (spec[i].kind);

      if (k == size_kind_parent)
      {
        // Resolve this one right away by scaling the anchor. That gives the
        // element a definite size, so its subtree anchors to it and not to
        // the anchor that we inherited.
        //
        size[i]   = a * spec[i].value;
        anchor[i] = size[i];
      }
      else if (k == size_kind_children && (flags[i] & overflow) == 0)
      {
        // We don't know this size yet. Nor can descendants use it as their
        // parent-relative basis yet either. So just carry the last useful
        // anchor through this element.
        //
        // This is the case that would otherwise require walking the parent
        // chain: a fraction can sit under an arbitrary number of
        // children-sized containers and still has to find the definite size
        // above them.
        //
        anchor[i] = a;
      }
      else
      {
        // This includes the slightly curious children-sized-with-overflow
        // case. Such an element anchors its descendants even though its size
        // kind normally says that the descendants determine its size.
        //
        // The reason is scrolling. Once overflow is allowed, this element is
        // the sizing space for its overflowing contents. Passing our own
        // ancestor through would make a fractional child of a scrolling
        // container size against something outside that container.
        //
        anchor[i] = size[i];
      }
    }
  }

  // Resolve the sizes that depend on descendants.
  //
  // Descending index order reaches every descendant before its parent, so one
  // sweep accumulates each element into its parent with every contribution
  // already final, without recursion.
  //
  // An element accumulates along the axis its parent lays out on and takes
  // the largest across it. A floating element contributes nothing, because it
  // sits where its parent put it rather than in the flow.
  //
  void
  layout_sizes_from_children (
    const size_spec* LIBCANVAS_RESTRICT spec,
    const uint32_t* LIBCANVAS_RESTRICT parent,
    const uint32_t* LIBCANVAS_RESTRICT flags,
    uint32_t count,
    uint32_t axis,
    float* LIBCANVAS_RESTRICT size,
    float* LIBCANVAS_RESTRICT accumulator) noexcept
  {
    LIBCANVAS_PRE (axis < axis_count);

    if (count == 0)
      return;

    // scratch[] was the anchor array in the previous pass. None of those
    // values mean anything here, so turn it into the child accumulator in
    // place. The two temporaries never overlap in lifetime and keeping two
    // frame-sized arrays for them would just be wasted storage.
    //
    for (uint32_t i (0); i != count; ++i)
      accumulator[i] = 0.0f;

    const uint32_t floating (element_float_x << axis);

    // A column accumulates on y and takes the maximum on x. A row does the
    // opposite. Expressing this as "is this the along axis?" saves us from
    // having two copies of the loop below.
    //
    const uint32_t along (axis == axis_y ? element_column : 0u);

    for (uint32_t i (count); i-- > 1;)
    {
      // By the time we get here every descendant of i has already been
      // visited. So if i sizes to its children, its accumulator is now
      // complete and we can turn it into the actual size before contributing
      // i to its own parent.
      //
      // Note that nested children-sized elements depend on this order. The
      // parent must see the resolved size here, not the zero that the
      // independent pass left behind.
      //
      if (spec[i].kind == size_kind_children)
        size[i] = accumulator[i];

      // Floating elements are outside their parent's flow. We still resolved
      // i above since a floating container may itself size to its children,
      // but its resulting size does not consume any of the parent's flow.
      //
      if ((flags[i] & floating) != 0)
        continue;

      uint32_t p (parent[i]);

      // If this is the parent's layout axis, children follow one another and
      // their sizes add. On the other axis they all start at the same place,
      // and so the largest one determines how much the parent needs.
      //
      // element_column says that the layout axis is y. along says that the
      // axis we are currently resolving is y. Equality therefore means this
      // is the parent's layout axis.
      //
      if (((flags[p] & element_column) != 0) == (along != 0))
        accumulator[p] += size[i];
      else
        accumulator[p] = max_f (accumulator[p], size[i]);
    }

    // The loop stops before zero since there is nowhere for the root to
    // contribute. Its own accumulator still needs resolving though.
    //
    if (spec[0].kind == size_kind_children)
      size[0] = accumulator[0];
  }

  // Apply the constraints and place the children.
  //
  // Each element distributes its own size among its children and gives each
  // of them a position. Ascending index order reaches an element after its
  // own position is settled, so a child's position is written once and in
  // absolute coordinates.
  //
  // The children of an element are the contiguous range that follows it, and
  // stepping from one to the next is a load of the subtree end. A parent
  // whose children are all leaves walks a plain sequence.
  //
  void
  layout_place (frame* f, uint32_t axis) noexcept
  {
    LIBCANVAS_PRE (axis < axis_count);

    const uint32_t n (f->element_count);

    if (n == 0)
      return;

    const uint32_t* LIBCANVAS_RESTRICT subtree_end (f->subtree_end);
    const uint32_t* LIBCANVAS_RESTRICT flags       (f->flags);
    const size_spec* LIBCANVAS_RESTRICT spec       (f->spec[axis]);
    const float* LIBCANVAS_RESTRICT fixed          (f->fixed_position[axis]);
    const float* LIBCANVAS_RESTRICT view_off       (f->view_off[axis]);

    float* LIBCANVAS_RESTRICT size         (f->size[axis]);
    float* LIBCANVAS_RESTRICT position     (f->position[axis]);
    float* LIBCANVAS_RESTRICT view_bounds  (f->view_bounds[axis]);

    const uint32_t floating (element_float_x << axis);
    const uint32_t overflow (element_overflow_x << axis);
    const uint32_t unscroll (element_fixed_x << axis);

    const bool column (axis == axis_y);

    // Positions are absolute from this point on, with the viewport at zero.
    //
    position[0] = 0.0f;

    for (uint32_t p (0); p != n; ++p)
    {
      uint32_t end (subtree_end[p]);

      // Bail out early for leaves. Apart from avoiding the setup below this
      // also establishes the useful convention that a leaf's content extent
      // is zero.
      //
      if (end == p + 1)
      {
        view_bounds[p] = 0.0f;
        continue;
      }

      // along means this axis is the one on which p lays out its children.
      // Thus for a column it is true on y and for a row it is true on x.
      //
      const bool along (((flags[p] & element_column) != 0) == column);

      // If overflow is allowed then the requested child sizes are left alone.
      // We still calculate their positions and extent below since both are
      // needed for scrolling.
      //
      const bool clamp ((flags[p] & overflow) == 0);

      float avail (size[p]);

      // For the along axis we cannot decide how much to shrink a child by
      // looking at that child alone. We first have to know how much the whole
      // row/column exceeds the parent and, more subtly, how much space the
      // children can actually give up.
      //
      // There is no corresponding problem across the layout axis since every
      // child can be clamped independently to the parent's available size.
      //
      float total (0.0f);
      float slack (0.0f);

      if (along && clamp)
      {
        for (uint32_t c (p + 1); c < end; c = subtree_end[c])
        {
          // Floating children do not consume a place in the flow and so must
          // not cause the normal children to shrink.
          //
          if ((flags[c] & floating) != 0)
            continue;

          float s (size[c]);

          total += s;

          // There are two limits on what we can take from this child.
          // strictness says how much of its requested size it wants to
          // retain, while min_size gives it an absolute floor. Whichever
          // leaves less room to shrink is the one that applies.
          //
          // Note that this is also why a single-pass distribution is subtly
          // wrong. It distributes the excess and only afterwards discovers
          // that some children have hit min_size. The amount those children
          // can't give back is then simply lost. Work out the real slack
          // first and the second pass can distribute what is really
          // available.
          //
          slack += max_f (0.0f,
                          min_f (s - spec[c].min_size,
                                 s * (1.0f - spec[c].strictness)));
        }
      }

      // take is the fraction of every child's available slack that we need.
      // If it reaches one then everybody has given as much as they are
      // allowed to give. Any excess after that is genuine overflow caused by
      // the constraints, so leave it as such.
      //
      float take (0.0f);

      if (along && clamp && total > avail && slack > 0.0f)
        take = min_f ((total - avail) / slack, 1.0f);

      // And now do the actual placement. offset advances through the normal
      // flow while extent follows the furthest piece of movable content so
      // that scrolling knows how much content there is.
      //
      float offset (0.0f);
      float extent (0.0f);
      float origin (position[p]);

      // The scroll belongs to the parent, so decide once whether it is
      // active. view_off[] may contain a value even when scrolling is
      // currently disabled and in that case it must have no effect on
      // geometry.
      //
      float scroll ((flags[p] & element_scroll) != 0 ? view_off[p] : 0.0f);

      for (uint32_t c (p + 1); c < end; c = subtree_end[c])
      {
        float s (size[c]);

        if ((flags[c] & floating) != 0)
        {
          // Floating children use the position supplied by the application
          // instead of taking the next slot in the flow. The position is
          // still relative to the parent, so add the parent's absolute origin
          // here.
          //
          // Unless fixed, a floating child is part of the scrolling contents
          // and moves with everything else.
          //
          bool moves ((flags[c] & unscroll) == 0);

          position[c] = origin + fixed[c] - (moves ? scroll : 0.0f);

          // Being outside the flow only means it does not consume layout
          // space. It can still extend the scrollable contents. For example,
          // an item explicitly placed at x=1000 inside a canvas should make
          // that canvas scrollable out to the item.
          //
          // A fixed child is attached to the viewport and stays put while the
          // contents move, so including it here would make the scroll range
          // depend on something the scroll cannot move.
          //
          if (moves)
            extent = max_f (extent, fixed[c] + size[c]);

          continue;
        }

        if (clamp)
        {
          if (along)
          {
            if (take > 0.0f)
            {
              // Recalculate this child's slack and take the fraction computed
              // above. We could keep the value from the first sweep in
              // another array, but recomputing these few operations is
              // considerably cheaper than another frame-sized temporary.
              //
              float give (max_f (0.0f,
                                 min_f (s - spec[c].min_size,
                                        s * (1.0f - spec[c].strictness))));

              s -= give * take;
            }
          }
          else
          {
            // Across the flow axis children do not share the available space,
            // so each one can simply be limited to it.
            //
            s = min_f (s, avail);
          }
        }

        // min_size remains a hard floor even if the parent is smaller. In
        // that case the child simply cannot be made to fit and the resulting
        // extent records the overflow.
        //
        s = max_f (s, spec[c].min_size);

        float rel (along ? offset : 0.0f);

        // Store the constrained size before c itself is visited below as a
        // parent. Its children must see the size it actually ended up with.
        //
        size[c] = s;

        // This is the one place where scrolling changes element geometry.
        // Keeping it here means every later user of position[] sees the same
        // coordinates, including drawing and hit testing.
        //
        // Fixed children just omit the parent's scroll offset.
        //
        position[c] = origin + rel -
                      ((flags[c] & unscroll) != 0 ? 0.0f : scroll);

        if (along)
          offset += s;

        // Keep the extent in the parent's unscrolled local coordinates.
        // Scrolling changes which part we see, not how large the contents
        // are.
        //
        extent = max_f (extent, rel + s);
      }

      view_bounds[p] = extent;
    }
  }

  // Form the rectangles and propagate clipping and visibility.
  //
  // The two axes come together here. A clip region descends from the root,
  // and an element that clips narrows what its descendants receive without
  // changing where any of them sit.
  //
  // Edges are taken to whole pixels. Layout arithmetic stays in floating
  // point and the result lands on the pixel grid once, so a glyph and the box
  // behind it round the same way.
  //
  void
  layout_rects (frame* f) noexcept
  {
    const uint32_t n (f->element_count);

    if (n == 0)
      return;

    const uint32_t* LIBCANVAS_RESTRICT parent (f->parent);
    const uint32_t* LIBCANVAS_RESTRICT flags  (f->flags);

    const float* LIBCANVAS_RESTRICT x (f->position[axis_x]);
    const float* LIBCANVAS_RESTRICT y (f->position[axis_y]);
    const float* LIBCANVAS_RESTRICT w (f->size[axis_x]);
    const float* LIBCANVAS_RESTRICT h (f->size[axis_y]);

    rect* LIBCANVAS_RESTRICT bounds (f->bounds);
    rect* LIBCANVAS_RESTRICT clip   (f->clip);

    uint8_t* LIBCANVAS_RESTRICT vis (f->visible);

    // Snap all the geometry first. Each edge is snapped on its own, from
    // the unsnapped geometry, so that an element's far edge and its
    // neighbor's near edge, which are the same value before snapping, are
    // the same pixel after it. Snapping the origin and then adding the size
    // would keep every element's size whole but leave a pixel of gap (or
    // overlap) between neighbors whenever the sizes are fractional, which
    // at a fractional display scale is most of the time. The price is that
    // an element's size can vary by a pixel with its position.
    //
    for (uint32_t i (0); i != n; ++i)
      bounds[i] = rect {floorf (x[i]),
                        floorf (y[i]),
                        floorf (x[i] + w[i]),
                        floorf (y[i] + h[i])};

    // The root has no inherited clip, so its own rectangle is the initial
    // clip region.
    //
    clip[0] = bounds[0];

    vis[0] = rect_empty (bounds[0]) ? 0u : 1u;

    for (uint32_t i (1); i != n; ++i)
    {
      uint32_t p (parent[i]);

      // Start with everything the parent was allowed to draw into. If the
      // parent clips its contents then narrow that by the parent's own bounds
      // before handing it to the child.
      //
      // Note that an element's clip flag starts affecting things one level
      // below the element. In particular, it does not clip the element's own
      // border. This is useful for the usual case where a container confines
      // its contents while its decoration still occupies the container's full
      // rectangle.
      //
      rect c (clip[p]);

      if ((flags[p] & element_clip) != 0)
        c = rect_intersect (c, bounds[p]);

      clip[i] = c;

      // We only need to know whether any part of the element survives the
      // inherited clip. Keep the inherited region itself in clip[] since the
      // children need it.
      //
      rect v (rect_intersect (c, bounds[i]));

      vis[i] = rect_empty (v) ? 0u : 1u;
    }
  }

  void
  layout (frame* f, float width, float height) noexcept
  {
    const uint32_t n (f->element_count);

    if (n == 0)
      return;

    // The root is the viewport. Force it to the viewport dimensions before
    // doing any of the normal sizing so there is always a definite size at
    // the top of both ancestor passes.
    //
    // Doing this through the normal size specification also means the rest of
    // the code does not need a special "viewport" case.
    //
    set_size_axis (f, axis_x, 0, size_pixels (width));
    set_size_axis (f, axis_y, 0, size_pixels (height));

    // Do the complete pipeline once per axis. The tree relationships are the
    // same for both, with the selected axis choosing the size specification
    // and corresponding frame arrays.
    //
    for (uint32_t a (0); a != axis_count; ++a)
    {
      // Resolve everything we can without looking at another element first.
      //
      layout_sizes_independent (f->spec[a],
                                f->text_size[a],
                                f->flags,
                                n,
                                f->size[a]);

      // Then carry definite ancestor sizes down and use them to resolve
      // fractions.
      //
      layout_sizes_from_ancestor (f->spec[a],
                                  f->parent,
                                  f->flags,
                                  n,
                                  a,
                                  f->size[a],
                                  f->scratch[a]);

      // At this point the anchor values in scratch[] are dead. Reuse the same
      // array while walking the tree backwards and collecting child extents.
      //
      // Note that layout_sizes_from_children() clears it itself, which is why
      // there is no separate reset between the two calls.
      //
      layout_sizes_from_children (f->spec[a],
                                  f->parent,
                                  f->flags,
                                  n,
                                  a,
                                  f->size[a],
                                  f->scratch[a]);

      // All sizes for this axis are now known. Applying the parent's
      // constraints can change them, so do that as part of placement before
      // descendants are visited as parents themselves.
      //
      layout_place (f, a);
    }

    // The axis passes have stayed separate up to here. Now that both are
    // final, combine them into rectangles and propagate clipping.
    //
    layout_rects (f);
  }
}
