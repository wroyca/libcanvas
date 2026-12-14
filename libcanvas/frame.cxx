#include <libcanvas/frame.hxx>

#include <cstdio>

#include <cstring>

#include <libcanvas/buffer.hxx>

using namespace std;

namespace canvas
{
#if LIBCANVAS_CONTRACT >= LIBCANVAS_CONTRACT_DEFAULT

  namespace
  {
    // Round up to a power of two. We need this for the duplicate key table
    // below where we want to wrap the probe with a mask.
    //
    // Note that __builtin_clz(0) is undefined which is why we handle the
    // first two values separately.
    //
    uint32_t
    round_pow2 (uint32_t n) noexcept
    {
      return n <= 1 ? 1 : 1u << (32 - __builtin_clz (n - 1));
    }
  }

#endif

  bool
  frame_create (frame* f, const frame_config& c) noexcept
  {
    // Zero the frame first. Besides giving us the initial values for all the
    // counters, this allows frame_destroy() to clean up after any failed
    // reservation below. Anything we haven't reserved yet will simply still
    // be null.
    //
    memset (f, 0, sizeof (frame));

    // A frame that fits in the text byte reservation should also fit in the
    // shaped reservation. In practice UTF-8 normally gives us fewer glyphs
    // than bytes, so this is a conservative relationship. We keep it because
    // otherwise the effective text limit could depend on which representation
    // happened to fill up first.
    //
    LIBCANVAS_PRE (c.shaped_capacity >= c.text_byte_capacity);

    // Save these before making any reservations. frame_destroy() needs them
    // below if, say, the third reservation fails.
    //
    f->element_capacity   = c.element_capacity;
    f->text_byte_capacity = c.text_byte_capacity;
    f->shaped_capacity    = c.shaped_capacity;
    f->style_capacity     = c.style_capacity;

    // Reserve all the per-element arrays up front. Their addresses then don't
    // change while the frame is being built. So once an element gets index i,
    // every piece of frame data associated with it remains at i for the rest
    // of the frame.
    //
    f->parent       = buffer_reserve_array<uint32_t> (c.element_capacity);
    f->subtree_end  = buffer_reserve_array<uint32_t> (c.element_capacity);
    f->element_key  = buffer_reserve_array<key>      (c.element_capacity);
    f->flags        = buffer_reserve_array<uint32_t> (c.element_capacity);
    f->text         = buffer_reserve_array<text_ref> (c.element_capacity);

    // Text bytes and shaped glyphs don't have a one-to-one relationship with
    // elements and therefore get their own reservations and counters. The
    // per-element text/text_run entries above and below only describe ranges
    // in these two arrays.
    //
    f->text_bytes = buffer_reserve_array<uint8_t>      (c.text_byte_capacity);
    f->text_run   = buffer_reserve_array<text_ref>     (c.element_capacity);
    f->shaped     = buffer_reserve_array<shaped_glyph> (c.shaped_capacity);

    f->styles      = buffer_reserve_array<style>    (c.style_capacity);
    f->style_index = buffer_reserve_array<uint16_t> (c.element_capacity);

    // Shapes, which have their own reservation (see frame::shape_first).
    //
    f->shape_capacity = c.shape_capacity;

    f->shape_first  = buffer_reserve_array<uint32_t>   (c.element_capacity);
    f->shape_last   = buffer_reserve_array<uint32_t>   (c.element_capacity);
    f->shape_next   = buffer_reserve_array<uint32_t>   (c.shape_capacity);
    f->shape_kinds  = buffer_reserve_array<shape_kind> (c.shape_capacity);
    f->shape_x0     = buffer_reserve_array<float>      (c.shape_capacity);
    f->shape_y0     = buffer_reserve_array<float>      (c.shape_capacity);
    f->shape_x1     = buffer_reserve_array<float>      (c.shape_capacity);
    f->shape_y1     = buffer_reserve_array<float>      (c.shape_capacity);
    f->shape_width  = buffer_reserve_array<float>      (c.shape_capacity);
    f->shape_color  = buffer_reserve_array<uint32_t>   (c.shape_capacity);
    f->shape_border = buffer_reserve_array<uint32_t>   (c.shape_capacity);
    f->shape_solids = buffer_reserve_array<solid>      (c.shape_capacity);

    f->bounds  = buffer_reserve_array<rect>    (c.element_capacity);
    f->clip    = buffer_reserve_array<rect>    (c.element_capacity);
    f->visible = buffer_reserve_array<uint8_t> (c.element_capacity);

    // The layout arrays are kept per-axis since most of the layout machinery
    // runs the same calculation once for x and once for y. Besides making
    // that code mechanical, this means a pass that is working on one axis
    // only touches the values for that axis.
    //
    const uint32_t ec (c.element_capacity);

    for (uint32_t a (0); a != axis_count; ++a)
    {
      f->text_size[a]      = buffer_reserve_array<float>     (ec);
      f->spec[a]           = buffer_reserve_array<size_spec> (ec);
      f->fixed_position[a] = buffer_reserve_array<float>     (ec);
      f->view_off[a]       = buffer_reserve_array<float>     (ec);
      f->size[a]           = buffer_reserve_array<float>     (ec);
      f->position[a]       = buffer_reserve_array<float>     (ec);
      f->scratch[a]        = buffer_reserve_array<float>     (ec);
      f->view_bounds[a]    = buffer_reserve_array<float>     (ec);

      // Bail out here instead of finishing the remaining reservations. The
      // frame was zeroed above and we saved the capacities before starting,
      // so frame_destroy() can release whatever we have managed to reserve so
      // far.
      //
      if (f->text_size[a] == nullptr ||
          f->spec[a] == nullptr || f->fixed_position[a] == nullptr ||
          f->view_off[a] == nullptr || f->size[a] == nullptr ||
          f->position[a] == nullptr || f->scratch[a] == nullptr ||
          f->view_bounds[a] == nullptr)
      {
        frame_destroy (f);
        return false;
      }
    }

#if LIBCANVAS_CONTRACT >= LIBCANVAS_CONTRACT_DEFAULT

    // Keep the duplicate key table at most half full, including for a frame
    // that uses every element slot. This makes the simple linear probing in
    // frame_note_key() good enough for something that only exists in
    // checking builds.
    //
    // We round before doubling so the result is still a power of two and can
    // use n - 1 as the mask. Note also that the table is sized once for the
    // reservation, not for each frame's actual element count.
    //
    uint32_t n (round_pow2 (c.element_capacity) * 2);

    f->seen_key  = buffer_reserve_array<key> (n);
    f->seen_mask = n - 1;

#endif

    // Check the rest of the reservations here. The axis reservations were
    // checked in the loop because otherwise we would have to remember how far
    // through the loop we got. For these there is nothing useful to do except
    // tear the whole frame down if any one failed.
    //
    if (f->parent == nullptr || f->subtree_end == nullptr ||
        f->element_key == nullptr || f->flags == nullptr ||
        f->text == nullptr || f->text_bytes == nullptr ||
        f->bounds == nullptr || f->clip == nullptr ||
        f->visible == nullptr || f->styles == nullptr ||
        f->style_index == nullptr || f->shape_first == nullptr ||
        f->shape_last == nullptr || f->shape_next == nullptr ||
        f->shape_kinds == nullptr || f->shape_x0 == nullptr ||
        f->shape_y0 == nullptr || f->shape_x1 == nullptr ||
        f->shape_y1 == nullptr || f->shape_width == nullptr ||
        f->shape_color == nullptr || f->shape_border == nullptr ||
        f->shape_solids == nullptr)
    {
      frame_destroy (f);
      return false;
    }

    return true;
  }

