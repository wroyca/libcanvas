#include <libcanvas/raster.hxx>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <libcanvas/buffer.hxx>
#include <libcanvas/style.hxx>

using namespace std;

namespace canvas
{
  namespace
  {
    inline float
    min_f (float a, float b) noexcept
    {
      return a < b ? a : b;
    }

    inline float
    max_f (float a, float b) noexcept
    {
      return a > b ? a : b;
    }

    inline float
    clamp01 (float v) noexcept
    {
      return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    }

    // Signed distance from a point to a rounded rectangle. Negative means
    // inside.
    //
    inline float
    rounded_distance (float px,
                      float py,
                      float hx,
                      float hy,
                      float r) noexcept
    {
      // Fold the four corners onto one first. This is also the form we use in
      // the fragment shader, so keep the expression here close to what can be
      // written there.
      //
      float qx (fabsf (px) - hx + r);
      float qy (fabsf (py) - hy + r);

      // q is relative to the box left after taking the corner radius away.
      // Outside that box we need the distance to the round corner. Inside it
      // the max/min term below gives us the distance to the straight edge.
      //
      float ox (max_f (qx, 0.0f));
      float oy (max_f (qy, 0.0f));

      return sqrtf (ox * ox + oy * oy) +
             min_f (max_f (qx, qy), 0.0f) - r;
    }

    // Signed distance from a point to an ellipse of half extents hx and hy
    // about the origin, as the fragment shader measures it: exact for a
    // circle and close enough for an ellipse not too far from one.
    //
    inline float
    ellipse_distance (float px, float py, float hx, float hy) noexcept
    {
      hx = max_f (hx, 1e-3f);
      hy = max_f (hy, 1e-3f);

      float x (px / hx);
      float y (py / hy);

      return (sqrtf (x * x + y * y) - 1.0f) * min_f (hx, hy);
    }

    inline float
    coverage (float d) noexcept
    {
      // For now treat the edge as one pixel wide. d is in surface pixels by
      // the time it gets here, so this gives us the usual half-pixel either
      // side of the edge.
      //
      return clamp01 (0.5f - d);
    }

    inline float
    corner_radius (uint32_t c, float px, float py) noexcept
    {
      // One byte per corner. Note that a point exactly on an axis goes to the
      // positive side. This only becomes observable if the two corner radii
      // differ.
      //
      uint32_t i ((px < 0.0f ? 0u : 1u) + (py < 0.0f ? 0u : 2u));

      return static_cast<float> ((c >> (i * 8)) & 0xff);
    }

    inline uint32_t
    blend (uint32_t dst, uint32_t src, float a) noexcept
    {
      // a is the coverage of the shape at this pixel. Fold it into the source
      // alpha first and from here on do ordinary source-over.
      //
      float sa (static_cast<float> (color_alpha (src)) *
                (1.0f / 255.0f) * a);

      if (sa <= 0.0f)
        return dst;

      float da (static_cast<float> (color_alpha (dst)) * (1.0f / 255.0f));
      float oa (sa + da * (1.0f - sa));

      // This should only be possible for two transparent colors. Still, bail
      // out here since the channel calculation below divides by oa.
      //
      if (oa <= 0.0f)
        return 0;

      // Our pixels use straight alpha, hence the division by the resulting
      // alpha after doing the source-over arithmetic.
      //
      float r ((static_cast<float> (color_red (src)) * sa +
                static_cast<float> (color_red (dst)) * da *
                (1.0f - sa)) / oa);

      float g ((static_cast<float> (color_green (src)) * sa +
                static_cast<float> (color_green (dst)) * da *
                (1.0f - sa)) / oa);

      float b ((static_cast<float> (color_blue (src)) * sa +
                static_cast<float> (color_blue (dst)) * da *
                (1.0f - sa)) / oa);

      return rgba (static_cast<uint32_t> (r + 0.5f),
                   static_cast<uint32_t> (g + 0.5f),
                   static_cast<uint32_t> (b + 0.5f),
                   static_cast<uint32_t> (oa * 255.0f + 0.5f));
    }

    inline uint32_t
    mix (uint32_t a, uint32_t b, float t) noexcept
    {
      float u (1.0f - t);

      return rgba (
        static_cast<uint32_t> (static_cast<float> (color_red (a)) * u +
                               static_cast<float> (color_red (b)) * t + 0.5f),
        static_cast<uint32_t> (static_cast<float> (color_green (a)) * u +
                               static_cast<float> (color_green (b)) * t +
                               0.5f),
        static_cast<uint32_t> (static_cast<float> (color_blue (a)) * u +
                               static_cast<float> (color_blue (b)) * t +
                               0.5f),
        static_cast<uint32_t> (static_cast<float> (color_alpha (a)) * u +
                               static_cast<float> (color_alpha (b)) * t +
                               0.5f));
    }

    // Integer pixel bounds, with the high end exclusive.
    //
    struct span
    {
      int32_t x0;
      int32_t y0;
      int32_t x1;
      int32_t y1;
    };

