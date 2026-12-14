#pragma once

#include <libcanvas/types.hxx>

namespace canvas
{
  // Identity of an element across frames.
  //
  // A key correlates the same logical thing in consecutive frames. It refers
  // to no storage. Nothing is looked up by key while a frame is being built,
  // and holding a key gives no access to anything.
  //
  // The application supplies the value. An application that already has a
  // stable integer for a thing passes that integer directly, and identity
  // then survives the thing moving inside its own collection.
  //
  struct key
  {
    uint64_t v;
  };

  inline bool
  key_equal (key a, key b) noexcept
  {
    // There isn't any secondary identity associated with a key. Once
    // composed, the value is all we carry from frame to frame, so equality
    // really is just integer equality.
    //
    return a.v == b.v;
  }

  // The identity that stands for nothing.
  //
  // Interaction uses it to say that nothing is hot, nothing holds a press,
  // and nothing has focus, which saves carrying a separate flag beside each
  // of them.
  //
  // A composed key could in principle land on zero and would then be treated
  // as nothing for as long as the composition producing it stayed the same.
  // The chance is one in two to the sixty four, and a development build
  // reports it where keys are recorded rather than paying for a test in every
  // append.
  //
  constexpr key key_none {0};

  inline bool
  key_zero (key k) noexcept
  {
    // Keep this as an operation on key instead of letting the sentinel value
    // leak into the interaction code. There are quite a few places where we
    // ask this question and a named operation also makes the intent clear.
    //
    return k.v == 0;
  }

  // Combine a scope seed with a value.
  //
  // This is the splitmix64 finalizer over the sum of the two inputs. Every
  // input bit reaches every output bit, which is what makes an application's
  // small sequential identifiers usable directly as keys. The whole function
  // is two multiplies, three shifts, and three exclusive ors with no memory
  // access, so composing a key inside a scope costs a handful of
  // instructions.
  //
  constexpr key
  key_mix (key seed, uint64_t value) noexcept
  {
    // We want the scope to participate in the key the same way as the value.
    // In particular, value is quite often 0, 1, 2, ... and scopes are often
    // built from similarly small application identifiers. Adding the
    // golden-ratio constant gives splitmix64 its usual starting point and
    // avoids feeding the finalizer an unnecessarily regular sequence.
    //
    uint64_t x (seed.v + 0x9e3779b97f4a7c15ull + value);

    // Now avalanche the bits. Note that this is the splitmix64 finalizer, not
    // a stateful generator; there is no state to update and no dependency on
    // the order in which keys are composed. The same pair of inputs therefore
    // always gives us the same key, which is the property we need across
    // frames.
    //
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;

    // Do the last xor-shift separately since there is no following multiply.
    // At this point the value is the composed identity and can be used as the
    // seed for the next level as-is.
    //
    return key {x ^ (x >> 31)};
  }

  // Hash a textual identifier.
  //
  // FNV-1a over the bytes, followed by the same finalizer the integer path
  // uses so that both reach the same quality. Marked constexpr so that a
  // literal identifier is folded at compile time and the bytes stay out of
  // the binary.
  //
  constexpr key
  key_text (key seed, const char* text, size_t size) noexcept
  {
    // FNV-1a is sufficient here because this value is only the textual part
    // of the identity. We still run it through key_mix() below, which
    // supplies the avalanche and incorporates the scope.
    //
    uint64_t h (0xcbf29ce484222325ull);

    for (size_t i (0); i != size; ++i)
    {
      // char may be signed, so widen through unsigned char. Without this the
      // same byte sequence containing values above 0x7f could hash
      // differently depending on the implementation's char signedness.
      //
      h ^= static_cast<uint64_t> (static_cast<unsigned char> (text[i]));
      h *= 0x100000001b3ull;
    }

    // Treat the resulting hash like an integer identifier supplied by the
    // application. This is useful since after this point nobody needs to care
    // whether the local part of the key came from text or from a number.
    //
    return key_mix (seed, h);
  }

  // The seed of the outermost scope.
  //
  // Chosen as a fixed non-zero value so that a key composed at the top of a
  // frame avalanches from the first mix.
  //
  constexpr key key_root {0x243f6a8885a308d3ull};

  namespace literals
  {
    // A key for a fixed textual identifier, evaluated at compile time.
    //
    //   canvas::open_scope (&f, "toolbar"_k);
    //
    // The result is a constant in the instruction stream. The identifier
    // itself never exists at run time, so a fixed control costs the same as
    // one built from an application integer.
    //
    consteval key
    operator""_k (const char* text, size_t size) noexcept
    {
      // A literal has no surrounding run-time scope to supply, so root it
      // here. Being consteval also makes this a useful distinction from
      // key_text(): there is no accidental run-time hashing hidden behind the
      // convenient literal syntax.
      //
      return key_text (key_root, text, size);
    }
  }
}