  void
  frame_destroy (frame* f) noexcept
  {
    // Note that this is also the cleanup path for a partially-created frame.
    // So some of these pointers can be null (and buffer_release_array() is
    // expected to handle that).
    //
    buffer_release_array (f->parent,       f->element_capacity);
    buffer_release_array (f->subtree_end,  f->element_capacity);
    buffer_release_array (f->element_key,  f->element_capacity);
    buffer_release_array (f->flags,        f->element_capacity);
    buffer_release_array (f->text,         f->element_capacity);

    buffer_release_array (f->text_bytes, f->text_byte_capacity);
    buffer_release_array (f->text_run,   f->element_capacity);
    buffer_release_array (f->shaped,     f->shaped_capacity);

    buffer_release_array (f->styles,      f->style_capacity);
    buffer_release_array (f->style_index, f->element_capacity);

    buffer_release_array (f->shape_first,  f->element_capacity);
    buffer_release_array (f->shape_last,   f->element_capacity);
    buffer_release_array (f->shape_next,   f->shape_capacity);
    buffer_release_array (f->shape_kinds,  f->shape_capacity);
    buffer_release_array (f->shape_x0,     f->shape_capacity);
    buffer_release_array (f->shape_y0,     f->shape_capacity);
    buffer_release_array (f->shape_x1,     f->shape_capacity);
    buffer_release_array (f->shape_y1,     f->shape_capacity);
    buffer_release_array (f->shape_width,  f->shape_capacity);
    buffer_release_array (f->shape_color,  f->shape_capacity);
    buffer_release_array (f->shape_border, f->shape_capacity);
    buffer_release_array (f->shape_solids, f->shape_capacity);

    buffer_release_array (f->bounds,  f->element_capacity);
    buffer_release_array (f->clip,    f->element_capacity);
    buffer_release_array (f->visible, f->element_capacity);

    for (uint32_t a (0); a != axis_count; ++a)
    {
      buffer_release_array (f->text_size[a],      f->element_capacity);
      buffer_release_array (f->spec[a],           f->element_capacity);
      buffer_release_array (f->fixed_position[a], f->element_capacity);
      buffer_release_array (f->view_off[a],       f->element_capacity);
      buffer_release_array (f->size[a],           f->element_capacity);
      buffer_release_array (f->position[a],       f->element_capacity);
      buffer_release_array (f->scratch[a],        f->element_capacity);
      buffer_release_array (f->view_bounds[a],    f->element_capacity);
    }

    // seen_mask is one less than the reservation size (see frame_create()).
    // Also note that seen_key is null when contracts are not checked or if we
    // failed before reserving it.
    //
    if (f->seen_key != nullptr)
      buffer_release_array (f->seen_key, f->seen_mask + 1);

    // Apart from making a destroyed frame recognizable, zeroing it here also
    // means calling this function from the frame_create() failure path leaves
    // the same state regardless of where creation failed.
    //
    memset (f, 0, sizeof (frame));
  }

