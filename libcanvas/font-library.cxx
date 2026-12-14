#include <libcanvas/font-library.hxx>

#include <cstdio>    // fprintf()
#include <cstdlib>   // calloc(), free()
#include <cstring>   // strlen(), memset()
#include <algorithm> // max()

#include <libcanvas/font-source.hxx>

#include <hb-ft.h>

#include <libcanvas/buffer.hxx>

#include <libcanvas/key.hxx>

using namespace std;

namespace canvas
{
  font_library*
  font_open (const font_config& c) noexcept
  {
    // Zeroing the object here is useful for more than initialization. The
    // construction below has several places where only part of the library
    // exists and we use font_close() to unwind all of them. Zero gives that
    // function sensible values for everything we have not reached yet.
    //
    font_library* l (static_cast<font_library*> (
      calloc (1, sizeof (font_library))));

    if (l == nullptr)
      return nullptr;

    // Start with FreeType since every face we open later belongs to this
    // library. At this point nothing else has been acquired, so its failure
    // path is the simple one.
    //
    if (FT_Init_FreeType (&l->ft) != 0)
    {
      fprintf (stderr, "canvas: unable to start FreeType\n");

      free (l);
      return nullptr;
    }

    // The machine's fonts are what turn a description such as
    // "sans-serif" into an actual file on this machine (see
    // font-source.hxx). Treat failure to start them as failure to open the
    // font library; there isn't a useful font_load() implementation
    // without them.
    //
    if (!font_source_open ())
    {
      fprintf (stderr, "canvas: unable to find the system's fonts\n");

      FT_Done_FreeType (l->ft);
      free (l);

      return nullptr;
    }

    // Reserve the rest, after which there can be several live pieces,
    // including an incompletely constructed atlas. font_close() is written
    // to accept that state, so we use it as the common cleanup path.
    //
    // One HarfBuzz buffer serves all shaping: hb_buffer_reset() keeps the
    // storage it has grown, and strings are shaped one after another and
    // never concurrently through the same library.
    //
    // The coverage atlas's table is generous. There is no resize path and
    // linear probing stays cheap while most slots are empty. A normal
    // interface is nowhere near four thousand distinct rasterized glyphs. The
    // color atlas holds emoji, which are fewer and larger.
    //
    const size_t scratch (size_t (4) * font_scratch_texels);

    l->shaping         = hb_buffer_create ();
    l->scratch.rows    = buffer_reserve_array<float> (scratch);
    l->scratch.texels  = buffer_reserve_array<uint8_t> (scratch);
    l->runs.text       = buffer_reserve_array<char> (font_run_text);
    l->runs.glyphs     = buffer_reserve_array<shaped_glyph> (
                           font_run_glyphs);

    if (l->shaping == nullptr           ||
        l->scratch.rows == nullptr      ||
        l->scratch.texels == nullptr    ||
        l->runs.text == nullptr         ||
        l->runs.glyphs == nullptr       ||
        !glyph_atlas_create (&l->atlas, c.atlas_size, 1, 4096) ||
        !glyph_atlas_create (&l->color_atlas, c.atlas_size, 4, 1024))
    {
      font_close (l);
      return nullptr;
    }

    return l;
  }

  void
  font_close (font_library* l) noexcept
  {
    // Besides the ordinary close path, this is also used by font_open() while
    // construction is only partially complete.
    //
    if (l == nullptr)
      return;

    // A face enters the table only after both its FreeType face and
    // HarfBuzz font have been created. Destroy the HarfBuzz side first since
    // it was created from the FreeType face.
    //
    font_faces& fs (l->faces);

    for (uint32_t i (0); i != fs.count; ++i)
    {
      hb_font_destroy (fs.hb[i]);
      FT_Done_Face (fs.ft[i]);
    }

    glyph_atlas_destroy (&l->atlas);
    glyph_atlas_destroy (&l->color_atlas);

    const size_t scratch (size_t (4) * font_scratch_texels);

    buffer_release_array (l->scratch.rows, scratch);
    buffer_release_array (l->scratch.texels, scratch);
    buffer_release_array (l->runs.text, font_run_text);
    buffer_release_array (l->runs.glyphs, font_run_glyphs);

    if (l->shaping != nullptr)
      hb_buffer_destroy (l->shaping);

    // All faces are gone at this point, so FreeType itself can go as well.
    //
    if (l->ft != nullptr)
      FT_Done_FreeType (l->ft);

    free (l);
  }

  uint32_t
  find_face (const font_library& l, uint64_t name, uint32_t pixels) noexcept
  {
    const font_faces& fs (l.faces);

    for (uint32_t i (0); i != fs.count; ++i)
    {
      if (fs.name[i] == name && fs.pixels[i] == pixels)
        return i;
    }

    return UINT32_MAX;
  }

