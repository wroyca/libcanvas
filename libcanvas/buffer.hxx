#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits> // is_trivially_copyable_v

#include <libcanvas/contract.hxx>

namespace canvas
{
  // Arrays that grow (a frame's, the draw data's) use a fixed
  // reservation of virtual address space. We reserve enough address space
  // for the largest array we are prepared to represent and then let the
  // operating system provide backing pages as the array is written.
  //
  // With this arrangement growing an array never moves its base. An index
  // obtained earlier therefore continues to designate the same element, and a
  // pointer handed to one of the kernels remains valid while more elements
  // are appended.
  //
  // It also makes appending simple. Once the reservation has been made,
  // appending consists of checking that the next element still fits and
  // storing it. There is no allocation path hidden behind growth that could
  // move the array halfway through its use.
  //
  // Note that reserving the maximum size does not mean committing that amount
  // of memory. Untouched pages consume address space without becoming
  // resident, which lets us make the reservation comfortably larger than the
  // usual need while keeping the memory cost proportional to what was
  // actually written.
  //
  // Leave one complete 512-bit vector after the logical end of every
  // reservation. Some of the vectorized kernels process their last batch at
  // full width, which saves them a tail loop for the elements remaining, and
  // may consequently store through this padding.
  //
  // The padding is part of the mapping for this reason. It never contributes
  // elements to the array and its contents must not subsequently be observed
  // as element data.
  //
  constexpr std::size_t buffer_tail_padding = 64;

  // Start every reservation on a cache-line boundary. mmap() provides at
  // least page alignment on the platform backend, so the implementation can
  // satisfy this requirement directly from the returned mapping without
  // maintaining a separately adjusted pointer.
  //
  // Sixty-four bytes also covers the widest vector alignment used by the
  // current kernels. If that requirement grows, then the reservation backend
  // has to be changed with it rather than relying on incidental alignment.
  //
  constexpr std::size_t buffer_alignment = 64;

  // Reserve enough address space for bytes plus buffer_tail_padding and
  // make the resulting extent immediately readable and writable.
  //
  // Physical pages are supplied lazily by the platform backend, so callers
  // are expected to size the reservation for the maximum array capacity and
  // then use only the prefix needed by a particular frame.
  //
  // Return nullptr if the reservation cannot be created. This is the point at
  // which allocation failure crosses into the frame-storage interface; once a
  // reservation exists, growing within its declared capacity cannot allocate
  // another address range.
  //
  void*
  buffer_reserve (std::size_t bytes) noexcept;

  // Release the reservation rooted at base.
  //
  // Note that bytes is the logical size originally supplied to
  // buffer_reserve(), not the page-rounded mapping size. The platform backend
  // derives the actual extent from it again, including the tail padding, so
  // the same value must be supplied here.
  //
  // A null base is accepted and means there is no reservation, so cleaning up
  // partially initialized frame storage needs no checks.
  //
  void
  buffer_release (void* base, std::size_t bytes) noexcept;

  // A type whose array can live in a reservation.
  //
  // Nothing constructs the elements of such an array or destroys them: an
  // element begins its life when it is first written and the reservation is
  // later released as plain memory. Only an implicit-lifetime type can begin
  // its life by being written, and a trivially copyable type is one. It also
  // can't ask for more alignment than the reservation's base has (see
  // buffer_alignment), since then its very first element would be misaligned.
  //
  template <typename T>
  concept buffer_element = std::is_trivially_copyable_v<T> &&
                           alignof (T) <= buffer_alignment;

  // Reserve storage for count elements of T.
  //
  // Keep this helper as the typed edge of the otherwise byte-oriented
  // reservation interface. The multiplication is done in size_t so the byte
  // count passed to buffer_reserve() is expressed in the same type used by
  // the platform backend.
  //
  template <buffer_element T>
  inline T*
  buffer_reserve_array (std::uint32_t count) noexcept
  {
    return static_cast<T*> (
      buffer_reserve (static_cast<std::size_t> (count) * sizeof (T)));
  }

  // Release an array reservation using the same element count from which its
  // byte size was originally derived.
  //
  // Keep the conversion here symmetrical with buffer_reserve_array(). The
  // lower-level release function expects the caller-visible byte count and
  // reconstructs the page-rounded reservation extent itself.
  //
  template <buffer_element T>
  inline void
  buffer_release_array (T* base, std::uint32_t count) noexcept
  {
    buffer_release (base, static_cast<std::size_t> (count) * sizeof (T));
  }
}
