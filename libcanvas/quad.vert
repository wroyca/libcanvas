// One quad per instance.
//
// There is no vertex buffer for the four corners. The vertex index already
// tells us which corner is being produced, so each instance only has to carry
// the data that actually differs from one quad to another.
//
// The draw uses a four vertex strip. This is also why the particular bit
// arithmetic below works: the vertex indices enumerate the four combinations
// of the two rectangle axes.
//

#version 450

layout (location = 0) in vec4 in_rect;
layout (location = 1) in vec3 in_position;   // Where the element stands.
layout (location = 2) in vec4 in_rotation;   // Which way it faces.
layout (location = 3) in float in_scale;
layout (location = 4) in uvec4 in_color;     // Color, alt, border, corner.
layout (location = 5) in float in_border_width;
layout (location = 6) in uint in_flags;

const uint quad_segment = 1024u;

layout (push_constant) uniform push
{
  mat4 view_projection;
} pc;

layout (location = 0) out vec2 out_local;   // From the center of the quad.
layout (location = 1) out vec2 out_half;
layout (location = 2) out flat uvec4 out_color;
layout (location = 3) out flat float out_border_width;
layout (location = 4) out flat uint out_flags;
layout (location = 5) out vec2 out_uv;      // Atlas texels, for a glyph.

// Rotate one vector by q.
//
// Building a matrix here would mostly be work spent constructing values used
// once. This form performs the quaternion rotation directly and leaves q in the
// same representation in which it is stored in the instance.
//
vec3
turn (vec4 q, vec3 v)
{
  // Keep the common cross product since it appears in both terms of the
  // quaternion-vector product.
  //
  vec3 t = 2.0 * cross (q.xyz, v);

  return v + q.w * t + cross (q.xyz, t);
}

void
main ()
{
  // Recover the corner from the vertex index. Bit zero selects the horizontal
  // side and bit one the vertical side, which gives us the four (0,0), (1,0),
  // (0,1), (1,1) combinations expected by the strip.
  //
  // Note that keeping the corner as zero or one is useful below as well: mix()
  // can then select both the rectangle position and, for glyphs, the matching
  // atlas coordinate without another branch or lookup.
  //
  vec2 corner = vec2 (float (gl_VertexIndex & 1),
                      float (gl_VertexIndex >> 1));

  // in_rect stores the two opposite corners of the rectangle. Selecting
  // between them independently on each axis gives us the current vertex in the
  // element's two-dimensional coordinate system.
  //
  vec2 p = mix (in_rect.xy, in_rect.zw, corner);

  // Most of the fragment-side shape work is expressed about the center of the
  // quad, so establish that origin here once. We also need the center
  // separate when we rotate the element below: the rectangle should turn
  // about itself, not about the surface origin.
  //
  vec2 c = (in_rect.xy + in_rect.zw) * 0.5;

  // Pass the fragment shader coordinates relative to the center together with
  // the half extent. Interpolation of out_local then gives every fragment the
  // point at which to evaluate the rounded rectangle.
  //
  // out_half is constant for the instance in practice. It is left as an
  // ordinary varying here because both ends of each edge receive the same
  // value, so interpolation preserves it without requiring another packed
  // instance representation on the fragment side.
  //
  out_local = p - c;
  out_half = (in_rect.zw - in_rect.xy) * 0.5;

  // A segment's rectangle is its ends instead, which we make a quad along
  // it: as long as it (its ends square), as wide as it is, and a pixel more
  // all around for its edge to fade in. Its local coordinates are along it
  // and across it from its middle, and its half extent half its length and
  // half its width, which is what the fragment shader measures the
  // distance to it with.
  //
  if ((in_flags & quad_segment) != 0u)
  {
    vec2  d = in_rect.zw - in_rect.xy;
    float l = length (d);
    vec2  u = l > 0.0 ? d / l : vec2 (1.0, 0.0);
    vec2  n = vec2 (-u.y, u.x);
    float h = in_border_width * 0.5 + 1.0;

    vec2 q = vec2 (mix (-1.0, l + 1.0, corner.x) - l * 0.5,
                   mix (-h, h, corner.y));

    p = c + u * q.x + n * q.y;

    out_local = q;
    out_half = vec2 (l * 0.5, in_border_width * 0.5);
  }

  // These values describe the instance as a whole. Marking the corresponding
  // outputs flat keeps them as instance data all the way into the fragment
  // shader instead of asking the rasterizer to interpolate integer flags or
  // packed colors across the primitive.
  //
  out_color = in_color;
  out_border_width = in_border_width;
  out_flags = in_flags;

  // A glyph reuses the words that an ordinary quad uses for its alternate fill
  // and border colors. In that case each word contains two 16-bit atlas
  // coordinates, with x in the low half and y in the high half.
  //
  // We can unpack them unconditionally. For a non-glyph quad out_uv is simply
  // ignored by the fragment shader, which keeps this path free of a per-vertex
  // flag branch.
  //
  vec2 uv0 = vec2 (float (in_color.y & 0xffffu),
                   float (in_color.y >> 16));

  vec2 uv1 = vec2 (float (in_color.z & 0xffffu),
                   float (in_color.z >> 16));

  // Use the same corner selector as for the rectangle. This makes the atlas
  // rectangle follow the geometry corner-for-corner, and interpolation then
  // supplies the atlas position for fragments between them.
  //
  // Keep these coordinates in texels. The fragment shader knows the actual
  // atlas dimensions and performs the normalization immediately before the
  // texture lookup.
  //
  out_uv = mix (uv0, uv1, corner);

  // The spatial transform applies to the displacement from the rectangle
  // center. Scaling and rotating that displacement first means the element
  // keeps c as its pivot.
  //
  // in_position is the element's position in the scene. Add c separately
  // afterwards because c belongs to the original surface layout and identifies
  // where this rectangle stood before its spatial transform was applied.
  //
  vec3 local = vec3 (p - c, 0.0);

  vec3 world = turn (in_rotation, local * in_scale) + in_position
             + vec3 (c, 0.0);

  // Leave projection until the final vertex position. The rasterizer then
  // performs interpolation using the clip-space positions produced here,
  // which is the interpolation we need once perspective is involved.
  //
  // Note that doing the camera transform on the processor would require us to
  // reproduce that perspective relationship in the instance data. Carrying the
  // four vertices through the normal graphics pipeline gives it to us directly.
  //
  gl_Position = pc.view_projection * vec4 (world, 1.0);
}