  uint32_t
  add_face (font_library& l,
            FT_Face ft,
            uint64_t name,
            float pixel_size) noexcept
  {
    LIBCANVAS_PRE (ft != nullptr);
    LIBCANVAS_PRE (pixel_size > 0.0f);

    font_faces& fs (l.faces);

    if (fs.count == font_max_faces)
    {
      FT_Done_Face (ft);
      return UINT32_MAX;
    }

    // Set the size before looking at any scaled metrics and before
    // constructing the HarfBuzz font. The same FreeType face is later used
    // to rasterize the glyph indices HarfBuzz gives us, so there is one size
    // in effect for the whole face.
    //
    // A face of fixed sizes (bitmaps) can only be set to one of them: the
    // smallest at least as large as asked for (scaled down, which keeps
    // detail), or else the largest (scaled up).
    //
    float   scale (1.0f);
    uint8_t flags (FT_HAS_COLOR (ft) ? face_color : face_none);

    if (!FT_IS_SCALABLE (ft) && ft->num_fixed_sizes > 0)
    {
      auto ppem = [ft] (int i)
      {
        return static_cast<float> (ft->available_sizes[i].y_ppem) / 64.0f;
      };

      int best (0);
      for (int i (1); i != ft->num_fixed_sizes; ++i)
      {
        float b (ppem (best));
        float y (ppem (i));

        if ((b < pixel_size && y > b) || (y >= pixel_size && y < b))
          best = i;
      }

      if (FT_Select_Size (ft, best) != 0)
      {
        FT_Done_Face (ft);
        return UINT32_MAX;
      }

      scale  = pixel_size / ppem (best);
      flags |= face_fixed;
    }
    else if (FT_Set_Pixel_Sizes (ft,
                                 0,
                                 static_cast<FT_UInt> (pixel_size + 0.5f)) !=
             0)
    {
      FT_Done_Face (ft);
      return UINT32_MAX;
    }

    // Build HarfBuzz on the FreeType face itself, so shaping and
    // rasterization use the same face and size. The advances that we later
    // combine with FreeType's bitmap bearings depend on that most.
    //
    hb_font_t* hb (hb_ft_font_create_referenced (ft));

    if (hb == nullptr)
    {
      FT_Done_Face (ft);
      return UINT32_MAX;
    }

    // FreeType reports the scaled metrics in 26.6 pixel units. Convert them
    // at the boundary and keep the rest of canvas in its normal float
    // coordinate system.
    //
    // Note that FreeType's descender is negative. Our descent is a distance
    // below the baseline, so store its magnitude.
    //
    const FT_Size_Metrics& sm (ft->size->metrics);
    const float            unit (scale / 64.0f);

    font_metrics m {static_cast<float> (sm.ascender) * unit,
                    -static_cast<float> (sm.descender) * unit,
                    static_cast<float> (sm.height) * unit};

    // There is a small trap in using the recommended line height as the box
    // height. Some fonts recommend less than ascent plus descent. Noto Sans
    // at thirty four pixels, for example, recommends forty six while its
    // metrics span forty seven. Such a box would clip a glyph that reaches
    // the reported metrics, so we take the actual span first and only
    // increase it when the font recommends more spacing.
    //
    float line_box (max (m.ascent + m.descent, m.line_height));

    // Add the face. Note that we don't advance the count until the face is
    // complete, so font_close() can assume that every face below it owns
    // both objects.
    //
    uint32_t i (fs.count);

    fs.ft[i]             = ft;
    fs.hb[i]             = hb;
    fs.name[i]           = name;
    fs.pixels[i]         = static_cast<uint32_t> (pixel_size + 0.5f);
    fs.size[i]           = pixel_size;
    fs.scale[i]          = scale;
    fs.metrics[i]        = m;
    fs.line_box[i]       = line_box;
    fs.flags[i]          = flags;
    fs.fallback_count[i] = 0;

    fs.count = i + 1;
    return i;
  }

