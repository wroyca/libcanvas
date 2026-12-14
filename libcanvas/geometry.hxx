#pragma once

#include <libcanvas/types.hxx>

namespace canvas
{
  // The axes.
  //
  // These are also indices into all the per-axis arrays in a frame. The idea
  // is that most of the layout code can do one axis at a time and use the
  // same code for both instead of having an x and y version of every
  // operation.
  //
  // Note that this makes the actual values significant: changing them would
  // change how the frame storage is interpreted.
  //
  constexpr uint32_t axis_x (0);
  constexpr uint32_t axis_y (1);
  constexpr uint32_t axis_count (2);

  // How an element decides its size along one axis.
  //
  enum : uint32_t
  {
    // An exact number of pixels, taken from value.
    //
    size_kind_pixels = 0,

    // What the element's text occupies along this axis, plus value as
    // padding.
    //
    // Note that the text has already been measured by the time we get to
    // layout. So resolving this kind is just reading that measurement and
    // adding the padding; there is no trip back through the font machinery.
    //
    size_kind_text = 1,

    // A fraction of the nearest ancestor whose size does not itself depend on
    // its descendants, taken from value.
    //
    // There is a catch here. Suppose the parent sizes itself from its
    // children and one of those children asks for half of the parent. We
    // cannot know the child size until we know the parent size, and we cannot
    // know the parent size until we know the child size.
    //
    // So in this case we simply keep walking up and use the nearest ancestor
    // whose size can be known independently of this subtree. This is also why
    // "parent" here really means the sizing parent and not necessarily the
    // immediate structural parent.
    //
    size_kind_parent = 2,

    // The extent of the element's children.
    //
    // Along the axis in which the element lays out its children this is the
    // sum of their sizes. Along the other axis it is the largest child. So,
    // for example, a horizontal container gets its width from the sum and its
    // height from the tallest child.
    //
    size_kind_children = 3
  };

  // A size specification for one element on one axis.
  //
  // value is interpreted according to kind. For pixels it is the pixel size,
  // for text it is the padding, and for parent sizing it is the fraction. The
  // children kind does not need a value.
  //
  // strictness says how much of the requested size we insist on keeping if
  // the children do not fit. At one the size is fixed as far as shrinking is
  // concerned. At zero it can give up all the space necessary, down to
  // min_size. Values in between let it participate proportionally.
  //
  // The slightly non-obvious part is that we use the same mechanism for
  // growth. There is no separate pass that finds leftover space and hands it
  // out. Instead an element that wants whatever its siblings leave can ask
  // for more than its parent has, with strictness zero. This produces an
  // overflow and the normal shrinking arithmetic does the rest.
  //
  // min_size puts a floor under that shrinking. Once an element reaches it we
  // stop taking space from that element. If there is still not enough room
  // after all the flexible elements have reached their floors, then we really
  // do have an overflow and leave it as such.
  //
  struct size_spec
  {
    float    value;
    float    strictness;
    float    min_size;
    uint32_t kind;
  };

  static_assert (sizeof (size_spec) == 16);

  constexpr size_spec
  size_pixels (float px, float strictness = 1.0f, float min = 0.0f) noexcept
  {
    // Nothing to resolve for this kind: value is already the requested size.
    // Keep the value untouched here and let the layout pass deal with any
    // shrinking that may be necessary.
    //
    return size_spec {px, strictness, min, size_kind_pixels};
  }

  constexpr size_spec
  size_text (float padding = 0.0f,
             float strictness = 1.0f,
             float min = 0.0f) noexcept
  {
    // Store just the part that belongs to the size specification. The actual
    // text extent is kept with the text attached to the frame and has already
    // been computed by the time this is resolved.
    //
    return size_spec {padding, strictness, min, size_kind_text};
  }

  constexpr size_spec
  size_parent (float fraction,
               float strictness = 0.0f,
               float min = 0.0f) noexcept
  {
    // Parent-relative sizing is flexible by default. This is useful for the
    // common case where several children make claims against the same parent
    // and we want the overflow machinery to settle those claims.
    //
    // Note that we also don't clamp fraction to one. Asking for more than the
    // parent has is useful since a flexible element takes up the space left
    // by its siblings that way.
    //
    return size_spec {fraction, strictness, min, size_kind_parent};
  }

