// The generated protocol definitions.
//
// wayland-scanner emits C, and one thing about C++ has to be answered before
// that C means the same thing here.
//
// A const object at namespace scope has internal linkage in C++ and external
// linkage in C. Left alone, every interface description would be defined here
// and invisible everywhere else, which the linker reports as an undefined
// reference from the file that uses them.
//
// The client headers declare each of them extern, and a declaration seen
// first is what gives the definition that follows external linkage. So the
// client headers (protocol.hxx) are included before the definitions, and that
// order is why this file exists.
//

#include <libcanvas/protocol.hxx>

#include <libcanvas/xdg-shell-protocol-code.hxx>
#include <libcanvas/fractional-scale-protocol-code.hxx>
#include <libcanvas/viewporter-protocol-code.hxx>
#include <libcanvas/xdg-activation-protocol-code.hxx>
#include <libcanvas/tablet-protocol-code.hxx>
#include <libcanvas/cursor-shape-protocol-code.hxx>
