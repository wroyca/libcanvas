#pragma once

#include <cstdint>

#include <libcanvas/frame.hxx>
#include <libcanvas/layout.hxx>

namespace canvas
{
  namespace benchmarks
  {
    // Scenes.
    //
    // A measurement is only worth as much as the frame it runs on. These build
    // the three arrangements that a real interface produces, at whatever size
    // the caller asks for, so that a kernel meets the mixture of size kinds,
    // nesting depths, and clipped fractions it will meet in use.
    //
    // Each one fills the frame and leaves it complete, ready for layout.
    //

    // A scrolling grid of cards.
    //
    // The shape of a typical dashboard. Cards are floating at absolute
    // positions inside one clipped container, which is what lets a card cross
    // a row without changing parent. Most of them are outside the viewport at
    // any moment, so this is also the scene that says what culling is worth.
    //
    void
    scene_cards (canvas::frame*, std::uint32_t cards);

    // A long list of rows, each holding an icon and two labels.
    //
    // The most common arrangement in an interface, and the one that puts the
    // most text through layout. Rows flow vertically and their contents flow
    // horizontally, so both axes meet a mixture.
    //
    void
    scene_list (canvas::frame*, std::uint32_t rows);

    // Panels within panels, with sizes drawn from every kind.
    //
    // Deep, not wide: a pass that walks an ancestor chain or recurses would
    // show its cost on a tree like this.
    //
    void
    scene_nested (canvas::frame*, std::uint32_t elements);

    // How much of the frame survived clipping, as a fraction.
    //
    double
    visible_fraction (const canvas::frame*);
  }
}