  void
  frame_begin (frame* f, uint64_t time_ns, float scale) noexcept
  {
    // We need at least element zero for the root that is installed below.
    //
    LIBCANVAS_PRE (f->element_capacity != 0);

    // Note that this also rejects NaN.
    //
    LIBCANVAS_PRE (scale > 0.0f && scale <= 1e6f);

    // time_ns is expected to come from a monotonic clock. Treat zero as the
    // first frame since there is no previous timestamp to subtract in that
    // case.
    //
    // We also put an upper bound on the delta. For example, if execution was
    // stopped in the debugger for a minute, feeding that minute into
    // animation or interaction code on the next frame is generally not
    // useful.
    //
    LIBCANVAS_PRE (time_ns >= f->time_ns);

    uint64_t d (f->time_ns == 0 ? 0 : time_ns - f->time_ns);

    f->delta_ns = d < frame_delta_max_ns ? d : frame_delta_max_ns;
    f->time_ns  = time_ns;
    f->scale    = scale;

    // The reservations are reused between frames. Resetting the counts makes
    // the previous contents dead and construction can start writing from the
    // beginning again.
    //
    f->element_count   = 0;
    f->text_byte_count = 0;
    f->shaped_count    = 0;
    f->shape_count     = 0;

    // Style zero is always the empty style. This is convenient because an
    // element for which no style was supplied can carry an ordinary style
    // index and all the code that consumes styles can remain oblivious to how
    // it got there.
    //
    f->styles[0]     = style_none;
    f->style_count   = 1;
    f->current_style = 0;

    // Clear the duplicate key table from the previous frame. Zero means an
    // unused slot, which is also why frame_note_key() doesn't allow a real
    // key with that value.
    //
    if (f->seen_key != nullptr)
      memset (f->seen_key,
              0,
              static_cast<size_t> (f->seen_mask + 1) * sizeof (key));

    // Put an artificial root at element zero. Its parent points back to
    // itself, which saves a special parent value. It also lets code that
    // walks the hierarchy stop at zero without first asking whether the
    // current element has a parent.
    //
    // The root is keyed as well. This gives top-level elements a real parent
    // key to mix with and keeps key construction the same at every depth.
    //
    // For now its subtree contains just itself. We only know the real end
    // once frame construction is complete, so frame_end() fixes it up.
    //
    f->parent[0]       = 0;
    f->subtree_end[0]  = 1;
    f->element_key[0]  = key_root;
    f->flags[0]        = element_keyed;
    f->element_count   = 1;
    f->open_element    = 0;
  }

