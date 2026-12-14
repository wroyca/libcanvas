#include <libcanvas/camera.hxx>

using namespace std;

namespace canvas
{
  camera
  camera_default (float width, float height) noexcept
  {
    camera c {};

    c.kind = camera_orthographic;

    // The default camera changes nothing. With the camera at the origin and
    // the identity orientation, camera_view() below produces the identity
    // matrix and an ordinary two-dimensional frame goes through without
    // acquiring a spatial transform simply because cameras exist.
    //
    c.position    = vec3 {0.0f, 0.0f, 0.0f};
    c.orientation = quat_identity;

    c.span = 1.0f;

    // This is unused by the orthographic camera. Still give it a sensible
    // value so that switching the kind is enough to get a usable perspective
    // camera during experimentation.
    //
    c.fov = 1.0472f; // Sixty degrees.

    // The interface itself lives around z == 0 but spatial placement is
    // allowed to move parts of it on either side of that plane. Give it a
    // depth range comparable to the surface size so the default does not
    // start clipping as soon as somebody tilts a layer.
    //
    // Use the larger dimension since there is no useful reason for the amount
    // of available depth to depend on which way around the window happens to
    // be.
    //
    float d (width > height ? width : height);

    c.near_plane = -d;
    c.far_plane  = d;

    return c;
  }

  void
  camera_look_at (camera* c, vec3 eye, vec3 at, vec3 up) noexcept
  {
    c->position = eye;

    // We already have one place that knows how to construct a view from these
    // three vectors, so use it here as well. Besides saving another basis
    // construction, this means look-at cameras necessarily follow the same
    // handedness and axis conventions as mat4_look_at().
    //
    mat4 v (mat4_look_at (eye, at, up));

    // Now recover the rotation from the view matrix. Note that this gives us
    // the view rotation first; the camera orientation is its inverse and is
    // dealt with after the conversion.
    //
    // The somewhat unattractive branching below is the usual matrix to
    // quaternion conversion. Which expression we use depends on which
    // quaternion component can be recovered most comfortably from this
    // particular matrix. Picking the largest one also avoids dividing through
    // a component that is close to zero.
    //
    float t (v.c[0].x + v.c[1].y + v.c[2].z);

    quat q {};

    if (t > 0.0f)
    {
      // Positive trace is the common case and gives us w directly.
      //
      float s (sqrtf (t + 1.0f) * 2.0f);

      q = quat {(v.c[1].z - v.c[2].y) / s,
                (v.c[2].x - v.c[0].z) / s,
                (v.c[0].y - v.c[1].x) / s,
                0.25f * s};
    }
    else if (v.c[0].x > v.c[1].y && v.c[0].x > v.c[2].z)
    {
      // Otherwise use the largest diagonal entry. Here that is x.
      //
      float s (sqrtf (1.0f + v.c[0].x - v.c[1].y - v.c[2].z) * 2.0f);

      q = quat {0.25f * s,
                (v.c[1].x + v.c[0].y) / s,
                (v.c[2].x + v.c[0].z) / s,
                (v.c[1].z - v.c[2].y) / s};
    }
    else if (v.c[1].y > v.c[2].z)
    {
      // Same thing with y as the well-conditioned component.
      //
      float s (sqrtf (1.0f + v.c[1].y - v.c[0].x - v.c[2].z) * 2.0f);

      q = quat {(v.c[1].x + v.c[0].y) / s,
                0.25f * s,
                (v.c[2].y + v.c[1].z) / s,
                (v.c[2].x - v.c[0].z) / s};
    }
    else
    {
      // And if neither x nor y won, z did.
      //
      float s (sqrtf (1.0f + v.c[2].z - v.c[0].x - v.c[1].y) * 2.0f);

      q = quat {(v.c[2].x + v.c[0].z) / s,
                (v.c[2].y + v.c[1].z) / s,
                0.25f * s,
                (v.c[0].y - v.c[1].x) / s};
    }

    // q is the rotation that takes the world into camera space. What we keep
    // in camera is the camera's own orientation in world space, so invert it.
    // Normalize as part of the conversion since the arithmetic above need not
    // land exactly on a unit quaternion after rounding.
    //
    c->orientation = normalize (conjugate (q));
  }

  mat4
  camera_view (const camera& c) noexcept
  {
    // The camera stores its placement in the world while a view matrix has to
    // undo that placement. For a unit quaternion the inverse rotation is the
    // conjugate, which gives us the rotational part directly.
    //
    quat r (conjugate (c.orientation));

    mat4 m (mat4_rotation (r));

    // The translation needs the same inverse rotation. It is tempting to just
    // put -position into the last column, but that only works for an
    // unrotated camera. Once the camera turns, its position has to be
    // expressed in the resulting camera coordinate system as well.
    //
    vec3 t (rotate (r, -c.position));

    m.c[3] = vec4 {t.x, t.y, t.z, 1.0f};

    return m;
  }

  mat4
  camera_projection (const camera& c, float width, float height) noexcept
  {
    if (c.kind == camera_perspective)
    {
      // A zero height is possible while the native surface is being changed.
      // There is no meaningful aspect ratio in that state, but returning a
      // finite projection is considerably more useful than introducing an
      // infinity into everything downstream.
      //
      float aspect (height != 0.0f ? width / height : 1.0f);

      // Note that the default orthographic camera has a negative near plane.
      // Perspective projection cannot use that convention since its near
      // plane must be in front of the eye. Treat such a value as an unset
      // perspective near plane and use a small positive distance.
      //
      return mat4_perspective (c.fov,
                               aspect,
                               c.near_plane > 0.0f ? c.near_plane : 0.1f,
                               c.far_plane);
    }

    // span is expressed as a multiple of the surface dimensions. One
    // therefore gives us the ordinary pixel-sized projection, while
    // increasing it shows a larger portion of the composed space.
    //
    // Accept a zero-initialized span as one as well, so that an otherwise
    // valid zero-initialized orthographic camera doesn't produce a degenerate
    // projection.
    //
    float s (c.span != 0.0f ? c.span : 1.0f);

    float w (width  * s);
    float h (height * s);

    // Keep the orthographic coordinates in layout convention: the origin is
    // at the upper-left and y grows downward. With the default view a
    // rectangle produced by layout then arrives at the renderer with the same
    // coordinates.
    //
    return mat4_orthographic (0.0f, 0.0f, w, h, c.near_plane, c.far_plane);
  }

  mat4
  camera_view_projection (const camera& c, float w, float h) noexcept
  {
    // Keep this composition in one place since multiplication order is easy
    // to get wrong at call sites. A point goes through the view first and
    // through the projection second.
    //
    return camera_projection (c, w, h) * camera_view (c);
  }
}
