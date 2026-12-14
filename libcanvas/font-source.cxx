#include <libcanvas/font-source.hxx>

#include <cstring> // strlen(), memcpy()

#ifndef _WIN32
#  include <fontconfig/fontconfig.h>
#else
#  include <mutex>    // call_once()
#  include <concepts> // derived_from

#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <dwrite_2.h>
#endif

using namespace std;

namespace canvas
{
  namespace
  {
    // Copy a path of n bytes into a font's, returning false if it doesn't
    // fit.
    //
    bool
    set_path (font_file& f, const char* p, size_t n) noexcept
    {
      if (n >= sizeof (f.path))
        return false;

      memcpy (f.path, p, n);
      f.path[n] = '\0';
      return true;
    }
  }

#ifndef _WIN32
  bool
  font_source_open () noexcept
  {
    return FcInit () == FcTrue;
  }

  bool
  font_source_match (const char* description, font_file& f) noexcept
  {
    // Let fontconfig interpret the description, which is what gives names
    // such as "sans-serif" their machine-specific meaning and also handles
    // the rest of fontconfig's pattern syntax, with its usual
    // substitutions (in particular, defaults belong there rather than
    // here).
    //
    FcPattern* want (FcNameParse (
      reinterpret_cast<const FcChar8*> (description)));

    if (want == nullptr)
      return false;

    FcConfigSubstitute (nullptr, want, FcMatchPattern);
    FcDefaultSubstitute (want);

    FcResult   why;
    FcPattern* got (FcFontMatch (nullptr, want, &why));

    FcPatternDestroy (want);

    if (got == nullptr)
      return false;

    // A matched font gives us a file and, for a collection, the face
    // index within that file. Note that the file string belongs to the
    // pattern.
    //
    FcChar8* file (nullptr);
    int      index (0);

    FcPatternGetString (got, FC_FILE, 0, &file);
    FcPatternGetInteger (got, FC_INDEX, 0, &index);

    const char* p (reinterpret_cast<const char*> (file));
    const bool  r (p != nullptr && set_path (f, p, strlen (p)));

    f.index = index;
    FcPatternDestroy (got);
    return r;
  }

  uint32_t
  font_source_fallbacks (const char* family,
                         int32_t cp,
                         font_file* out,
                         uint32_t n) noexcept
  {
    // Ask for the character, preferring the family.
    //
    FcPattern* want (FcPatternCreate ());
    if (want == nullptr)
      return 0;

    if (FcCharSet* c = FcCharSetCreate ())
    {
      FcCharSetAddChar (c, static_cast<FcChar32> (cp));
      FcPatternAddCharSet (want, FC_CHARSET, c);
      FcCharSetDestroy (c);
    }

    if (family != nullptr)
      FcPatternAddString (want,
                          FC_FAMILY,
                          reinterpret_cast<const FcChar8*> (family));

    FcConfigSubstitute (nullptr, want, FcMatchPattern);
    FcDefaultSubstitute (want);

    FcResult   why;
    FcFontSet* set (FcFontSort (nullptr, want, FcFalse, nullptr, &why));

    FcPatternDestroy (want);

    if (set == nullptr)
      return 0;

    // Take those that say they have it, in the order sorted.
    //
    uint32_t k (0);

    for (int i (0); i != set->nfont && k != n; ++i)
    {
      FcPattern* m (set->fonts[i]);
      FcBool     color (FcFalse);
      FcCharSet* has (nullptr);
      FcChar8*   file (nullptr);
      int        index (0);

      FcPatternGetBool (m, FC_COLOR, 0, &color);

      if (color == FcTrue ||
          FcPatternGetCharSet (m, FC_CHARSET, 0, &has) != FcResultMatch ||
          FcCharSetHasChar (has, static_cast<FcChar32> (cp)) != FcTrue  ||
          FcPatternGetString (m, FC_FILE, 0, &file) != FcResultMatch)
        continue;

      FcPatternGetInteger (m, FC_INDEX, 0, &index);

      const char* p (reinterpret_cast<const char*> (file));
      if (set_path (out[k], p, strlen (p)))
        out[k++].index = index;
    }

    FcFontSetDestroy (set);
    return k;
  }
#else
  namespace
  {
    // A COM interface, which is one that IUnknown's reference counting
    // (Release() in particular) applies to.
    //
    template <typename T>
    concept com_interface = derived_from<T, IUnknown>;

    // A COM interface held for a scope.
    //
    template <com_interface T>
    struct com
    {
      T* p {nullptr};

      com () = default;
      ~com () noexcept {if (p != nullptr) p->Release ();}