  constexpr size_spec
  size_children (float strictness = 1.0f, float min = 0.0f) noexcept
  {
    // There is no value associated with this kind; the value comes entirely
    // from the children when layout resolves the specification. Keep it zero
    // so the unused field has a predictable value.
    //
    return size_spec {0.0f, strictness, min, size_kind_children};
  }

  // The specification an append writes if the caller does not provide one.
  //
  // The default is to hug the children. This also gives us a sensible answer
  // for a leaf: with no children there is nothing to contribute and its size
  // is zero.
  //
  // It also means layout never has to deal with an unspecified size. Every
  // element has a real size_spec by the time the frame is resolved.
  //
  constexpr size_spec size_default (size_children ());

  // Take the lengths of a size specification given in logical units to
  // physical pixels (see frame::scale). These are the value of the pixel
  // and text (padding) kinds and the minimum of every kind. A fraction of
  // the parent and the strictness are not lengths.
  //
  // Note that this is on the path of every set_size(), so the kind selects
  // the factor rather than a branch (the pixel and text kinds come first).
  //
  constexpr size_spec
  size_scaled (size_spec s, float k) noexcept
  {
    s.value    *= s.kind <= size_kind_text ? k : 1.0f;
    s.min_size *= k;
    return s;
  }

  // A rectangle, as two corners.
  //
  // This representation makes the operations we care about particularly
  // simple. Clipping is a minimum/maximum on the corresponding edges and
  // point containment is four comparisons.
  //
  // Note that intersection is allowed to produce x1 <= x0 or y1 <= y0. We use
  // that directly as the representation of an empty rectangle instead of
  // fixing it up in rect_intersect().
  //
  // Origin plus extent is the obvious alternative.
  //
  struct rect
  {
    float x0;
    float y0;
    float x1;
    float y1;
  };

  static_assert (sizeof (rect) == 16);

  inline float
  rect_width (const rect& r) noexcept
  {
    // Don't clamp this to zero. An inverted rectangle is how an empty
    // intersection can naturally come out of rect_intersect(), and preserving
    // that relationship keeps this helper as the literal distance between the
    // two edges.
    //
    return r.x1 - r.x0;
  }

  inline float
  rect_height (const rect& r) noexcept
  {
    // Same deal as with the width: leave an inverted rectangle inverted and
    // let rect_empty() answer whether it has any area.
    //
    return r.y1 - r.y0;
  }

  inline bool
  rect_empty (const rect& r) noexcept
  {
    // Include the equal case here since a rectangle with zero width or height
    // has no area. This also means two rectangles that merely touch produce
    // an empty intersection, as we would expect.
    //
    return r.x1 <= r.x0 || r.y1 <= r.y0;
  }

  // Return true if the rectangle contains the point.
  //
  // Containment takes the low edge and leaves the high edge out, so two
  // rectangles that share an edge do not both contain a point on it.
  //
  // This is especially useful for hit testing adjacent elements. A point on
  // their common edge has one unambiguous owner instead of matching both
  // rectangles.
  //
  inline bool
  rect_contains (const rect& r, float x, float y) noexcept
  {
    // Note that there is no need to first check rect_empty(). An empty or
    // inverted interval cannot satisfy both comparisons on that axis.
    //
    return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1;
  }

  inline rect
  rect_intersect (const rect& a, const rect& b) noexcept
  {
    // Take the inner pair of edges on each axis. If the rectangles overlap,
    // these are the corners of the overlap.
    //
    // If they don't overlap, the same arithmetic gives us an inverted (or
    // zero-sized) rectangle. Leave it that way since rect_empty() already
    // knows how to recognize it and we avoid having a special empty value to
    // construct here.
    //
    return rect {a.x0 > b.x0 ? a.x0 : b.x0,
                 a.y0 > b.y0 ? a.y0 : b.y0,
                 a.x1 < b.x1 ? a.x1 : b.x1,
                 a.y1 < b.y1 ? a.y1 : b.y1};
  }
}
