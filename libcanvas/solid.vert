// A solid's vertex (see solid_instance in draw.hxx).
//
// The light is worked out here, for the vertex, and interpolated across the
// triangle, which is what the software rasterizer does as well. Keep the two
// the same: the rasterizer is the reference for what a solid looks like.
//

#version 450

layout (location = 0) in vec3 in_position;
layout (location = 1) in vec3 in_normal;
layout (location = 2) in vec2 in_uv;

layout (push_constant) uniform push
{
  mat4 transform;
  vec4 light;     // Towards the light; w is unused.
  uint color;
  uint blend;     // See solid_blend.
  float cutoff;   // Of 255.
} pc;

layout (location = 0) out vec4 out_color;
layout (location = 1) out vec2 out_uv;

// See solid_ambient.
//
const float ambient = 0.35;

void
main ()
{
  gl_Position = pc.transform * vec4 (in_position, 1.0);

  // Facing the light or facing away from it is the same: a triangle is drawn
  // whichever way it faces, and so is lit whichever way it faces too.
  //
  float l = ambient + (1.0 - ambient) * abs (dot (in_normal, pc.light.xyz));

  vec4 c = unpackUnorm4x8 (pc.color);

  out_color = vec4 (c.rgb * l, c.a);
  out_uv    = in_uv;
}