      com (const com&) = delete;
      com& operator= (const com&) = delete;

      T* operator-> () const noexcept {return p;}
    };

    // The system's font collection and fallback, opened once per process
    // (see font_source_open()).
    //
    IDWriteFactory2*       factory  (nullptr);
    IDWriteFontCollection* fonts    (nullptr);
    IDWriteFontFallback*   fallback (nullptr);

    // The families that stand for each generic name fontconfig knows
    // (sans-serif, monospace, etc). We take the first one installed,
    // trying Windows' own first and then those of older systems (or of
    // Wine).
    //
    struct generic_row
    {
      const char*    name;
      const wchar_t* families[4];
    };

    const generic_row generics[] {
      {"sans-serif", {L"Segoe UI", L"Tahoma", L"Arial", nullptr}},
      {"sans",       {L"Segoe UI", L"Tahoma", L"Arial", nullptr}},
      {"system-ui",  {L"Segoe UI", L"Tahoma", L"Arial", nullptr}},
      {"serif",      {L"Times New Roman", L"Georgia", nullptr, nullptr}},
      {"monospace",  {L"Consolas", L"Courier New", L"Lucida Console",
                      nullptr}},
      {"mono",       {L"Consolas", L"Courier New", L"Lucida Console",
                      nullptr}},
      {"cursive",    {L"Comic Sans MS", nullptr, nullptr, nullptr}},
      {"fantasy",    {L"Impact", nullptr, nullptr, nullptr}},
      {"emoji",      {L"Segoe UI Emoji", nullptr, nullptr, nullptr}}};

    // The families we fall back to when none of a description's is
    // installed. Since fontconfig always matches something, so do we:
    // these and, failing them, whatever family comes first.
    //
    const wchar_t* const default_families[] {
      L"Segoe UI", L"Tahoma", L"Arial", L"Microsoft Sans Serif"};

    // The weights a description can name, spelled as fontconfig's.
    //
    struct weight_row
    {
      const char*        name;
      DWRITE_FONT_WEIGHT weight;
    };

    const weight_row weights[] {
      {"thin",       DWRITE_FONT_WEIGHT_THIN},
      {"extralight", DWRITE_FONT_WEIGHT_EXTRA_LIGHT},
      {"ultralight", DWRITE_FONT_WEIGHT_ULTRA_LIGHT},
      {"light",      DWRITE_FONT_WEIGHT_LIGHT},
      {"regular",    DWRITE_FONT_WEIGHT_REGULAR},
      {"normal",     DWRITE_FONT_WEIGHT_NORMAL},
      {"book",       DWRITE_FONT_WEIGHT_NORMAL},
      {"medium",     DWRITE_FONT_WEIGHT_MEDIUM},
      {"semibold",   DWRITE_FONT_WEIGHT_SEMI_BOLD},
      {"demibold",   DWRITE_FONT_WEIGHT_DEMI_BOLD},
      {"bold",       DWRITE_FONT_WEIGHT_BOLD},
      {"extrabold",  DWRITE_FONT_WEIGHT_EXTRA_BOLD},
      {"ultrabold",  DWRITE_FONT_WEIGHT_ULTRA_BOLD},
      {"black",      DWRITE_FONT_WEIGHT_BLACK},
      {"heavy",      DWRITE_FONT_WEIGHT_HEAVY}};

    // The families tried for a character after the system's fallback,
    // which between them have most of what is written: Windows' own
    // interface fonts for each script, in the order its fallback prefers
    // them.
    //
    const wchar_t* const fallback_families[] {
      L"Segoe UI",
      L"Segoe UI Symbol",
      L"Segoe UI Historic",
      L"Nirmala UI",
      L"Microsoft YaHei",
      L"Yu Gothic",
      L"Malgun Gothic",
      L"Microsoft JhengHei",
      L"Ebrima",
      L"Gadugi",
      L"Leelawadee UI",
      L"Myanmar Text",
      L"Javanese Text",
      L"Mongolian Baiti",
      L"Microsoft Himalaya",
      L"Cambria Math",
      L"Arial",
      L"Consolas"};

    inline char
    lower (char c) noexcept
    {
      return c >= 'A' && c <= 'Z' ? static_cast<char> (c - 'A' + 'a') : c;
    }

    // Return true if [b, e) is s, ignoring ASCII case.
    //
    bool
    equal (const char* b, const char* e, const char* s) noexcept
    {
      for (; b != e && *s != '\0'; ++b, ++s)
        if (lower (*b) != *s)
          return false;

      return b == e && *s == '\0';
    }

