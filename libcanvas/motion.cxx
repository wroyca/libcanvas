#include <libcanvas/motion.hxx>

#include <cmath>

#include <cstring>

using namespace std;

namespace canvas
{
  void
  integrate_euler (float* LIBCANVAS_RESTRICT p,
                   float* LIBCANVAS_RESTRICT v,
                   const float* LIBCANVAS_RESTRICT a,
                   uint32_t n,
                   float dt) noexcept
  {
    // Use semi-implicit Euler here. First advance the velocity and then use
    // that new velocity to advance the position:
    //
    //   v[n+1] = v[n] + a[n] dt
    //   p[n+1] = p[n] + v[n+1] dt.
    //
    // This ordering is the semi-implicit, or symplectic, Euler method. It is
    // particularly useful for the mechanical systems we have here since its
    // long-term energy behavior is much better suited to oscillation than
    // the explicit Euler update.
    //
    // For the method and its behavior on mechanical systems see:
    //
    //   E. Hairer, C. Lubich, G. Wanner,
    //   Geometric Numerical Integration: Structure-Preserving Algorithms for
    //   Ordinary Differential Equations, 2nd ed., Springer, 2006.
    //
    //   DOI 10.1007/3-540-30666-8.
    //
    for (uint32_t i (0); i != n; ++i)
    {
      v[i] += a[i] * dt;
      p[i] += v[i] * dt;
    }
  }

  void
  integrate_euler_damped (float* LIBCANVAS_RESTRICT p,
                          float* LIBCANVAS_RESTRICT v,
                          const float* LIBCANVAS_RESTRICT a,
                          uint32_t n,
                          float damping,
                          float dt) noexcept
  {
    // Treat damping as exponential decay in continuous time. If velocity
    // satisfies
    //
    //   v' = -lambda v,
    //
    // then the homogeneous solution over an interval dt is
    //
    //   v(t + dt) = v(t) exp (-lambda dt).
    //
    // The damping value used by this interface is the fraction left after one
    // second. Thus
    //
    //   damping = exp (-lambda)
    //
    // and consequently
    //
    //   exp (-lambda dt) = damping^dt.
    //
    // This also gives us the composition property
    //
    //   damping^a damping^b = damping^(a+b).
    //
    // So two half-second intervals apply the same total damping as one
    // one-second interval. The resulting motion therefore depends on elapsed
    // time instead of how many integration calls happened to cover it.
    //
    // For the exponential solution of linear ordinary differential equations
    // and the numerical treatment of such equations see:
    //
    //   E. Hairer, S.P. Norsett, G. Wanner,
    //   Solving Ordinary Differential Equations I: Nonstiff Problems,
    //   2nd ed., Springer, 1993.
    //
    //   DOI 10.1007/978-3-540-78862-1.
    //
    float k (powf (damping, dt));

    // Use the same semi-implicit Euler ordering as integrate_euler(). The
    // acceleration changes the velocity for this interval. Apply the exact
    // exponential decay factor to that velocity and then advance the position
    // with the value that leaves the interval:
    //
    //   v[n+1] = (v[n] + a[n] dt) damping^dt
    //   p[n+1] = p[n] + v[n+1] dt.
    //
    // Note that the damping factor itself is the exact solution of the
    // homogeneous decay equation above. The approximation here comes from the
    // Euler treatment of the remaining dynamics.
    //
    // For semi-implicit Euler see also:
    //
    //   E. Hairer, C. Lubich, G. Wanner,
    //   Geometric Numerical Integration, 2nd ed., Springer, 2006.
    //
    for (uint32_t i (0); i != n; ++i)
    {
      v[i] = (v[i] + a[i] * dt) * k;
      p[i] += v[i] * dt;
    }
  }

