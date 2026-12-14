// Usage: argv[0] [duplicate|overflow|unbalanced]
//
// With no argument the in-process checks run. Each named mode violates one of
// the frame's contracts. The violation is reported to stderr and the driver
// exits with status 1, which is driven from the testscript.
//

#undef NDEBUG
#include <cassert>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#include <libcanvas/contract.hxx>

#include <libcanvas/frame.hxx>
#include <libcanvas/geometry.hxx>
#include <libcanvas/key.hxx>
#include <libcanvas/text.hxx>

using namespace std;
using namespace canvas;
using namespace canvas::literals;

namespace
{
  // A frame instant, one sixtieth of a second apart. Tests that do not care
  // about time still have to supply it, and a moving clock is closer to what
  // a host does than a constant.
  //
  uint64_t clock_ns (0);

  void
  begin (frame* f)
  {
    clock_ns += 16666667ull;
    frame_begin (f, clock_ns);
  }

  // Attach text measured with the test font. This stands in for the wrapper
  // that a font layer provides, and it is what keeps the core free of any
  // font dependency.
  //
  void
  label (frame* f, uint32_t i, const char* s, uint32_t n)
  {
    equip_fixed_text (f, i, fixed_font_default, s, n,
                      texel (0, 0), texel (8, 16));
  }

  // Identity
  //
  void
  test_key ()
  {
    // A key is a pure function of its seed and value, so the same composition
    // in two frames produces the same key with no state carried between them.
    //
    assert (key_equal (key_mix (key_root, 7), key_mix (key_root, 7)));
    assert (!key_equal (key_mix (key_root, 7), key_mix (key_root, 8)));

    // Small sequential application identifiers are the intended input. They
    // must not produce keys that are close to each other, because the
    // duplicate table indexes on the low bits.
    //
    key a (key_mix (key_root, 1));
    key b (key_mix (key_root, 2));
    assert ((a.v ^ b.v) >> 32 != 0);

    // The seed separates two identical values used under different scopes.
    //
    key s0 (key_mix (key_root, 100));
    key s1 (key_mix (key_root, 200));
    assert (!key_equal (key_mix (s0, 1), key_mix (s1, 1)));

    // A textual identifier is folded at compile time.
    //
    constexpr key t ("toolbar"_k);
    static_assert (t.v != 0);
    assert (key_equal (t, key_text (key_root, "toolbar", 7)));
    assert (!key_equal ("toolbar"_k, "toolbaq"_k));
  }

  // Topology
  //
  void
  test_topology ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    // An empty frame is the root alone.
    //
    begin (&f);
    frame_end (&f);
    assert (f.element_count == 1);
    assert (f.subtree_end[0] == 1);

    // root
    //   panel            open
    //     a              leaf
    //     row            open, unkeyed
    //       b            leaf
    //     c              leaf
    //   footer           leaf
    //
    begin (&f);

    uint32_t panel (open_scope (&f, "panel"_k));
    uint32_t a     (emit (&f, key {1}));
    uint32_t row   (open_scope (&f));
    uint32_t b     (emit (&f, key {2}));
    close_scope (&f, row);
    uint32_t c (emit (&f, key {3}));
    close_scope (&f, panel);
    uint32_t footer (emit (&f, "footer"_k));

    frame_end (&f);

    assert (panel == 1 && a == 2 && row == 3 && b == 4 && c == 5 &&
            footer == 6);
    assert (f.element_count == 7);

    // A parent always precedes its descendants, which is what makes a
    // forward sweep a top down pass.
    //
    for (uint32_t i (1); i != f.element_count; ++i)
      assert (f.parent[i] < i);

    // Check the subtree ranges. The descendants of an element are the
    // contiguous range that follows it.
    //
    assert (f.subtree_end[0] == 7);
    assert (f.subtree_end[panel] == 6);
    assert (f.subtree_end[row] == 5);
    assert (f.subtree_end[a] == a + 1);
    assert (f.subtree_end[footer] == 7);

