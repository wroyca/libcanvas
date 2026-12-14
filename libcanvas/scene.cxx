#include <libcanvas/scene.hxx>

#include <cstring>

#include <libcanvas/buffer.hxx>

using namespace std;

namespace canvas
{
  namespace
  {
    inline placement
    drawn_from (const transform& t) noexcept
    {
      // Keep this conversion in one place since placement is really just the
      // rendering form of a resolved transform. In particular, the renderer
      // should not have to know how a scene transform is represented.
      //
      return placement {t.position.x, t.position.y, t.position.z,
                        t.rotation.x, t.rotation.y, t.rotation.z,
                        t.rotation.w,
                        t.scale};
    }
  }

  mat4
  transform_matrix (const transform& t) noexcept
  {
    mat4 m (mat4_rotation (t.rotation));

    // Fold the uniform scale into the three rotation columns directly. This
    // saves constructing a scale matrix and multiplying it with the rotation
    // matrix, with no difference in the resulting transform.
    //
    // Note that the translation column is replaced below, so leave it out of
    // this operation.
    //
    m.c[0] = m.c[0] * t.scale;
    m.c[1] = m.c[1] * t.scale;
    m.c[2] = m.c[2] * t.scale;

    m.c[3] = vec4 {t.position.x, t.position.y, t.position.z, 1.0f};

    return m;
  }

  transform
  transform_compose (const transform& a, const transform& b) noexcept
  {
    // b is relative to a. So carry b's position through a first and then add
    // a's position. This is also the order in which the rotations below are
    // composed: b happens first.
    //
    // Note that b's position is scaled by a, not by b. b.scale describes what
    // happens to things below b; its own origin is already expressed in a's
    // coordinate system.
    //
    return transform {a.position + rotate (a.rotation, b.position * a.scale),
                      a.rotation * b.rotation,
                      a.scale * b.scale};
  }

  transform
  transform_inverse (const transform& t) noexcept
  {
    // There is no inverse for a zero scale. Keep the result finite in that
    // case and let the collapsed transform remain collapsed. Nothing useful
    // would come from manufacturing an infinity here.
    //
    float s (t.scale != 0.0f ? 1.0f / t.scale : 0.0f);

    // Rotations stored here are unit quaternions, so the conjugate is the
    // inverse rotation.
    //
    quat r (conjugate (t.rotation));

    // Translation was applied after the rotation and scale. To express the
    // inverse as another transform, carry the negated translation back
    // through both of them.
    //
    return transform {rotate (r, -t.position) * s, r, s};
  }

  transform
  transform_lerp (const transform& a, const transform& b, float t) noexcept
  {
    // Position and scale interpolate in the obvious way. Rotation needs slerp
    // since interpolating quaternion components would generally stop
    // producing a useful rotation along the way.
    //
    // Note that t is not clamped here. The caller owns that policy and may
    // use this for extrapolation.
    //
    return transform {lerp (a.position, b.position, t),
                      slerp (a.rotation, b.rotation, t),
                      a.scale + (b.scale - a.scale) * t};
  }

  bool
  scene_create (scene* s, uint32_t capacity) noexcept
  {
    // Start with an empty scene since scene_destroy() is also our unwind path
    // below. A failed reservation can then leave the allocations that did
    // succeed to the normal destruction code.
    //
    memset (s, 0, sizeof (scene));

    // These arrays are all indexed by element index and therefore have the
    // same capacity. Resolution can then walk the frame without another
    // mapping in between.
    //
    s->local  = buffer_reserve_array<transform> (capacity);
    s->world  = buffer_reserve_array<transform> (capacity);
    s->drawn  = buffer_reserve_array<placement> (capacity);
    s->placed = buffer_reserve_array<uint8_t> (capacity);

    // Bail out unless the complete scene was reserved. Note that capacity is
    // still zero here, which is fine for the partially constructed scene we
    // pass to scene_destroy().
    //
    if (s->local == nullptr || s->world == nullptr || s->drawn == nullptr ||
        s->placed == nullptr)
    {
      scene_destroy (s);
      return false;
    }

    s->capacity = capacity;

    return true;
  }

  void
  scene_destroy (scene* s) noexcept
  {
    // Use the common capacity for all four arrays, as established by
    // scene_create(). The partially constructed case is also handled here
    // since any reservation that did not happen is still null.
    //
    buffer_release_array (s->local, s->capacity);
    buffer_release_array (s->world, s->capacity);
    buffer_release_array (s->drawn, s->capacity);
    buffer_release_array (s->placed, s->capacity);

    // Leave the scene in the same empty state scene_create() expects. This is
    // useful for the failure path above as well as ordinary destruction.
    //
    memset (s, 0, sizeof (scene));
  }

  void
  scene_begin (scene* s) noexcept
  {
    // placed[] is what gives local[] meaning for the current frame, so there
    // is no need to clear the transforms themselves. In particular, an old
    // local transform cannot be observed once its flag has been cleared.
    //
    // Also only clear the part that could have been touched. A scene will
    // normally reserve more space than many of its frames actually use.
    //
    if (s->count != 0)
      memset (s->placed, 0, s->count);

    s->count = 0;
  }