    inline span
    covered (const surface* s, const rect& b, const rect& c) noexcept
    {
      // Intersect while everything is still in surface coordinates and only
      // then round to pixels. Round outwards since this is a candidate span;
      // the actual shape test happens below for every pixel.
      //
      float x0 (max_f (b.x0, c.x0));
      float y0 (max_f (b.y0, c.y0));
      float x1 (min_f (b.x1, c.x1));
      float y1 (min_f (b.y1, c.y1));

      span r {static_cast<int32_t> (floorf (x0)),
              static_cast<int32_t> (floorf (y0)),
              static_cast<int32_t> (ceilf (x1)),
              static_cast<int32_t> (ceilf (y1))};

      // And trim it to the surface here so the loops using this span don't
      // need to check the destination for every pixel.
      //
      if (r.x0 < 0)
        r.x0 = 0;

      if (r.y0 < 0)
        r.y0 = 0;

      if (r.x1 > static_cast<int32_t> (s->width))
        r.x1 = static_cast<int32_t> (s->width);

      if (r.y1 > static_cast<int32_t> (s->height))
        r.y1 = static_cast<int32_t> (s->height);

      return r;
    }

    // The part of placement that the reference rasterizer can undo. Rotation
    // stays with the device renderer where the actual corners are
    // transformed.
    //
    struct placed
    {
      float cx;
      float cy;
      float hx;
      float hy;
      float inv;
    };

    inline placed
    place (const quad_instance& q) noexcept
    {
      // Zero means the instance wasn't scaled. Besides being the
      // representation we use for that case, treating it as one here keeps
      // the inverse usable below.
      //
      float k (q.scale != 0.0f ? q.scale : 1.0f);

      return placed {(q.x0 + q.x1) * 0.5f + q.px,
                     (q.y0 + q.y1) * 0.5f + q.py,
                     (q.x1 - q.x0) * 0.5f * k,
                     (q.y1 - q.y0) * 0.5f * k,
                     1.0f / k};
    }

    inline rect
    placed_bounds (const placed& p) noexcept
    {
      return rect {p.cx - p.hx, p.cy - p.hy, p.cx + p.hx, p.cy + p.hy};
    }

    void
    draw_rect (surface* s, const quad_instance& q, const rect& c) noexcept
    {
      placed pl (place (q));

      // Work out everything that limits the pixel walk before we get into it.
      // In particular, covered() has already taken care of the surface
      // bounds.
      //
      span sp (covered (s, placed_bounds (pl), c));

      float cx (pl.cx);
      float cy (pl.cy);
      float hx (pl.hx);
      float hy (pl.hy);

      // These are per-instance decisions. Keep them out of the inner loop
      // since this is also the path we use for large reference images.
      //
      bool gradient ((q.flags & style_gradient) != 0);
      bool border (q.border_width > 0.0f && color_alpha (q.border) != 0);
      bool ellipse ((q.flags & quad_ellipse) != 0);

      for (int32_t y (sp.y0); y < sp.y1; ++y)
      {
        for (int32_t x (sp.x0); x < sp.x1; ++x)
        {
          // Sample in the middle of the pixel and make the point relative to
          // the rectangle center at the same time. rounded_distance() assumes
          // that coordinate system.
          //
          float px (static_cast<float> (x) + 0.5f - cx);
          float py (static_cast<float> (y) + 0.5f - cy);

          // The rectangle has already been scaled into surface coordinates
          // while the corner radius is still in element coordinates. Scale
          // the radius as well before mixing the two.
          //
          float r (corner_radius (q.corner, px, py) / pl.inv);
          float d (ellipse
                   ? ellipse_distance (px, py, hx, hy)
                   : rounded_distance (px, py, hx, hy, r));
          float a (coverage (d));

          // The integer bounds include the square around rounded corners, so
          // quite a few pixels here can still have no coverage.
          //
          if (a <= 0.0f)
            continue;

          uint32_t fill (q.color);

          if (gradient)
          {
            // The gradient runs diagonally across the rectangle. Normalize
            // both coordinates and average them to get the interpolation
            // position.
            //
            // Note that samples around a rounded edge can be just outside the
            // rectangle proper, hence the clamp.
            //
            float t (clamp01 (((px + hx) / (hx * 2.0f) +
                               (py + hy) / (hy * 2.0f)) * 0.5f));

            fill = mix (q.color, q.color_alt, t);
          }

          uint32_t& p (s->pixels[static_cast<uint32_t> (y) * s->width +
                                 static_cast<uint32_t> (x)]);

          if (border)
          {
            // Get the inner shape by moving the same distance field inwards.
            // border_width is in element coordinates as well, so account for
            // the instance scale here just like we did for the radius.
            //
            float inner (coverage (d + q.border_width / pl.inv));

            // The inner coverage belongs to the fill. Whatever is left
            // between it and the outer coverage is the border. Doing the two
            // blends here saves us from rasterizing essentially the same
            // rectangle twice.
            //
            p = blend (p, fill, inner);
            p = blend (p, q.border, a - inner);
          }
          else
            p = blend (p, fill, a);
        }
      }
    }

