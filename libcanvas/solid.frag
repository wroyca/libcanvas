// A solid's pixel, in the color its vertices were lit to (see solid.vert),
// by its texture's, which is a white pixel if it has none, unless its alpha
// is less than the cutoff. Its alpha is what it is blended by, and of one
// that covers (see solid_blend) its color's.
//

#version 450

layout (location = 0) in vec4 in_color;
layout (location = 1) in vec2 in_uv;

layout (set = 0, binding = 0) uniform sampler2D tex;

layout (push_constant) uniform push
{
  mat4 transform;
  vec4 light;
  uint color;
  uint blend;
  float cutoff;
} pc;

layout (location = 0) out vec4 out_color;

void
main ()
{
  vec4  t = texture (tex, in_uv);
  float a = in_color.a * t.a;

  if (a * 255.0 < pc.cutoff)
    discard;

  out_color = vec4 (in_color.rgb * t.rgb, pc.blend == 0u ? in_color.a : a);
}
