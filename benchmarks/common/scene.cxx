#include <common/scene.hxx>

#include <cstdio>

#include <libcanvas/draw.hxx>
#include <libcanvas/text.hxx>

using namespace std;
using namespace canvas;
using namespace canvas::literals;

namespace canvas
{
  namespace benchmarks
  {
    namespace
    {
      // A fixed generator, so a run is reproducible and two candidates meet the
      // same frame.
      //
      struct random
      {
        uint64_t s;

        explicit random (uint64_t seed) noexcept : s (seed) {}

        uint32_t
        next () noexcept
        {
          s ^= s << 13;
          s ^= s >> 7;
          s ^= s << 17;
          return static_cast<uint32_t> (s >> 32);
        }

        uint32_t
        below (uint32_t n) noexcept
        {
          return next () % n;
        }
      };

      const char* const words[16] =
      {
        "amber", "brisk", "candid", "dapper", "eager", "fluent", "gilded",
        "hardy", "ivory", "jaunty", "keen", "lucid", "mellow", "nimble",
        "opal", "prime"
      };

      void
      label (frame* f, uint32_t i, const char* s)
      {
        uint32_t n (0);

        while (s[n] != '\0')
          ++n;

        equip_fixed_text (f, i, fixed_font_default, s, n,
                          texel (0, 0), texel (8, 16));
      }

      // The kinds of leaf in the nested scene.
      //
      enum class leaf_kind: uint32_t
      {
        fixed,     // 20 by 12 pixels.
        text,      // Four characters of text.
        fraction,  // A quarter of the parent's width.
        shrinkable // 8 pixels that may shrink to 2.
      };
    }

    void
    scene_cards (frame* f, uint32_t cards)
    {
      const float    w (110.0f);
      const float    h (72.0f);
      const float    gap (10.0f);
      const uint32_t columns (11);

      random r (0x9e3779b97f4a7c15ull);

      uint32_t root (open_scope (f, "cards"_k));
      f->flags[root] |= element_column;
      set_size (f, root, size_parent (1.0f), size_parent (1.0f));

      uint32_t bar (emit (f, "toolbar"_k));
      set_size (f, bar, size_parent (1.0f), size_pixels (48.0f));

      uint32_t view (open_scope (f, "viewport"_k));
      f->flags[view] |= element_clip | element_overflow_y;
      set_size (f, view, size_parent (1.0f), size_parent (1.0f));

      // Scrolled about a third of the way in, so the frame carries content
      // above the viewport, inside it, and below it.
      //
      uint32_t rows ((cards + columns - 1) / columns);

      set_scroll (f, view, 0.0f, static_cast<float> (rows / 3) * (h + gap));

      uint32_t sheet (open_scope (f, "sheet"_k));
      f->flags[sheet] |= element_overflow_y;
      set_size (f,
                sheet,
                size_parent (1.0f),
                size_pixels (static_cast<float> (rows) * (h + gap)));

      for (uint32_t i (0); i != cards; ++i)
      {
        uint32_t c (open_scope (f, key {i}));
        f->flags[c] |= element_column | element_clip;
        set_size (f, c, size_pixels (w), size_pixels (h));
        set_float_x (f, c, static_cast<float> (i % columns) * (w + gap));
        set_float_y (f, c, static_cast<float> (i / columns) * (h + gap));

        uint32_t title (emit (f, "title"_k));
        set_size (f, title, size_text (6.0f), size_text (2.0f));
        label (f, title, words[r.below (16)]);

        uint32_t body (emit (f, "body"_k));
        set_size (f, body, size_parent (1.0f), size_pixels (18.0f));

        close_scope (f, c);
      }

      close_scope (f, sheet);
      close_scope (f, view);
      close_scope (f, root);
    }

    void
    scene_list (frame* f, uint32_t rows)
    {
      random r (0x243f6a8885a308d3ull);

      uint32_t root (open_scope (f, "list"_k));
      f->flags[root] |= element_column | element_clip | element_overflow_y;
      set_size (f, root, size_parent (1.0f), size_parent (1.0f));
      set_scroll (f, root, 0.0f, static_cast<float> (rows / 3) * 24.0f);

      for (uint32_t i (0); i != rows; ++i)
      {
        uint32_t row (open_scope (f, key {i}));
        set_size (f, row, size_parent (1.0f), size_pixels (24.0f));

        uint32_t icon (emit (f, "icon"_k));
        set_size (f, icon, size_pixels (16.0f), size_pixels (16.0f));

        uint32_t name (emit (f, "name"_k));
        set_size (f, name, size_text (8.0f), size_parent (1.0f));
        label (f, name, words[r.below (16)]);

        // The column that takes whatever the fixed parts leave.
        //
        uint32_t fill (emit (f, "fill"_k));
        set_size (f, fill, size_parent (1.0f, 0.0f), size_parent (1.0f));

        uint32_t meta (emit (f, "meta"_k));
        set_size (f, meta, size_text (8.0f), size_parent (1.0f));
        label (f, meta, words[r.below (16)]);

        close_scope (f, row);
      }

      close_scope (f, root);
    }

    void
    scene_nested (frame* f, uint32_t elements)
    {
      random r (0xbf58476d1ce4e5b9ull);

      uint32_t root (open_scope (f, "nested"_k));
      f->flags[root] |= element_column;
      set_size (f, root, size_parent (1.0f), size_parent (1.0f));

      // Sixteen levels of panel, each holding four children, which reaches the
      // requested count without either extreme of a flat list or a chain.
      //
      uint32_t stack[64];
      uint32_t depth (0);
      uint32_t made (0);

      while (made < elements)
      {
        bool descend (depth < 16 && (depth == 0 || r.below (4) != 0));

        if (descend)
        {
          uint32_t p (open_scope (f, key {made}));

          if ((r.below (2)) != 0)
            f->flags[p] |= element_column;

          set_size (f, p, size_children (), size_children ());

          stack[depth++] = p;
          ++made;
          continue;
        }

        // A leaf, with a kind drawn from the four.
        //
        uint32_t leaf (emit (f, key {made}));
        ++made;

        switch (static_cast<leaf_kind> (r.below (4)))
        {
          case leaf_kind::fixed:
          {
            set_size (f, leaf, size_pixels (20.0f), size_pixels (12.0f));
            break;
          }
          case leaf_kind::text:
          {
            set_size (f, leaf, size_text (4.0f), size_text ());
            label (f, leaf, words[r.below (16)]);
            break;
          }
          case leaf_kind::fraction:
          {
            set_size (f, leaf, size_parent (0.25f), size_pixels (12.0f));
            break;
          }
          case leaf_kind::shrinkable:
          {
            set_size (f,
                      leaf,
                      size_pixels (8.0f, 0.0f, 2.0f),
                      size_pixels (12.0f));
            break;
          }
        }

        if (r.below (3) == 0 && depth != 0)
          close_scope (f, stack[--depth]);
      }

      while (depth != 0)
        close_scope (f, stack[--depth]);

      close_scope (f, root);
    }

    double
    visible_fraction (const frame* f)
    {
      uint32_t n (0);

      for (uint32_t i (0); i != f->element_count; ++i)
        n += f->visible[i];

      return static_cast<double> (n) / static_cast<double> (f->element_count);
    }
  }
}