    // A segment's rectangle is its ends (see quad_segment) and its border
    // width how thick it is, its ends square. Placement moves and scales it
    // about its middle, as it does a rectangle.
    //
    void
    draw_segment (surface* s, const quad_instance& q, const rect& c) noexcept
    {
      placed pl (place (q));

      const float k  (1.0f / pl.inv);
      const float ax (pl.cx + (q.x0 - (q.x0 + q.x1) * 0.5f) * k);
      const float ay (pl.cy + (q.y0 - (q.y0 + q.y1) * 0.5f) * k);
      const float bx (pl.cx + (q.x1 - (q.x0 + q.x1) * 0.5f) * k);
      const float by (pl.cy + (q.y1 - (q.y0 + q.y1) * 0.5f) * k);
      const float h  (q.border_width * 0.5f * k);

      // Its pixels are those of the rectangle around it, its half width and
      // a pixel more out from its ends (which is more than a diagonal one
      // needs, but not by much).
      //
      const rect b {min_f (ax, bx) - h - 1.0f,
                    min_f (ay, by) - h - 1.0f,
                    max_f (ax, bx) + h + 1.0f,
                    max_f (ay, by) + h + 1.0f};

      span sp (covered (s, b, c));

      // Along it and across it, from its middle.
      //
      const float dx (bx - ax);
      const float dy (by - ay);
      const float l  (sqrtf (dx * dx + dy * dy));
      const float ux (l > 0.0f ? dx / l : 1.0f);
      const float uy (l > 0.0f ? dy / l : 0.0f);
      const float mx ((ax + bx) * 0.5f);
      const float my ((ay + by) * 0.5f);

      for (int32_t y (sp.y0); y < sp.y1; ++y)
      {
        for (int32_t x (sp.x0); x < sp.x1; ++x)
        {
          // How far the pixel's middle is from the rectangle the segment
          // is, as the fragment shader measures it.
          //
          float px (static_cast<float> (x) + 0.5f - mx);
          float py (static_cast<float> (y) + 0.5f - my);

          float qx (fabsf (px * ux + py * uy) - l * 0.5f);
          float qy (fabsf (py * ux - px * uy) - h);

          float ox (max_f (qx, 0.0f));
          float oy (max_f (qy, 0.0f));

          float a (coverage (sqrtf (ox * ox + oy * oy) +
                             min_f (max_f (qx, qy), 0.0f)));

          if (a <= 0.0f)
            continue;

          uint32_t& p (s->pixels[static_cast<uint32_t> (y) * s->width +
                                 static_cast<uint32_t> (x)]);

          p = blend (p, q.color, a);
        }
      }
    }

    void
    draw_glyph (surface* s,
                const quad_instance& q,
                const rect& c,
                const atlas& t) noexcept
    {
      placed pl (place (q));
      span   sp (covered (s, placed_bounds (pl), c));

      // Glyph instances have no use for the alternate color and border, so
      // these fields carry the atlas rectangle instead. Keep the unpacking
      // here next to their special interpretation.
      //
      float u0 (static_cast<float> (q.color_alt & 0xffff));
      float v0 (static_cast<float> (q.color_alt >> 16));

      float u1 (static_cast<float> (q.border & 0xffff));
      float v1 (static_cast<float> (q.border >> 16));

      float qx0 (pl.cx - pl.hx);
      float qy0 (pl.cy - pl.hy);

      float w (pl.hx * 2.0f);
      float h (pl.hy * 2.0f);

      // Bail out on an empty placement. The atlas can also legitimately be
      // empty before any glyph has been rasterized.
      //
      const bool     color ((q.flags & quad_color) != 0);
      const uint8_t* texels (color ? t.color : t.texels);
      const uint32_t tw (color ? t.color_width : t.width);
      const uint32_t th (color ? t.color_height : t.height);

      if (w <= 0.0f || h <= 0.0f || texels == nullptr)
        return;

      // A color glyph is faded by the instance's alpha.
      //
      const float fade (static_cast<float> (color_alpha (q.color)) *
                        (1.0f / 255.0f));

      for (int32_t y (sp.y0); y < sp.y1; ++y)
      {
        for (int32_t x (sp.x0); x < sp.x1; ++x)
        {
          // Convert the pixel center to a position in the quad and carry that
          // position over to the atlas rectangle.
          //
          float fx ((static_cast<float> (x) + 0.5f - qx0) / w);
          float fy ((static_cast<float> (y) + 0.5f - qy0) / h);

          // We rasterize glyphs at their drawing size, so use the nearest
          // atlas texel here. This also keeps the software reference
          // independent of whatever filtering the device happens to provide.
          //
          uint32_t tx (static_cast<uint32_t> (u0 + fx * (u1 - u0)));
          uint32_t ty (static_cast<uint32_t> (v0 + fy * (v1 - v0)));

          // The compiler should only produce atlas rectangles that are in
          // bounds. Still, rounding at the far edge is cheap to guard against
          // here and isn't worth turning into a bad read.
          //
          if (tx >= tw || ty >= th)
            continue;

          uint32_t& p (s->pixels[static_cast<uint32_t> (y) * s->width +
                                 static_cast<uint32_t> (x)]);

          // A color texel is premultiplied BGRA: take it back to the
          // straight alpha the surface is in, and blend it at its own alpha
          // times the fade.
          //
          if (color)
          {
            const uint8_t* c (texels +
                              (static_cast<size_t> (ty) * tw + tx) * 4);

            uint32_t a (c[3]);
            if (a == 0)
              continue;

            auto straight = [a] (uint8_t v) noexcept
            {
              uint32_t r ((static_cast<uint32_t> (v) * 255 + a / 2) / a);
              return r > 255 ? 255u : r;
            };

            p = blend (p,
                       rgba (straight (c[2]), straight (c[1]),
                             straight (c[0]), a),
                       fade);
            continue;
          }

          // Atlas values are coverage only. q.color supplies the actual glyph
          // color, including its alpha.
          //
          float a (static_cast<float> (texels[ty * tw + tx]) *
                   (1.0f / 255.0f));

          if (a <= 0.0f)
            continue;

          p = blend (p, q.color, a);
        }
      }
    }
  }