    assert (contains (&f, panel, b));
    assert (contains (&f, row, b));
    assert (contains (&f, panel, panel));
    assert (!contains (&f, row, c));
    assert (!contains (&f, panel, footer));

    // Sibling order comes out of the ranges with nothing stored for it.
    //
    assert (next_sibling (&f, a) == row);
    assert (next_sibling (&f, row) == c);
    assert (has_next_sibling (&f, a));
    assert (has_next_sibling (&f, row));
    assert (!has_next_sibling (&f, c));
    assert (!has_next_sibling (&f, footer));

    // A reverse sweep reaches every descendant before its parent, which is
    // what makes it a bottom up pass.
    //
    for (uint32_t i = f.element_count; i-- > 1;)
      assert (f.parent[i] < i);

    frame_destroy (&f);
  }

  // An unkeyed element takes the key of its parent, so introducing one
  // between a keyed element and its keyed child leaves the child's identity
  // where it was.
  //
  void
  test_unkeyed_is_transparent ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);
    uint32_t p0 (open_scope (&f, "panel"_k));
    uint32_t d0 (emit (&f, key {7}));
    close_scope (&f, p0);
    frame_end (&f);
    key direct (f.element_key[d0]);

    begin (&f);
    uint32_t p1 (open_scope (&f, "panel"_k));
    uint32_t r1 (open_scope (&f));
    uint32_t d1 (emit (&f, key {7}));
    close_scope (&f, r1);
    close_scope (&f, p1);
    frame_end (&f);
    key nested (f.element_key[d1]);

    assert (key_equal (direct, nested));

    // Two unkeyed containers change nothing either.
    //
    begin (&f);
    uint32_t p2 (open_scope (&f, "panel"_k));
    uint32_t r2 (open_scope (&f));
    uint32_t r3 (open_scope (&f));
    uint32_t d2 (emit (&f, key {7}));
    close_scope (&f, r3);
    close_scope (&f, r2);
    close_scope (&f, p2);
    frame_end (&f);

    assert (key_equal (direct, f.element_key[d2]));

    frame_destroy (&f);
  }

  // Identity survives the application reordering its own data. This is the
  // property the whole design exists to provide, so it is checked against
  // position rather than against a recorded value.
  //
  void
  test_identity_across_reorder ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    const uint64_t forward[5]  {10, 20, 30, 40, 50};
    const uint64_t shuffled[5] {40, 10, 50, 20, 30};

    key first[5];
    key second[5];

    begin (&f);
    uint32_t p (open_scope (&f, "list"_k));
    for (int i (0); i != 5; ++i)
      first[i] = f.element_key[emit (&f, key {forward[i]})];
    close_scope (&f, p);
    frame_end (&f);

    begin (&f);
    p = open_scope (&f, "list"_k);
    for (int i (0); i != 5; ++i)
      second[i] = f.element_key[emit (&f, key {shuffled[i]})];
    close_scope (&f, p);
    frame_end (&f);

    // The element that moved from index 3 to index 0 kept its key.
    //
    for (int i (0); i != 5; ++i)
    {
      int j (0);
      while (forward[j] != shuffled[i])
        ++j;

      assert (key_equal (second[i], first[j]));
    }

    // Removing an element leaves the identity of the rest alone.
    //
    begin (&f);
    p = open_scope (&f, "list"_k);
    uint32_t kept (emit (&f, key {10}));
    emit (&f, key {30});
    close_scope (&f, p);
    frame_end (&f);

    assert (key_equal (f.element_key[kept], first[0]));

    frame_destroy (&f);
  }

  // Text
  //
  void
  test_text ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    begin (&f);

    uint32_t a (emit (&f, key {1}));
    label (&f, a, "Delete", 6);

    uint32_t b (emit (&f, key {2}));
    label (&f, b, "Save", 4);

    // An element with no text is distinguishable from one with empty text by
    // its flag rather than by its size.
    //
    uint32_t c (emit (&f, key {3}));
    label (&f, c, "", 0);

    uint32_t d (emit (&f, key {4}));

    frame_end (&f);

    assert (f.text_byte_count == 10);
    assert (f.text[a].offset == 0 && f.text[a].size == 6);
    assert (f.text[b].offset == 6 && f.text[b].size == 4);
    assert (memcmp (f.text_bytes, "DeleteSave", 10) == 0);

    assert ((f.flags[c] & element_text) != 0);
    assert ((f.flags[d] & element_text) == 0);

    // The extent is measured once, at the append, and layout reads it from
    // here without reaching a font.
    //
    assert (f.text_size[axis_x][a] == 48.0f);   // Six characters at eight.
    assert (f.text_size[axis_y][a] == 16.0f);
    assert (f.text_size[axis_x][b] == 32.0f);
    assert (f.text_size[axis_x][c] == 0.0f);

    // Beginning a frame drops the text of the one before it while keeping the
    // reservation.
    //
    const uint8_t* bytes (f.text_bytes);
    begin (&f);
    assert (f.text_byte_count == 0);
    assert (f.text_bytes == bytes);
    frame_end (&f);

    frame_destroy (&f);
  }

  // Storage is reused. A frame in a steady state takes its reservations once
  // and reaches the same addresses every frame after that.
  //
  void
  test_storage_is_reused ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    const uint32_t*   parent (f.parent);
    const uint8_t* text   (f.text_bytes);

    for (int n (0); n != 8; ++n)
    {
      begin (&f);
      uint32_t p (open_scope (&f, "list"_k));
      for (uint64_t i (0); i != 1000; ++i)
      {
        uint32_t e (emit (&f, key {i}));
        label (&f, e, "item", 4);
      }
      close_scope (&f, p);
      frame_end (&f);

      assert (f.element_count == 1002);
      assert (f.text_byte_count == 4000);
      assert (f.parent == parent);
      assert (f.text_bytes == text);
    }

    frame_destroy (&f);
  }

  // A wide container. The children of a leaf only parent are contiguous, which
  // is the shape a card grid produces and the one the layout kernels are built
  // around.
  //
  void
  test_wide_container ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    const uint32_t n (50000);

    begin (&f);
    uint32_t grid (open_scope (&f, "grid"_k));
    for (uint64_t i (0); i != n; ++i)
      emit (&f, key {i});
    close_scope (&f, grid);
    frame_end (&f);

    assert (f.element_count == n + 2);
    assert (f.subtree_end[grid] == n + 2);

    for (uint32_t i (grid + 1); i != f.element_count; ++i)
    {
      assert (f.parent[i] == grid);
      assert (f.subtree_end[i] == i + 1);
    }

    frame_destroy (&f);
  }

  // Deep nesting. The scope chain is the parent array, so depth costs one
  // element each and no separate storage.
  //
  void
  test_deep_nesting ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    const uint32_t depth (4096);
    uint32_t       stack[depth];

    begin (&f);
    for (uint64_t i (0); i != depth; ++i)
      stack[i] = open_scope (&f, key {i});
    for (uint32_t i = depth; i-- != 0;)
      close_scope (&f, stack[i]);
    frame_end (&f);

    assert (f.element_count == depth + 1);
    assert (f.open_element == 0);

    for (uint32_t i (0); i != depth; ++i)
      assert (f.subtree_end[stack[i]] == depth + 1);

    frame_destroy (&f);
  }

  // UTF-8 and measurement
  //
  void
  test_text_encoding ()
  {
    // "aé€\U0001f600b": one, two, three and four byte sequences, and an ASCII
    // byte on each side so that a boundary walk has somewhere to land.
    //
    const char*    s ("a\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80" "b");
    const uint8_t* b (reinterpret_cast<const uint8_t*> (s));
    const uint32_t n (11);

    assert (utf8_count (b, n) == 5);

    // Boundaries, in bytes: 0 a, 1 e-acute, 3 euro, 6 emoji, 10 b, 11 end.
    //
    const uint32_t at[6] {0, 1, 3, 6, 10, 11};

    for (uint32_t i (0); i != 5; ++i)
      assert (utf8_next (b, n, at[i]) == at[i + 1]);

    for (uint32_t i (5); i != 0; --i)
      assert (utf8_prev (b, at[i]) == at[i - 1]);

    // An offset inside a sequence comes back to the boundary that begins it,
    // which is what a caller needs before it indexes the buffer.
    //
    assert (utf8_floor (b, n, 2) == 1);
    assert (utf8_floor (b, n, 7) == 6);
    assert (utf8_floor (b, n, 8) == 6);
    assert (utf8_floor (b, n, 9) == 6);
    assert (utf8_floor (b, n, 10) == 10);

    // Walking past the end stays at the end rather than running on.
    //
    assert (utf8_next (b, n, 11) == 11);
    assert (utf8_prev (b, 0) == 0);

    uint32_t o (0);
    assert (utf8_decode (b, n, &o) == 0x61 && o == 1);
    assert (utf8_decode (b, n, &o) == 0xe9 && o == 3);
    assert (utf8_decode (b, n, &o) == 0x20ac && o == 6);
    assert (utf8_decode (b, n, &o) == 0x1f600 && o == 10);
    assert (utf8_decode (b, n, &o) == 0x62 && o == 11);

    // Malformed input yields the replacement character and advances past its
    // maximal subpart, so a decoder driven by this terminates on any input. A
    // byte that can't continue what came before (the overlong and surrogate
    // cases) is a subpart by itself, one byte, while a sequence cut short is
    // one subpart however many bytes it has.
    //
    const uint8_t overlong[2]  {0xc0, 0x80};       // Overlong NUL.
    const uint8_t surrogate[3] {0xed, 0xa0, 0x80}; // U+D800.
    const uint8_t truncated[2] {0xe2, 0x82};       // Euro, one byte short.
    const uint8_t lone[1]      {0x80};             // Continuation with no lead.

    o = 0; assert (utf8_decode (overlong, 2, &o) == 0xfffd && o == 1);
    o = 0; assert (utf8_decode (surrogate, 3, &o) == 0xfffd && o == 1);
    o = 0; assert (utf8_decode (truncated, 2, &o) == 0xfffd && o == 2);
    o = 0; assert (utf8_decode (lone, 1, &o) == 0xfffd && o == 1);

    // Counting, walking, and decoding see the same characters in malformed
    // input: here 'a', the euro cut short, and 'b'.
    //
    const uint8_t mixed[4] {0x61, 0xe2, 0x82, 0x62};

    assert (utf8_count (mixed, 4) == 3);
    assert (utf8_next (mixed, 4, 1) == 3);
    assert (utf8_prev (mixed, 3) == 1);
    assert (utf8_floor (mixed, 4, 2) == 1);

    o = 1; assert (utf8_decode (mixed, 4, &o) == 0xfffd && o == 3);
    o = 3; assert (utf8_decode (mixed, 4, &o) == 0x62 && o == 4);

    // Measurement counts characters, so a string outside ASCII measures as
    // wide as it reads.
    //
    text_extent e (fixed_font_measure (fixed_font_default, b, n));
    assert (e.width == 40.0f);
    assert (e.height == 16.0f);
  }

  // Wrapping
  //
  // The reference: a line taken a word at a time, with a branch where a
  // line is broken, which is what text_wrap() is to agree with.
  //
  uint32_t
  wrap_reference (const uint32_t* w,
                  const uint16_t* c,
                  uint32_t n,
                  uint32_t space,
                  uint32_t mw,
                  uint32_t mc,
                  uint16_t* first,
                  uint32_t capacity)
  {
    if (n == 0)
      return 0;

    uint32_t r (1);
    uint64_t lw (w[0]);
    uint32_t lc (c[0]);

    first[0] = 0;

    for (uint32_t i (1); i != n; ++i)
    {
      if (lw + space + w[i] > mw || lc + 1 + c[i] > mc)
      {
        if (r == capacity)
          break;

        first[r++] = static_cast<uint16_t> (i);
        lw = w[i];
        lc = c[i];
      }
      else
      {
        lw += uint64_t (space) + w[i];
        lc += 1 + c[i];
      }
    }

    return r;
  }

  void
  test_text_wrap ()
  {
    // "the quick brown fox jumps": a character 8 wide, a space 8 wide.
    //
    const uint32_t w[5] {24, 40, 40, 24, 40};
    const uint16_t c[5] {3, 5, 5, 3, 5};
    const uint32_t inf (UINT32_MAX);

    uint16_t first[8];

    // Nothing is no lines, and everything that fits is one.
    //
    assert (text_wrap (w, c, 0, 8, 100, 72, first, 8) == 0);
    assert (text_wrap (w, c, 5, 8, inf, 72, first, 8) == 1);
    assert (first[0] == 0);

    // By width: "the quick" is 72 wide, "brown fox" 72, "jumps" 40.
    //
    assert (text_wrap (w, c, 5, 8, 72, 72, first, 8) == 3);
    assert (first[0] == 0 && first[1] == 2 && first[2] == 4);

    // Exactly as wide fits, a hair less doesn't.
    //
    assert (text_wrap (w, c, 5, 8, 71, 72, first, 8) == 5);

    // By length alone: "the quick" is 9 characters, "brown fox" 9.
    //
    assert (text_wrap (w, c, 5, 8, inf, 9, first, 8) == 3);
    assert (first[0] == 0 && first[1] == 2 && first[2] == 4);

    // Every word is wider than the line, so each one starts a line.
    //
    assert (text_wrap (w, c, 5, 8, 10, 72, first, 8) == 5);

    for (uint16_t i (0); i != 5; ++i)
      assert (first[i] == i);

    // Out of capacity, the last line takes the rest.
    //
    assert (text_wrap (w, c, 5, 8, 10, 72, first, 2) == 2);
    assert (first[0] == 0 && first[1] == 1);
    assert (text_wrap (w, c, 5, 8, 10, 72, first, 1) == 1);
    assert (first[0] == 0);

    // Words as wide as can be still start a line each, where a sum that
    // wrapped around would have them fit.
    //
    const uint32_t ww[3] {UINT32_MAX, UINT32_MAX, 1};
    const uint16_t wc[3] {1, 1, 1};

    assert (text_wrap (ww, wc, 3, UINT32_MAX, inf, 72, first, 8) == 3);

    // And as long as can be, which each fill a line of the most columns.
    //
    const uint16_t lc[3] {UINT16_MAX, 1, 1};

    assert (text_wrap (w, lc, 3, 8, inf, UINT16_MAX, first, 8) == 2);
    assert (first[0] == 0 && first[1] == 1);

    // The conversion to 26.6, which rounds, and saturates an infinite width.
    //
    assert (text_fixed (1.0f) == 64 && text_fixed (0.5f / 64.0f) == 1);
    assert (text_fixed (-1.0f) == 0);
    assert (text_fixed (numeric_limits<float>::infinity ()) == UINT32_MAX);

    // And on a deterministic sweep it agrees with the reference.
    //
    uint32_t x (0x9e3779b9u);
    auto next = [&x] () {x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x;};

    uint32_t rw[300];
    uint16_t rc[300];

    for (uint32_t i (0); i != 300; ++i)
    {
      rc[i] = static_cast<uint16_t> (1 + next () % 12);
      rw[i] = rc[i] * (320 + next () % 256);
    }

    for (uint32_t t (0); t != 200; ++t)
    {
      uint32_t n  (next () % 301);
      uint32_t mw (next () % (600 * 64));
      uint32_t mc (1 + next () % 100);
      uint32_t cp (1 + next () % 300);

      uint16_t a[300];
      uint16_t b[300];

      uint32_t na (text_wrap (rw, rc, n, 256, mw, mc, a, cp));
      uint32_t nb (wrap_reference (rw, rc, n, 256, mw, mc, b, cp));

      assert (na == nb);

      for (uint32_t i (0); i != na; ++i)
        assert (a[i] == b[i]);
    }

    // As well as on one over the whole range of each, which is where the
    // packing (see text_wrap()) would carry from one measure into the other
    // if it were too narrow.
    //
    for (uint32_t i (0); i != 300; ++i)
    {
      rc[i] = static_cast<uint16_t> (next ());
      rw[i] = next ();
    }

    for (uint32_t t (0); t != 2000; ++t)
    {
      uint32_t n  (next () % 301);
      uint32_t sp (t % 2 == 0 ? next () : next () % 256);
      uint32_t mw (t % 3 == 0 ? UINT32_MAX : next ());
      uint32_t mc (next () % (UINT16_MAX + 1));
      uint32_t cp (1 + next () % 300);

      uint16_t a[300];
      uint16_t b[300];

      uint32_t na (text_wrap (rw, rc, n, sp, mw, mc, a, cp));
      uint32_t nb (wrap_reference (rw, rc, n, sp, mw, mc, b, cp));

      assert (na == nb);

      for (uint32_t i (0); i != na; ++i)
        assert (a[i] == b[i]);
    }
  }

  // Time is supplied by the host. Nothing in the core reads a clock, which is
  // what lets a test drive an animation through an exact sequence of instants.
  //
  void
  test_time ()
  {
    frame f;
    assert (frame_create (&f, frame_config {}));

    // The first frame has no predecessor to measure against.
    //
    frame_begin (&f, 1000000000ull);
    frame_end (&f);
    assert (f.time_ns == 1000000000ull);
    assert (f.delta_ns == 0);

    frame_begin (&f, 1016666667ull);
    frame_end (&f);
    assert (f.delta_ns == 16666667ull);

    // A stall is reported as the largest interval a frame acts on, so an
    // animation slows down rather than skipping to its end.
    //
    frame_begin (&f, 3016666667ull);
    frame_end (&f);
    assert (f.delta_ns == frame_delta_max_ns);

    // An instant that repeats reports nothing elapsed.
    //
    frame_begin (&f, 3016666667ull);
    frame_end (&f);
    assert (f.delta_ns == 0);

    frame_destroy (&f);
  }
}

