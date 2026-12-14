#pragma once

#include <cmath>

#include <libcanvas/types.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Composition algebra.
  //
  // This is the small bit of algebra used to carry positions and orientations
  // through the rest of canvas. Keep these types as plain float aggregates.
  // In particular, there is no hidden initialization or ownership associated
  // with copying one of them and arrays have the layout that the code using
  // them expects.
  //
  // There are a few conventions worth stating here since mixing any of them
  // usually produces something that is almost correct and therefore rather
  // unpleasant to find.
  //
  // The vertical axis grows downwards, as it does in surface coordinates.
  // Depth grows away from the viewer and projection maps it to [0, 1].
  //
  // Matrices are stored by column. This is also the representation sent to
  // the shader, so there is no transpose or other representation change at
  // that boundary.
  //
  // Finally, composition follows the usual matrix convention: in a * b, b is
  // applied first.
  //
  struct vec2
  {
    float x;
    float y;
  };

  struct vec3
  {
    float x;
    float y;
    float z;
  };

  struct vec4
  {
    float x;
    float y;
    float z;
    float w;
  };

  // Besides catching an accidental layout change, these are useful
  // assumptions for code that treats a contiguous array of these values as
  // contiguous scalar data.
  //
  static_assert (sizeof (vec2) == 8);
  static_assert (sizeof (vec3) == 12);
  static_assert (sizeof (vec4) == 16);

  // vec2
  //

  constexpr vec2
  operator+ (vec2 a, vec2 b) noexcept
  {
    return vec2 {a.x + b.x, a.y + b.y};
  }

  constexpr vec2
  operator- (vec2 a, vec2 b) noexcept
  {
    return vec2 {a.x - b.x, a.y - b.y};
  }

  constexpr vec2
  operator* (vec2 a, float s) noexcept
  {
    return vec2 {a.x * s, a.y * s};
  }

  constexpr float
  dot (vec2 a, vec2 b) noexcept
  {
    return a.x * b.x + a.y * b.y;
  }

  // vec3
  //

  constexpr vec3
  operator+ (vec3 a, vec3 b) noexcept
  {
    return vec3 {a.x + b.x, a.y + b.y, a.z + b.z};
  }

  constexpr vec3
  operator- (vec3 a, vec3 b) noexcept
  {
    return vec3 {a.x - b.x, a.y - b.y, a.z - b.z};
  }

  constexpr vec3
  operator- (vec3 a) noexcept
  {
    return vec3 {-a.x, -a.y, -a.z};
  }

  constexpr vec3
  operator* (vec3 a, float s) noexcept
  {
    return vec3 {a.x * s, a.y * s, a.z * s};
  }

  // This is component-wise multiplication. We use it principally for scale,
  // where each axis is meant to be multiplied independently.
  //
  constexpr vec3
  operator* (vec3 a, vec3 b) noexcept
  {
    return vec3 {a.x * b.x, a.y * b.y, a.z * b.z};
  }

  constexpr float
  dot (vec3 a, vec3 b) noexcept
  {
    return a.x * b.x + a.y * b.y + a.z * b.z;
  }

  constexpr vec3
  cross (vec3 a, vec3 b) noexcept
  {
    return vec3 {a.y * b.z - a.z * b.y,
                 a.z * b.x - a.x * b.z,
                 a.x * b.y - a.y * b.x};
  }

  inline float
  length (vec3 a) noexcept
  {
    // dot(a,a) is the squared length, so only pay for the square root in the
    // operation that actually promises a length.
    //
    return std::sqrtf (dot (a, a));
  }

  inline vec3
  normalize (vec3 a) noexcept
  {
    // Keep the squared length here. We only need its reciprocal square root
    // and computing length(a) first would throw away that useful form.
    //
    float n (dot (a, a));

    // There is no direction to preserve if all components are zero. Return
    // the zero vector in that case. This is especially useful for the callers
    // that construct a direction from two coincident points: the degeneracy
    // remains visible as zero instead of becoming NaN and spreading through
    // subsequent arithmetic.
    //
    return n > 0.0f ? a * (1.0f / std::sqrtf (n)) : vec3 {0.0f, 0.0f, 0.0f};
  }

  constexpr vec3
  lerp (vec3 a, vec3 b, float t) noexcept
  {
    // Write this as a + (b-a)t. Apart from being the form normally useful to
    // the caller, it preserves the endpoints directly for t equal to zero or
    // one.
    //
    return vec3 {a.x + (b.x - a.x) * t,
                 a.y + (b.y - a.y) * t,
                 a.z + (b.z - a.z) * t};
  }

  // vec4
  //

  constexpr vec4
  operator+ (vec4 a, vec4 b) noexcept
  {
    return vec4 {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w};
  }

  constexpr vec4
  operator* (vec4 a, float s) noexcept
  {
    return vec4 {a.x * s, a.y * s, a.z * s, a.w * s};
  }

  constexpr float
  dot (vec4 a, vec4 b) noexcept
  {
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
  }

  // A rotation.
  //
  // We keep rotations as quaternions while composing them. Four floats are
  // enough and multiplication keeps the representation close to unit length
  // without accumulating the orthogonality error of repeatedly multiplying
  // matrices. w is the scalar part.
  //
  struct quat
  {
    float x;
    float y;
    float z;
    float w;
  };

  static_assert (sizeof (quat) == 16);

  constexpr quat quat_identity {0.0f, 0.0f, 0.0f, 1.0f};

  // Compose two rotations. As with matrices, a * b means that b is applied
  // first and a second.
  //
  constexpr quat
  operator* (quat a, quat b) noexcept
  {
    // This is the Hamilton product written out in scalar/vector component
    // form. Keep it here instead of converting through matrices since this is
    // the representation in which rotations are accumulated.
    //
    return quat {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                 a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                 a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                 a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
  }

  inline quat
  normalize (quat q) noexcept
  {
    // As for vec3, keep the norm squared until we know that there is
    // something to normalize.
    //
    float n (q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);

    // A zero quaternion describes no usable rotation. Identity is the useful
    // neutral value here since callers can continue composing it without
    // manufacturing an invalid rotation.
    //
    if (n <= 0.0f)
      return quat_identity;

    float s (1.0f / std::sqrtf (n));

    return quat {q.x * s, q.y * s, q.z * s, q.w * s};
  }

  // Return the inverse of a unit quaternion, which is its conjugate.
  //
  // Rotations constructed by the helpers here are kept at unit length, so
  // undoing one only requires changing the sign of its vector part.
  //
  constexpr quat
  conjugate (quat q) noexcept
  {
    return quat {-q.x, -q.y, -q.z, q.w};
  }

  inline quat
  quat_axis_angle (vec3 axis, float radians) noexcept
  {
    // The quaternion form uses a unit axis. Normalize it here so callers can
    // naturally pass whatever direction they already have without having to
    // duplicate this step.
    //
    vec3 a (normalize (axis));

    // Quaternion rotation uses the half-angle. The vector part is the axis
    // multiplied by sin(angle/2), while the scalar part is cos(angle/2).
    //
    // Note that a zero axis consequently leaves the vector part at zero. For
    // a meaningful non-zero angle the caller is expected to provide a
    // direction.
    //
    float h (radians * 0.5f);
    float s (std::sinf (h));

    return quat {a.x * s, a.y * s, a.z * s, std::cosf (h)};
  }

  // Rotate a vector by q.
  //
  inline vec3
  rotate (quat q, vec3 v) noexcept
  {
    // Expanding q * (v,0) * conjugate(q) and collecting terms gives the two
    // cross products below:
    //
    //   t = 2 (u x v)
    //   v' = v + w t + u x t
    //
    // where u is the vector part of q. This is the useful form when there is
    // one vector to rotate since there is no temporary matrix to construct.
    //
    // The expansion assumes q is a unit quaternion, which is the invariant
    // maintained by the rotation constructors and interpolation below.
    //
    vec3 u {q.x, q.y, q.z};
    vec3 t (cross (u, v) * 2.0f);

    return v + t * q.w + cross (u, t);
  }

  // Interpolate between two rotations along the shortest arc.
  //
  inline quat
  slerp (quat a, quat b, float t) noexcept
  {
    // A quaternion and its negation describe the same orientation. They are
    // opposite points in quaternion space though, so interpolating the raw
    // values can otherwise choose the long way around.
    //
    // The dot product tells us which representation of b is nearer to a. Flip
    // b when it is negative and the interpolation stays on the short arc.
    //
    float d (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
    float s (d < 0.0f ? -1.0f : 1.0f);

    // We use normalized linear interpolation here. Once b has been moved to
    // the near side, normalizing the chord back onto the unit sphere follows
    // the same great-circle arc as spherical interpolation. Its angular speed
    // is slightly non-uniform, which is fine for the short interface motions
    // this is used for and saves the trigonometric work of the spherical
    // formula.
    //
    // Normalize at the end since the linear combination itself is generally
    // no longer a unit quaternion.
    //
    return normalize (quat {a.x + (b.x * s - a.x) * t,
                            a.y + (b.y * s - a.y) * t,
                            a.z + (b.z * s - a.z) * t,
                            a.w + (b.w * s - a.w) * t});
  }

  // A four by four matrix stored by column.
  //
  // c[i] is the i-th column. In particular, c[3] contains the translation
  // of an affine transform. The representation is also the one consumed by
  // the renderer, so a mat4 can cross that boundary as sixteen floats
  // unchanged.
  //
  struct mat4
  {
    vec4 c[4];
  };

  static_assert (sizeof (mat4) == 64);

  constexpr mat4 mat4_identity {{{1.0f, 0.0f, 0.0f, 0.0f},
                                 {0.0f, 1.0f, 0.0f, 0.0f},
                                 {0.0f, 0.0f, 1.0f, 0.0f},
                                 {0.0f, 0.0f, 0.0f, 1.0f}}};

  constexpr mat4
  operator* (const mat4& a, const mat4& b) noexcept
  {
    mat4 r {};

    // Think of multiplication one result column at a time. Column i of a*b is
    // simply a multiplied by column i of b. Since a is itself stored as four
    // columns, multiplying it by a vector is the weighted sum below.
    //
    // Keeping the operation in this form matches the storage directly and
    // also makes the composition order explicit: every column of b is
    // transformed by a.
    //
    for (uint32_t i (0); i != 4; ++i)
    {
      const vec4& v (b.c[i]);

      r.c[i] = a.c[0] * v.x +
               a.c[1] * v.y +
               a.c[2] * v.z +
               a.c[3] * v.w;
    }

    return r;
  }

  constexpr vec4
  operator* (const mat4& m, vec4 v) noexcept
  {
    // With column storage, multiplying by a column vector is the sum of the
    // matrix columns weighted by the corresponding vector component. Spell it
    // that way so this operation agrees visibly with the matrix
    // multiplication above.
    //
    return m.c[0] * v.x +
           m.c[1] * v.y +
           m.c[2] * v.z +
           m.c[3] * v.w;
  }

  constexpr vec3
  transform_point (const mat4& m, vec3 p) noexcept
  {
    // A point has homogeneous w equal to one, which is what causes the fourth
    // matrix column to contribute its translation.
    //
    // This helper is for affine transforms, so w remains one and there is no
    // perspective divide to perform here. Projection code keeps the vec4
    // until that divide is actually needed.
    //
    vec4 r (m * vec4 {p.x, p.y, p.z, 1.0f});

    return vec3 {r.x, r.y, r.z};
  }

  constexpr vec3
  transform_direction (const mat4& m, vec3 d) noexcept
  {
    // A direction has homogeneous w equal to zero. This drops the translation
    // column while keeping the linear part of the transform: a direction
    // differs from a point here only in not being translated.
    //
    vec4 r (m * vec4 {d.x, d.y, d.z, 0.0f});

    return vec3 {r.x, r.y, r.z};
  }

  constexpr mat4
  mat4_translation (vec3 t) noexcept
  {
    // Translation lives in the fourth column for the column-vector convention
    // used above. Start from identity so the linear part remains unchanged.
    //
    mat4 r (mat4_identity);

    r.c[3] = vec4 {t.x, t.y, t.z, 1.0f};

    return r;
  }

  constexpr mat4
  mat4_scale (vec3 s) noexcept
  {
    // Scaling the three basis columns independently amounts to placing the
    // scale on the diagonal. The homogeneous component remains one.
    //
    mat4 r (mat4_identity);

    r.c[0].x = s.x;
    r.c[1].y = s.y;
    r.c[2].z = s.z;

    return r;
  }

  inline mat4
  mat4_rotation (quat q) noexcept
  {
    // Do not make callers maintain the unit-length precondition of the
    // quaternion-to-matrix formula. Normalizing here also keeps small drift
    // accumulated by repeated quaternion multiplication from turning into
    // scale in the resulting matrix.
    //
    quat n (normalize (q));

    // Cache the products that occur more than once in the expansion. Besides
    // avoiding repeated multiplication, these names make the correspondence
    // with the usual quaternion rotation formula easier to see below.
    //
    float xx (n.x * n.x), yy (n.y * n.y), zz (n.z * n.z);
    float xy (n.x * n.y), xz (n.x * n.z), yz (n.y * n.z);
    float wx (n.w * n.x), wy (n.w * n.y), wz (n.w * n.z);

    mat4 r (mat4_identity);

    // This is the unit-quaternion rotation matrix written in our column-major
    // representation. Pay attention to the signs around the mixed terms: they
    // follow from the composition convention used by rotate() and
    // operator*().
    //
    // Leave the fourth row and column as identity so the result is an affine
    // rotation with no translation.
    //
    r.c[0] = vec4 {1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz),
                   2.0f * (xz - wy), 0.0f};

    r.c[1] = vec4 {2.0f * (xy - wz), 1.0f - 2.0f * (xx + zz),
                   2.0f * (yz + wx), 0.0f};

    r.c[2] = vec4 {2.0f * (xz + wy), 2.0f * (yz - wx),
                   1.0f - 2.0f * (xx + yy), 0.0f};

    return r;
  }

  // Invert a transform made from a rotation, uniform scale, and translation.
  //
  // This restriction is part of the interface. Every transform that needs
  // this operation has that form, which lets the implementation use the
  // transpose of the basis instead of carrying a general 4 by 4 inverse
  // through this library.
  //
  LIBCANVAS_SYMEXPORT mat4
  mat4_inverse_rigid (const mat4&) noexcept;

  // Construct the world-to-view transform for an eye looking at at.
  //
  // up supplies the orientation around the viewing direction. With canvas
  // coordinates increasing downwards, a vector pointing down the screen is
  // the natural up direction for this coordinate system.
  //
  LIBCANVAS_SYMEXPORT mat4
  mat4_look_at (vec3 eye, vec3 at, vec3 up) noexcept;

  // Construct a perspective projection with depth in [0, 1].
  //
  // fov is the vertical field of view in radians. Positive z points away
  // from the viewer, consistently with mat4_look_at().
  //
  LIBCANVAS_SYMEXPORT mat4
  mat4_perspective (float fov,
                    float aspect,
                    float near_plane,
                    float far_plane) noexcept;

  // Construct an orthographic projection over the supplied surface rectangle
  // with depth in [0, 1].
  //
  // top is the smaller vertical coordinate and bottom the larger one, as
  // they are in the rest of the interface. The projection consequently keeps
  // the surface orientation unchanged.
  //
  LIBCANVAS_SYMEXPORT mat4
  mat4_orthographic (float left,
                     float top,
                     float right,
                     float bottom,
                     float near_plane,
                     float far_plane) noexcept;
}
