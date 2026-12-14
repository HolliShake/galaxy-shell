/*
 * dirty-test.c — numerical checks of Common/dirty.c (Tests/).
 *
 * The dirty-rectangle set is what general panel updates clip their
 * repaint to, so its merging, capacity and fallback rules are worth
 * locking down: multiple disjoint regions must survive as separate
 * rectangles (all of them repainted in one pass), overlapping or
 * nearly-touching regions merge, past-capacity input degrades to a
 * full repaint instead of dropping damage, and an explicit full mark
 * is honored.
 *
 * No display is needed; run via `make check-dirty`.
 */
#include "galaxy/galaxy.h"

static int checks = 0, failures = 0;

static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    if (!ok)
        failures++;
}

static int rect_eq(const GalaxyRect *r, int x, int y, int w, int h)
{
    return r->x == x && r->y == y && r->width == w && r->height == h;
}

int main(void)
{
    /* 1. Disjoint rectangles stay separate: both get repainted. */
    {
        GalaxyDirty d;
        dirty_reset(&d, false);
        dirty_add(&d, 10, 0, 40, 36);
        dirty_add(&d, 600, 0, 80, 36);
        check(!dirty_is_full(&d), "disjoint: not full");
        check(dirty_count(&d) == 2, "disjoint: two rectangles kept");
        check(rect_eq(dirty_rect(&d, 0), 10, 0, 40, 36),
              "disjoint: first rect is exactly the damage");
        check(rect_eq(dirty_rect(&d, 1), 600, 0, 80, 36),
              "disjoint: second rect is exactly the damage");
        check(dirty_rect(&d, 2) == nullptr, "disjoint: no third rect");
    }

    /* 2. Overlapping rectangles merge into their covering rect. */
    {
        GalaxyDirty d;
        dirty_reset(&d, false);
        dirty_add(&d, 10, 0, 40, 36);
        dirty_add(&d, 30, 0, 40, 36);        /* overlaps [10,50) */
        check(dirty_count(&d) == 1, "overlap: merged into one");
        check(rect_eq(dirty_rect(&d, 0), 10, 0, 60, 36),
              "overlap: covering rectangle");
    }

    /* 3. Neighbouring rectangles within the merge gap join. */
    {
        GalaxyDirty d;
        dirty_reset(&d, false);
        dirty_add(&d, 10, 0, 40, 36);
        dirty_add(&d, 60, 0, 40, 36);        /* 10 px gap: too far */
        check(dirty_count(&d) == 2, "gap: far regions stay separate");
        dirty_add(&d, 44, 0, 20, 36);         /* bridges [50,60) */
        check(dirty_count(&d) == 1,
              "gap: bridge merges all three");
        check(rect_eq(dirty_rect(&d, 0), 10, 0, 90, 36),
              "gap: covering rectangle after bridge");
    }

    /* 4. A union of old and new spans (a moved applet) covers both. */
    {
        GalaxyDirty d;
        dirty_reset(&d, false);
        dirty_add(&d, 100, 0, 50, 36);       /* old span */
        dirty_add(&d, 140, 0, 50, 36);       /* new span, shifted right */
        check(dirty_count(&d) == 1, "moved: old+new merge");
        check(rect_eq(dirty_rect(&d, 0), 100, 0, 90, 36),
              "moved: covers the whole glide span");
    }

    /* 5. Capacity overflow degrades to full rather than losing damage. */
    {
        GalaxyDirty d;
        dirty_reset(&d, false);
        for (int i = 0; i < GALAXY_DIRTY_MAX + 3; i++)
            dirty_add(&d, i * 200, 0, 40, 36);
        check(dirty_is_full(&d), "overflow: falls back to full");
        check(dirty_count(&d) == 0, "overflow: no partial rects claimed");
    }

    /* 6. dirty_full() and dirty_reset(, true) force the full path. */
    {
        GalaxyDirty d;
        dirty_reset(&d, false);
        dirty_add(&d, 10, 0, 40, 36);
        dirty_full(&d);
        check(dirty_is_full(&d), "full: explicit mark honored");
        dirty_reset(&d, true);
        check(dirty_is_full(&d), "full: reset(true) honored");
        dirty_reset(&d, false);
        dirty_add(&d, 10, 0, 40, 36);
        check(!dirty_is_full(&d) && dirty_count(&d) == 1,
              "full: reset(false) clears the mark");
    }

    /* 7. Empty and malformed rectangles are ignored. */
    {
        GalaxyDirty d;
        dirty_reset(&d, false);
        dirty_add(&d, 10, 0, 0, 36);
        dirty_add(&d, 10, 0, 40, 0);
        dirty_add(&d, 10, 0, -5, 36);
        check(dirty_count(&d) == 0 && !dirty_is_full(&d),
              "empty: zero/negative extents add nothing");
    }

    printf("%d checks, %d failed\n", checks, failures);
    printf("dirty-test: %s\n", failures ? "FAIL" : "all checks passed");
    return failures ? 1 : 0;
}
