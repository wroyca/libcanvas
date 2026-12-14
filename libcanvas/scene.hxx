#pragma once

#include <libcanvas/draw.hxx>
#include <libcanvas/frame.hxx>
#include <libcanvas/geometry.hxx>

#include <libcanvas/algebra.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Space.
  //
  // Layout gives an element its rectangle. The scene adds the placement of
  // that rectangle in space.
  //
  // Placements follow the frame hierarchy. A transform attached to a child is
  // relative to its parent, and resolving the scene composes those transforms
  // down the same parent-before-child order used elsewhere by the frame.
  // Since a parent always has a lower index than its descendants, the world
  // placements can be produced with one forward pass over the arrays.
  //
  // Note that placement is optional per element. An element with no transform
  // simply inherits the world transform of its parent. If no element is
  // explicitly placed, the resolved scene is the same planar interface that
  // layout produced.
  //

  // Where an element stands relative to its parent.
  //
  // Keep this as the values the application actually manipulates. Position
  // moves the element, rotation turns it, and scale changes its size
  // uniformly. A matrix is produced only where matrix arithmetic is needed.
  //
  // This representation is also what makes interpolation useful. Motion can
  // interpolate each part according to what that part means without having to
  // recover a placement from a matrix afterwards.
  //
  struct transform
  {
    vec3  position;
    quat  rotation;
    float scale;
  };

  static_assert (sizeof (transform) == 32);

  // The ordinary planar placement. Besides being useful as a default,
  // identity is what an element inherits when nothing in its ancestor chain
  // has been placed.
  //
  constexpr transform transform_identity {{0.0f, 0.0f, 0.0f},
                                          quat_identity,
                                          1.0f};

  // Produce the matrix that performs this transform.
  //
  // This is kept as an explicit conversion since the scene itself works with
  // transform throughout. Code that needs a matrix asks for one at the point
  // where matrix form becomes useful.
  //
  LIBCANVAS_SYMEXPORT mat4
  transform_matrix (const transform&) noexcept;

  // Compose two placements.
  //
  // b happens first and a happens afterwards. In scene terms this means that
  // b is the child's local placement and a is the already-resolved placement
  // of its parent.
  //
  LIBCANVAS_SYMEXPORT transform
  transform_compose (const transform& a, const transform& b) noexcept;

  // Produce the placement that undoes the supplied one.
  //
  LIBCANVAS_SYMEXPORT transform
  transform_inverse (const transform&) noexcept;

  // Interpolate between two placements.
  //
  // Position and scale follow their straight interpolation. Rotation follows
  // the quaternion interpolation used by the spatial algebra. Keeping that
  // operation on transform means callers do not have to interpolate matrices
  // and deal with the invalid intermediate transforms that would result.
  //
  // Note that the interpolation parameter is passed through as supplied. Code
  // that wants it restricted to the interval between the endpoints should do
  // so before calling this function.
  //
  LIBCANVAS_SYMEXPORT transform
  transform_lerp (const transform& a, const transform& b, float t) noexcept;

  // Spatial state for one frame.
  //
  // The arrays use frame element indices directly. local contains the
  // placements supplied while the frame is being built, and world contains
  // their resolved form after composition through the hierarchy.
  //
  // Keep this storage beside frame. A frame remains the ordinary layout and
  // drawing representation, while scene is only present for code that needs
  // spatial placement.
  //
  struct scene
  {
    transform* local;
    transform* world;

    // Rendering needs the resolved placement in the layout expected by draw
    // generation. Keep a separate array instead of relying on type-punning
    // between transform and placement, even though both currently contain the
    // same eight floats.
    //
    // scene_resolve() is already writing the resolved transform, so producing
    // the drawing record in the same pass costs one additional store and
    // keeps the two representations synchronized at a single point.
    //
    placement* drawn;

    // A local transform is meaningful only when its corresponding byte is set
    // for the current frame. This lets scene_begin() forget old placements by
    // clearing one byte per used element instead of clearing the considerably
    // larger transform array.
    //
    // It also gives resolution a cheap common path: an unplaced element
    // simply inherits its parent's world transform.
    //
    uint8_t* placed;

    // All arrays above have this many entries.
    //
    uint32_t capacity;

    // One past the highest element for which set_transform() supplied local
    // state during the current frame. Bytes in placed[] beyond this point do
    // not belong to the current frame and must not be inspected as such.
    //
    uint32_t count;
  };

  // Reserve scene storage for at most capacity frame elements.
  //
  // All scene arrays are reserved together and use the same element index.
  // Return false if the reservation fails, in which case the scene is empty
  // and suitable for destruction or another creation attempt.
  //
  LIBCANVAS_SYMEXPORT bool
  scene_create (scene*, uint32_t capacity) noexcept;

  // Release all storage owned by the scene and return it to the empty state.
  //
  LIBCANVAS_SYMEXPORT void
  scene_destroy (scene*) noexcept;

  // Start collecting placements for another frame.
  //
  // Existing transform bytes are left alone. Only their validity is cleared,
  // since an unset entry is never read as local state. So the cost of
  // beginning a frame follows the range that was actually touched previously.
  //
  LIBCANVAS_SYMEXPORT void
  scene_begin (scene*) noexcept;

  // Place an element relative to its parent.
  //
  inline void
  set_transform (scene* s, uint32_t i, const transform& t) noexcept
  {
    // Scene storage uses the frame element index directly, so there is
    // nowhere to put an element outside the reserved range.
    //
    LIBCANVAS_PRE (i < s->capacity);

    s->local[i]  = t;
    s->placed[i] = 1;

    // count bounds the part of placed[] that belongs to this frame. Keep it
    // one past the highest written index so callers may set transforms
    // sparsely without having to maintain a separate list of placed elements.
    //
    if (i >= s->count)
      s->count = i + 1;
  }

  // Resolve local placements into world placements.
  //
  // The frame topology makes this a forward sweep. When element i is reached,
  // its parent's world transform is already final and can be composed
  // directly with local[i].
  //
  // An element without local state inherits that final parent transform. In
  // an ordinary interface most elements have no local placement at all, so
  // most take this path.
  //
  LIBCANVAS_SYMEXPORT void
  scene_resolve (scene*, const frame*) noexcept;

  // Return the rendering form of the resolved placements.
  //
  // The returned array is indexed by frame element index and is produced by
  // scene_resolve() from the same world transforms exposed through the rest
  // of the spatial code.
  //
  inline const placement*
  scene_placements (const scene* s) noexcept
  {
    return s->drawn;
  }

  // Fold the planar part of a resolved scene back into frame geometry.
  //
  // Layout and hit testing already consume bounds and clip arrays. Applying
  // planar placement there means translation and uniform scale reach those
  // consumers without giving either subsystem a second geometry
  // representation to understand.
  //
  // Rotation cannot be represented by an axis-aligned rect once the element
  // turns away from its original orientation. Such rotations remain in the
  // scene and we return how many were encountered. The caller can then
  // decide whether the resulting frame still needs spatial treatment.
  //
  // Note that changing bounds also changes the clipping inherited by
  // descendants. The implementation therefore rebuilds that derived state
  // after applying the placements.
  //
  LIBCANVAS_SYMEXPORT uint32_t
  scene_apply_planar (const scene*, frame*) noexcept;

  // Produce the four spatial corners of an element.
  //
  // The frame rectangle supplies the unplaced width and height. The resolved
  // scene transform is then applied about the rectangle center, which keeps a
  // rotation centered on the element itself.
  //
  // This is the geometry needed once an axis-aligned rectangle is no longer
  // enough to describe where the element ended up.
  //
  LIBCANVAS_SYMEXPORT void
  element_quad (const scene*,
                const frame*,
                uint32_t element,
                vec3 out[4]) noexcept;
}