  namespace
  {
    // Append a shape to element i's list, its points in logical units, and
    // return it.
    //
    uint32_t
    add_shape (frame* f,
               uint32_t i,
               shape_kind k,
               float x0, float y0,
               float x1, float y1) noexcept
    {
      LIBCANVAS_PRE (i < f->element_count);

      const uint32_t s (f->shape_count);

      if (s == f->shape_capacity)
        frame_overflow ("shapes");

      const float c (f->scale);

      f->shape_next[s]  = UINT32_MAX;
      f->shape_kinds[s] = k;
      f->shape_x0[s]    = x0 * c;
      f->shape_y0[s]    = y0 * c;
      f->shape_x1[s]    = x1 * c;
      f->shape_y1[s]    = y1 * c;
      f->shape_count    = s + 1;

      if ((f->flags[i] & element_shaped) == 0)
      {
        f->flags[i]      |= element_shaped;
        f->shape_first[i] = s;
      }
      else
        f->shape_next[f->shape_last[i]] = s;

      f->shape_last[i] = s;
      return s;
    }
  }

  void
  shape_segment (frame* f,
                 uint32_t i,
                 float x0, float y0,
                 float x1, float y1,
                 float w,
                 uint32_t c) noexcept
  {
    LIBCANVAS_PRE (w >= 0.0f);

    const uint32_t s (add_shape (f, i, shape_kind::segment, x0, y0, x1, y1));

    f->shape_width[s]  = w * f->scale;
    f->shape_color[s]  = c;
    f->shape_border[s] = 0;
  }

  void
  shape_ellipse (frame* f,
                 uint32_t i,
                 float x0, float y0,
                 float x1, float y1,
                 uint32_t fill,
                 uint32_t border,
                 float w) noexcept
  {
    LIBCANVAS_PRE (x0 <= x1 && y0 <= y1 && w >= 0.0f);

    const uint32_t s (add_shape (f, i, shape_kind::ellipse, x0, y0, x1, y1));

    f->shape_width[s]  = w * f->scale;
    f->shape_color[s]  = fill;
    f->shape_border[s] = border;
  }

  void
  shape_solid (frame* f,
               uint32_t i,
               float x0, float y0,
               float x1, float y1,
               const solid& d) noexcept
  {
    LIBCANVAS_PRE (x0 <= x1 && y0 <= y1);
    LIBCANVAS_PRE (d.count % 3 == 0);

    const uint32_t s (add_shape (f, i, shape_kind::solid, x0, y0, x1, y1));

    f->shape_width[s]  = 0.0f;
    f->shape_color[s]  = d.color;
    f->shape_border[s] = 0;
    f->shape_solids[s] = d;
  }

  void
  frame_end (frame* f) noexcept
  {
    // Every opened element should have been closed by now. open_element is
    // the current element while the tree is being built, so getting back to
    // zero means we got back to the artificial root.
    //
    // If this isn't the case then at least one subtree_end below is
    // unfinished and there isn't much sense in letting any of the later
    // passes see the frame.
    //
    LIBCANVAS_PRE (f->open_element == 0);

    // Close the root over everything that was emitted.
    //
    f->subtree_end[0] = f->element_count;

#if LIBCANVAS_CONTRACT >= LIBCANVAS_CONTRACT_DEFAULT

    // Verify the representation expected by the passes that walk subtrees.
    // Elements are emitted in preorder, so a parent must appear before its
    // child and every subtree occupies the contiguous range
    // [i, subtree_end[i]).
    //
    // Checking that the child's end does not extend past its parent's end is
    // enough to establish the nesting we care about here. In particular, code
    // can later skip a subtree by jumping directly to subtree_end[i].
    //
    for (uint32_t i (1); i != f->element_count; ++i)
    {
      uint32_t p (f->parent[i]);

      LIBCANVAS_ASSERT (p < i);
      LIBCANVAS_ASSERT (f->subtree_end[i] > i);
      LIBCANVAS_ASSERT (f->subtree_end[i] <= f->subtree_end[p]);
    }

#endif
  }