  namespace
  {
    // A solid's vertex: where it is in clip space and how lit it is.
    //
    struct corner
    {
      float x;
      float y;
      float z;
      float w;
      float lit;
      float u;
      float v;
    };

    inline corner
    between (const corner& a, const corner& b, float t) noexcept
    {
      return corner {a.x + (b.x - a.x) * t,
                     a.y + (b.y - a.y) * t,
                     a.z + (b.z - a.z) * t,
                     a.w + (b.w - a.w) * t,
                     a.lit + (b.lit - a.lit) * t,
                     a.u + (b.u - a.u) * t,
                     a.v + (b.v - a.v) * t};
    }

    // Sample level l of the texture at (u, v), between its four nearest
    // pixels, past its edges as though it repeated, into c (R, G, B, and
    // A, 0 to 1).
    //
    void
    sample (const texture_data& t,
            uint32_t l,
            float u,
            float v,
            float* c) noexcept
    {
      uint32_t       tw, th;
      const uint8_t* p (t.rgba + texture_level (t, l, tw, th));

      const float x (u * static_cast<float> (tw) - 0.5f);
      const float y (v * static_cast<float> (th) - 0.5f);
      const float fx (floorf (x));
      const float fy (floorf (y));
      const float ax (x - fx);
      const float ay (y - fy);

      auto wrap = [] (float i, uint32_t n) noexcept
      {
        const int64_t m (static_cast<int64_t> (i) % n);
        return static_cast<size_t> (m < 0 ? m + n : m);
      };

      const size_t x0 (wrap (fx, tw));
      const size_t x1 (wrap (fx + 1.0f, tw));
      const size_t y0 (wrap (fy, th));
      const size_t y1 (wrap (fy + 1.0f, th));

      const uint8_t* p00 (p + (y0 * tw + x0) * 4);
      const uint8_t* p10 (p + (y0 * tw + x1) * 4);
      const uint8_t* p01 (p + (y1 * tw + x0) * 4);
      const uint8_t* p11 (p + (y1 * tw + x1) * 4);

      for (uint32_t k (0); k != 4; ++k)
      {
        const float top (p00[k] + (p10[k] - p00[k]) * ax);
        const float bot (p01[k] + (p11[k] - p01[k]) * ax);

        c[k] = (top + (bot - top) * ay) * (1.0f / 255.0f);
      }
    }

    // Sample the texture at (u, v) where a pixel covers r of its first
    // level's pixels (squared, the longer of the pixel's sides), between
    // the two levels nearest that, into c.
    //
    void
    sample (const texture_data& t,
            float u,
            float v,
            float r,
            float* c) noexcept
    {
      const float last (static_cast<float> (t.levels - 1));
      float       lod (r > 1.0f ? 0.5f * log2f (r) : 0.0f);

      if (!(lod < last))
        lod = last;

      const uint32_t l (static_cast<uint32_t> (lod));
      const float    f (lod - static_cast<float> (l));

      sample (t, l, u, v, c);

      if (f > 0.0f)
      {
        float d[4];
        sample (t, l + 1, u, v, d);

        for (uint32_t k (0); k != 4; ++k)
          c[k] += (d[k] - c[k]) * f;
      }
    }

    // How far a corner is behind the near plane and before the far one.
    //
    inline float
    past_near (const corner& v) noexcept
    {
      return v.z;
    }

    inline float
    before_far (const corner& v) noexcept
    {
      return v.w - v.z;
    }

    // Cut the polygon in (of n corners) down to where d(corner) is not
    // negative, into out, and return how many corners that leaves.
    //
    uint32_t
    cut (const corner* in,
         uint32_t n,
         corner* out,
         float (*d) (const corner&) noexcept) noexcept
    {
      uint32_t r (0);

      for (uint32_t i (0); i != n; ++i)
      {
        const corner& a (in[i]);
        const corner& b (in[(i + 1) % n]);

        const float da (d (a));
        const float db (d (b));

        if (da >= 0.0f)
          out[r++] = a;

        if ((da >= 0.0f) != (db >= 0.0f))
          out[r++] = between (a, b, da / (da - db));
      }

      return r;
    }

    // Return channel c lit by l, rounded as a device stores it.
    //
    inline uint32_t
    shade (uint32_t c, float l) noexcept
    {
      const float v (static_cast<float> (c) * l + 0.5f);

      return static_cast<uint32_t> (v < 255.0f ? v : 255.0f);
    }

