/*
 * anim.c — shared easing curves (Common/).
 *
 * One small library of interpolation helpers so every animated part
 * of the shell (genie warp, fades, dock slide, hover magnification)
 * uses the same, documented curves instead of hand-rolled math.  All
 * functions clamp <t> into [0,1] and return the eased position, so
 * callers never need to pre-clamp.
 */
#include "galaxy/galaxy.h"

double anim_clamp01(double t)
{
    if (t < 0.0) return 0.0;
    if (t > 1.0) return 1.0;
    return t;
}

double anim_linear(double t)
{
    return anim_clamp01(t);
}

double anim_smoothstep(double t)
{
    t = anim_clamp01(t);
    return t * t * (3.0 - 2.0 * t);            /* C1 continuous at both ends */
}

double anim_out_cubic(double t)
{
    t = anim_clamp01(t);
    double u = 1.0 - t;
    return 1.0 - u * u * u;                   /* fast start, soft landing */
}

double anim_in_cubic(double t)
{
    t = anim_clamp01(t);
    return t * t * t;                         /* slow start, hard landing */
}

double anim_in_out_cubic(double t)
{
    t = anim_clamp01(t);
    if (t < 0.5)
        return 4.0 * t * t * t;
    double u = 2.0 * t - 2.0;                 /* mirror of the first half */
    return 1.0 + u * u * u * 0.5;
}

double anim_out_back(double t)
{
    /* slight overshoot (~10%) past 1.0 and back: the "pop" feel */
    t = anim_clamp01(t);
    if (t == 0.0 || t == 1.0)
        return t;                     /* the ends are exact, not 1e-16 off */
    const double c1 = 1.70158, c3 = c1 + 1.0;
    double u = t - 1.0;
    return 1.0 + c3 * u * u * u + c1 * u * u;
}

double anim_out_elastic(double t)
{
    t = anim_clamp01(t);
    if (t == 0.0 || t == 1.0)
        return t;
    const double c4 = (2.0 * M_PI) / 3.0;
    return pow(2.0, -10.0 * t) * sin(-(c4 * t) - M_PI_2) + 1.0;
}

/*
 * anim_spring() — advance a damped spring one frame toward <target>.
 *
 * anim_exp_approach() moves a value by a fixed fraction of the remaining
 * distance per frame: fast, but its speed is tied to that distance, so a
 * target that jumps (the pointer crossing dock icons, a bubble whose
 * neighbour closes) makes the value lurch.  A spring carries a velocity,
 * and the velocity changes continuously, so the motion starts softly and
 * keeps its momentum when the target moves.
 *
 * <value> and <velocity> hold the spring's state and are updated in
 * place.  <response_s> is roughly the time a critically damped spring
 * needs to settle; <damping> is the damping ratio — 1.0 settles without
 * overshoot, smaller values wobble past the target (0.7..0.9 look
 * lively), larger ones are sluggish and never overshoot.  The step is
 * the exact solution of the damped oscillator for the frame time <dt_s>,
 * so the path is the same at any frame rate; a stalled loop (dt clamped
 * to one second) cannot make it explode.  Returns false once the spring
 * is within <settle> of the target and too slow to leave it again; it
 * then snaps onto the target with no velocity left.
 */
bool anim_spring(double *value, double *velocity, double target,
                 double response_s, double damping, double dt_s,
                 double settle)
{
    if (response_s < 0.01)
        response_s = 0.01;
    if (dt_s < 0.0)
        dt_s = 0.0;
    if (dt_s > 1.0)
        dt_s = 1.0;
    if (damping < 0.0)
        damping = 0.0;
    if (settle < 1e-6)
        settle = 1e-6;
    double omega = 2.0 * M_PI / response_s;
    double x = *value - target, v = *velocity;
    double next_x, next_v;
    if (damping < 0.999) {                 /* under-damped: a damped sine */
        double wd = omega * sqrt(1.0 - damping * damping);
        double e = exp(-damping * omega * dt_s);
        double a = x;
        double b = (v + damping * omega * x) / wd;
        double c = cos(wd * dt_s), s = sin(wd * dt_s);
        next_x = e * (a * c + b * s);
        next_v = e * ((b * wd - a * damping * omega) * c -
                      (a * wd + b * damping * omega) * s);
    } else if (damping <= 1.001) {        /* critically damped */
        double e = exp(-omega * dt_s);
        double b = v + omega * x;
        next_x = e * (x + b * dt_s);
        next_v = e * (v - omega * b * dt_s);
    } else {                              /* over-damped: two real roots */
        double q = omega * sqrt(damping * damping - 1.0);
        double r1 = -damping * omega + q, r2 = -damping * omega - q;
        double e1 = exp(r1 * dt_s), e2 = exp(r2 * dt_s);
        double a = (v - r2 * x) / (r1 - r2);
        double b = x - a;
        next_x = a * e1 + b * e2;
        next_v = a * r1 * e1 + b * r2 * e2;
    }
    if (fabs(next_x) <= settle && fabs(next_v) <= settle / response_s) {
        *value = target;
        *velocity = 0.0;
        return false;
    }
    *value = target + next_x;
    *velocity = next_v;
    return true;
}

/*
 * anim_exp_approach() — frame-rate-independent exponential glide of
 * <value> toward <target>, covering ~63% of the remaining distance per
 * <tau_ms>.  This is what the panel hover glow and the popover slide use:
 * multiply the remaining delta by this factor each tick.  <elapsed_ms>
 * is clamped to 200 ms so a stalled loop cannot teleport anything.  Where
 * the target moves while the value is under way, anim_spring() is the
 * smoother choice.
 */
double anim_exp_approach(double value, double target, double tau_ms,
                         double elapsed_ms)
{
    if (elapsed_ms < 0.0)
        elapsed_ms = 0.0;
    if (elapsed_ms > 200.0)
        elapsed_ms = 200.0;
    if (tau_ms < 1.0)
        tau_ms = 1.0;
    double step = 1.0 - exp(-elapsed_ms / tau_ms);
    return value + (target - value) * step;
}