  second_order_coefficients
  second_order_prepare (const second_order& s) noexcept
  {
    // This implementation follows the second-order dynamics parameterization
    // described by t3ssel8r. The useful parts for this code start with the
    // second-order system at 1:43, its implementation at 7:03, and the
    // stability treatment at 9:50:
    //
    //   t3ssel8r,
    //   Giving Personality to Procedural Animations using Math, 2022.
    //
    //   https://www.youtube.com/watch?v=KPoeNZZ6H4s
    //
    // The same mathematics is the standard second-order system from control
    // theory. For a treatment in that setting see:
    //
    //   K.J. Astrom, R.M. Murray,
    //   Feedback Systems: An Introduction for Scientists and Engineers,
    //   2nd ed., Princeton University Press.
    //
    // We write the system as
    //
    //   x + k1 x' + k2 x'' = target + k3 target'
    //
    // which gives the acceleration used by step_one():
    //
    //   x'' = (target + k3 target' - x - k1 x') / k2.
    //
    // The caller describes the time scale with frequency. The damping ratio
    // determines how the homogeneous response decays. The response parameter
    // determines how strongly motion of the target is fed forward. Convert
    // this description once since the resulting coefficients normally survive
    // for many calls to second_order_step().
    //
    const float pi (3.14159265358979323846f);

    // Frequency is supplied in cycles per second. The differential equation
    // is most conveniently written in angular frequency, so
    //
    //   w = 2 pi f.
    //
    float w (2.0f * pi * s.frequency);
    float z (s.damping);

    // With
    //
    //   k1 = 2 z / w
    //   k2 = 1 / w^2
    //
    // the homogeneous part becomes
    //
    //   x'' + 2 z w x' + w^2 x = 0.
    //
    // Looking for a solution of the form
    //
    //   x(t) = exp (q t)
    //
    // gives the characteristic equation
    //
    //   q^2 + 2 z w q + w^2 = 0
    //
    // and therefore the two continuous poles
    //
    //   q1,2 = -z w +/- w sqrt (z^2 - 1).
    //
    // Below critical damping the square-root term is imaginary. Its magnitude
    //
    //   w sqrt (1 - z^2)
    //
    // is the damped angular frequency. Above critical damping the same
    // magnitude gives the separation of the two real decay rates. Keep that
    // magnitude here and let stable_for() select the appropriate solution
    // once it knows which side of critical damping we are on.
    //
    // For characteristic roots and the usual second-order system
    // parameterization see the Astrom/Murray reference above.
    //
    float d (w * sqrtf (fabsf (z * z - 1.0f)));

    // The parameterization used by t3ssel8r gives
    //
    //   k1 = 2 z / w
    //      = z / (pi f)
    //
    //   k2 = 1 / w^2
    //
    //   k3 = response z / w.
    //
    // Keep w and z with these coefficients. We also keep d since stable_for()
    // needs the continuous poles when a frame is long enough that we switch
    // to pole matching for that interval.
    //
    return second_order_coefficients {z / (pi * s.frequency),
                                      1.0f / (w * w),
                                      s.response * z / w,
                                      w,
                                      z,
                                      d};
  }

  namespace
  {
    // Coefficients for one particular integration interval.
    //
    // Most intervals use the coefficients prepared above after applying the
    // discrete stability bound. A sufficiently long interval uses
    // coefficients obtained by matching the continuous poles over dt. Keeping
    // the result in this small structure makes it clear that these values
    // belong to one step and do not change the prepared system.
    //
    struct stepping
    {
      float k1;
      float k2;
    };

