#pragma once

#include <libcanvas/frame.hxx>

#include <libcanvas/camera.hxx>
#include <libcanvas/scene.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Asking what is under a point once elements have been placed in space.
  //
  // For an ordinary frame this is just the familiar point-in-rectangle test.
  // Once a scene has moved or turned an element, though, its rectangle is a
  // quad in three dimensions and the surface point by itself is no longer
  // enough to test it. In that case we turn the point into a ray through the
  // camera and ask which element quad the ray crosses.
  //
  // Note that this is the scene hit-testing path. The ordinary
  // two-dimensional path stays as cheap as before; putting spatial
  // composition in the library doesn't make every pointer move pay for it.
  //
  struct ray
  {
    vec3 origin;
    vec3 direction;
  };

  // Construct the ray through a point on the camera surface.
  //
  // x and y are in the same surface coordinates as pointer input, while w and
  // h describe that surface. For a perspective camera the ray starts at the
  // camera and points through this position. For an orthographic camera the
  // position moves the origin and all the rays remain parallel.
  //
  // The returned ray is in scene coordinates, so it can be used directly with
  // the quads produced by element_quad().
  //
  LIBCANVAS_SYMEXPORT ray
  camera_ray (const camera&, float x, float y, float w, float h) noexcept;

  // Intersect a ray with an element quad.
  //
  // The corners are the two ends of the top edge followed by the two ends of
  // the bottom edge, which is the order produced by element_quad(). The first
  // corner together with q[1] and q[2] defines the local frame of the quad;
  // q[3] is the corresponding opposite corner.
  //
  // Return the distance along the ray if the intersection falls inside this
  // frame, or a negative value if it doesn't. On a hit, u and v receive the
  // position across the quad in the zero-to-one range. These are useful, for
  // example, when the caller needs the point back in element-local
  // coordinates.
  //
  LIBCANVAS_SYMEXPORT float
  ray_quad (const ray&, const vec3 q[4], float* u, float* v) noexcept;

  // Intersect a ray with the plane that passes through point and has normal.
  //
  // Return the ray parameter at the intersection. A negative value can mean
  // that the intersection lies behind the ray origin, and the parallel case
  // is also reported as a negative value. Callers that only care about a
  // forward ray can therefore reject both with the same test.
  //
  // The normal need not be normalized.
  //
  LIBCANVAS_SYMEXPORT float
  ray_plane (const ray&, vec3 point, vec3 normal) noexcept;

  // Find the topmost visible element met by the ray that carries every flag
  // in accepts.
  //
  // Note what "topmost" means here. A scene doesn't acquire a second ordering
  // merely because its elements have been placed in three dimensions.
  // Construction order is still paint order, so if several quads contain the
  // point then the element described last wins, as it does in the ordinary
  // two-dimensional hit test.
  //
  // In particular, don't use the nearest ray intersection to choose between
  // elements. Moving a panel along the depth axis is a placement operation;
  // it doesn't silently change which sibling was painted over which.
  //
  // Return the element index or no_index if nothing is hit. On a hit, u and
  // v are the local quad coordinates returned by ray_quad().
  //
  LIBCANVAS_SYMEXPORT uint32_t
  scene_hit_test (const scene*,
                  const frame*,
                  const ray&,
                  uint32_t accepts,
                  float* u,
                  float* v) noexcept;
}
