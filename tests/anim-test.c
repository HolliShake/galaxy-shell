/*
 * anim-test.c — numerical checks of Common/anim.c (the easing curves
 * and the damped spring).  Needs no display: run it with "make
 * check-anim".  Every check prints the measured value next to the
 * bounds it has to fall into; the exit status is nonzero when one of
 * them fails.  The bounds come from the closed-form solution of the
 * spring (they are printed next to the checks), so a change to
 * anim_spring() that alters the path is caught here.
 */
#include "galaxy/galaxy.h"

/* Spring run: from <x0> with <v0> toward the target 0, stepped at <hz>
 * for at most <seconds> (or the frame count given).  Reports how far
 * the spring settled, when, and how fast it went. */
typedef struct Run {
    double value;          /* where it stopped                         */
    double velocity;       /* its velocity there                        */
    double settle_s;       /* step time when anim_spring() said "done"  */
    double overshoot;      /* farthest it went past the target, as a
                            * fraction of the start distance           */
    double peak_speed;     /* largest |velocity| seen                  */
    double first_step;     /* displacement of the very first frame      */
    int    steps;
} Run;

static Run spring_run(double x0, double v0, double response, double zeta,
                      double hz, int max_steps, double settle)
{
    Run r = {0};
    r.value = x0;
    r.velocity = v0;
    double dt = 1.0 / hz;
    for (int i = 0; i < max_steps; i++) {
        double before = r.value;
        bool moving = anim_spring(&r.value, &r.velocity, 0.0, response,
                                  zeta, dt, settle);
        double step = fabs(r.value - before);
        if (i == 0)
            r.first_step = step;
        if (fabs(r.velocity) > r.peak_speed)
            r.peak_speed = fabs(r.velocity);
        if (x0 > 0.0 && r.value < 0.0 && -r.value / x0 > r.overshoot)
            r.overshoot = -r.value / x0;
        if (x0 < 0.0 && r.value > 0.0 && r.value / -x0 > r.overshoot)
            r.overshoot = r.value / -x0;
        r.steps = i + 1;
        if (!moving) {
            r.settle_s = r.steps * dt;
            break;
        }
    }
    return r;
}

static int s_checks, s_failures;

/* expect() — one check: <value> must lie in [low, high]. */
static void expect(const char *what, double value, double low, double high)
{
    s_checks++;
    bool ok = value >= low && value <= high;
    if (!ok)
        s_failures++;
    printf("%s  %-56s %13.6f   in [%g .. %g]\n",
           ok ? "PASS" : "FAIL", what, value, low, high);
}

