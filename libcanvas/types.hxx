#pragma once

#include <cstddef>
#include <cstdint>

#include <libcanvas/contract.hxx>

namespace canvas
{
  using std::size_t;
  using std::ptrdiff_t;

  using std::int8_t;
  using std::int16_t;
  using std::int32_t;
  using std::int64_t;
  using std::uint8_t;
  using std::uint16_t;
  using std::uint32_t;
  using std::uint64_t;
  using std::uintptr_t;

  // All references between objects stored in a frame are indices into one of
  // the frame arrays. Keep these indices explicitly 32-bit instead of using
  // size_t: the latter would make their representation depend on the target
  // architecture, and on a 64-bit target it would double the size of the
  // small topology records.
  //
  // Note that 32 bits is already considerably more than we can make practical
  // use of here. Frame storage has finite reservations and every element has
  // data in several arrays, so address space and memory consumption become
  // the limiting factors long before the index space does. Using uint32_t
  // therefore gives us a fixed representation without imposing a useful limit
  // on a frame.
  //
  // We also spell uint32_t out at the point of use instead of hiding it
  // behind an index typedef. A fair amount of this code is concerned with
  // keeping the frame representation compact, and being able to read the
  // width of every field directly from a record declaration makes such
  // layouts considerably easier to reason about.
  //
  // Reserve the largest value for the case where a relation is absent. This
  // value must never be a valid frame index; the frame limits implied above
  // leave ample room for that invariant.
  //
  constexpr uint32_t no_index (0xffffffffu);

  // Use this on pointer parameters for which the caller guarantees that the
  // referenced range does not overlap any other range accessed through a
  // different pointer during the call. This is principally useful for the
  // small frame kernels where several independent arrays are walked together
  // and the compiler can otherwise be forced to assume that stores through
  // one pointer may affect loads through another.
  //
  // Note that this is a caller-side contract, despite being written on the
  // callee's parameter. If two ranges covered by such parameters do overlap,
  // then the program has undefined behavior. For this reason the qualifier
  // is kept visible at each declaration where we rely on the guarantee
  // instead of being folded into some general pointer abstraction.
  //
#define LIBCANVAS_RESTRICT __restrict__

  // Checks of the assumptions the frame kernels make about the data they are
  // about to process (an index within the active part of an array, a
  // begin/end operation with the expected nesting, and so on) are contracts
  // (see libcanvas/contract.hxx): a precondition where the caller supplies
  // the value, an assertion where our own code established it. Once such an
  // assumption has been checked at the boundary, an inner loop uses the data
  // directly without repeating the check on every iteration.
  //
}