    // Fill the triangle a, b, c (clip space) of solid o within the span,
    // of the texture t, if any.
    //
    void
    fill_triangle (surface* s,
                   const solid_instance& o,
                   const texture_data* t,
                   const span& sp,
                   const corner& a,
                   const corner& b,
                   const corner& c) noexcept
    {
      const float w (o.x1 - o.x0);
      const float h (o.y1 - o.y0);

      // Into the surface's pixels: x and y over the rectangle, depth and
      // what is interpolated in perspective over w.
      //
      float px[3], py[3], pz[3], pw[3], pl[3], pu[3], pv[3];

      const corner* v[3] {&a, &b, &c};

      for (uint32_t k (0); k != 3; ++k)
      {
        const float iw (1.0f / v[k]->w);

        px[k] = o.x0 + (v[k]->x * iw * 0.5f + 0.5f) * w;
        py[k] = o.y0 + (v[k]->y * iw * 0.5f + 0.5f) * h;
        pz[k] = v[k]->z * iw;
        pw[k] = iw;
        pl[k] = v[k]->lit * iw;
        pu[k] = v[k]->u * iw;
        pv[k] = v[k]->v * iw;
      }

      const float area ((px[1] - px[0]) * (py[2] - py[0]) -
                        (py[1] - py[0]) * (px[2] - px[0]));

      if (area == 0.0f || !isfinite (area))
        return;

      const float inv (1.0f / area);

      // How the first two barycentric weights change a pixel across and
      // down (the third's is what's left), and so what is interpolated
      // over w, from which the texture's change in a pixel is found.
      //
      const float b0x ((py[1] - py[2]) * inv);
      const float b0y ((px[2] - px[1]) * inv);
      const float b1x ((py[2] - py[0]) * inv);
      const float b1y ((px[0] - px[2]) * inv);
      const float b2x (-b0x - b1x);
      const float b2y (-b0y - b1y);

      // Whether a pixel of weight b, which grows by (x, y) a pixel across
      // and down, is inside. One on an edge is inside one of the two
      // triangles that share it, the one it grows into rightward (or, of a
      // level edge, downward), so that a blended solid isn't blended twice
      // along it.
      //
      auto inside = [] (float b, float x, float y) noexcept
      {
        return b > 0.0f ||
               (b == 0.0f && (x > 0.0f || (x == 0.0f && y > 0.0f)));
      };

      auto across = [b0x, b1x] (const float* f) noexcept
      {
        return b0x * (f[0] - f[2]) + b1x * (f[1] - f[2]);
      };

      auto down = [b0y, b1y] (const float* f) noexcept
      {
        return b0y * (f[0] - f[2]) + b1y * (f[1] - f[2]);
      };

      const float ux (across (pu)), uy (down (pu));
      const float vx (across (pv)), vy (down (pv));
      const float wx (across (pw)), wy (down (pw));

      const float tw (t != nullptr ? static_cast<float> (t->width) : 0.0f);
      const float th (t != nullptr ? static_cast<float> (t->height) : 0.0f);

      int32_t x0 (static_cast<int32_t> (
        floorf (min_f (px[0], min_f (px[1], px[2])))));
      int32_t y0 (static_cast<int32_t> (
        floorf (min_f (py[0], min_f (py[1], py[2])))));
      int32_t x1 (static_cast<int32_t> (
        ceilf (max_f (px[0], max_f (px[1], px[2])))) + 1);
      int32_t y1 (static_cast<int32_t> (
        ceilf (max_f (py[0], max_f (py[1], py[2])))) + 1);

      if (x0 < sp.x0) x0 = sp.x0;
      if (y0 < sp.y0) y0 = sp.y0;
      if (x1 > sp.x1) x1 = sp.x1;
      if (y1 > sp.y1) y1 = sp.y1;

      const uint32_t ink (o.color);

      for (int32_t y (y0); y < y1; ++y)
      {
        const float cy (static_cast<float> (y) + 0.5f);

        for (int32_t x (x0); x < x1; ++x)
        {
          const float cx (static_cast<float> (x) + 0.5f);

          // The barycentric weights, of the same sign as the area inside
          // the triangle whichever way it winds.
          //
          const float b0 (((px[1] - cx) * (py[2] - cy) -
                           (py[1] - cy) * (px[2] - cx)) * inv);
          const float b1 (((px[2] - cx) * (py[0] - cy) -
                           (py[2] - cy) * (px[0] - cx)) * inv);
          const float b2 (((px[0] - cx) * (py[1] - cy) -
                           (py[0] - cy) * (px[1] - cx)) * inv);

          if (!inside (b0, b0x, b0y) ||
              !inside (b1, b1x, b1y) ||
              !inside (b2, b2x, b2y))
            continue;

          const float z (b0 * pz[0] + b1 * pz[1] + b2 * pz[2]);
          const size_t i (static_cast<size_t> (y) * s->width +
                          static_cast<size_t> (x));

          if (z < 0.0f || z > 1.0f || !(z < s->depth[i]))
            continue;

          const float iw (1.0f / (b0 * pw[0] + b1 * pw[1] + b2 * pw[2]));
          const float l  ((b0 * pl[0] + b1 * pl[1] + b2 * pl[2]) * iw);

          float tc[4] {1.0f, 1.0f, 1.0f, 1.0f};

          if (t != nullptr)
          {
            const float u ((b0 * pu[0] + b1 * pu[1] + b2 * pu[2]) * iw);
            const float v ((b0 * pv[0] + b1 * pv[1] + b2 * pv[2]) * iw);

            // Of (u, v) = (U / W, V / W), each changes by (U' - u W') / W
            // and is then in the texture's pixels.
            //
            const float dux ((ux - u * wx) * iw * tw);
            const float dvx ((vx - v * wx) * iw * th);
            const float duy ((uy - u * wy) * iw * tw);
            const float dvy ((vy - v * wy) * iw * th);

            sample (*t, u, v,
                    max_f (dux * dux + dvx * dvx, duy * duy + dvy * dvy),
                    tc);
          }

          // Its alpha, of 255, which decides whether it is drawn at all.
          //
          const float a (static_cast<float> (color_alpha (ink)) * tc[3]);

          if (a < static_cast<float> (o.cutoff))
            continue;

          const uint32_t sc[3] {shade (color_red (ink), l * tc[0]),
                                shade (color_green (ink), l * tc[1]),
                                shade (color_blue (ink), l * tc[2])};

          if (o.blend == solid_blend::opaque)
          {
            s->depth[i]  = z;
            s->pixels[i] = rgba (sc[0], sc[1], sc[2], color_alpha (ink));
            continue;
          }

          // Otherwise as the device blends, which leaves depth as it is.
          //
          const uint32_t d (s->pixels[i]);
          const float    dc[3] {static_cast<float> (color_red (d)),
                                static_cast<float> (color_green (d)),
                                static_cast<float> (color_blue (d))};
          const float    da (static_cast<float> (color_alpha (d)));
          const float    sa (a * (1.0f / 255.0f));

          float    oc[3] {};
          uint32_t oa (0);

          switch (o.blend)
          {
            case solid_blend::alpha:
            case solid_blend::premultiplied:
            {
              const bool m (o.blend == solid_blend::alpha);

              for (uint32_t k (0); k != 3; ++k)
                oc[k] = static_cast<float> (sc[k]) * (m ? sa : 1.0f) +
                        dc[k] * (1.0f - sa);

              oa = static_cast<uint32_t> (a + da * (1.0f - sa) + 0.5f);
              break;
            }
            case solid_blend::add:
            {
              for (uint32_t k (0); k != 3; ++k)
                oc[k] = static_cast<float> (sc[k]) + dc[k];

              oa = color_alpha (d);
              break;
            }
            default:
              LIBCANVAS_UNREACHABLE ();
          }

          auto byte = [] (float v) noexcept
          {
            return static_cast<uint32_t> (v < 254.5f ? v + 0.5f : 255.0f);
          };

          s->pixels[i] = rgba (byte (oc[0]),
                               byte (oc[1]),
                               byte (oc[2]),
                               oa < 255 ? oa : 255);
        }
      }
    }