  void
  frame_overflow (const char* what) noexcept
  {
    // A frame reservation can't grow (see buffer.hxx). Hitting this means the
    // configured capacity wasn't large enough for the frame we tried to
    // build, which is a requirement on whoever configured it. So report it as
    // a violated precondition naming the reservation that needs attention,
    // whatever the checking level.
    //
    // The expression is composed here, and a static buffer is good enough
    // for that since this never returns.
    //
    static char e[64];
    snprintf (e, sizeof (e), "frame %s reservation exhausted", what);

    contract_fail (contract_kind::precondition,
                   __FILE__,
                   __LINE__,
                   __func__,
                   e,
                   "raise the capacity in frame_config");
  }

  void
  frame_duplicate_key (const frame* f, key k, uint32_t i) noexcept
  {
    // There isn't a sensible meaning for two elements with the same identity
    // in one frame. In particular, interaction state carried under that key
    // would no longer identify which of the two elements it belongs to.
    //
    // Print the index as well as the key since the key itself is normally the
    // result of several mixes and isn't especially helpful when looking for
    // the second element that produced it.
    //
    static char m[96];
    snprintf (m, sizeof (m),
              "duplicate identity %016llx at element %u of %u",
              static_cast<unsigned long long> (k.v),
              i,
              f->element_count);

    contract_fail (contract_kind::precondition,
                   __FILE__,
                   __LINE__,
                   __func__,
                   "unique element identity",
                   m);
  }

  void
  frame_note_key (frame* f, key k, uint32_t i) noexcept
  {
    // The table is only reserved when the library itself is built with
    // checking (see frame_create()), while this is called according to the
    // checking level of the code appending the element. If the two differ,
    // there is nothing to note the key in.
    //
    if (f->seen_key == nullptr)
      return;

    // Zero is our empty slot marker. It is also the value used elsewhere for
    // no identity, so accepting it here would make the key disappear from the
    // duplicate check and from interaction for essentially the same reason.
    //
    LIBCANVAS_PRE (!key_zero (k));

    // The key has already gone through the identity mixer, so use the low
    // bits directly. seen_mask is valid here because the table size was
    // rounded to a power of two in frame_create().
    //
    uint32_t h (static_cast<uint32_t> (k.v) & f->seen_mask);

    // This is just ordinary linear probing. With the table kept at half
    // capacity there is always an empty slot and we should normally find one
    // without going very far.
    //
    for (;;)
    {
      key s (f->seen_key[h]);

      if (s.v == 0)
      {
        f->seen_key[h] = k;
        return;
      }

      // Finding the key itself before an empty slot means it has already been
      // emitted by an earlier element in this frame.
      //
      if (key_equal (s, k))
        frame_duplicate_key (f, k, i);

      h = (h + 1) & f->seen_mask;
    }
  }

  uint16_t
  push_style (frame* f, const style& s) noexcept
  {
    uint16_t was (f->current_style);

    // The usual case is a style being pushed once and then used for a run of
    // elements. So before appending anything see if it is the style we just
    // appended.
    //
    // We could, in principle, search the earlier styles and reuse an older
    // identical one. That turns every style change into a scan whose cost
    // grows with the frame, though, while appending the occasional duplicate
    // style costs us one style record. The latter is the tradeoff we want
    // here.
    //
    uint32_t last (f->style_count - 1);

    if (style_equal (f->styles[last], s))
    {
      f->current_style = static_cast<uint16_t> (last);
      return was;
    }

    if (f->style_count == f->style_capacity)
      frame_overflow ("styles");

    f->styles[f->style_count] = s;
    f->current_style = static_cast<uint16_t> (f->style_count);
    f->style_count += 1;

    return was;
  }

