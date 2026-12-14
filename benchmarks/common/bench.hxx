#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>     // aligned_alloc(), free()
#ifdef _WIN32
#  include <malloc.h>  // _aligned_malloc(), _aligned_free()
#endif
#include <cstring>     // strcmp()
#include <ctime>       // clock_gettime()
#include <type_traits> // is_trivially_copyable_v

// The benchmark harness.
//
// A measurement is the best of several rounds rather than an average. The
// interference a machine produces is one sided, so the fastest round is the
// one that ran with the least of it and is the closest estimate of what the
// code costs.
//
// The report gives the time per element and, with the clock rate measured
// (see clock_rate()), the cycles per element.
//
namespace canvas
{
  namespace benchmarks
  {
    // Allocate size bytes aligned to alignment. Free with aligned_free().
    //
    // Note that the Windows C runtime has no aligned_alloc() (its free()
    // can't free what is aligned), so there it is its own pair.
    //
    inline void*
    aligned (std::size_t alignment, std::size_t size) noexcept
    {
#ifndef _WIN32
      return std::aligned_alloc (alignment, size);
#else
      return _aligned_malloc (size, alignment);
#endif
    }

    inline void
    aligned_free (void* p) noexcept
    {
#ifndef _WIN32
      std::free (p);
#else
      _aligned_free (p);
#endif
    }

    // Return the current time in seconds.
    //
    // The clock is the raw monotonic one, which is not disciplined by NTP and
    // therefore cannot step underneath a measurement. Where there is no raw
    // one (MinGW, whose monotonic clock is the performance counter, which
    // nothing disciplines) it is the monotonic one.
    //
    inline double
    now () noexcept
    {
#ifdef CLOCK_MONOTONIC_RAW
      const clockid_t c (CLOCK_MONOTONIC_RAW);
#else
      const clockid_t c (CLOCK_MONOTONIC);
#endif
      timespec t;
      clock_gettime (c, &t);
      return static_cast<double> (t.tv_sec) +
             static_cast<double> (t.tv_nsec) * 1e-9;
    }

    // Keep a value the compiler would otherwise see no use for.
    //
    // Without this a kernel whose result is never read is removed entirely and
    // the measurement reports the cost of an empty loop. The value is passed to
    // the (empty) assembly in a register or memory, so it must be something
    // that can be copied as bytes.
    //
    template <typename T>
    concept kept_value = std::is_trivially_copyable_v<T>;

    template <kept_value T>
    inline void
    keep (const T& v) noexcept
    {
      asm volatile ("" : : "r,m" (v) : "memory");
    }

    inline void
    keep_memory () noexcept
    {
      asm volatile ("" : : : "memory");
    }

    // Return the rate the core runs at while busy, in cycles per second, or
    // zero if we cannot tell on this architecture.
    //
    // The time stamp counter ticks at a fixed rate whatever the core does, so
    // it says nothing about cycles. Instead we time a chain of dependent
    // additions, each of which takes one cycle on every x86-64 core there is.
    // Measured right before a kernel, this is the rate the kernel then runs
    // at, turbo included.
    //
    inline double
    clock_rate () noexcept
    {
#if defined(__x86_64__)
      double best (1e30);
      const std::uint64_t n (200000000);

      for (int r (0); r != 5; ++r)
      {
        std::uint64_t x (0), i (n);
        double t (now ());

        asm volatile ("1:\n\t"
                      "add $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\t"
                      "add $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\t"
                      "add $1, %0\n\tadd $1, %0\n\t"
                      "sub $8, %1\n\t"
                      "jnz 1b"
                      : "+r" (x), "+r" (i));

        t = now () - t;

        if (t < best)
          best = t;
      }

      return static_cast<double> (n) / best;
#else
      return 0.0;
#endif
    }

    // Run every measurement for a single round of a single repetition. The
    // test operation runs benchmarks in this mode (see build/root.build),
    // which checks that a benchmark still builds and runs without spending
    // the time a measurement takes.
    //
    inline bool quick (false);

    // Handle the harness's own options, which precede the benchmark's and are
    // removed from the command line:
    //
    //   --quick  see quick above
    //
    // Note that in the quick mode the measurements are not worth reporting,
    // so stdout is discarded (diagnostics on stderr are not affected). A
    // passing test then prints nothing.
    //
    inline void
    parse_options (int& argc, char**& argv) noexcept
    {
      if (argc > 1 && std::strcmp (argv[1], "--quick") == 0)
      {
        quick = true;

        argv[1] = argv[0];
        ++argv;
        --argc;

        if (std::freopen ("/dev/null", "w", stdout) == nullptr)
          std::fprintf (stderr, "warning: unable to discard stdout\n");
      }
    }

    // A measurement in progress.
    //
    //   benchmarks::run r (benchmarks::run_start ("pass 1, corners", n));
    //   while (benchmarks::run_round (r))
    //     for (int q (0); q != r.reps; ++q)
    //       kernel (...);
    //   benchmarks::run_report (r);
    //
    // The loop that calls the kernel belongs to the caller, so nothing here
    // sits inside the region being timed.
    //
    struct run
    {
      const char*   name;
      std::uint64_t elements; // Processed by one kernel call.
      int           reps;     // Kernel calls per round.
      int           rounds;

      int    round_index;
      double round_start;
      double best;            // Fastest round, in seconds.
    };

    inline run
    run_start (const char* name,
               std::uint64_t elements,
               int reps = 200,
               int rounds = 25) noexcept
    {
      if (quick)
        reps = rounds = 1;

      return run {name, elements, reps, rounds, 0, 0.0, 1e30};
    }

    // Finish the current round, if any, and start the next one. Return false
    // once all the rounds are done.
    //
    inline bool
    run_round (run& r) noexcept
    {
      double t (now ());

      if (r.round_index != 0)
      {
        double d (t - r.round_start);

        if (d < r.best)
          r.best = d;
      }

      if (r.round_index == r.rounds)
        return false;

      ++r.round_index;
      r.round_start = now ();
      return true;
    }

    inline double
    run_ns_per_element (const run& r) noexcept
    {
      return r.best / r.reps / static_cast<double> (r.elements) * 1e9;
    }

    // Report the time per element and, if the clock rate is known, the
    // cycles per element, followed by the time per call.
    //
    inline void
    run_report (const run& r, double rate = 0.0) noexcept
    {
      double ns (run_ns_per_element (r));

      std::printf ("  %-34s %8llu  %8.3f ns/elem",
                   r.name,
                   static_cast<unsigned long long> (r.elements),
                   ns);

      if (rate != 0.0)
        std::printf ("  %7.1f cycles/elem", ns * 1e-9 * rate);

      std::printf ("  %9.1f us/call\n", r.best / r.reps * 1e6);
    }

    inline void
    heading (const char* what, double rate = 0.0) noexcept
    {
      std::printf ("\n%s", what);

      if (rate != 0.0)
        std::printf (" (core at %.2f GHz)", rate * 1e-9);

      std::printf ("\n");
    }
  }
}
