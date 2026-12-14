/*
 * dirty.c — bounded dirty-rectangle set for partial repaints (Common/).
 *
 * A tiny, allocation-free bookkeeping helper shared by the panel's
 * repaint paths: callers accumulate the rectangles that actually
 * changed (a moved applet's old and new spans, a repainted clock
 * chip, the chevron that shifted) and then clip one repaint pass to
 * exactly those pixels (`cairo_rectangle` + `cairo_clip` through
 * gdraw_clip_rects in Common/draw.c).
 *
 * Rules:
 *   - Rectangles that overlap or come within a few pixels of each
 *     other merge into their covering rectangle, keeping the set
 *     small while never losing a damaged pixel.
 *   - The set has a fixed capacity (GALAXY_DIRTY_MAX).  Adding past
 *     it degrades to `full` — repaint everything — rather than
 *     dropping damage.
 *   - dirty_full() forces the whole-surface fallback; dirty_reset()
 *     clears the set (starting either full or empty).
 */
#include "galaxy/galaxy.h"

/* Merge two rectangles when they overlap or nearly touch: gaps of up
 * to DIRTY_MERGE_GAP px are spanned by the union, because neighbouring
 * panel content (hover glow, chip outlines) bleeds across the seam. */
#define DIRTY_MERGE_GAP 4

static bool rects_mergeable(const GalaxyRect *a, const GalaxyRect *b)
{
    return a->x - (b->x + b->width) <= DIRTY_MERGE_GAP &&
           b->x - (a->x + a->width) <= DIRTY_MERGE_GAP &&
           a->y - (b->y + b->height) <= DIRTY_MERGE_GAP &&
           b->y - (a->y + a->height) <= DIRTY_MERGE_GAP;
}

static GalaxyRect rect_union(const GalaxyRect *a, const GalaxyRect *b)
{
    int x0 = a->x < b->x ? a->x : b->x;
    int y0 = a->y < b->y ? a->y : b->y;
    int ax = a->x + a->width, bx = b->x + b->width;
    int ay = a->y + a->height, by = b->y + b->height;
    GalaxyRect u = { x0, y0, (ax > bx ? ax : bx) - x0,
                     (ay > by ? ay : by) - y0 };
    return u;
}

void dirty_reset(GalaxyDirty *d, bool full)
{
    d->count = 0;
    d->full = full;
}

void dirty_full(GalaxyDirty *d)
{
    d->count = 0;
    d->full = true;
}

bool dirty_is_full(const GalaxyDirty *d)
{
    return d->full;
}

int dirty_count(const GalaxyDirty *d)
{
    return d->full ? 0 : d->count;
}

const GalaxyRect *dirty_rect(const GalaxyDirty *d, int i)
{
    if (!d || d->full || i < 0 || i >= d->count)
        return nullptr;
    return &d->rects[i];
}

/*
 * dirty_add() — record one damaged rectangle.  Merges with any
 * existing rectangle it touches; the first merge may cascade into
 * others, so the union is re-checked against the rest of the set.
 */
void dirty_add(GalaxyDirty *d, int x, int y, int width, int height)
{
    if (!d || d->full)
        return;
    if (width < 1 || height < 1)
        return;                              /* nothing damaged */

    GalaxyRect r = { x, y, width, height };
    for (int i = 0; i < d->count; i++) {
        if (!rects_mergeable(&d->rects[i], &r))
            continue;
        r = rect_union(&d->rects[i], &r);    /* absorb it, retry the rest */
        d->rects[i] = d->rects[d->count - 1];
        d->count--;
        i = -1;                              /* rescan: unions cascade */
    }
    if (d->count >= GALAXY_DIRTY_MAX) {      /* capacity: fall back */
        dirty_full(d);
        return;
    }
    d->rects[d->count++] = r;
}