    // Convert [b, e) from UTF-8 to UTF-16 into w, of n characters,
    // terminating it with a NUL. Return false if it doesn't fit or isn't
    // valid UTF-8.
    //
    bool
    widen (const char* b, const char* e, wchar_t* w, int n) noexcept
    {
      if (b == e)
      {
        w[0] = L'\0';
        return true;
      }

      const int k (MultiByteToWideChar (CP_UTF8,
                                        MB_ERR_INVALID_CHARS,
                                        b,
                                        static_cast<int> (e - b),
                                        w,
                                        n - 1));
      if (k == 0)
        return false;

      w[k] = L'\0';
      return true;
    }

    // Write a font's file path and face index to f. Return false if its
    // file has no path (a font in memory, say, or one made of several
    // files).
    //
    bool
    file_of (IDWriteFont* font, font_file& f) noexcept
    {
      com<IDWriteFontFace> face;
      if (FAILED (font->CreateFontFace (&face.p)))
        return false;

      UINT32 n (0);
      if (FAILED (face->GetFiles (&n, nullptr)) || n != 1)
        return false;

      com<IDWriteFontFile> file;
      if (FAILED (face->GetFiles (&n, &file.p)))
        return false;

      const void* key (nullptr);
      UINT32      key_size (0);
      if (FAILED (file->GetReferenceKey (&key, &key_size)))
        return false;

      com<IDWriteFontFileLoader> loader;
      if (FAILED (file->GetLoader (&loader.p)))
        return false;

      // Only the local loader's files have a path.
      //
      com<IDWriteLocalFontFileLoader> local;
      if (FAILED (loader->QueryInterface (
                    __uuidof (IDWriteLocalFontFileLoader),
                    reinterpret_cast<void**> (&local.p))))
        return false;

      wchar_t path[MAX_PATH * 4];
      UINT32  m (0);

      if (FAILED (local->GetFilePathLengthFromKey (key, key_size, &m)) ||
          m >= sizeof (path) / sizeof (path[0])                       ||
          FAILED (local->GetFilePathFromKey (key, key_size, path, m + 1)))
        return false;

      // FreeType opens a path in the ANSI code page, so we give a path
      // that isn't ASCII in its short (8.3) form, which is ASCII if the
      // volume has short names.
      //
      const wchar_t* p (path);
      wchar_t        s[MAX_PATH * 4];

      bool ascii (true);
      for (UINT32 i (0); i != m && ascii; ++i)
        ascii = path[i] < 0x80;

      if (!ascii)
      {
        const DWORD k (GetShortPathNameW (path, s, MAX_PATH * 4));
        if (k != 0 && k < MAX_PATH * 4)
          p = s;
      }

      const int k (WideCharToMultiByte (CP_UTF8,
                                        0,
                                        p,
                                        -1,
                                        f.path,
                                        sizeof (f.path),
                                        nullptr,
                                        nullptr));
      if (k == 0)
        return false;

      f.index = static_cast<int> (face->GetIndex ());
      return true;
    }

    // Return true if a font has the character and isn't a color one.
    //
    bool
    usable (IDWriteFont* font, int32_t cp) noexcept
    {
      BOOL has (FALSE);
      if (FAILED (font->HasCharacter (static_cast<UINT32> (cp), &has)) ||
          !has)
        return false;

      // A font that can't say (before Windows 8.1) isn't a color one.
      //
      com<IDWriteFont2> f2;
      if (FAILED (font->QueryInterface (__uuidof (IDWriteFont2),
                                        reinterpret_cast<void**> (&f2.p))))
        return true;

      return !f2->IsColorFont ();
    }

    // Return the first font of a family, at a weight and style, or null.
    //
    IDWriteFont*
    family_font (const wchar_t* family,
                 DWRITE_FONT_WEIGHT w,
                 DWRITE_FONT_STYLE s) noexcept
    {
      UINT32 i (0);
      BOOL   exists (FALSE);

      if (FAILED (fonts->FindFamilyName (family, &i, &exists)) || !exists)
        return nullptr;

      com<IDWriteFontFamily> fam;
      if (FAILED (fonts->GetFontFamily (i, &fam.p)))
        return nullptr;

      IDWriteFont* f (nullptr);
      return SUCCEEDED (fam->GetFirstMatchingFont (w,
                                                   DWRITE_FONT_STRETCH_NORMAL,
                                                   s,
                                                   &f))
             ? f
             : nullptr;
    }

