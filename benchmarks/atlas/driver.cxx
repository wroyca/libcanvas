// Usage: driver [--quick]
//
// Shelf packing against free rectangle packing, on the glyphs a real face
// produces at the sizes an interface uses.
//
// The order makes more difference than the algorithm. Glyphs are met in
// whatever order the text asks for them, which is the order this uses,
// because sorting them by height first is a luxury an atlas filled on demand
// does not have.
//

#include <initializer_list>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <ft2build.h>
#include FT_FREETYPE_H


#include <common/bench.hxx>

#include <libcanvas/pack.hxx>
#include <libcanvas/font-source.hxx>

using namespace std;
using namespace canvas::benchmarks;
using namespace canvas;

namespace
{
  struct glyph_size
  {
    uint16_t w;
    uint16_t h;
  };

  // A shelf packer, the obvious alternative. A row is as tall as the tallest
  // thing in it, and a row is closed when the next thing does not fit across.
  //
  struct shelf
  {
    uint16_t x;
    uint16_t y;
    uint16_t height;
    uint16_t width;
    uint16_t limit;
    uint32_t used;
  };

  bool
  shelf_place (shelf* s, uint16_t w, uint16_t h) noexcept
  {
    if (s->x + w > s->width)
    {
      s->x = 0;
      s->y = static_cast<uint16_t> (s->y + s->height);
      s->height = 0;
    }

    if (s->y + h > s->limit)
      return false;

    s->x = static_cast<uint16_t> (s->x + w);

    if (h > s->height)
      s->height = h;

    s->used += static_cast<uint32_t> (w) * h;
    return true;
  }

  // The glyphs a face produces, in the order text asks for them.
  //
  // A deterministic shuffle stands in for that order, since it only has to
  // avoid sorting by height and give both packers the same order.
  //
  uint32_t
  collect (glyph_size* out, uint32_t capacity)
  {
    FT_Library ft;

    if (FT_Init_FreeType (&ft) != 0)
      return 0;

    canvas::font_file file;

    if (!canvas::font_source_open () ||
        !canvas::font_source_match ("sans-serif", file))
    {
      FT_Done_FreeType (ft);
      return 0;
    }

    uint32_t n (0);

    // The sizes an interface uses at once: body text, a heading, a caption,
    // and each of those again on a display at twice the scale.
    //
    const uint32_t sizes[6] {13, 16, 22, 26, 32, 44};

    for (uint32_t s (0); s != 6 && n != capacity; ++s)
    {
      FT_Face face;

      if (FT_New_Face (ft, file.path, file.index, &face) != 0)
        continue;

      FT_Set_Pixel_Sizes (face, 0, sizes[s]);

      // Latin, punctuation, and the accented characters a European interface
      // meets, which is what a real atlas fills with.
      //
      for (uint32_t c (0x20); c != 0x180 && n != capacity; ++c)
      {
        uint32_t gi (FT_Get_Char_Index (face, c));

        if (gi == 0)
          continue;

        if (FT_Load_Glyph (face, gi, FT_LOAD_RENDER) != 0)
          continue;

        uint32_t w (face->glyph->bitmap.width);
        uint32_t h (face->glyph->bitmap.rows);

        if (w == 0 || h == 0)
          continue;

        // One texel of gap, as both packers are given the same.
        //
        out[n].w = static_cast<uint16_t> (w + 1);
        out[n].h = static_cast<uint16_t> (h + 1);
        ++n;
      }

      FT_Done_Face (face);
    }

    FT_Done_FreeType (ft);
    return n;
  }

  void
  shuffle (glyph_size* g, uint32_t n)
  {
    uint64_t s (0x9e3779b97f4a7c15ull);

    for (uint32_t i (n); i-- > 1;)
    {
      s ^= s << 13;
      s ^= s >> 7;
      s ^= s << 17;

      uint32_t j (static_cast<uint32_t> (s % (i + 1)));

      glyph_size t (g[i]);

      g[i] = g[j];
      g[j] = t;
    }
  }

  void
  measure (const glyph_size* g, uint32_t n, uint16_t side, uint32_t cap)
  {
    // How much of the atlas the glyphs themselves occupy, which is the most
    // any packer could reach.
    //
    uint64_t area (0);

    for (uint32_t i (0); i != n; ++i)
      area += static_cast<uint64_t> (g[i].w) * g[i].h;

    printf ("\n%u glyphs, %llu texels of ink, atlas %ux%u (%u texels)\n",
            n,
            static_cast<unsigned long long> (area),
            side, side,
            static_cast<uint32_t> (side) * side);

    // Measure the shelf packer.
    //
    {
      shelf s {};

      s.width = side;
      s.limit = side;

      uint32_t placed (0);

      for (uint32_t i (0); i != n; ++i)
        if (shelf_place (&s, g[i].w, g[i].h))
          ++placed;

      printf ("  %-22s %5u of %u placed, %5.1f%% occupancy\n",
              "shelf",
              placed, n,
              static_cast<double> (s.used) * 100.0 /
              (static_cast<double> (side) * side));
    }

    // Measure the free rectangle packer.
    //
    {
      packer p;

      packer_create (&p, side, side, cap);

      uint32_t placed (0);

      for (uint32_t i (0); i != n; ++i)
      {
        uint16_t x, y;

        if (packer_place (&p, g[i].w, g[i].h, &x, &y))
          ++placed;
      }

      printf ("  %-22s %5u of %u placed, %5.1f%% occupancy, %u free rects\n",
              "free rectangles",
              placed, n,
              static_cast<double> (packer_occupancy (&p)) * 100.0,
              p.count);

      packer_destroy (&p);
    }
  }