  void
  equip_fixed_text (frame* f,
                    uint32_t i,
                    const fixed_font& font,
                    const char* text,
                    uint32_t size,
                    uint32_t uv0,
                    uint32_t uv1) noexcept
  {
    const uint8_t* b (reinterpret_cast<const uint8_t*> (text));

    // Fixed-font shaping is simple enough that we can write the result
    // straight into the frame. In particular, we don't need a temporary glyph
    // array in order to discover how much room the result will take.
    //
    // size is an upper bound on the number of glyphs produced here, so check
    // that first and then let the shaper use all remaining space.
    // shaped_count only moves once the rest of the text state has been
    // installed below.
    //
    if (f->shaped_count + size > f->shaped_capacity)
      frame_overflow ("glyphs");

    // The font's metrics are in logical units, so shape with them taken to
    // physical pixels (see frame::scale). The glyphs are then drawn larger
    // from the same atlas texels.
    //
    const float k (f->scale);

    const font_metrics metrics_scaled {font.metrics.ascent * k,
                                       font.metrics.descent * k,
                                       font.metrics.line_height * k};

    const fixed_font font_scaled {font.advance * k, metrics_scaled};

    uint32_t n (fixed_font_shape (font_scaled,
                                  b,
                                  size,
                                  uv0,
                                  uv1,
                                  f->shaped + f->shaped_count,
                                  f->shaped_capacity - f->shaped_count));

    // There is no need for another measurement pass after shaping. Every
    // glyph has the same advance and fixed_font_shape() has just told us how
    // many glyphs there are. The height comes directly from the font metrics.
    //
    text_extent extent {font_scaled.advance * static_cast<float> (n),
                        font_scaled.metrics.line_height};

    // Use equip_text() for the byte copy and element-side text state. We pass
    // zero glyphs since the glyphs are already in shaped[] at shaped_count,
    // so copying them again would at best be redundant (and the source and
    // destination would in fact be the same place here).
    //
    equip_text (f,
                i,
                text,
                size,
                extent,
                f->shaped + f->shaped_count,
                0);

    // equip_text() consequently installed an empty run. Replace it with the
    // run we shaped above and then advance the glyph cursor.
    //
    // Note that this order is what makes f->shaped_count still denote the
    // beginning of the run here.
    //
    f->text_run[i] = text_ref {f->shaped_count, n};

    f->shaped_count += n;
  }

  void
  equip_text (frame* f,
              uint32_t i,
              const char* text,
              uint32_t size,
              text_extent extent,
              const shaped_glyph* glyphs,
              uint32_t glyph_count) noexcept
  {
    LIBCANVAS_PRE (i < f->element_count);

    // Check both reservations before copying anything. frame_overflow()
    // doesn't return, but keeping the checks ahead of the writes also means
    // we never have a frame with the bytes appended and the corresponding
    // glyph run missing.
    //
    if (f->text_byte_count + size > f->text_byte_capacity)
      frame_overflow ("text");

    if (f->shaped_count + glyph_count > f->shaped_capacity)
      frame_overflow ("glyphs");

    // Keep the original bytes in the frame. The shaped run is enough to draw
    // the text but isn't enough to answer questions in terms of the original
    // string (hit testing being the obvious example).
    //
    memcpy (f->text_bytes + f->text_byte_count, text, size);

    // Some callers already have shaped glyphs and hand them to us here. A
    // zero count is also used by equip_fixed_text() which writes directly
    // into this array before calling us.
    //
    if (glyph_count != 0)
      memcpy (f->shaped + f->shaped_count,
              glyphs,
              static_cast<size_t> (glyph_count) * sizeof (shaped_glyph));

    // Both counters still point at the start of what was just appended, so
    // use them to form the references before advancing either one.
    //
    f->text[i]     = text_ref {f->text_byte_count, size};
    f->text_run[i] = text_ref {f->shaped_count, glyph_count};

    // Layout shouldn't have to look at the glyph run again just to find the
    // intrinsic text size. Keep the measurement with the element in the same
    // per-axis form used by the rest of the layout input.
    //
    f->text_size[axis_x][i] = extent.width;
    f->text_size[axis_y][i] = extent.height;

    f->flags[i] |= element_text;

    f->text_byte_count += size;
    f->shaped_count    += glyph_count;
  }
}