namespace
{
  // Report a contract violation and exit with a status the testscript can
  // check. The default handler reports and aborts, which a testscript sees as
  // abnormal termination rather than as a failure status.
  //
  [[noreturn]] void
  exit_handler (const canvas::contract_violation& v)
  {
    fprintf (stderr,
             "%s violated: %s\n",
             canvas::contract_kind_name (v.kind),
             v.expression);

    if (v.message != nullptr)
      fprintf (stderr, "note: %s\n", v.message);

    exit (1);
  }
}

int
main (int argc, char* argv[])
{
  if (argc == 2)
  {
    canvas::set_contract_handler (&exit_handler);

    frame f;
    assert (frame_create (&f, frame_config {}));

    // Give two elements the same identity under the same scope.
    //
    if (strcmp (argv[1], "duplicate") == 0)
    {
      begin (&f);
      uint32_t p (open_scope (&f, "list"_k));
      emit (&f, key {5});
      emit (&f, key {5});
      close_scope (&f, p);
      frame_end (&f);
    }
    // Append past the reservation.
    //
    else if (strcmp (argv[1], "overflow") == 0)
    {
      begin (&f);
      for (uint64_t i (0);; ++i)
        emit (&f, key {i});
    }
    // Close a scope out of order.
    //
    else if (strcmp (argv[1], "unbalanced") == 0)
    {
      begin (&f);
      uint32_t outer (open_scope (&f, "outer"_k));
      open_scope (&f, "inner"_k);
      close_scope (&f, outer);
      frame_end (&f);
    }
    else
      return 2;

    // Each mode above exits through the contract handler. Reaching here means
    // the contract was not checked.
    //
    return 3;
  }

  test_key ();
  test_topology ();
  test_unkeyed_is_transparent ();
  test_identity_across_reorder ();
  test_text ();
  test_storage_is_reused ();
  test_wide_container ();
  test_deep_nesting ();
  test_text_encoding ();
  test_text_wrap ();
  test_time ();
}