    inline stepping
    stable_for (const second_order_coefficients& c, float dt) noexcept
    {
      // The stability treatment here follows the second-order dynamics
      // implementation described by t3ssel8r:
      //
      //   t3ssel8r,
      //   Giving Personality to Procedural Animations using Math, 2022,
      //   implementation at 7:03 and stability discussion at 9:50.
      //
      // The video also points to semi-implicit Euler and pole-zero matching
      // as the numerical tools behind the implementation.
      //
      // There are two useful regimes. A normal frame interval can keep the
      // prepared coefficients once k2 satisfies the stability bounds of the
      // discrete recurrence. This path is also cheap, and it is where we
      // expect ordinary animation frames to land.
      //
      if (c.w * dt < c.z)
      {
        float k2 (c.k2);

        // step_one() advances the homogeneous part as
        //
        //   x1 = x0 + v0 dt
        //
        //   v1 = v0 + dt (-x1 - k1 v0) / k2.
        //
        // The stable-coefficient construction gives the lower bounds
        //
        //   k2 >= dt^2 / 2 + dt k1 / 2
        //
        //   k2 >= dt k1.
        //
        // Raise k2 to the largest value required by these bounds. Note that
        // both contain dt, so this adjustment belongs to the individual step
        // and cannot be folded into second_order_prepare().
        //
        float a (dt * dt * 0.5f + dt * c.k1 * 0.5f);
        float b (dt * c.k1);

        if (k2 < a)
          k2 = a;

        if (k2 < b)
          k2 = b;

        return stepping {c.k1, k2};
      }

      // A long interval is handled by matching the poles of the discrete
      // recurrence to the continuous system over dt. This is the usual
      // pole-zero matching, also called the matched Z-transform construction.
      //
      // If q is a pole of a continuous system, sampling its exponential mode
      // every dt seconds maps it to
      //
      //   lambda = exp (q dt).
      //
      // For the continuous/discrete relation and sampled systems see:
      //
      //   K.J. Astrom, B. Wittenmark,
      //   Computer-Controlled Systems: Theory and Design,
      //   3rd ed., Prentice Hall, 1997.
      //
      // t3ssel8r also gives pole-zero matching as the reference for this part
      // of the implementation.
      //
      // The continuous poles derived in second_order_prepare() share the real
      // part -z w. Their common decay over this interval is therefore
      //
      //   e = exp (-z w dt).
      //
      float t1 (expf (-c.z * c.w * dt));

      // Consider the underdamped case first. The poles are
      //
      //   q1,2 = -z w +/- i d
      //
      // and the sampled poles are
      //
      //   lambda1,2 = e exp (+/- i d dt).
      //
      // Their sum follows directly from Euler's formula:
      //
      //   exp (i a) + exp (-i a) = 2 cos (a),
      //
      // giving
      //
      //   lambda1 + lambda2 = 2 e cos (d dt).
      //
      // Above critical damping the continuous poles are real:
      //
      //   q1,2 = -z w +/- d.
      //
      // Their sampled sum uses
      //
      //   exp (a) + exp (-a) = 2 cosh (a),
      //
      // giving
      //
      //   lambda1 + lambda2 = 2 e cosh (d dt).
      //
      // t2 is therefore the sum of the desired discrete poles in either case.
      // For a two-state transition matrix that sum is its trace.
      //
      float t2 (
        2.0f * t1 *
        (c.z <= 1.0f ? cosf (dt * c.d) : coshf (dt * c.d)));

      // The product is simpler. The opposite d terms cancel in either damping
      // regime:
      //
      //   lambda1 lambda2
      //     = exp ((q1 + q2) dt)
      //     = exp (-2 z w dt)
      //     = e^2.
      //
      // t3 is thus the product of the desired poles. For the transition
      // matrix this is its determinant.
      //
      float t3 (t1 * t1);

      // Now match that trace and determinant to the recurrence actually used
      // by step_one().
      //
      // Its homogeneous update is
      //
      //   x1 = x0 + dt v0
      //
      //   v1 = v0 + dt (-x1 - k1 v0) / k2.
      //
      // Substituting x1 into the second equation gives
      //
      //   v1 = -dt/k2 x0
      //        + (1 - dt k1/k2 - dt^2/k2) v0.
      //
      // The state transition matrix is therefore
      //
      //          [ 1        dt                         ]
      //   A =    [                                      ].
      //          [ -dt/k2   1-dt*k1/k2-dt^2/k2       ]
      //
      // Its trace is
      //
      //   tr(A) = 2 - dt k1/k2 - dt^2/k2
      //
      // and its determinant is
      //
      //   det(A) = 1 - dt k1/k2.
      //
      // Set
      //
      //   tr(A)  = t2
      //   det(A) = t3
      //
      // and solve the two equations. From the determinant,
      //
      //   dt k1/k2 = 1 - t3.
      //
      // Substitute this in the trace:
      //
      //   t2 = 1 + t3 - dt^2/k2,
      //
      // hence
      //
      //   k2 = dt^2 / (1 + t3 - t2).
      //
      // Then
      //
      //   k1 = (1 - t3) k2 / dt.
      //
      // Both contain the term
      //
      //   q = dt / (1 + t3 - t2),
      //
      // so keep it in t4 and form
      //
      //   k1 = (1 - t3) q
      //   k2 = dt q.
      //
      // This derivation is worth keeping beside the code since these few
      // expressions otherwise look arbitrary, and any change to the
      // recurrence in step_one() changes this matrix as well.
      //
      float t4 (dt / (1.0f + t3 - t2));

      return stepping {(1.0f - t3) * t4, dt * t4};
    }