    void
    draw_solid (surface* s,
                const solid_instance& o,
                const rect& c,
                const solid_source& ss) noexcept
    {
      if (o.mesh >= ss.mesh_count)
        return;

      const mesh_data&    m (ss.meshes[o.mesh]);
      const texture_data* tx (o.texture < ss.texture_count &&
                              m.uv != nullptr
                              ? ss.textures + o.texture
                              : nullptr);

      if (o.first > m.index_count || o.count > m.index_count - o.first)
        return;
      const span sp (covered (s, rect {o.x0, o.y0, o.x1, o.y1}, c));

      if (sp.x0 >= sp.x1 || sp.y0 >= sp.y1)
        return;

      if ((o.flags & solid_clear) != 0)
        for (int32_t y (sp.y0); y != sp.y1; ++y)
          for (int32_t x (sp.x0); x != sp.x1; ++x)
            s->depth[static_cast<size_t> (y) * s->width +
                     static_cast<size_t> (x)] = 1.0f;

      const float* t (o.transform);

      for (uint32_t i (o.first), e (o.first + o.count); i + 2 < e; i += 3)
      {
        corner p[3];
        bool   bad (false);

        for (uint32_t k (0); k != 3; ++k)
        {
          const uint32_t v (m.index[i + k]);

          if (v >= m.vertex_count)
          {
            bad = true;
            break;
          }

          const float* q (m.position + v * 3);
          const float* n (m.normal + v * 3);

          p[k].x = t[0] * q[0] + t[4] * q[1] + t[8] * q[2] + t[12];
          p[k].y = t[1] * q[0] + t[5] * q[1] + t[9] * q[2] + t[13];
          p[k].z = t[2] * q[0] + t[6] * q[1] + t[10] * q[2] + t[14];
          p[k].w = t[3] * q[0] + t[7] * q[1] + t[11] * q[2] + t[15];

          p[k].lit = solid_ambient + (1.0f - solid_ambient) *
                     fabsf (n[0] * o.lx + n[1] * o.ly + n[2] * o.lz);

          p[k].u = m.uv != nullptr ? m.uv[v * 2] : 0.0f;
          p[k].v = m.uv != nullptr ? m.uv[v * 2 + 1] : 0.0f;
        }

        if (bad)
          continue;

        // Cut away what is in front of the near plane (z < 0) and past the
        // far one (z > w). What remains is in front of the eye, so w is
        // positive there, and the sides are left to the span.
        //
        corner a[5];
        corner b[5];

        uint32_t n (cut (p, 3, a, &past_near));
        n = cut (a, n, b, &before_far);

        for (uint32_t k (1); k + 1 < n; ++k)
          fill_triangle (s, o, tx, sp, b[0], b[k], b[k + 1]);
      }
    }
  }

