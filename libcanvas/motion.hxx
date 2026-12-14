#pragma once

#include <libcanvas/types.hxx>

#include <libcanvas/algebra.hxx>

#include <libcanvas/export.hxx>

namespace canvas
{
  // Motion.
  //
  // Motion here is nothing but state and a step over that state. There is no
  // object representing an animation and nothing is registered with a
  // scheduler. The caller owns the values that persist from one frame to the
  // next and passes them back when it is time to advance them.
  //
  // This also means that moving many things is still one operation over
  // arrays of values rather than many little objects being called
  // independently. The functions below are consequently specific. We know the
  // handful of systems we need, so there is little value in hiding their
  // loops behind a general integrator and a function pointer.
  //

  // Convert the frame interval to seconds.
  //
  // The frame clock uses nanoseconds while the motion interfaces below use
  // seconds. delta_ns is expected to have been bounded by the caller already;
  // feeding a several-second debugger stop into one motion step is generally
  // not useful.
  //
  inline float
  seconds (uint64_t delta_ns) noexcept
  {
    return static_cast<float> (delta_ns) * 1e-9f;
  }

  // Advance position and velocity with semi-implicit Euler.
  //
  // position, velocity, and acceleration contain count scalar values. The
  // arrays are kept separate because this function is normally used as a pass
  // over a larger collection of moving values.
  //
  // dt is in seconds and is expected to be a bounded frame interval.
  //
  LIBCANVAS_SYMEXPORT void
  integrate_euler (float* LIBCANVAS_RESTRICT position,
                   float* LIBCANVAS_RESTRICT velocity,
                   const float* LIBCANVAS_RESTRICT acceleration,
                   uint32_t count,
                   float dt) noexcept;

  // Same as integrate_euler() with velocity damping.
  //
  // damping is the fraction of velocity that remains after one second. So one
  // leaves the velocity alone while a value below one gradually removes it.
  // Stated per second, damping means the same independent of how many frames
  // happen to make up that second.
  //
  LIBCANVAS_SYMEXPORT void
  integrate_euler_damped (float* LIBCANVAS_RESTRICT position,
                          float* LIBCANVAS_RESTRICT velocity,
                          const float* LIBCANVAS_RESTRICT acceleration,
                          uint32_t count,
                          float damping,
                          float dt) noexcept;

  // Description of a second order response.
  //
  // These are the values we normally want to choose when deciding how motion
  // should behave. The coefficients used by the actual step are prepared from
  // them once with second_order_prepare().
  //
  // frequency controls how quickly the value responds.
  //
  // damping controls how much the response oscillates. Zero keeps
  // oscillating, one settles without overshooting, and values in between
  // overshoot and then settle.
  //
  // response controls how strongly motion of the target itself affects the
  // response. Zero starts gently, one reacts immediately, values above one
  // can pull ahead, and negative values initially wind up in the other
  // direction.
  //
  struct second_order
  {
    float frequency;
    float damping;
    float response;
  };

  constexpr second_order motion_snappy {4.0f, 0.7f, 1.0f};
  constexpr second_order motion_smooth {2.0f, 1.0f, 0.0f};
  constexpr second_order motion_springy {3.0f, 0.35f, 1.2f};

  // Prepared form of a second order response.
  //
  // This contains everything second_order_step() needs that depends only on
  // the response itself. Prepare it once and share it between all values that
  // use the same motion parameters.
  //
  // w, z, and d are retained because the step also needs them when adapting
  // the response to the supplied interval. The details belong with the
  // stepping code in motion.cxx.
  //
  struct second_order_coefficients
  {
    float k1;
    float k2;
    float k3;
    float w;      // Angular frequency.
    float z;      // Damping.
    float d;      // Pole separation rate.
  };

  // Prepare a second order response for stepping.
  //
  // Normally this is done when the motion parameters are chosen or changed.
  // The result contains no per-value state and can therefore be reused for
  // any number of values.
  //
  LIBCANVAS_SYMEXPORT second_order_coefficients
  second_order_prepare (const second_order&) noexcept;

  // Advance a collection of second order systems toward their targets.
  //
  // value and velocity are the state that persists between calls. target is
  // the desired value for this step. All count entries use the same prepared
  // response.
  //
  // target_velocity may be null. Supply it when the target's velocity is
  // already known. Otherwise the step derives what it needs from the target
  // movement it observes between calls.
  //
  // Note that the caller must preserve value and velocity between frames. The
  // coefficient object contains no animation state.
  //
  LIBCANVAS_SYMEXPORT void
  second_order_step (const second_order_coefficients&,
                     float* LIBCANVAS_RESTRICT value,
                     float* LIBCANVAS_RESTRICT velocity,
                     const float* LIBCANVAS_RESTRICT target,
                     const float* LIBCANVAS_RESTRICT target_velocity,
                     uint32_t count,
                     float dt) noexcept;

