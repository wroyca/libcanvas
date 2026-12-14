// What an instance means.
//
// Keep this in step with the software rasterizer. Besides being useful on its
// own, the software path gives us something straightforward to compare
// against when the two backends disagree on a pixel.
//

#version 450

layout (location = 0) in vec2 in_local;
layout (location = 1) in vec2 in_half;
layout (location = 2) in flat uvec4 in_color;
layout (location = 3) in flat float in_border_width;
layout (location = 4) in flat uint in_flags;
layout (location = 5) in vec2 in_uv;

layout (set = 0, binding = 0) uniform sampler2D atlas;
layout (set = 0, binding = 1) uniform sampler2D color_atlas;

layout (location = 0) out vec4 out_color;

const uint style_gradient = 1u;
const uint quad_glyph = 256u;
const uint quad_color = 512u;
const uint quad_segment = 1024u;
const uint quad_ellipse = 2048u;

// Signed distance to a rounded rectangle, negative on the inside.
//
// Note that the caller has already put p in coordinates relative to the center
// of the quad. Folding those coordinates with abs() means the four corners can
// all be treated as the same corner here.
//
float
rounded (vec2 p, vec2 h, float r)
{
  vec2 q = abs (p) - h + r;

  // Outside the straight part of the rectangle max(q,0) is the displacement
  // from the center of the rounded corner. Inside it there is no such
  // displacement and the second term supplies the distance to the nearest
  // straight edge. In either case subtracting r leaves zero on the boundary,
  // which is the useful part for the coverage calculation below.
  //
  return length (max (q, 0.0)) + min (max (q.x, q.y), 0.0) - r;
}

// Pick the radius for the corner containing p.
//
// The radii arrive packed as four bytes in top-left, top-right, bottom-left,
// bottom-right order. Since p is relative to the center, its two signs are
// enough to form that index.
//
float
radius_at (uint c, vec2 p)
{
  uint i = (p.x < 0.0 ? 0u : 1u) + (p.y < 0.0 ? 0u : 2u);

  return float ((c >> (i * 8u)) & 0xffu);
}

void
main ()
{
  // Glyphs are a slightly special use of a quad. Their geometry still gets us
  // here in the usual way, but the interesting coverage has already been
  // rasterized into the atlas. So handle this case before interpreting the
  // instance as a rounded rectangle.
  //
  if ((in_flags & quad_glyph) != 0u)
  {
    vec4 ink = unpackUnorm4x8 (in_color.x);

    // A color glyph (an emoji) is drawn in the colors that the font gave
    // it, faded by the instance's alpha. Its texels are premultiplied (which is what
    // makes filtering them right), and what we output is straight.
    //
    if ((in_flags & quad_color) != 0u)
    {
      vec4 c = texture (color_atlas,
                        in_uv / vec2 (textureSize (color_atlas, 0)));

      out_color = vec4 (c.rgb / max (c.a, 1e-5), c.a * ink.a);
      return;
    }

    // The UV stored in the instance is in atlas pixels. Keep it that way in
    // the frame data and normalize here, where we know the actual texture
    // dimensions. This also means changing the atlas size does not require
    // rewriting the glyph coordinates.
    //
    float a = texture (atlas, in_uv / vec2 (textureSize (atlas, 0))).r;

    // There is no color baked into the atlas. It only tells us how much of
    // this pixel the glyph covers, while the color comes from the instance.
    // Thus one copy of a glyph in the atlas can be used for arbitrary text
    // colors.
    //
    out_color = vec4 (ink.rgb, ink.a * a);
    return;
  }

  // From here on we have an ordinary shape. First work out which corner this
  // fragment belongs to since each corner may have a different radius. With
  // that radius selected the shape itself can be treated as one rounded
  // rectangle.
  //
  // A segment: how far from it (a rectangle along it, its ends square),
  // in its fill.
  //
  if ((in_flags & quad_segment) != 0u)
  {
    vec2  q = abs (in_local) - in_half;
    float e = length (max (q, 0.0)) + min (max (q.x, q.y), 0.0);
    float a = clamp (0.5 - e, 0.0, 1.0);

    if (a <= 0.0)
      discard;

    vec4 ink = unpackUnorm4x8 (in_color.x);
    out_color = vec4 (ink.rgb, ink.a * a);
    return;
  }

  // An ellipse is a rectangle measured another way: how far out of the
  // ellipse in its rectangle, which is exact for a circle and close enough
  // for an ellipse not too far from one.
  //
  float d;

  if ((in_flags & quad_ellipse) != 0u)
  {
    vec2 h = max (in_half, vec2 (1e-3));
    d = (length (in_local / h) - 1.0) * min (h.x, h.y);
  }
  else
    d = rounded (in_local, in_half, radius_at (in_color.w, in_local));

  // Turn the distance into coverage over one pixel centered on the edge.
  // There is no multisample pattern involved here; this is the same simple
  // analytic edge used by the software rasterizer and keeping the two
  // expressions alike is more useful than making this one independently
  // clever.
  //
  float a = clamp (0.5 - d, 0.0, 1.0);

  // Nothing we do below can make a fragment outside the shape visible, so
  // bail out now. In particular, this cuts away the square corners of the
  // quad that carried the rounded rectangle here.
  //
  if (a <= 0.0)
    discard;

  // The first color is always present. For a solid style this is already the
  // final fill color. A gradient uses it as the first end point and stores
  // the other one in the next packed word.
  //
  vec4 fill = unpackUnorm4x8 (in_color.x);

  if ((in_flags & style_gradient) != 0u)
  {
    // in_local is centered around zero while the gradient is easier to state
    // over the unit square. Shift and scale it once and then use the average of
    // the two axes for the diagonal progression.
    //
    vec2 t = (in_local + in_half) / (in_half * 2.0);

    // Note that fragments participating in edge coverage can be just outside
    // the nominal rectangle. Clamp the parameter so those fragments still see
    // the endpoint color instead of extrapolating past it.
    //
    fill = mix (fill, unpackUnorm4x8 (in_color.y),
                clamp ((t.x + t.y) * 0.5, 0.0, 1.0));
  }

  vec4 border = unpackUnorm4x8 (in_color.z);

  if (in_border_width > 0.0 && border.a > 0.0)
  {
    // We already know the coverage of the outside edge. The inside edge of the
    // border is the same shape moved inward by the border width, which means
    // we can get its coverage from the distance we already have simply by
    // adding that width.
    //
    // The useful consequence is that inner is the part belonging to the fill
    // while 'a - inner' is the border ring. There is no need to draw another
    // quad or make a second pass over the shape.
    //
    float inner = clamp (0.5 - (d + in_border_width), 0.0, 1.0);

    vec4 c = vec4 (fill.rgb, fill.a * inner);
    float ba = border.a * (a - inner);

    // At this point c contains the covered fill and ba contains the covered
    // border alpha. Put the border over the fill and convert the weighted RGB
    // back to the straight-alpha representation expected by the rest of the
    // renderer.
    //
    // Note that both contributions can be zero at the extreme edge. Keep the
    // divisor non-zero in that case; the RGB value is immaterial when the
    // resulting alpha is zero.
    //
    out_color = vec4 (mix (c.rgb, border.rgb, ba / max (c.a + ba, 1e-5)),
                      c.a + ba);
    return;
  }

  // No visible border leaves the fill covering the whole shape. Its color is
  // already settled above, so only the edge coverage remains to be applied.
  //
  out_color = vec4 (fill.rgb, fill.a * a);
}