  bool
  surface_create (surface* s, uint32_t w, uint32_t h) noexcept
  {
    // Start with a proper empty surface so a failed reservation leaves
    // something surface_destroy() can still handle.
    //
    memset (s, 0, sizeof (surface));

    s->pixels = buffer_reserve_array<uint32_t> (w * h);
    s->depth  = buffer_reserve_array<float> (w * h);

    if (s->pixels == nullptr || s->depth == nullptr)
    {
      buffer_release_array (s->pixels, w * h);
      buffer_release_array (s->depth, w * h);

      memset (s, 0, sizeof (surface));
      return false;
    }

    // Set the dimensions only once the storage is there. We use them later to
    // release the reservation, so a non-zero size always means pixels were
    // successfully reserved.
    //
    s->width  = w;
    s->height = h;

    return true;
  }

  void
  surface_destroy (surface* s) noexcept
  {
    // Keep the dimensions until after release since they are part of the
    // reservation size.
    //
    buffer_release_array (s->pixels, s->width * s->height);
    buffer_release_array (s->depth, s->width * s->height);

    memset (s, 0, sizeof (surface));
  }

  void
  surface_clear (surface* s, uint32_t color) noexcept
  {
    uint32_t n (s->width * s->height);

    for (uint32_t i (0); i != n; ++i)
      s->pixels[i] = color;
  }

  uint32_t
  surface_at (const surface* s, uint32_t x, uint32_t y) noexcept
  {
    LIBCANVAS_PRE (x < s->width && y < s->height);

    return s->pixels[y * s->width + x];
  }

  void
  rasterize (surface* s,
             const draw_data& d,
             const atlas& t,
             const solid_source& ss) noexcept
  {
    // The compiler has already put commands and instances in painter's order.
    // Preserve it here since each blend depends on what was drawn before it.
    //
    for (uint32_t i (0); i != d.command_count; ++i)
    {
      const draw_command& c (d.commands[i]);

      if (c.solid != UINT32_MAX)
      {
        draw_solid (s, d.solids[c.solid], c.clip, ss);
        continue;
      }

      // A command is also where the clip changes, so all the instances in
      // this range use the same one.
      //
      for (uint32_t j (0); j != c.count; ++j)
      {
        const quad_instance& q (d.instances[c.first + j]);

        // Glyphs use the same instance stream, with some fields carrying
        // atlas coordinates. The flag is what switches that interpretation.
        //
        if ((q.flags & quad_glyph) != 0)
          draw_glyph (s, q, c.clip, t);
        else if ((q.flags & quad_segment) != 0)
          draw_segment (s, q, c.clip);
        else
          draw_rect (s, q, c.clip);
      }
    }
  }

  namespace
  {
    uint32_t
    crc32_of (const uint8_t* p, size_t n, uint32_t c) noexcept
    {
      static uint32_t table[256];
      static bool     ready (false);

      if (!ready)
      {
        // Generate the table instead of carrying 256 constants just for the
        // PNG writer. This is done once and is insignificant next to writing
        // the image.
        //
        for (uint32_t i (0); i != 256; ++i)
        {
          uint32_t v (i);

          for (int k (0); k != 8; ++k)
            v = (v & 1) != 0 ? 0xedb88320u ^ (v >> 1) : v >> 1;

          table[i] = v;
        }

        ready = true;
      }

      // Keep c in the usual externally-complemented form, so that chunk() can
      // checksum the type and then continue with the data without needing a
      // separate CRC interface.
      //
      c = ~c;

      for (size_t i (0); i != n; ++i)
        c = table[(c ^ p[i]) & 0xff] ^ (c >> 8);

      return ~c;
    }

    void
    put32 (uint8_t* p, uint32_t v) noexcept
    {
      // PNG uses big-endian integers irrespective of the host.
      //
      p[0] = static_cast<uint8_t> (v >> 24);
      p[1] = static_cast<uint8_t> (v >> 16);
      p[2] = static_cast<uint8_t> (v >> 8);
      p[3] = static_cast<uint8_t> (v);
    }

    bool
    chunk (FILE* f, const char* tag, const uint8_t* data, size_t n) noexcept
    {
      // Put the length and type together since we write them first. Note that
      // the length is only the data size.
      //
      uint8_t head[8];

      put32 (head, static_cast<uint32_t> (n));
      memcpy (head + 4, tag, 4);

      // The CRC covers the type followed by the data. crc32_of() is arranged
      // so we can feed these two pieces separately.
      //
      uint32_t c (crc32_of (head + 4, 4, 0));

      if (n != 0)
        c = crc32_of (data, n, c);

      uint8_t tail[4];

      put32 (tail, c);

      return fwrite (head, 1, 8, f) == 8 &&
             (n == 0 || fwrite (data, 1, n, f) == n) &&
             fwrite (tail, 1, 4, f) == 4;
    }
  }

