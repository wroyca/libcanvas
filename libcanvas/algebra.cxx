#include <libcanvas/algebra.hxx>

using namespace std;

namespace canvas
{
  mat4
  mat4_inverse_rigid (const mat4& m) noexcept
  {
    // We can get away with a considerably cheaper inverse here because
    // the caller promises us a rigid transform with uniform scale. In
    // particular, the first three columns are the basis vectors and
    // they are perpendicular and all have the same length.
    //
    // For such a matrix the inverse of the 3 by 3 part is its transpose
    // with the scale removed. Since the scale is already present in
    // each basis vector, what we actually need to divide by is its
    // squared length. That is, we can pick the first column and under
    // the above assumption, any of the three would give us the same
    // value.
    //
    // Note also that using the squared length directly is convenient
    // here since there is no reason to compute the scale itself with
    // sqrt() only to square it again.
    //
    float s2 (m.c[0].x * m.c[0].x +
              m.c[0].y * m.c[0].y +
              m.c[0].z * m.c[0].z);

    // A zero scale is singular. There is not much useful we can do with such
    // a transform, but producing zero here keeps the result finite and is
    // more useful to the caller than letting a division by zero spread
    // infinities through the rest of the matrix.
    //
    float k (s2 > 0.0f ? 1.0f / s2 : 0.0f);

    mat4 r (mat4_identity);

    // Transpose the basis and remove the scale at the same time. It is easy
    // to get turned around reading this because matrices are stored by
    // column: each result column below is consequently assembled from one
    // component of all three input columns.
    //
    r.c[0] = vec4 {m.c[0].x * k, m.c[1].x * k, m.c[2].x * k, 0.0f};
    r.c[1] = vec4 {m.c[0].y * k, m.c[1].y * k, m.c[2].y * k, 0.0f};
    r.c[2] = vec4 {m.c[0].z * k, m.c[1].z * k, m.c[2].z * k, 0.0f};

    // Now for the translation. If the original transform first applies A and
    // then adds t, its inverse has to apply A^-1 to the negated translation.
    // We have A^-1 in r already, so apply it to -t here.
    //
    // Keep this spelled out instead of going through the general
    // matrix/vector machinery. Besides being a small operation, this makes it
    // clear that we are only dealing with the affine 3 by 3 part.
    //
    vec3 t {m.c[3].x, m.c[3].y, m.c[3].z};

    r.c[3] = vec4 {-(r.c[0].x * t.x +
                     r.c[1].x * t.y +
                     r.c[2].x * t.z),

                   -(r.c[0].y * t.x +
                     r.c[1].y * t.y +
                     r.c[2].y * t.z),

                   -(r.c[0].z * t.x +
                     r.c[1].z * t.y +
                     r.c[2].z * t.z),

                   1.0f};

    return r;
  }

  mat4
  mat4_look_at (vec3 eye, vec3 at, vec3 up) noexcept
  {
    // Build the camera basis first. Forward points from the eye towards the
    // point being looked at. We use positive z for forward, so there is no
    // negation here as there is in the usual right-handed OpenGL form of this
    // matrix.
    //
    vec3 f (normalize (at - eye));

    // up tells us which way the camera should be standing, though it does
    // not have to already be perpendicular to forward. Crossing it with
    // forward gives us the right vector and normalizing that gets rid of
    // whatever length the caller supplied with up.
    //
    // This does assume that up is not parallel to f. There is no unique
    // camera orientation in that case, so dealing with it here would amount
    // to inventing an orientation for the caller.
    //
    vec3 r (normalize (cross (up, f)));

    // Reconstruct up from the two vectors we now know are perpendicular.
    // Apart from completing the basis, this also removes any forward
    // component that may have been present in the original up argument.
    //
    vec3 u (cross (f, r));

    mat4 m (mat4_identity);

    // We are constructing a world-to-view transform. This is the part that is
    // worth looking at twice if the storage convention is changed: r, u, and
    // f form the rows of the logical matrix, while mat4 stores columns. Hence
    // the components appear transposed below.
    //
    m.c[0] = vec4 {r.x, u.x, f.x, 0.0f};
    m.c[1] = vec4 {r.y, u.y, f.y, 0.0f};
    m.c[2] = vec4 {r.z, u.z, f.z, 0.0f};

    // The basis above only changes orientation and still leaves the camera at
    // the origin. Move the world by -eye as part of the same transform.
    // Taking the dot product with each basis vector gives us that translation
    // already expressed in view coordinates.
    //
    // One useful way of checking this code is to substitute eye as the
    // input point: all three resulting coordinates become zero.
    //
    m.c[3] = vec4 {-dot (r, eye),
                   -dot (u, eye),
                   -dot (f, eye),
                   1.0f};

    return m;
  }

