#include <libcanvas/draw.hxx>

#include <cmath>
#include <cstring>

#include <libcanvas/buffer.hxx>

using namespace std;

namespace canvas
{
  namespace
  {
    // Compare two clipping rectangles.
    //
    // Note that we do this for essentially every drawable element below, so
    // keep this as boring as possible. There is no fuzzy comparison involved
    // here: these are the rectangles produced by layout and two commands can
    // only be joined if the renderer would see the same clip.
    //
    inline bool
    clip_equal (const rect& a, const rect& b) noexcept
    {
      return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
    }

    // Start a new command.
    //
    // The idea is that commands describe runs in the instance array. So first
    // is where this run starts and count is filled in as instances are added
    // to it below. In the common case we don't get here at all since adjacent
    // elements normally extend the command already open.
    //
    // Keep this out of line for that reason. open_command() is called for
    // every rectangle and text run and we want its usual path to amount to
    // checking the last command and returning.
    //
    // Note also that the arrays are fixed-size reservations. Running out of
    // commands is therefore a normal generation limit, not something we can
    // recover from by growing the array here.
    //
    [[gnu::noinline]] bool
    append_command (draw_list* d,
                    const rect& clip,
                    uint32_t texture,
                    uint32_t first) noexcept
    {
      if (d->command_count == d->command_capacity)
        return false;

      // Start with an empty run. The caller increments count only after it
      // has actually written an instance.
      //
      d->commands[d->command_count] =
        draw_command {clip, texture, first, 0, UINT32_MAX};

      d->command_count += 1;

      return true;
    }

    // Extend the current command if possible or open a new one.
    //
    // There are two things that can force a split here. One is the clipping
    // rectangle and the other is the texture that has to be bound for the
    // run. Everything else needed to draw the instance lives in the instance
    // itself.
    //
    inline bool
    open_command (draw_list* d,
                  const rect& clip,
                  uint32_t texture,
                  uint32_t first) noexcept
    {
      if (d->command_count != 0)
      {
        draw_command& c (d->commands[d->command_count - 1]);

        // Texture zero means that this instance doesn't sample a texture (a
        // normal rectangle, for example). Such an instance can live in either
        // an untextured command or a textured one since the bound texture is
        // simply ignored by it.
        //
        // There is one slightly interesting case here. If an untextured
        // rectangle opened the command and a glyph follows it, then we can
        // still keep the two together by assigning the glyph texture to the
        // command. The rectangle doesn't care what is bound and the glyph now
        // gets the texture it needs.
        //
        // Once the command has a non-zero texture, though, another different
        // non-zero texture really does require a new command.
        //
        if (c.solid == UINT32_MAX && clip_equal (c.clip, clip) &&
            (texture == 0 || c.texture == 0 || c.texture == texture))
        {
          if (c.texture == 0)
            c.texture = texture;

          return true;
        }
      }

      return append_command (d, clip, texture, first);
    }
  }

  bool
  draw_list_create (draw_list* d, const draw_config& c) noexcept
  {
    // Start with an empty draw list. Besides being the state we want on
    // success before filling in the reservations, this lets us use destroy()
    // for cleanup if only one of the two reservations below succeeds.
    //
    memset (d, 0, sizeof (draw_list));

    // Reserve both arrays once. They are reused from frame to frame and never
    // moved while the draw list is alive. Apart from avoiding allocation in
    // generate_draw_data(), this also means all the indices we put into draw
    // commands remain valid while a frame is being generated.
    //
    d->commands  = buffer_reserve_array<draw_command> (c.command_capacity);
    d->instances = buffer_reserve_array<quad_instance> (c.instance_capacity);
    d->solids    = buffer_reserve_array<solid_instance> (c.solid_capacity);

    if (d->commands == nullptr || d->instances == nullptr ||
        d->solids == nullptr)
    {
      // This is also why the object was zeroed first: destroy() can handle
      // whichever reservation, if any, we managed to make.
      //
      draw_list_destroy (d);
      return false;
    }

    d->command_capacity  = c.command_capacity;
    d->instance_capacity = c.instance_capacity;
    d->solid_capacity    = c.solid_capacity;

    return true;
  }

  void
  draw_list_destroy (draw_list* d) noexcept
  {
    // The capacities are part of the reservation information, so make sure we
    // pass back the values recorded by create().
    //
    buffer_release_array (d->commands, d->command_capacity);
    buffer_release_array (d->instances, d->instance_capacity);
    buffer_release_array (d->solids, d->solid_capacity);

    // Leave the object in the same empty state as before create(). This is
    // also useful for the partial-construction path above.
    //
    memset (d, 0, sizeof (draw_list));
  }

