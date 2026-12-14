#include <libcanvas/buffer.hxx>

#ifndef _WIN32
#  include <sys/mman.h>

#  include <unistd.h>
#else
#  include <mutex>   // once_flag
#  include <cstring> // memmove()

#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

using namespace std;

namespace canvas
{
  namespace
  {
    size_t
    page_size () noexcept
    {
      // We need the page size below both when creating the mapping and when
      // deriving its extent again for madvise()/munmap(). It cannot change
      // during the lifetime of the process, so read it once and use the same
      // value everywhere.
      //
#ifndef _WIN32
      static const size_t n (
        static_cast<size_t> (sysconf (_SC_PAGESIZE)));
#else
      static const size_t n ([] ()
      {
        SYSTEM_INFO i;
        GetSystemInfo (&i);
        return static_cast<size_t> (i.dwPageSize);
      } ());
#endif

      return n;
    }

    inline size_t
    reservation_size (size_t bytes) noexcept
    {
      // The actual mapping is slightly larger than the requested buffer. In
      // particular, buffer_tail_padding is expected to be addressable by the
      // code operating on the buffer and thus has to be part of the mapping,
      // not something we can account for after the page rounding.
      //
      // Note also that the caller only keeps the requested size around. So
      // this calculation has to be reproducible from bytes alone when we
      // later release the mapping.
      //
      size_t p (page_size ());
      size_t n (bytes + buffer_tail_padding);

      // mmap() gives us complete pages anyway, so round the resulting extent
      // up to the next page boundary. This assumes the page size is a power
      // of two which is the case on the platforms supported by this
      // implementation.
      //
      return (n + p - 1) & ~(p - 1);
    }
  }

#ifndef _WIN32
  void*
  buffer_reserve (size_t bytes) noexcept
  {
    // What we want here is a large range of address space which costs us
    // physical memory only as we actually touch it. An anonymous mapping
    // already gives us demand paging and MAP_NORESERVE additionally prevents
    // the kernel from charging the whole range against commit accounting at
    // reservation time.
    //
    // We need this since these buffers reserve for the largest frame and
    // normally use a fraction of it. Without MAP_NORESERVE enough such
    // buffers could exhaust the commit limit while most of their mappings
    // still consist entirely of untouched pages.
    //
    void* p (mmap (nullptr,
                   reservation_size (bytes),
                   PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                   -1,
                   0));

    // Note that mmap() uses MAP_FAILED as its failure value. Convert that to
    // nullptr here so the rest of the buffer interface can use the usual
    // null-pointer representation for a failed reservation.
    //
    if (p == MAP_FAILED)
      return nullptr;

    // We also rely on the mapping itself to provide buffer_alignment. mmap()
    // returns a page-aligned address and the page size on our targets is at
    // least as large as this alignment, so there is no additional alignment
    // adjustment to keep track of.
    //
    // Keep this assertion close to the mmap() nevertheless. If we ever raise
    // buffer_alignment beyond what the VM mapping guarantees, then simply
    // returning p is no longer sufficient and the reservation scheme has
    // to change with it.
    //
    LIBCANVAS_ASSERT ((reinterpret_cast<uintptr_t> (p) &
                    (buffer_alignment - 1)) == 0);

    return p;
  }

  void
  buffer_release (void* base, size_t bytes) noexcept
  {
    // A null base is what buffer_reserve() leaves us with on failure and is
    // also convenient for cleanup of a buffer that was never reserved. There
    // is nothing to release in either case.
    //
    if (base == nullptr)
      return;

    // Recall that bytes is the requested buffer size, not the mmap() size.
    // Reconstruct the latter the same way as when reserving it so that the
    // tail padding and the final partial page are included as well.
    //
    munmap (base, reservation_size (bytes));
  }
#else
  // Windows.
  //
  // Windows has no reservation that pages arrive in as they are touched: a
  // range is either reserved, which a touch of faults on, or committed,
  // which is charged against the commit limit whole at once. Committing
  // every reservation would charge the lot of them at their largest (which
  // is what MAP_NORESERVE is there to avoid), so we reserve and commit as
  // the range is touched, from a handler of the fault a touch of a reserved
  // page raises, which then has the touch retried. The memory a reservation
  // costs is then what is written to it, as on Linux.
  //
  // The handler commits the 64 KiB granule (the unit a reservation is made
  // in) around the touch, so a buffer written from its start faults once
  // per granule rather than once per page. A fault is some microseconds,
  // which against the 16 pages of a granule is about what Linux takes to
  // fault the same pages in one at a time.
  //
  // A touch of a reserved page that is not one of ours (the part of a
  // thread's stack that is not yet committed, say, which is a stack
  // overflow) is left to whatever handles it otherwise, so the handler only
  // acts on the ranges recorded below. Note that a debugger sees each of
  // these faults first, as a first-chance access violation, which it should
  // be told to pass on.
  //
  namespace
  {
    constexpr size_t granule (64 * 1024);

