#include <libcanvas/ray.hxx>

using namespace std;

namespace canvas
{
  ray
  camera_ray (const camera& c, float x, float y, float w, float h) noexcept
  {
    if (c.kind == camera_orthographic)
    {
      // With an orthographic camera the position on the view changes the ray
      // origin while its direction stays the same. Construct both in camera
      // space and then transform them into the scene.
      //
      // Note that a zero span is useful as the zero-initialized/default case,
      // so treat it as one instead of collapsing all the origins onto the
      // depth axis.
      //
      float s (c.span != 0.0f ? c.span : 1.0f);

      vec3 o {x * s, y * s, c.near_plane};
      vec3 d {0.0f, 0.0f, 1.0f};

      // The origin is a point and thus gets both rotation and translation.
      // The direction only gets the camera rotation.
      //
      return ray {rotate (c.orientation, o) + c.position,
                  rotate (c.orientation, d)};
    }

    // For perspective we need the direction from the camera position through
    // the corresponding point on the view plane. First convert the point into
    // the camera-local view coordinates.
    //
    // A zero-sized surface can happen while a window is being brought up (or
    // down). There isn't anything particularly useful to project in this case
    // but producing the center ray is preferable to introducing infinities
    // into the scene code.
    //
    float aspect (h != 0.0f ? w / h : 1.0f);
    float t (tanf (c.fov * 0.5f));

    float nx ((w != 0.0f ? (x / w) * 2.0f - 1.0f : 0.0f) * t * aspect);
    float ny ((h != 0.0f ? (y / h) * 2.0f - 1.0f : 0.0f) * t);

    // At unit depth (nx,ny) is the point on the view plane. Rotate this
    // direction with the camera and normalize it since ray parameters are
    // expected to be in terms of this direction.
    //
    return ray {c.position,
                normalize (rotate (c.orientation, vec3 {nx, ny, 1.0f}))};
  }

  float
  ray_plane (const ray& r, vec3 point, vec3 normal) noexcept
  {
    // First see how much the ray moves in the direction of the plane normal.
    // If this is (close enough to) zero, then the ray is parallel to the
    // plane and there is no single intersection for us to return.
    //
    float d (dot (normal, r.direction));

    if (d > -1e-6f && d < 1e-6f)
      return -1.0f;

    // Project the distance from the ray origin to the plane onto the same
    // normal. Note that the normal doesn't have to be normalized since its
    // length is present in both terms.
    //
    // Leave a negative result alone here. Some callers may care about the
    // plane behind the ray while the hit tests below simply reject it.
    //
    return dot (normal, point - r.origin) / d;
  }

  float
  ray_quad (const ray& r, const vec3 q[4], float* u, float* v) noexcept
  {
    // Treat the first corner as the origin and the next two as the two axes
    // of the quad. element_quad() produces the fourth corner from the same
    // frame, so we don't need q[3] to recover the local coordinates.
    //
    vec3 e0 (q[1] - q[0]);
    vec3 e1 (q[2] - q[0]);

    // First intersect the plane containing the quad. There is no need to
    // normalize the cross product since ray_plane() doesn't require a unit
    // normal.
    //
    vec3 n (cross (e0, e1));

    float t (ray_plane (r, q[0], n));

    // This also catches the parallel case from ray_plane(). An intersection
    // behind the origin isn't a ray hit.
    //
    if (t < 0.0f)
      return -1.0f;

    // Now express the intersection relative to the first corner. What we want
    // are a and b in:
    //
    //   p = a * e0 + b * e1
    //
    // Besides telling us whether the point is inside the quad, these are the
    // local coordinates we return to the caller.
    //
    vec3 p (r.origin + r.direction * t - q[0]);

    float d00 (dot (e0, e0));
    float d01 (dot (e0, e1));
    float d11 (dot (e1, e1));

    float dp0 (dot (p, e0));
    float dp1 (dot (p, e1));

    // Solve the two-coordinate system. Bail out if the two edges no longer
    // span an area. This can happen, for example, when placement collapses an
    // element along one of its axes.
    //
    float det (d00 * d11 - d01 * d01);

    if (det > -1e-12f && det < 1e-12f)
      return -1.0f;

    float k (1.0f / det);

    float a ((d11 * dp0 - d01 * dp1) * k);
    float b ((d00 * dp1 - d01 * dp0) * k);

    // Both coordinates have to fall on the element. Keep the boundary
    // inclusive since a point on an edge still belongs to the element.
    //
    if (a < 0.0f || a > 1.0f || b < 0.0f || b > 1.0f)
      return -1.0f;

    *u = a;
    *v = b;

    return t;
  }

  uint32_t
  scene_hit_test (const scene* s,
                  const frame* f,
                  const ray& r,
                  uint32_t accepts,
                  float* u,
                  float* v) noexcept
  {
    // Keep the candidate coordinates locally since we may replace the
    // candidate several times as we walk the paint order. Zero also gives the
    // caller a well-defined pair of coordinates if nothing is hit.
    //
    uint32_t best (no_index);

    uint32_t n (f->element_count);

    float bu (0.0f), bv (0.0f);

    // Element zero is the root and isn't something the user can hit, so start
    // with the first element that was actually appended to it.
    //
    for (uint32_t i (1); i < n; ++i)
    {
      // Do the cheap frame-data checks before constructing the scene quad. In
      // particular, accepts is a set of required flags rather than a choice
      // of flags, so all of its bits have to be present.
      //
      if (f->visible[i] == 0 || (f->flags[i] & accepts) != accepts)
        continue;

      vec3 q[4];

      element_quad (s, f, i, q);

      float qu (0.0f), qv (0.0f);

      // We don't pick the nearest intersection here. Elements are visited in
      // construction order which is also paint order, and later elements
      // cover earlier ones. So simply replacing the previous hit gives us the
      // element the user actually sees at this point.
      //
      if (ray_quad (r, q, &qu, &qv) >= 0.0f)
      {
        best = i;
        bu   = qu;
        bv   = qv;
      }
    }

    // Publish the coordinates of the winning element only after the walk is
    // complete.
    //
    *u = bu;
    *v = bv;

    return best;
  }
}