  // Same second order step for one scalar value.
  //
  // This is the common small case where manufacturing one-element arrays
  // would only obscure the call. value and velocity have the same
  // persistent-state meaning as in the array form.
  //
  LIBCANVAS_SYMEXPORT void
  second_order_step (const second_order_coefficients&,
                     float* value,
                     float* velocity,
                     float target,
                     float dt) noexcept;

  // Advance damped springs with classical fourth-order Runge-Kutta.
  //
  // This interface takes stiffness and damping directly because it is
  // intended for places where the spring itself is being specified
  // explicitly. Use the second_order interface when the desired response is
  // being chosen in terms of how it should feel.
  //
  // value and velocity are persistent state, while target contains the
  // desired value for each of the count entries.
  //
  LIBCANVAS_SYMEXPORT void
  integrate_rk4_spring (float* LIBCANVAS_RESTRICT value,
                        float* LIBCANVAS_RESTRICT velocity,
                        const float* LIBCANVAS_RESTRICT target,
                        uint32_t count,
                        float stiffness,
                        float damping,
                        float dt) noexcept;

  // Kinetic bodies.
  //
  // This is the corresponding state for motion driven by forces. The caller
  // owns the arrays and keeps them alive between steps. Keeping each quantity
  // in its own array lets the stepping code walk the state directly.
  //
  struct bodies
  {
    vec3* position;
    vec3* velocity;

    // Force accumulated for the next step.
    //
    // Several parts of the application may contribute to the same body. The
    // values therefore accumulate until integrate_bodies() consumes and
    // clears them.
    //
    vec3* force;

    // Reciprocal mass.
    //
    // Keeping 1/m is convenient for the integration pass and also gives zero
    // a useful meaning: a body with zero inverse mass is fixed and is
    // unaffected by finite forces and impulses.
    //
    float* inverse_mass;

    uint32_t count;
  };

  // Apply the same force to every body.
  //
  // The force is added to whatever has already been accumulated for the next
  // step.
  //
  LIBCANVAS_SYMEXPORT void
  apply_force (const bodies&, vec3) noexcept;

  // Apply the same acceleration to every movable body.
  //
  // This is normally what we want for something like gravity where bodies of
  // different mass should change velocity at the same rate.
  //
  LIBCANVAS_SYMEXPORT void
  apply_acceleration (const bodies&, vec3) noexcept;

  // Apply a force to one body.
  //
  inline void
  apply_force (const bodies& b, uint32_t i, vec3 f) noexcept
  {
    LIBCANVAS_PRE (i < b.count);

    // Force is accumulated until the body step, so preserve anything that was
    // already applied to this body during the current interval.
    //
    b.force[i] = b.force[i] + f;
  }

  // Apply an instantaneous impulse to one body.
  //
  // Unlike force, an impulse changes velocity immediately and therefore does
  // not wait in the force accumulator for integrate_bodies().
  //
  inline void
  apply_impulse (const bodies& b, uint32_t i, vec3 j) noexcept
  {
    LIBCANVAS_PRE (i < b.count);

    // Note that the fixed-body case falls out naturally from inverse_mass
    // being zero, so there is no separate branch for it here.
    //
    b.velocity[i] = b.velocity[i] + j * b.inverse_mass[i];
  }

  // Advance every body and consume the forces accumulated for this step.
  //
  // damping has the same meaning as in integrate_euler_damped(): it is the
  // fraction of velocity retained after one second.
  //
  // Force is transient state. The step clears it after applying it, so a
  // force that should persist must be supplied again before the next call.
  //
  LIBCANVAS_SYMEXPORT void
  integrate_bodies (const bodies&, float damping, float dt) noexcept;

  // Return the momentum of one body.
  //
  // A zero inverse mass is our fixed-body representation and has no finite
  // mass to recover. Treat it as contributing zero here so callers do not
  // acquire an infinity merely by querying a fixed body.
  //
  inline vec3
  momentum (const bodies& b, uint32_t i) noexcept
  {
    LIBCANVAS_PRE (i < b.count);

    float m (b.inverse_mass[i] != 0.0f ? 1.0f / b.inverse_mass[i] : 0.0f);

    return b.velocity[i] * m;
  }

  // Return the total kinetic energy of the movable bodies.
  //
  // Fixed bodies do not contribute since their zero inverse mass does not
  // represent a finite mass that could be used for this quantity.
  //
  LIBCANVAS_SYMEXPORT float
  kinetic_energy (const bodies&) noexcept;
}