  void
  scene_resolve (scene* s, const frame* f) noexcept
  {
    // The scene may have been reserved for fewer elements than the frame
    // contains. Resolve what fits; users of elements outside this range fall
    // back to the identity transform where needed.
    //
    uint32_t n (f->element_count);

    if (n > s->capacity)
      n = s->capacity;

    if (n == 0)
      return;

    // The root has no parent to inherit from. If it was not explicitly
    // placed, identity gives us the ordinary planar frame.
    //
    // A placement's position is in logical units, like the rest of the
    // description, while the elements it places are laid out in physical
    // pixels (see frame::scale). So take the positions to physical pixels as
    // the placements are composed. Rotation and scale are not lengths.
    //
    const float k (f->scale);

    auto local = [s, k] (uint32_t i)
    {
      transform t (s->local[i]);
      t.position = vec3 {t.position.x * k,
                         t.position.y * k,
                         t.position.z * k};
      return t;
    };

    s->world[0] = (s->placed[0] != 0) ? local (0) : transform_identity;
    s->drawn[0] = drawn_from (s->world[0]);

    // The frame is stored parent before child, which is doing most of the
    // work for us here. By the time we reach an element its parent's world
    // transform has already been resolved, so the whole scene is one forward
    // pass.
    //
    for (uint32_t i (1); i != n; ++i)
    {
      const transform& p (s->world[f->parent[i]]);

      // No local placement means inherit the parent's spatial transform. This
      // is the common case: layout still supplies the element's own
      // rectangle, while the scene only carries whatever happened above it.
      //
      // Note that count bounds the part of placed[] belonging to this frame.
      // Bytes beyond it may still contain an old value since scene_begin()
      // clears only the range that was previously used.
      //
      s->world[i] = (i < s->count && s->placed[i] != 0)
                    ? transform_compose (p, local (i))
                    : p;

      // Produce the rendering form while we have the resolved transform here.
      // From this point on drawn[] and world[] describe the same placement.
      //
      s->drawn[i] = drawn_from (s->world[i]);
    }
  }

  uint32_t
  scene_apply_planar (const scene* s, frame* f) noexcept
  {
    uint32_t n (f->element_count);

    if (n > s->capacity)
      n = s->capacity;

    // Count elements that cannot be represented by moving and scaling their
    // axis-aligned rectangle. The caller uses this to tell whether the
    // spatial path is still needed after we have folded in what can be kept
    // planar.
    //
    uint32_t turned (0);

    for (uint32_t i (0); i != n; ++i)
    {
      const transform& w (s->world[i]);

      // Identity rotation has w equal to one. Use a small tolerance here
      // since quaternion operations can leave it a little either side of that
      // value even when the resulting orientation is effectively unchanged.
      //
      // We only need the yes/no answer in this pass; the actual rotation
      // stays in the resolved scene.
      //
      if (w.rotation.w < 0.9999f || w.rotation.w > 1.0001f)
        ++turned;

      // Depth and rotation do not change an axis-aligned planar bound here.
      // If scale and planar translation are also unchanged, there is nothing
      // to fold back into the frame.
      //
      if (w.scale == 1.0f && w.position.x == 0.0f && w.position.y == 0.0f)
        continue;

      // Scale around the center of the existing rectangle. The transform
      // describes placement of the element itself, so growing it should not
      // also move its center.
      //
      rect& b (f->bounds[i]);

      float cx ((b.x0 + b.x1) * 0.5f);
      float cy ((b.y0 + b.y1) * 0.5f);

      float hx ((b.x1 - b.x0) * 0.5f * w.scale);
      float hy ((b.y1 - b.y0) * 0.5f * w.scale);

      b = rect {cx - hx + w.position.x,
                cy - hy + w.position.y,
                cx + hx + w.position.x,
                cy + hy + w.position.y};
    }

    // Clipping is derived from bounds, and some of those bounds have just
    // moved. Rebuild the clips instead of trying to adjust the old values.
    // This also naturally handles a child whose own bounds did not move but
    // whose clipping parent did.
    //
    // As above, parents precede children, so f->clip[p] is already the
    // rebuilt clip by the time we get to i.
    //
    for (uint32_t i (1); i != f->element_count; ++i)
    {
      uint32_t p (f->parent[i]);
      rect     c (f->clip[p]);

      // The inherited clip reaches the parent's bounds only if that parent is
      // a clipping element.
      //
      if ((f->flags[p] & element_clip) != 0)
        c = rect_intersect (c, f->bounds[p]);

      f->clip[i] = c;

      // Visibility is derived from the same clip, so update it while
      // rebuilding that state. Leaving the old value here would make it
      // describe the pre-placement bounds.
      //
      rect v (rect_intersect (c, f->bounds[i]));

      f->visible[i] = rect_empty (v) ? 0u : 1u;
    }

    return turned;
  }

  void
  element_quad (const scene* s,
                const frame* f,
                uint32_t i,
                vec3 out[4]) noexcept
  {
    LIBCANVAS_PRE (i < f->element_count);

    const rect& b (f->bounds[i]);

    // Work around the center of the layout rectangle since that is the origin
    // about which the element's scale and rotation are defined.
    //
    float cx ((b.x0 + b.x1) * 0.5f);
    float cy ((b.y0 + b.y1) * 0.5f);

    float hx ((b.x1 - b.x0) * 0.5f);
    float hy ((b.y1 - b.y0) * 0.5f);

    // Keep these in the order expected by the quad intersection code: top
    // left/right followed by bottom left/right. There is no reason to reorder
    // them again after doing the spatial transform.
    //
    const vec2 corner[4] {{-hx, -hy}, {hx, -hy}, {-hx, hy}, {hx, hy}};

    // An element outside scene capacity has no resolved spatial placement.
    // Identity is the useful answer in that case since it leaves the frame
    // rectangle where layout put it.
    //
    const transform& w (i < s->capacity ? s->world[i] : transform_identity);

    for (uint32_t k (0); k != 4; ++k)
    {
      // The corner is relative to the element center here. Apply the spatial
      // transform in that local coordinate system and add the layout center
      // back only after it has been placed.
      //
      vec3 p {corner[k].x, corner[k].y, 0.0f};

      p = rotate (w.rotation, p * w.scale) + w.position;

      out[k] = vec3 {p.x + cx, p.y + cy, p.z};
    }
  }
}