int main(void)
{
    puts("curves ------------------------------------------------------------------");
    expect("out_back(0) = 0", anim_out_back(0.0), 0.0, 0.0);
    expect("out_back(1) = 1", anim_out_back(1.0), 1.0, 1.0);
    expect("out_back peak (1.1 at t = 0.58)", anim_out_back(0.5801), 1.0999, 1.1001);
    expect("out_back crosses 1.0 just before t = 0.371",
           anim_out_back(0.37015), 0.9999, 1.0001);
    /* the pop-in scale of a mapped window: 94% + 6% * out_back */
    expect("pop-in scale peak (0.94 + 0.06 * 1.1)",
           0.94 + 0.06 * anim_out_back(0.5801), 1.0059, 1.0061);
    expect("pop-in scale after the curve = window size",
           0.94 + 0.06 * anim_out_back(1.0), 1.0, 1.0);
    expect("out_cubic(0.1): a tenth of the time, this much of the way",
           anim_out_cubic(0.1), 0.2709, 0.2711);
    expect("in_out_cubic(0.1) for comparison (the old genie ease)",
           anim_in_out_cubic(0.1), 0.0039, 0.0041);
    expect("out_cubic(0.5)", anim_out_cubic(0.5), 0.8749, 0.8751);
    expect("in_out_cubic never passes 1 (t = 2)", anim_in_out_cubic(2.0), 1.0, 1.0);
    expect("clamp of a negative t", anim_out_cubic(-3.0), 0.0, 0.0);
    double glide = anim_exp_approach(0.0, 1.0, 55.0, 16.0);
    expect("exp_approach: one 16 ms step at tau = 55 ms",
           glide, 1.0 - exp(-16.0 / 55.0) - 1e-12, 1.0 - exp(-16.0 / 55.0) + 1e-12);

    puts("spring, critically damped (the dock, the OSD) ----------------------------");
    Run r60 = spring_run(1.0, 0.0, 0.20, 1.0, 60.0, 600, 1e-4);
    /* closed form: settled once e^-t (1 + t) <= 1e-4 with t = 2*pi*time/response */
    expect("settles onto the target (60 Hz)", fabs(r60.value), 0.0, 0.0);
    expect("... with no velocity left", fabs(r60.velocity), 0.0, 0.0);
    expect("settle time (the closed form: 0.435 s, frame 27 at 60 Hz)",
           r60.settle_s, 0.44, 0.46);
    expect("never passes the target", r60.overshoot, 0.0, 0.0);
    /* peak speed of the closed form: 2*pi/e * x0 / response = 11.56 /s */
    expect("peak speed (2.3115 / response)", r60.peak_speed, 11.0, 11.56 + 1e-6);
    /* closed form of the first frame: 1 - e^-t (1 + t), t = 2*pi/(0.2*60)
     * = 0.09744; a glide with tau = 55 ms covers 0.252 */
    expect("first 16 ms frame: this much of the distance (a glide: 0.252)",
           r60.first_step, 0.0973, 0.0976);

    puts("spring: the path does not depend on the frame rate -----------------------");
    /* x(T)/x0 = e^-wT (1 + wT) at T = 0.25 s with response 0.3 s */
    double reference = 0.033185217;
    double hz[] = {24.0, 60.0, 120.0, 144.0};
    for (unsigned i = 0; i < sizeof hz / sizeof hz[0]; i++) {
        int frames = (int)(hz[i] * 0.25 + 0.5);
        /* 0.25 s is a whole number of frames at 24, 60 and 120 Hz; at
         * 144 Hz the last frame is cut to land exactly on 0.25 s */
        double value = 1.0, velocity = 0.0;
        for (int f = 0; f < frames; f++) {
            double dt = 1.0 / hz[i];
            if ((f + 1) * dt > 0.25)
                dt = 0.25 - f * dt;
            anim_spring(&value, &velocity, 0.0, 0.3, 1.0, dt, 1e-12);
        }
        char what[80];
        snprintf(what, sizeof what, "x(0.25 s) at %.0f Hz vs closed form", hz[i]);
        expect(what, value, reference - 1e-8, reference + 1e-8);
    }

    puts("spring: damping ratios ---------------------------------------------------");
    /* first overshoot of an under-damped spring: e^(-zeta*pi/sqrt(1-zeta^2)) */
    expect("zeta 0.8 overshoots 1.5% of the start distance",
           spring_run(1.0, 0.0, 0.20, 0.8, 600.0, 6000, 1e-6).overshoot,
           0.01516 - 1e-4, 0.01516 + 1e-4);
    expect("zeta 0.9 overshoots 0.15%",
           spring_run(1.0, 0.0, 0.20, 0.9, 600.0, 6000, 1e-6).overshoot,
           0.00152 - 1e-4, 0.00152 + 1e-4);
    expect("zeta 0.7 overshoots 4.6%",
           spring_run(1.0, 0.0, 0.20, 0.7, 600.0, 6000, 1e-6).overshoot,
           0.04599 - 1e-3, 0.04599 + 1e-3);
    Run over = spring_run(1.0, 0.0, 0.20, 1.5, 60.0, 600, 1e-4);
    expect("zeta 1.5 never passes the target", over.overshoot, 0.0, 0.0);
    expect("zeta 1.5 settles (slower than critical)", over.settle_s,
           r60.settle_s + 0.05, 1.2);

    puts("spring: retarget mid-flight -----------------------------------------------");
    /* 1.0 at rest, target 0; after six frames (0.1 s) the target jumps to -1. */
    double value = 1.0, velocity = 0.0;
    for (int f = 0; f < 6; f++)
        anim_spring(&value, &velocity, 0.0, 0.20, 1.0, 1.0 / 60.0, 1e-4);
    /* closed form: x = e^-wt (1 + wt) = 0.179, v = -w*w*t*e^-wt = -4.265 */
    double distance = value + 1.0;         /* to the new target -1 */
    double v0 = velocity;
    double before = value;
    anim_spring(&value, &velocity, -1.0, 0.20, 1.0, 1.0 / 60.0, 1e-4);
    double first = fabs(value - before);
    /* The velocity is carried: the frame after the jump covers the
     * first-frame distance of the new gap (0.097 * 1.179 = 0.115) plus
     * what the old speed was already going to move (0.042) — 13% of the
     * gap, where a glide with tau = 55 ms would set off at 25%. */
    expect("first frame after a target jump: fraction of the new distance",
           first / distance, 0.125, 0.14);
    double peak = 0.0;
    for (int f = 0; f < 60; f++) {
        anim_spring(&value, &velocity, -1.0, 0.20, 1.0, 1.0 / 60.0, 1e-4);
        if (fabs(velocity) > peak)
            peak = fabs(velocity);
    }
    /* The response is the sum of a spring let loose from rest over the
     * new gap (peak 2.3115 * gap / response) and of the carried speed
     * (which a critically damped spring never exceeds: |v0|).  The
     * continuous peak is 13.74 /s. */
    expect("peak speed after the jump <= 2.3115 * gap / response + |v0|",
           peak, 10.0, 2.3115 * distance / 0.20 + fabs(v0));
    expect("arrives at the new target", value, -1.0, -1.0);

    puts("spring: robustness --------------------------------------------------------");
    value = 1000.0;
    velocity = 0.0;
    bool moving = anim_spring(&value, &velocity, 0.0, 0.20, 1.0, 5.0, 1e-4);
    expect("a stalled loop (5 s in one step) does not explode, value",
           value, 0.0, 0.0);
    expect("... and it is reported as settled", moving ? 1.0 : 0.0, 0.0, 0.0);
    Run odd = spring_run(1.0, -0.5, 0.20, 0.8, 60.0, 600, 1e-4);
    expect("already moving (v = -0.5) still settles", fabs(odd.value), 0.0, 0.0);
    value = 0.5;
    velocity = 0.3;
    moving = anim_spring(&value, &velocity, 0.0, 0.20, 1.0, 0.0, 1e-4);
    expect("a zero-length frame changes nothing (still moving)",
           moving ? 1.0 : 0.0, 1.0, 1.0);
    expect("... the value", value, 0.5, 0.5);
    expect("... the velocity", velocity, 0.3, 0.3);

    printf("%d checks, %d failed\n", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