  // What it costs to produce the glyph that is being placed.
  //
  // A placement is paid once per glyph, in the same breath as rasterizing it,
  // so the rasterizer is the thing a packing cost has to be read against.
  //
  void
  measure_raster ()
  {
    FT_Library ft;

    if (FT_Init_FreeType (&ft) != 0)
      return;

    canvas::font_file file;

    if (!canvas::font_source_open () ||
        !canvas::font_source_match ("sans-serif", file))
    {
      FT_Done_FreeType (ft);
      return;
    }

    FT_Face face;

    if (FT_New_Face (ft, file.path, file.index, &face) != 0)
    {
      FT_Done_FreeType (ft);
      return;
    }

    FT_Set_Pixel_Sizes (face, 0, 22);

    uint32_t gi[256];
    uint32_t gn (0);

    for (uint32_t c (0x20); c != 0x180 && gn != 256; ++c)
    {
      uint32_t i (FT_Get_Char_Index (face, c));

      if (i != 0)
        gi[gn++] = i;
    }

    run r (run_start ("raster", gn, 20, 5));

    while (run_round (r))
      for (int q (0); q != r.reps; ++q)
        for (uint32_t i (0); i != gn; ++i)
        {
          FT_Load_Glyph (face, gi[i], FT_LOAD_RENDER);
          keep_memory ();
        }

    printf ("  %-22s %8.1f ns per glyph\n", "freetype raster",
            r.best / r.reps / gn * 1e9);

    FT_Done_Face (face);
    FT_Done_FreeType (ft);
  }

  void
  measure_cost (const glyph_size* g, uint32_t n, uint16_t side, uint32_t cap)
  {
    printf ("\nwhat a placement costs\n");

    {
      run r (run_start ("shelf", n, 20, 5));

      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
        {
          shelf s {};

          s.width = side;
          s.limit = side;

          for (uint32_t i (0); i != n; ++i)
            shelf_place (&s, g[i].w, g[i].h);

          keep_memory ();
        }

      printf ("  %-22s %8.1f ns per glyph\n", "shelf",
              r.best / r.reps / n * 1e9);
    }

    {
      packer p;

      packer_create (&p, side, side, cap);

      run r (run_start ("free rectangles", n, 2, 5));

      while (run_round (r))
        for (int q (0); q != r.reps; ++q)
        {
          packer_reset (&p);

          for (uint32_t i (0); i != n; ++i)
          {
            uint16_t x, y;

            packer_place (&p, g[i].w, g[i].h, &x, &y);
          }

          keep_memory ();
        }

      printf ("  %-22s %8.1f ns per glyph\n", "free rectangles",
              r.best / r.reps / n * 1e9);

      packer_destroy (&p);
    }
  }
}

int
main (int argc, char* argv[])
{
  parse_options (argc, argv);

  // Make stdout line buffered so a long measurement reports as it goes rather
  // than holding everything until it ends.
  //
  setvbuf (stdout, nullptr, _IOLBF, 0);

  static glyph_size g[4096];

  uint32_t n (collect (g, 4096));

  if (n == 0)
  {
    fprintf (stderr, "driver: no face to measure with\n");
    return 1;
  }

  // Pack the glyphs in the order text asks for them, which is what an atlas
  // filled on demand meets.
  //
  shuffle (g, n);

  printf ("=== in the order text asks for them");

  for (uint16_t side : {512, 1024, 2048})
    measure (g, n, side, 4096);

  for (uint32_t cap : {4096u, 256u, 128u, 64u})
  {
    printf ("\nfree list capped at %u\n", cap);
    measure (g, n, 512, cap);
    measure_cost (g, n, 512, cap);
  }

  measure_raster ();

  // Pack them sorted by height, which is the order a packer would choose if
  // it could.
  // Shelf packing is at its best here, and the gap between the two is what
  // ordering is worth rather than what the algorithm is worth.
  //
  for (uint32_t i (0); i != n; ++i)
    for (uint32_t j (i + 1); j != n; ++j)
      if (g[j].h > g[i].h)
      {
        glyph_size t (g[i]);

        g[i] = g[j];
        g[j] = t;
      }

  printf ("\n=== sorted by height, which an atlas filled on demand cannot do");

  for (uint16_t side : {512, 1024})
    measure (g, n, side, 4096);
}