  mat4
  mat4_perspective (float fov,
                    float aspect,
                    float near_plane,
                    float far_plane) noexcept
  {
    // fov is the vertical field of view. The half-angle is what relates the
    // distance from the eye to the half-height of the visible frustum, so its
    // reciprocal tangent is the scale that takes that half-height to one
    // after the perspective divide.
    //
    // The horizontal scale follows from the aspect ratio. Thus there is no
    // separate horizontal field-of-view calculation hiding here.
    //
    float t (1.0f / tanf (fov * 0.5f));

    mat4 m {};

    m.c[0] = vec4 {t / aspect, 0.0f, 0.0f, 0.0f};
    m.c[1] = vec4 {0.0f, t, 0.0f, 0.0f};

    // The slightly less obvious part is depth. We use positive z in front of
    // the camera and a zero-to-one depth interval. We therefore want the near
    // plane to become zero and the far plane to become one after the
    // homogeneous divide.
    //
    // Setting the w component to z gives us the perspective divide. The two
    // coefficients below are then the solution that puts those two planes at
    // the required depth values:
    //
    //   z' = far_plane / (far_plane - near_plane) * z
    //        - far_plane * near_plane / (far_plane - near_plane)
    //
    // followed by division by w = z.
    //
    // We keep the convention explicit here since changing either the
    // handedness or the depth interval changes these signs and coefficients.
    // A matrix with the wrong convention can still produce an image that
    // looks vaguely plausible while depth testing is completely wrong.
    //
    m.c[2] = vec4 {0.0f, 0.0f, far_plane / (far_plane - near_plane), 1.0f};

    m.c[3] = vec4 {0.0f,
                   0.0f,
                   -(far_plane * near_plane) / (far_plane - near_plane),
                   0.0f};

    return m;
  }

  mat4
  mat4_orthographic (float left,
                     float top,
                     float right,
                     float bottom,
                     float near_plane,
                     float far_plane) noexcept
  {
    // This one is just a remapping of the supplied box. Keep the extents
    // around since both the scale and translation need them. Naming them also
    // makes the convention below easy to see.
    //
    float w (right - left);
    float h (bottom - top);
    float d (far_plane - near_plane);

    mat4 m (mat4_identity);

    // Map x and y to [-1, 1]. Depth follows the same convention as the
    // perspective matrix above and maps to [0, 1].
    //
    // Notice that h is 'bottom - top'. Canvas coordinates grow downwards, so
    // this maps top to -1 and bottom to +1 without having to introduce
    // another sign later.
    //
    // Treat a collapsed extent as zero scale. Such a projection is
    // degenerate, of course, though keeping the matrix finite makes failure
    // considerably less surprising than a division by zero here.
    //
    m.c[0].x = w != 0.0f ? 2.0f / w : 0.0f;
    m.c[1].y = h != 0.0f ? 2.0f / h : 0.0f;
    m.c[2].z = d != 0.0f ? 1.0f / d : 0.0f;

    // Scaling gets the size of each interval right; now shift it into place.
    // For x and y we subtract the center of the interval before scaling,
    // which gives the first two expressions below. Depth starts at zero, so
    // shifting the near plane to the origin gives -near_plane/d.
    //
    // As above, keep the zero-extent case consistent with the corresponding
    // scale. There is no meaningful projection in that direction, but there
    // is also no reason for this helper to manufacture an infinity.
    //
    m.c[3] = vec4 {w != 0.0f ? -(right + left) / w : 0.0f,
                   h != 0.0f ? -(bottom + top) / h : 0.0f,
                   d != 0.0f ? -near_plane / d : 0.0f,
                   1.0f};

    return m;
  }
}
