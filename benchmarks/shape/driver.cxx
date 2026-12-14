// Usage: driver [--quick] [--emoji <font>] [<filter>]
//
// What shaping a string costs (see libcanvas/font.hxx), for the strings an
// interface shapes every frame: an ASCII label (which the shaper puts in one
// run without looking for a fallback face),
// Latin text with accents (the face has them, but the string isn't ASCII),
// CJK (in a face fallback found), and emoji (in the emoji font, if one is
// given, such as Noto Color Emoji's bitmap build). All of these
// with their glyphs already in the atlas, which is the frame's usual case.
// And then what first meeting an emoji costs: rasterizing its bitmap and
// scaling it to the size asked for.
//
// A filter runs the measurements whose name contains it.
//

#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <common/bench.hxx>

#include <libcanvas/font.hxx>

using namespace std;
using namespace canvas::benchmarks;
using namespace canvas;

namespace
{
  const char* only (nullptr);

  bool
  wanted (const char* name)
  {
    return only == nullptr || strstr (name, only) != nullptr;
  }

  // Read a file into memory, which the library keeps reading the font from.
  //
  bool
  read_file (const char* path, string& out)
  {
    FILE* f (fopen (path, "rb"));
    if (f == nullptr)
      return false;

    char b[65536];
    for (size_t n; (n = fread (b, 1, sizeof (b), f)) != 0;)
      out.append (b, n);

    fclose (f);
    return true;
  }
}

int
main (int argc, char* argv[])
{
  parse_options (argc, argv);

  string emoji;

  for (int i (1); i < argc; ++i)
  {
    if (strcmp (argv[i], "--emoji") == 0 && i + 1 < argc)
    {
      if (!read_file (argv[++i], emoji))
      {
        fprintf (stderr, "error: unable to read %s\n", argv[i]);
        return 1;
      }
    }
    else
      only = argv[i];
  }

  font_library* l (font_open (font_config {}));
  if (l == nullptr)
  {
    fprintf (stderr, "error: unable to open fonts\n");
    return 1;
  }

  font_data ed {reinterpret_cast<const uint8_t*> (emoji.data ()),
                static_cast<uint32_t> (emoji.size ())};

  if (!emoji.empty () && !font_load_emoji (l, ed))
  {
    fprintf (stderr, "error: not a font\n");
    return 1;
  }

  font_id f (font_load (l, "sans-serif", 28.0f));
  if (f.v == 0)
  {
    fprintf (stderr, "error: no sans-serif face\n");
    return 1;
  }

  double rate (quick ? 0.0 : clock_rate ());

  struct string_case
  {
    const char* name;
    const char* text;
  };

  const string_case cases[] {
    {"ascii label",  "Snapshot (F5)"},
    {"latin",        "\xc3\x89t\xc3\xa9 \xc3\xa0 Montr\xc3\xa9" "al"},
    {"cjk",          "\xe6\xbc\xa2\xe5\xad\x97\xe3\x81\x8b\xe3\x81\xaa"
                     "\xe3\x82\xab\xe3\x83\x8a"},
    {"emoji",        "\xf0\x9f\x98\x80\xf0\x9f\x91\x8d\xf0\x9f\x8f\xbd"
                     "\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5"},
    {"mixed",        "Fix \xe6\x97\xa5\xe6\x9c\xac spawn \xf0\x9f\x98\x80"}};

  heading ("shaping a string kept, glyphs in the atlas", rate);

  shaped_glyph g[256];

  for (const string_case& c: cases)
  {
    if (!wanted (c.name))
      continue;

    uint32_t    n (static_cast<uint32_t> (strlen (c.text)));
    text_extent e {};

    // Once, for the atlas and the fallback faces.
    //
    font_shape (l, f, c.text, n, g, 256, e);

    run r (run_start (c.name, 1, 100000, 9));

    while (run_round (r))
      for (int q (0); q != r.reps; ++q)
      {
        keep (font_shape (l, f, c.text, n, g, 256, e));
        keep (e.width);
      }

    run_report (r, rate);
  }

  // Strings not kept: each label distinct, so each is shaped (and kept,
  // and the runs kept are forgotten whenever they fill). The time is per
  // string.
  //
  if (wanted ("labels not kept"))
  {
    heading ("shaping a string not kept, glyphs in the atlas", rate);

    const uint32_t count (quick ? 100 : 100000);
    const uint32_t rounds (quick ? 1 : 5);

    // Fresh labels for every round (and for the round before the first that
    // run_round() starts with), so that each round shapes labels that it
    // hasn't seen before.
    //
    vector<string> labels;
    for (uint32_t i (0); i != count * (rounds + 1); ++i)
      labels.push_back ("Label " + to_string (i));

    run r (run_start ("labels not kept", count, 1, static_cast<int> (rounds)));

    for (uint32_t k (0); run_round (r); ++k)
    {
      for (uint32_t i (k * count); i != (k + 1) * count; ++i)
      {
        const string& t (labels[i]);
        text_extent   e {};
        keep (font_shape (l, f, t.data (), static_cast<uint32_t> (t.size ()),
                          g, 256, e));
      }
    }

    run_report (r, rate);
  }

  // First meetings: every round opens a new library, which has none of the
  // emoji in its atlas, so each one is rasterized (and scaled) again. The
  // time is per emoji.
  //
  if (!emoji.empty () && wanted ("first emoji"))
  {
    heading ("rasterizing an emoji the first time", rate);

    string s;
    uint32_t count (0);
    for (uint32_t cp (0x1f600); cp != 0x1f640; ++cp, ++count)
    {
      s += static_cast<char> (0xf0);
      s += static_cast<char> (0x80 | ((cp >> 12) & 0x3f));
      s += static_cast<char> (0x80 | ((cp >> 6) & 0x3f));
      s += static_cast<char> (0x80 | (cp & 0x3f));
    }

    run r (run_start ("first emoji, 28 px", count, 1, 5));

    while (run_round (r))
    {
      font_library* fl (font_open (font_config {}));
      font_load_emoji (fl, ed);

      font_id     ff (font_load (fl, "sans-serif", 28.0f));
      text_extent e {};
      keep (font_shape (fl, ff, s.data (), static_cast<uint32_t> (s.size ()),
                        g, 256, e));

      font_close (fl);
    }

    run_report (r, rate);
  }

  font_close (l);
}
