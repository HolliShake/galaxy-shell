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
    /* slight overshoot (~10%) past 1.0 and back: the "pop" feel. */
    t = anim_clamp01(t);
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
 * anim_exp_approach() — frame-rate-independent exponential glide of
 * <value> toward <target>, covering ~63% of the remaining distance per
 * <tau_ms>.  This is what the dock slide and hover magnification use:
 * multiply the remaining delta by this factor each tick.  <elapsed_ms>
 * is clamped to 200 ms so a stalled loop cannot teleport anything.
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