    inline void
    step_one (float k1,
              float k2,
              float k3,
              float* x,
              float* v,
              float target,
              float target_velocity,
              float dt) noexcept
    {
      // Start with the continuous second-order equation prepared above:
      //
      //   x + k1 x' + k2 x'' = target + k3 target'.
      //
      // Solving for acceleration gives
      //
      //   x'' = (target + k3 target' - x - k1 x') / k2.
      //
      // Introduce
      //
      //   v = x'
      //
      // and we have the first-order system
      //
      //   x' = v
      //
      //   v' = (target + k3 target' - x - k1 v) / k2.
      //
      // The implementation uses the semi-implicit Euler recurrence described
      // by t3ssel8r and by the geometric-integration literature:
      //
      //   x[n+1] = x[n] + dt v[n]
      //
      //   v[n+1] =
      //     v[n] +
      //     dt (target + k3 target'
      //         - x[n+1] - k1 v[n]) / k2.
      //
      // See:
      //
      //   t3ssel8r,
      //   Giving Personality to Procedural Animations using Math, 2022.
      //
      //   E. Hairer, C. Lubich, G. Wanner,
      //   Geometric Numerical Integration, 2nd ed., Springer, 2006.
      //
      // Note that stable_for() is derived from this exact recurrence. Its
      // short-step bounds apply to this update, and its pole-matching branch
      // uses the trace and determinant of the corresponding transition
      // matrix. Keep the update ordering here in sync with that derivation.
      //
      *x += *v * dt;

      // A zero target velocity is the stationary-target case of the same
      // equation. This lets both public forms use the same k3 response term
      // and the same numerical update.
      //
      *v += dt *
            (target + k3 * target_velocity - *x - k1 * *v) /
            k2;
    }
  }

  void
  second_order_step (const second_order_coefficients& c,
                     float* LIBCANVAS_RESTRICT x,
                     float* LIBCANVAS_RESTRICT v,
                     const float* LIBCANVAS_RESTRICT target,
                     const float* LIBCANVAS_RESTRICT target_velocity,
                     uint32_t n,
                     float dt) noexcept
  {
    // Bail out if time has not advanced. Apart from there being no state
    // transition to perform, stable_for() assumes a positive interval in its
    // discrete-system calculations.
    //
    if (dt <= 0.0f)
      return;

    // The same second-order system is being stepped over the same dt for
    // every element in this batch, so work out the interval-specific
    // coefficients once. Note that stable_for() may have to evaluate an
    // exponential and a trigonometric function when the interval reaches the
    // pole-matching path.
    //
    // For the system parameterization and the stability construction see the
    // t3ssel8r reference in second_order_prepare() and stable_for() above.
    //
    stepping s (stable_for (c, dt));

    // Keep the optional target-velocity decision outside the loop. When no
    // velocity is supplied the target is stationary for this step, which is
    // represented by target' = 0 in the same differential equation.
    //
    if (target_velocity != nullptr)
    {
      for (uint32_t i (0); i != n; ++i)
        step_one (s.k1,
                  s.k2,
                  c.k3,
                  x + i,
                  v + i,
                  target[i],
                  target_velocity[i],
                  dt);
    }
    else
    {
      for (uint32_t i (0); i != n; ++i)
        step_one (s.k1,
                  s.k2,
                  c.k3,
                  x + i,
                  v + i,
                  target[i],
                  0.0f,
                  dt);
    }
  }

  void
  second_order_step (const second_order_coefficients& c,
                     float* x,
                     float* v,
                     float target,
                     float dt) noexcept
  {
    // This is the scalar form of second_order_step() above. Keep it on the
    // same stable_for()/step_one() path so the prepared coefficients mean the
    // same in both interfaces.
    //
    // The target is stationary in this form, so target' is zero in the
    // second-order equation described in second_order_prepare().
    //
    if (dt <= 0.0f)
      return;

    stepping s (stable_for (c, dt));

    step_one (s.k1, s.k2, c.k3, x, v, target, 0.0f, dt);
  }