  void
  generate_draw_data (draw_list* d,
                      const frame* f,
                      const glyph_source& g,
                      const placement* place) noexcept
  {
    // The storage itself survives between frames. We only rewind the used
    // portions and overwrite them as we generate this one.
    //
    d->command_count  = 0;
    d->instance_count = 0;
    d->solid_count    = 0;

    const uint32_t n (f->element_count);

    // Styles are kept in logical units (see frame::scale), so their lengths
    // are taken to physical pixels here, for the elements actually drawn.
    //
    const float k (f->scale);

    for (uint32_t i (0); i != n; ++i)
    {
      // Layout has already done the relatively expensive part of deciding
      // whether an element can contribute anything inside its clip. So don't
      // repeat any of that here; an invisible element simply produces no
      // instances.
      //
      // Long scrolling lists gain the most from this. There may be ten
      // thousand elements in the frame while only the twenty or so currently
      // visible ones make it this far.
      //
      if (f->visible[i] == 0)
        continue;

      const style& s (f->styles[f->style_index[i]]);
      const rect&  b (f->bounds[i]);
      const rect&  c (f->clip[i]);

      // placement is optional since most interfaces are still just ordinary
      // two-dimensional UI. Using placement_none in that case lets the rest
      // of the code use the same instance format without sprinkling special
      // cases through the rectangle and glyph paths.
      //
      const placement& w (place != nullptr ? place[i] : placement_none);

      if (style_draws (s))
      {
        // Rectangles don't need a texture, hence zero here. open_command()
        // can normally add this rectangle to the run already in progress
        // provided the clip is unchanged.
        //
        if (!open_command (d, c, 0, d->instance_count))
          break;

        // We cannot grow the reservation here. Bail out before writing the
        // instance if the frame turned out to need more than was configured.
        //
        if (d->instance_count == d->instance_capacity)
          break;

        // Apply opacity to the colors now. It is constant for the whole
        // element, so there is no reason to carry it all the way to the
        // fragment shader and multiply the same values for every pixel.
        //
        float o (s.opacity);

        d->instances[d->instance_count] =
          quad_instance {b.x0,
                         b.y0,
                         b.x1,
                         b.y1,
                         w.px, w.py, w.pz,
                         w.qx, w.qy, w.qz, w.qw,
                         w.scale,
                         color_fade (s.background, o),
                         color_fade (s.background_alt, o),
                         color_fade (s.border, o),
                         corners_scaled (s.corner, k),
                         s.border_width * k,
                         s.flags | quad_rect};

        // Now that the instance is there, include it in the command we opened
        // above. Note that count is updated after the store so a command
        // never describes an instance that wasn't actually written.
        //
        d->instance_count += 1;
        d->commands[d->command_count - 1].count += 1;
      }

      // Then the element's shapes, over its rectangle (and under its text),
      // moved from its corner to where it is. They don't sample a texture
      // either, so they normally join the rectangle's command.
      //
      // A solid ends the command and gets one by itself, and the shapes after
      // it start yet another. The first solid drawn into a rectangle clears
      // its depth, and so does one drawn into another rectangle than the
      // solid before it.
      //
      if ((f->flags[i] & element_shaped) != 0)
      {
        rect last {};
        bool any (false);

        for (uint32_t h (f->shape_first[i]);
             h != UINT32_MAX && d->instance_count != d->instance_capacity;
             h = f->shape_next[h])
        {
          const rect r {b.x0 + f->shape_x0[h],
                        b.y0 + f->shape_y0[h],
                        b.x0 + f->shape_x1[h],
                        b.y0 + f->shape_y1[h]};

          if (f->shape_kinds[h] == shape_kind::solid)
          {
            if (d->solid_count == d->solid_capacity ||
                !append_command (d, c, 0, d->instance_count))
              break;

            solid_instance& o  (d->solids[d->solid_count]);
            const solid&    sd (f->shape_solids[h]);

            memcpy (o.transform, &sd.transform, sizeof (mat4));

            o.x0      = r.x0;
            o.y0      = r.y0;
            o.x1      = r.x1;
            o.y1      = r.y1;
            o.lx      = sd.light.x;
            o.ly      = sd.light.y;
            o.lz      = sd.light.z;
            o.mesh    = sd.mesh;
            o.first   = sd.first;
            o.count   = sd.count;
            o.texture = sd.texture;
            o.color   = color_fade (sd.color, s.opacity);
            o.flags   = 0;
            o.blend   = sd.blend;
            o.cutoff  = sd.cutoff;

            if (!any || !clip_equal (last, r))
              o.flags |= solid_clear;

            d->commands[d->command_count - 1].solid = d->solid_count;
            d->solid_count += 1;

            last = r;
            any  = true;
            continue;
          }

          if (!open_command (d, c, 0, d->instance_count))
            break;

          const bool segment (f->shape_kinds[h] == shape_kind::segment);

          d->instances[d->instance_count] =
            quad_instance {r.x0,
                           r.y0,
                           r.x1,
                           r.y1,
                           w.px, w.py, w.pz,
                           w.qx, w.qy, w.qz, w.qw,
                           w.scale,
                           color_fade (f->shape_color[h], s.opacity),
                           0,
                           color_fade (f->shape_border[h], s.opacity),
                           0,
                           f->shape_width[h],
                           segment ? quad_segment : quad_ellipse};

          d->instance_count += 1;
          d->commands[d->command_count - 1].count += 1;
        }
      }

      // The rectangle and text parts of an element are independent. If this
      // isn't a text element, then we are done with it.
      //
      if ((f->flags[i] & element_text) == 0)
        continue;

      // First check the attached text itself. Normally element_text implies
      // there is something here, but keeping the empty case valid makes text
      // replacement and clearing considerably less special elsewhere.
      //
      text_ref t (f->text[i]);

      if (t.size == 0)
        continue;

      // And then check the shaped run. Shaping is done when the text is
      // attached to the frame, so all we keep here is a range into the shared
      // shaped glyph array.
      //
      // Note that a non-empty input string can still end up with no drawable
      // glyphs, which is why this is a separate check.
      //
      text_ref run (f->text_run[i]);

      if (run.size == 0)
        continue;

      // From here on the instances are glyphs and therefore need the atlas
      // texture. As with rectangles, adjacent runs using the same clip and
      // texture will normally collapse into the command already open.
      //
      if (!open_command (d, c, g.texture, d->instance_count))
        break;

      // The glyph positions themselves are already known. All that remains is
      // to move the complete run to the element origin and account for the
      // requested alignment.
      //
      // Keep the alignment offset outside the glyph loop. The text extent was
      // recorded at shaping time, so centered and end alignment are just a
      // subtraction here regardless of how many glyphs there are.
      //
      float ax (0.0f);
      float ay (0.0f);

      {
        uint32_t fl (f->flags[i]);

        if ((fl & element_text_center_x) != 0)
          ax = (b.x1 - b.x0 - f->text_size[0][i]) * 0.5f;
        else if ((fl & element_text_end_x) != 0)
          ax = b.x1 - b.x0 - f->text_size[0][i];

        if ((fl & element_text_center_y) != 0)
          ay = (b.y1 - b.y0 - f->text_size[1][i]) * 0.5f;
        else if ((fl & element_text_end_y) != 0)
          ay = b.y1 - b.y0 - f->text_size[1][i];
      }

      // The color is also common to the complete run, including the element
      // opacity, so calculate it once before walking the glyphs.
      //
      uint32_t ink (color_fade (s.text, s.opacity));

      for (uint32_t k (0); k != run.size; ++k)
      {
        // Unlike failure to open a command, filling the instance array in the
        // middle of a text run only stops this run. The outer loop will then
        // reach the same limit again if there are more elements. So the check
        // can stay next to the write that it protects.
        //
        if (d->instance_count == d->instance_capacity)
          break;

        // run.offset is the start of this element's shaped text in the
        // frame-wide glyph array. At this point the glyph already has its
        // position relative to the text origin, its size, and its atlas
        // coordinates. No font machinery is involved in draw generation.
        //
        const shaped_glyph& sg (f->shaped[run.offset + k]);

        // Put the bitmap on whole pixels. It was rasterized for whole
        // pixels, but the pen, a centered run's alignment, and the element
        // (a tab after one with a fractional width, say) can all leave it
        // between two, where the GPU's linear filter spreads each texel
        // over both and the text comes out blurred. Round each glyph on its
        // own, from the unsnapped position, so that the spacing is off by
        // at most a pixel rather than accumulating along the run.
        //
        float x (floorf (b.x0 + ax + sg.x + 0.5f));
        float y (floorf (b.y0 + ay + sg.y + 0.5f));

        d->instances[d->instance_count] =
          quad_instance {x,
                         y,
                         x + sg.w,
                         y + sg.h,
                         w.px, w.py, w.pz,
                         w.qx, w.qy, w.qz, w.qw,
                         w.scale,
                         ink,
                         sg.uv0,
                         sg.uv1 & ~texel_color,
                         0,
                         0.0f,
                         (sg.uv1 & texel_color) != 0
                         ? quad_glyph | quad_color
                         : quad_glyph};

        // The command was opened once for the complete run above. Each glyph
        // we successfully append simply extends it by one instance.
        //
        d->instance_count += 1;
        d->commands[d->command_count - 1].count += 1;
      }
    }
  }
}