    // The reservations, sorted by base, which the handler looks the faulting
    // address up in. Their number is in the dozens, and a reservation that
    // would not fit fails as one the system refuses would.
    //
    struct range
    {
      uintptr_t base;
      uintptr_t end;
    };

    constexpr size_t range_capacity (4096);

    range   ranges[range_capacity];
    size_t  range_count;
    SRWLOCK range_lock = SRWLOCK_INIT;

    // Return the index of the first range whose end is past address.
    //
    size_t
    find (uintptr_t a) noexcept
    {
      size_t b (0);
      size_t e (range_count);

      while (b != e)
      {
        size_t m (b + (e - b) / 2);

        if (ranges[m].end <= a)
          b = m + 1;
        else
          e = m;
      }

      return b;
    }

    LONG CALLBACK
    commit (EXCEPTION_POINTERS* x) noexcept
    {
      const EXCEPTION_RECORD& r (*x->ExceptionRecord);

      if (r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
          r.NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;

      const uintptr_t a (static_cast<uintptr_t> (r.ExceptionInformation[1]));

      AcquireSRWLockShared (&range_lock);

      const size_t i (find (a));
      const bool   ours (i != range_count && ranges[i].base <= a);
      range        g {};

      if (ours)
      {
        g.base = a & ~(granule - 1);
        g.end  = g.base + granule;

        if (g.base < ranges[i].base) g.base = ranges[i].base;
        if (g.end > ranges[i].end)   g.end  = ranges[i].end;
      }

      ReleaseSRWLockShared (&range_lock);

      // Committing what another thread has just committed is fine, so two
      // threads touching the same granule at once need nothing more.
      //
      if (!ours ||
          VirtualAlloc (reinterpret_cast<void*> (g.base),
                        g.end - g.base,
                        MEM_COMMIT,
                        PAGE_READWRITE) == nullptr)
        return EXCEPTION_CONTINUE_SEARCH;

      return EXCEPTION_CONTINUE_EXECUTION;
    }

    once_flag handler_once;
  }

  void*
  buffer_reserve (size_t bytes) noexcept
  {
    // The handler goes first in line, ahead of any installed before, since
    // it only ever acts on our own ranges.
    //
    call_once (handler_once,
               [] () {AddVectoredExceptionHandler (1, &commit);});

    const size_t n (reservation_size (bytes));
    void*        p (VirtualAlloc (nullptr, n, MEM_RESERVE, PAGE_READWRITE));

    if (p == nullptr)
      return nullptr;

    // A reservation starts on a 64 KiB boundary, which is more than
    // buffer_alignment asks for (see the Linux counterpart above).
    //
    LIBCANVAS_ASSERT ((reinterpret_cast<uintptr_t> (p) &
                        (buffer_alignment - 1)) == 0);

    const uintptr_t b (reinterpret_cast<uintptr_t> (p));

    AcquireSRWLockExclusive (&range_lock);

    bool added (range_count != range_capacity);

    if (added)
    {
      size_t i (find (b));
      memmove (ranges + i + 1,
               ranges + i,
               (range_count - i) * sizeof (range));

      ranges[i] = range {b, b + n};
      ++range_count;
    }

    ReleaseSRWLockExclusive (&range_lock);

    if (!added)
    {
      VirtualFree (p, 0, MEM_RELEASE);
      return nullptr;
    }

    return p;
  }

  void
  buffer_release (void* base, size_t) noexcept
  {
    if (base == nullptr)
      return;

    const uintptr_t b (reinterpret_cast<uintptr_t> (base));

    AcquireSRWLockExclusive (&range_lock);

    size_t i (find (b));

    if (i != range_count && ranges[i].base == b)
    {
      memmove (ranges + i,
               ranges + i + 1,
               (range_count - i - 1) * sizeof (range));
      --range_count;
    }

    ReleaseSRWLockExclusive (&range_lock);

    // Released whole, which is what a reservation is released as (and why
    // its size isn't needed here).
    //
    VirtualFree (base, 0, MEM_RELEASE);
  }
#endif
}