  font_id
  font_load (font_library* l,
             const char* description,
             float pixel_size) noexcept
  {
    LIBCANVAS_PRE (l != nullptr && description != nullptr);
    LIBCANVAS_PRE (pixel_size > 0.0f);

    // This function is expected to be called in the immediate-mode fashion:
    // say which font is wanted at the point text is being built and do that
    // again on the next frame. So first see if this exact request has
    // already opened a face. Note that we compare the rounded size FreeType
    // is given, or two sizes which rasterize identically could occupy
    // separate faces for no useful reason.
    //
    // We don't otherwise need to retain the description once it is
    // resolved, so we keep its key in the face and compare that.
    //
    uint32_t px (static_cast<uint32_t> (pixel_size + 0.5f));
    uint64_t name (key_text (key_root,
                             description,
                             strlen (description)).v);

    if (uint32_t i = find_face (*l, name, px); i != UINT32_MAX)
      return font_id {i + 1};

    // Faces are never removed (the atlases key glyphs by face index), so
    // bail out once the table is full.
    //
    if (l->faces.count == font_max_faces)
      return font_none;

    // Let the machine's fonts interpret the description, which is what
    // gives names such as "sans-serif" their machine-specific meaning
    // (see font-source.hxx). A matched font gives us a file and, for a
    // collection, the face index within that file.
    //
    font_file f;
    if (!font_source_match (description, f))
      return font_none;

    FT_Face ft (nullptr);
    if (FT_New_Face (l->ft, f.path, f.index, &ft) != 0)
      return font_none;

    uint32_t i (add_face (*l, ft, name, pixel_size));
    return i != UINT32_MAX ? font_id {i + 1} : font_none;
  }

  font_id
  font_load_memory (font_library* l,
                    const font_data& d,
                    float pixel_size) noexcept
  {
    LIBCANVAS_PRE (l != nullptr && d.bytes != nullptr);
    LIBCANVAS_PRE (pixel_size > 0.0f);

    // As font_load() does, but the source is identified by where it is and
    // how large it is: the bytes stay where they are for as long as the
    // library does, so the same address is the same font.
    //
    uint32_t px (static_cast<uint32_t> (pixel_size + 0.5f));
    uint64_t name (key_mix (key_mix (key_root,
                                     reinterpret_cast<uintptr_t> (d.bytes)),
                            d.size).v);

    if (uint32_t i = find_face (*l, name, px); i != UINT32_MAX)
      return font_id {i + 1};

    if (l->faces.count == font_max_faces)
      return font_none;

    // FreeType reads the face from the memory as it needs to rather than
    // copying it, which is why the bytes must outlive the library.
    //
    FT_Face ft (nullptr);
    if (FT_New_Memory_Face (l->ft,
                            d.bytes,
                            static_cast<FT_Long> (d.size),
                            0,
                            &ft) != 0)
      return font_none;

    uint32_t i (add_face (*l, ft, name, pixel_size));
    return i != UINT32_MAX ? font_id {i + 1} : font_none;
  }

  bool
  font_load_emoji (font_library* l, const font_data& d) noexcept
  {
    LIBCANVAS_PRE (l != nullptr);
    LIBCANVAS_PRE (d.bytes != nullptr && d.size != 0);

    // Open it once to see that it is a font. Its faces are opened at the
    // size of each primary that falls back on it.
    //
    FT_Face ft (nullptr);
    if (FT_New_Memory_Face (l->ft,
                            d.bytes,
                            static_cast<FT_Long> (d.size),
                            0,
                            &ft) != 0)
      return false;

    FT_Done_Face (ft);

    // Forget what was resolved for characters (the emoji face may have
    // them now) and what was shaped with it.
    //
    memset (l->resolution.keys, 0, sizeof (l->resolution.keys));
    l->resolution.count = 0;

    memset (l->runs.slots, 0, sizeof (l->runs.slots));
    l->runs.count      = 0;
    l->runs.text_used  = 0;
    l->runs.glyph_used = 0;

    l->emoji = d;
    return true;
  }

  font_metrics
  font_metrics_of (const font_library* l, font_id id) noexcept
  {
    LIBCANVAS_PRE (l != nullptr);

    // font_none and stale ids have no metrics. Returning zero here also
    // keeps a caller from having to special-case font_none before asking.
    //
    if (id.v == 0 || id.v > l->faces.count)
      return font_metrics {0.0f, 0.0f, 0.0f};

    return l->faces.metrics[id.v - 1];
  }

  font_atlas_image
  font_atlas (const font_library* l, atlas_kind k) noexcept
  {
    LIBCANVAS_PRE (l != nullptr);

    font_atlas_image r;
    r.texels = glyph_atlas_image (&atlas_of (*l, k),
                                  &r.width,
                                  &r.height,
                                  &r.generation);
    return r;
  }

  bool
  font_atlas_take_dirty (font_library* l,
                         atlas_kind k,
                         atlas_region& r) noexcept
  {
    LIBCANVAS_PRE (l != nullptr);

    return glyph_atlas_take_dirty (&atlas_of (*l, k),
                                   &r.x0,
                                   &r.y0,
                                   &r.x1,
                                   &r.y1);
  }
}