  void
  integrate_rk4_spring (float* LIBCANVAS_RESTRICT x,
                        float* LIBCANVAS_RESTRICT v,
                        const float* LIBCANVAS_RESTRICT target,
                        uint32_t n,
                        float stiffness,
                        float damping,
                        float dt) noexcept
  {
    // Bail out if there is no interval to integrate.
    //
    if (dt <= 0.0f)
      return;

    // Use the classical four-stage, fourth-order Runge-Kutta method (RK4).
    // A standard treatment of Runge-Kutta methods is:
    //
    //   E. Hairer, S.P. Norsett, G. Wanner,
    //   Solving Ordinary Differential Equations I: Nonstiff Problems,
    //   2nd ed., Springer, 1993.
    //
    //   DOI 10.1007/978-3-540-78862-1.
    //
    // The spring is the damped harmonic oscillator
    //
    //   x'' = -stiffness (x - target) - damping x'.
    //
    // Introduce
    //
    //   v = x'
    //
    // to obtain the first-order system required by the Runge-Kutta method:
    //
    //   x' = v
    //
    //   v' = -stiffness (x - target) - damping v.
    //
    // For the underlying damped oscillator as a mechanical system see:
    //
    //   J.R. Taylor,
    //   Classical Mechanics, University Science Books, 2005.
    //
    // Classical RK4 samples the derivative at the beginning of the interval.
    // It then makes two midpoint estimates and one end-point estimate. The
    // middle stages therefore use dt/2, and the final weighted sum uses dt/6.
    //
    float h (dt * 0.5f);
    float s (dt * (1.0f / 6.0f));

    for (uint32_t i (0); i != n; ++i)
    {
      // Keep the state at the beginning of the interval in locals. Every
      // stage is an estimate constructed from this same initial state. Commit
      // the result only after all four derivatives are available.
      //
      float p (x[i]);
      float u (v[i]);
      float g (target[i]);

      // The first RK stage samples the derivative at t:
      //
      //   k1_x = u
      //
      //   k1_v = -stiffness (p - g) - damping u.
      //
      // We call these p1 and a1 below since they are respectively the
      // derivative of position and the acceleration.
      //
      float a1 (-stiffness * (p - g) - damping * u);
      float p1 (u);

      // Estimate the state at t + dt/2 using the first stage:
      //
      //   x ~= p + p1 dt/2
      //   v ~= u + a1 dt/2,
      //
      // and evaluate the derivative there. This is the second RK stage.
      //
      float a2 (
        -stiffness * (p + p1 * h - g) -
        damping * (u + a1 * h));

      float p2 (u + a1 * h);

      // The third stage is also evaluated at t + dt/2. Use the second
      // derivative to form a new estimate of the state at that same time:
      //
      //   x ~= p + p2 dt/2
      //   v ~= u + a2 dt/2.
      //
      // The two midpoint stages share the same time and use different state
      // estimates. This is the correction that lets RK4 account for how the
      // derivative changes through the interval.
      //
      float a3 (
        -stiffness * (p + p2 * h - g) -
        damping * (u + a2 * h));

      float p3 (u + a2 * h);

      // Use the third stage to estimate the state at t + dt:
      //
      //   x ~= p + p3 dt
      //   v ~= u + a3 dt,
      //
      // then sample the derivative there for the fourth stage.
      //
      float a4 (
        -stiffness * (p + p3 * dt - g) -
        damping * (u + a3 * dt));

      float p4 (u + a3 * dt);

      // Classical RK4 combines its four stages with
      //
      //   y[n+1] =
      //     y[n] + dt/6 (k1 + 2 k2 + 2 k3 + k4).
      //
      // Apply that formula separately to the two components of our state.
      // p1..p4 are the derivatives of position. a1..a4 are the derivatives of
      // velocity.
      //
      // The 1,2,2,1 coefficients below are therefore the classical RK4
      // weights, not spring-specific tuning constants.
      //
      x[i] = p + s * (p1 + 2.0f * p2 + 2.0f * p3 + p4);
      v[i] = u + s * (a1 + 2.0f * a2 + 2.0f * a3 + a4);
    }
  }

  void
  apply_force (const bodies& b, vec3 f) noexcept
  {
    // force[] is the net-force accumulator for the next integration step.
    // Forces acting on the same body add, so applying another force means
    //
    //   F_net <- F_net + F.
    //
    // integrate_bodies() later turns this net force into acceleration with
    // Newton's second law.
    //
    // For Newtonian force accumulation and F=ma see:
    //
    //   J.R. Taylor,
    //   Classical Mechanics, University Science Books, 2005.
    //
    // Keep the accumulation here additive so independent pieces of simulation
    // code can contribute to the same body before integration.
    //
    for (uint32_t i (0); i != b.count; ++i)
      b.force[i] = b.force[i] + f;
  }