  bool
  surface_write_png (const surface* s, const char* path) noexcept
  {
    FILE* f (fopen (path, "wb"));

    if (f == nullptr)
      return false;

    // This writer is here so the reference rasterizer can produce an image
    // without acquiring another library dependency. For that use we don't
    // care much about the resulting file size, which lets us make the zlib
    // stream out of uncompressed blocks below.
    //
    static const uint8_t magic[8] {
      0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};

    bool ok (fwrite (magic, 1, 8, f) == 8);

    // Start with the image header. The surface is already RGBA8, so there is
    // very little to decide here.
    //
    uint8_t ihdr[13];

    put32 (ihdr, s->width);
    put32 (ihdr + 4, s->height);

    ihdr[8]  = 8;  // Bits per channel.
    ihdr[9]  = 6;  // RGBA.
    ihdr[10] = 0;
    ihdr[11] = 0;
    ihdr[12] = 0;

    ok = ok && chunk (f, "IHDR", ihdr, 13);

    // PNG prefixes every scanline with its filter method. Use no filtering
    // and build the resulting byte stream in one allocation so it can be fed
    // to the stored-block encoder below.
    //
    size_t row (static_cast<size_t> (s->width) * 4 + 1);
    size_t raw (row * s->height);

    uint8_t* data (static_cast<uint8_t*> (malloc (raw)));

    if (data == nullptr)
    {
      fclose (f);
      return false;
    }

    for (uint32_t y (0); y != s->height; ++y)
    {
      uint8_t* p (data + row * y);

      *p++ = 0; // No filter.

      for (uint32_t x (0); x != s->width; ++x)
      {
        uint32_t c (s->pixels[y * s->width + x]);

        // Don't depend on how rgba() happens to pack a uint32_t on this
        // machine. PNG wants the bytes in this order.
        //
        *p++ = static_cast<uint8_t> (color_red (c));
        *p++ = static_cast<uint8_t> (color_green (c));
        *p++ = static_cast<uint8_t> (color_blue (c));
        *p++ = static_cast<uint8_t> (color_alpha (c));
      }
    }

    // A stored DEFLATE block can hold at most 65535 bytes and needs five
    // bytes of framing. Reserve for all of those plus the zlib header and
    // checksum.
    //
    // Note that this can reserve one block more than we end up using when raw
    // is an exact multiple of 65535. It's an upper bound and keeps the sizing
    // independent of the block loop below.
    //
    size_t zn (2 + raw + (raw / 65535 + 1) * 5 + 4);

    uint8_t* z (static_cast<uint8_t*> (malloc (zn)));

    if (z == nullptr)
    {
      free (data);
      fclose (f);
      return false;
    }

    size_t o (0);

    // zlib header for DEFLATE with a 32K window and no preset dictionary.
    //
    z[o++] = 0x78;
    z[o++] = 0x01;

    size_t left (raw);
    size_t at (0);

    // Split the image into stored blocks. There is a slightly odd empty-input
    // case here: DEFLATE still needs a final block, so enter the loop once
    // even when there are no bytes.
    //
    while (left != 0 || at == 0)
    {
      uint16_t n (static_cast<uint16_t> (left > 65535 ? 65535 : left));

      bool last (static_cast<size_t> (n) == left);

      // BTYPE is zero for a stored block, so BFINAL is the only bit to set in
      // this byte.
      //
      z[o++] = last ? 1 : 0;

      // Stored block lengths are little-endian. They are followed by the
      // one's complement so the decoder can catch a damaged block header.
      //
      z[o++] = static_cast<uint8_t> (n);
      z[o++] = static_cast<uint8_t> (n >> 8);
      z[o++] = static_cast<uint8_t> (~n);
      z[o++] = static_cast<uint8_t> (~n >> 8);

      memcpy (z + o, data + at, n);

      o += n;
      at += n;
      left -= n;

      if (last)
        break;
    }

    // zlib wants Adler-32 of the original bytes after the DEFLATE stream. Do
    // the simple version here. PNG writing isn't on a path where optimizing
    // this checksum would buy us anything useful.
    //
    uint32_t a (1);
    uint32_t b (0);

    for (size_t i (0); i != raw; ++i)
    {
      a = (a + data[i]) % 65521;
      b = (b + a) % 65521;
    }

    put32 (z + o, (b << 16) | a);
    o += 4;

    // The complete zlib stream fits naturally in one IDAT chunk. Follow it
    // with the mandatory empty IEND and we're done.
    //
    ok = ok && chunk (f, "IDAT", z, o);
    ok = ok && chunk (f, "IEND", nullptr, 0);

    free (z);
    free (data);

    // fclose() may be where a buffered write failure is finally reported, so
    // include it in the result.
    //
    return fclose (f) == 0 && ok;
  }
}
