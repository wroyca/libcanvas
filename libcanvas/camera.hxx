#pragma once

#include <libcanvas/algebra.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // A camera.
  //
  // This is the part of spatial composition that says from where and in what
  // way the finished frame is observed. Nothing in ordinary layout requires a
  // camera to be interesting: the default below is arranged specifically so
  // that a frame with no spatial placement still looks like the two
  // dimensional interface that produced it.
  //
  // Position and orientation describe the camera in the same world space as
  // element placement. The remaining fields describe the projection. Keeping
  // those two things in one small value is useful since a renderer only needs
  // the camera for the duration of the frame and there is no camera object
  // with state hidden elsewhere.
  //
  enum : uint32_t
  {
    // Preserve size with depth. With the default position, orientation, and
    // span this covers the surface exactly, which is the usual interface
    // camera.
    //
    camera_orthographic = 0,

    // Apply perspective so depth affects apparent size. The field of view is
    // taken from camera::fov and the surface dimensions supply the aspect
    // ratio.
    //
    camera_perspective = 1
  };

  struct camera
  {
    // Which projection camera_projection() should construct.
    //
    uint32_t kind;

    // Camera placement in composition space. Note that this is the camera's
    // own placement, not the already inverted placement used by a view
    // matrix.
    //
    vec3 position;
    quat orientation;

    // Vertical field of view in radians. This is only consulted for a
    // perspective projection.
    //
    float fov;

    // Amount of composition space visible through an orthographic camera,
    // expressed relative to the surface. A value of one makes the visible
    // extent match the surface itself.
    //
    float span;

    // Depth interval accepted by the projection. Orthographic cameras may put
    // the near plane on the other side of zero since the interface surface
    // itself normally sits at zero depth.
    //
    // Note that these are spelled out rather than called near and far since
    // some system headers define those two as macros. A program that
    // included one first would then be unable to name these fields, and the
    // error it got would be about this declaration rather than about the
    // collision.
    //
    float near_plane;
    float far_plane;
  };

  // Construct the ordinary interface camera for a surface of this size.
  //
  // Its view is the identity and its orthographic projection covers the
  // surface, so geometry that has not been moved in depth reaches the
  // renderer at the coordinates produced by layout. The surface size is also
  // used to choose a useful default depth range for spatial placement.
  //
  LIBCANVAS_SYMEXPORT camera
  camera_default (float width, float height) noexcept;

  // Place the camera at eye and orient it towards at, using up to resolve the
  // remaining rotation. The stored result is still a camera placement;
  // camera_view() performs the inversion needed by rendering.
  //
  LIBCANVAS_SYMEXPORT void
  camera_look_at (camera*, vec3 eye, vec3 at, vec3 up) noexcept;

  // Produce the transform from composition space into camera space.
  //
  LIBCANVAS_SYMEXPORT mat4
  camera_view (const camera&) noexcept;

  // Produce the projection for a surface of the supplied size. The dimensions
  // determine the perspective aspect ratio and the orthographic surface
  // extent, depending on camera::kind.
  //
  LIBCANVAS_SYMEXPORT mat4
  camera_projection (const camera&, float width, float height) noexcept;

  // Compose the view and projection in the order expected by the renderer.
  // Keeping this here gives shader-facing code one definition of that order.
  //
  LIBCANVAS_SYMEXPORT mat4
  camera_view_projection (const camera&, float width, float height) noexcept;
}