    // The text the system's fallback maps to fonts: a single character.
    //
    // Note that this is a class because the fallback calls it through a
    // COM interface. It lives on the stack for the duration of the call,
    // so we don't reference-count it.
    //
    class character_source: public IDWriteTextAnalysisSource
    {
    public:
      character_source (const wchar_t* t, UINT32 n, const wchar_t* l)
        : text_ (t), size_ (n), locale_ (l) {}

      virtual HRESULT STDMETHODCALLTYPE
      QueryInterface (REFIID id, void** r) override
      {
        if (id == __uuidof (IDWriteTextAnalysisSource) ||
            id == __uuidof (IUnknown))
        {
          *r = static_cast<IDWriteTextAnalysisSource*> (this);
          return S_OK;
        }

        *r = nullptr;
        return E_NOINTERFACE;
      }

      virtual ULONG STDMETHODCALLTYPE
      AddRef () override {return 1;}

      virtual ULONG STDMETHODCALLTYPE
      Release () override {return 1;}

      virtual HRESULT STDMETHODCALLTYPE
      GetTextAtPosition (UINT32 p, const WCHAR** t, UINT32* n) override
      {
        *t = p < size_ ? text_ + p : nullptr;
        *n = p < size_ ? size_ - p : 0;
        return S_OK;
      }

      virtual HRESULT STDMETHODCALLTYPE
      GetTextBeforePosition (UINT32 p, const WCHAR** t, UINT32* n) override
      {
        *t = p != 0 && p <= size_ ? text_ : nullptr;
        *n = p != 0 && p <= size_ ? p : 0;
        return S_OK;
      }

      virtual DWRITE_READING_DIRECTION STDMETHODCALLTYPE
      GetParagraphReadingDirection () override
      {
        return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
      }

      virtual HRESULT STDMETHODCALLTYPE
      GetLocaleName (UINT32 p, UINT32* n, const WCHAR** l) override
      {
        *n = p < size_ ? size_ - p : 0;
        *l = locale_;
        return S_OK;
      }

      virtual HRESULT STDMETHODCALLTYPE
      GetNumberSubstitution (UINT32 p,
                             UINT32* n,
                             IDWriteNumberSubstitution** s) override
      {
        *n = p < size_ ? size_ - p : 0;
        *s = nullptr;
        return S_OK;
      }

    private:
      const wchar_t* text_;
      UINT32         size_;
      const wchar_t* locale_;
    };
  }

  bool
  font_source_open () noexcept
  {
    // Once per process: the factory is shared and everything it hands
    // out is the system's.
    //
    static once_flag started;

    call_once (started, [] ()
    {
      if (FAILED (DWriteCreateFactory (
                    DWRITE_FACTORY_TYPE_SHARED,
                    __uuidof (IDWriteFactory2),
                    reinterpret_cast<IUnknown**> (&factory))))
        return;

      if (FAILED (factory->GetSystemFontCollection (&fonts, FALSE)))
        fonts = nullptr;

      if (FAILED (factory->GetSystemFontFallback (&fallback)))
        fallback = nullptr;
    });

    return fonts != nullptr;
  }