  void
  apply_acceleration (const bodies& b, vec3 a) noexcept
  {
    // The body stores a force accumulator while this interface asks to apply
    // an acceleration. Convert the requested acceleration with Newton's
    // second law
    //
    //   F = m a.
    //
    // integrate_bodies() later performs the corresponding operation
    //
    //   a = F / m.
    //
    // For Newton's laws see:
    //
    //   J.R. Taylor,
    //   Classical Mechanics, University Science Books, 2005.
    //
    // For every body with finite mass these two conversions cancel exactly:
    //
    //   (m a) / m = a.
    //
    for (uint32_t i (0); i != b.count; ++i)
    {
      // Bodies store inverse mass because integration needs 1/m on every
      // step. Recover m here with
      //
      //   m = 1 / inverse_mass.
      //
      // An inverse mass of zero is our representation of an immovable body.
      // There is no finite mass to recover in that case. Contributing zero
      // force preserves the invariant that an acceleration applied through
      // this interface cannot move an immovable body.
      //
      float m (
        b.inverse_mass[i] != 0.0f
        ? 1.0f / b.inverse_mass[i]
        : 0.0f);

      b.force[i] = b.force[i] + a * m;
    }
  }

  void
  integrate_bodies (const bodies& b, float damping, float dt) noexcept
  {
    // Bail out before consuming the force accumulator. A zero-time call has
    // no physical interval over which to apply the force, so leave it
    // available for the next actual integration step.
    //
    if (dt <= 0.0f)
      return;

    // Use the same continuous exponential damping convention as
    // integrate_euler_damped():
    //
    //   k = damping^dt.
    //
    // See that function above for the derivation from
    //
    //   v' = -lambda v
    //
    // and:
    //
    //   E. Hairer, S.P. Norsett, G. Wanner,
    //   Solving Ordinary Differential Equations I, Springer, 1993.
    //
    float k (powf (damping, dt));

    for (uint32_t i (0); i != b.count; ++i)
    {
      // Newton's second law gives
      //
      //   F = m a
      //
      // and hence
      //
      //   a = F / m.
      //
      // Since bodies store
      //
      //   inverse_mass = 1 / m,
      //
      // the operation needed by the integrator becomes
      //
      //   a = F inverse_mass.
      //
      // Note that inverse_mass == 0 naturally gives zero acceleration for an
      // immovable body.
      //
      // For the mechanics see:
      //
      //   J.R. Taylor,
      //   Classical Mechanics, University Science Books, 2005.
      //
      vec3 a (b.force[i] * b.inverse_mass[i]);

      // Advance the body with the damped semi-implicit Euler step:
      //
      //   v[n+1] = (v[n] + a[n] dt) damping^dt
      //
      //   p[n+1] = p[n] + v[n+1] dt.
      //
      // The numerical method is the same one described in integrate_euler()
      // and integrate_euler_damped() above. For its geometric properties see:
      //
      //   E. Hairer, C. Lubich, G. Wanner,
      //   Geometric Numerical Integration, 2nd ed., Springer, 2006.
      //
      b.velocity[i] = (b.velocity[i] + a * dt) * k;
      b.position[i] = b.position[i] + b.velocity[i] * dt;

      // The accumulated net force has now contributed to this interval
      // through F=ma. Clear it before another frame starts accumulating
      // forces. A continuous force is applied again before the next
      // integration step.
      //
      b.force[i] = vec3 {0.0f, 0.0f, 0.0f};
    }
  }

  float
  kinetic_energy (const bodies& b) noexcept
  {
    // Sum the translational kinetic energy of the movable bodies. In
    // classical mechanics the kinetic energy of a particle is
    //
    //   E_k = 1/2 m |v|^2.
    //
    // See:
    //
    //   J.R. Taylor,
    //   Classical Mechanics, University Science Books, 2005.
    //
    float e (0.0f);

    for (uint32_t i (0); i != b.count; ++i)
    {
      // inverse_mass == 0 is the representation used for an immovable body.
      // There is no finite mass
      //
      //   m = 1 / inverse_mass
      //
      // to recover in that case, so it is outside this finite kinetic-energy
      // sum.
      //
      if (b.inverse_mass[i] == 0.0f)
        continue;

      float m (1.0f / b.inverse_mass[i]);

      // The Euclidean norm satisfies
      //
      //   |v|^2 = v . v.
      //
      // So the kinetic-energy formula can be evaluated directly as
      //
      //   E_k = 1/2 m (v . v).
      //
      // This is also the natural computational form since no square root is
      // needed.
      //
      e += 0.5f * m * dot (b.velocity[i], b.velocity[i]);
    }

    return e;
  }
}
