// Usage: driver [--quick] [<filter>]
//
// What breaking text into lines costs (see text_wrap() in text.hxx), per
// word, for words as long as an English text's, at a width that breaks
// rarely (72 columns), often (a narrow pane), and at nearly every word,
// against a breaker that branches on each break as the obvious one would.
// Where a break falls is data dependent, so the branch is mispredicted about
// as often as it is taken, which text_wrap() avoids by selecting instead.
// The words are drawn from a pool many times larger than a call takes, so
// that the predictor cannot learn where they break from the repetitions.
//
// A filter runs the measurements whose name contains it.
//

#include <cstdio>
#include <cstdint>
#include <cstring>

#include <common/bench.hxx>

#include <libcanvas/text.hxx>

using namespace std;
using namespace canvas;
using namespace canvas::benchmarks;

namespace
{
  const char* only (nullptr);

  bool
  wanted (const char* name)
  {
    return only == nullptr || strstr (name, only) != nullptr;
  }

  // The words a call breaks: as many as a long description has many times
  // over, so the measurement is not dominated by the call, taken in turn
  // from a pool that fits the second level cache.
  //
  constexpr uint32_t word_count (4096);
  constexpr uint32_t pool_count (65536);

  // The width of a column, as a 12px interface font's average advance, in
  // 26.6 fixed point.
  //
  constexpr uint32_t advance (422);

  // The breaker text_wrap() replaces: the same greedy fill, but a branch on
  // whether each word breaks. Kept out of line, as text_wrap() is.
  //
  [[gnu::noinline]] uint32_t
  wrap_branchy (const uint32_t* w,
                const uint16_t* c,
                uint32_t n,
                uint32_t space,
                uint32_t mw,
                uint32_t mc,
                uint16_t* first,
                uint32_t capacity) noexcept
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
}

int
main (int argc, char* argv[])
{
  parse_options (argc, argv);

  if (argc > 1)
    only = argv[1];

  // Word lengths from 1 to 12 columns, weighted towards the short ones as an
  // English text's are (a mean of about 5), from a fixed xorshift sequence.
  //
  static uint32_t widths[pool_count];
  static uint16_t columns[pool_count];
  static uint16_t first[word_count];

  uint32_t x (2463534242u);

  for (uint32_t i (0); i != pool_count; ++i)
  {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;

    uint32_t l (1 + (x % 7) + ((x >> 8) % 6) * ((x >> 16) % 2));

    columns[i] = static_cast<uint16_t> (l);
    widths[i] = l * advance;
  }

  double rate (quick ? 0.0 : clock_rate ());

  heading ("breaking 4096 words, per word", rate);

  struct width_case
  {
    const char* name;
    uint32_t    width;
  };

  // The names say how the line ends: at the column limit (72), at a pane's
  // width (300px, about 45 columns), or at nearly every word (40px).
  //
  const width_case cases[] {
    {"72 columns",  UINT32_MAX},
    {"300px",       300 * 64},
    {"40px",        40 * 64}};

  using breaker = uint32_t (const uint32_t*, const uint16_t*, uint32_t,
                            uint32_t, uint32_t, uint32_t, uint16_t*,
                            uint32_t) noexcept;

  struct breaker_case
  {
    const char* name;
    breaker*    f;
  };

  const breaker_case breakers[] {
    {"text_wrap",   &text_wrap},
    {"branchy",     &wrap_branchy}};

  for (const width_case& w: cases)
  {
    for (const breaker_case& b: breakers)
    {
      char name[64];
      snprintf (name, sizeof (name), "%s, %s", b.name, w.name);

      if (!wanted (name))
        continue;

      uint32_t n (0);
      uint32_t o (0);

      const int reps (quick ? 1 : 2000);
      run r (run_start (name, word_count, reps, 9));

      while (run_round (r))
      {
        for (int i (0); i != reps; ++i)
        {
          n = b.f (widths + o, columns + o, word_count, advance, w.width,
                   72, first, word_count);
          o = (o + word_count) % pool_count;
          keep (n);
          keep (first[0]);
        }
      }

      run_report (r, rate);

      if (!quick)
        printf ("  %-34s %8u lines (the last call)\n", "", n);
    }
  }
}