  bool
  font_source_match (const char* description, font_file& f) noexcept
  {
    if (!font_source_open ())
      return false;

    // The families come before a colon (if any), separated by commas, a
    // family possibly followed by a size (-12), which a face doesn't
    // need. What follows the colon are properties, of which the weight
    // and the style are what choose a face.
    //
    const char* e (description + strlen (description));
    const char* c (strchr (description, ':'));
    const char* fe (c != nullptr ? c : e);

    DWRITE_FONT_WEIGHT w (DWRITE_FONT_WEIGHT_NORMAL);
    DWRITE_FONT_STYLE  s (DWRITE_FONT_STYLE_NORMAL);

    if (c != nullptr)
    {
      // The words of the properties, whatever they are of (weight=bold,
      // style=Bold Italic, or just bold), as fontconfig takes them.
      //
      for (const char* b (c + 1); b < e; )
      {
        const char* we (b);
        while (we != e && *we != ':' && *we != '=' && *we != ' ' &&
               *we != ',')
          ++we;

        for (const weight_row& r: weights)
          if (equal (b, we, r.name))
            w = r.weight;

        if (equal (b, we, "italic"))
          s = DWRITE_FONT_STYLE_ITALIC;
        else if (equal (b, we, "oblique"))
          s = DWRITE_FONT_STYLE_OBLIQUE;

        b = we + 1;
      }
    }

    // Find the first of the families that is installed, else use the
    // default ones.
    //
    for (const char* b (description); b < fe; )
    {
      const char* ne (b);
      while (ne != fe && *ne != ',')
        ++ne;

      // Strip the size, if there is one.
      //
      const char* n (ne);
      {
        const char* d (n);
        while (d != b && ((d[-1] >= '0' && d[-1] <= '9') || d[-1] == '.'))
          --d;

        if (d != n && d != b && d[-1] == '-')
          n = d - 1;
      }

      while (b != n && *b == ' ')
        ++b;

      // A generic name stands for its families, any other name for
      // itself.
      //
      const wchar_t* const* families (nullptr);
      size_t                count (0);

      for (const generic_row& r: generics)
        if (equal (b, n, r.name))
        {
          families = r.families;
          count    = 4;
        }

      wchar_t        name[256];
      const wchar_t* named[1] {name};

      if (families == nullptr && b != n && widen (b, n, name, 256))
      {
        families = named;
        count    = 1;
      }

      for (size_t i (0); i != count && families[i] != nullptr; ++i)
      {
        com<IDWriteFont> font;
        font.p = family_font (families[i], w, s);

        if (font.p != nullptr)
          return file_of (font.p, f);
      }

      b = ne + 1;
    }

    for (const wchar_t* d: default_families)
    {
      com<IDWriteFont> font;
      font.p = family_font (d, w, s);

      if (font.p != nullptr)
        return file_of (font.p, f);
    }

    // Failing all that, take whatever family comes first.
    //
    com<IDWriteFontFamily> fam;
    com<IDWriteFont>       font;

    return fonts->GetFontFamilyCount () != 0                         &&
           SUCCEEDED (fonts->GetFontFamily (0, &fam.p))               &&
           SUCCEEDED (fam->GetFirstMatchingFont (w,
                                                 DWRITE_FONT_STRETCH_NORMAL,
                                                 s,
                                                 &font.p))            &&
           file_of (font.p, f);
  }

  uint32_t
  font_source_fallbacks (const char* family,
                         int32_t cp,
                         font_file* out,
                         uint32_t n) noexcept
  {
    if (n == 0 || !font_source_open ())
      return 0;

    uint32_t k (0);

    // Add a font unless we already have it.
    //
    auto add = [out, n, &k] (IDWriteFont* font)
    {
      if (k == n || !file_of (font, out[k]))
        return;

      for (uint32_t i (0); i != k; ++i)
        if (out[i].index == out[k].index &&
            strcmp (out[i].path, out[k].path) == 0)
          return;

      ++k;
    };

    // First, what the system's fallback picks: the font Windows itself
    // would show the character in after the family, which takes the
    // user's language into account.
    //
    if (fallback != nullptr)
    {
      wchar_t t[2];
      UINT32  tn (1);

      if (cp >= 0x10000)
      {
        t[0] = static_cast<wchar_t> (0xd800 + ((cp - 0x10000) >> 10));
        t[1] = static_cast<wchar_t> (0xdc00 + ((cp - 0x10000) & 0x3ff));
        tn   = 2;
      }
      else
        t[0] = static_cast<wchar_t> (cp);

      wchar_t locale[LOCALE_NAME_MAX_LENGTH];
      if (GetUserDefaultLocaleName (locale, LOCALE_NAME_MAX_LENGTH) == 0)
        wcscpy (locale, L"en-US");

      wchar_t fam[256];
      if (family == nullptr ||
          !widen (family, family + strlen (family), fam, 256))
        fam[0] = L'\0';

      character_source src (t, tn, locale);

      UINT32           mapped (0);
      com<IDWriteFont> font;
      FLOAT            scale (1.0f);

      if (SUCCEEDED (fallback->MapCharacters (&src,
                                              0,
                                              tn,
                                              fonts,
                                              fam[0] != L'\0' ? fam : nullptr,
                                              DWRITE_FONT_WEIGHT_NORMAL,
                                              DWRITE_FONT_STYLE_NORMAL,
                                              DWRITE_FONT_STRETCH_NORMAL,
                                              &mapped,
                                              &font.p,
                                              &scale)) &&
          font.p != nullptr                             &&
          usable (font.p, cp))
        add (font.p);
    }

    // Then the system's own fonts that have the character, in case that
    // one is a color font or has no file.
    //
    for (const wchar_t* f: fallback_families)
    {
      if (k == n)
        break;

      com<IDWriteFont> font;
      font.p = family_font (f,
                            DWRITE_FONT_WEIGHT_NORMAL,
                            DWRITE_FONT_STYLE_NORMAL);

      if (font.p != nullptr && usable (font.p, cp))
        add (font.p);
    }

    return k;
  }
#endif
}
