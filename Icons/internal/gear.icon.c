/*
 * gear.icon.c — the Settings gear glyph, pure Cairo paths (Icons/).
 *
 * Eight square teeth on a ring (radius computed from the size, so the
 * glyph scales with the panel) and four quarter-circular cut-outs in
 * the middle that leave the classic gear hub.  Drawn with arcs only —
 * no bitmaps — so it stays crisp at every panel height 28..56.
 */
#include "icons.h"

void icon_gear_draw(Window w, int x, int y, int size, GalaxyColor color)
{
    if (size < 8)
        return;
    cairo_t *context = gdraw_context(w);
    if (!context)
        return;

    double cx = x + size / 2.0;
    double cy = y + size / 2.0;
    double unit = size / 16.0;              /* everything in 16ths     */
    double r_ring = 5.0 * unit;             /* ring centerline          */
    double tooth = 1.6 * unit;              /* tooth radial extent      */
    double tooth_w = 1.7 * unit;            /* tooth half-width         */
    double r_hub = 1.8 * unit;              /* hub hole radius          */
    int teeth = 8;

    cairo_save(context);
    cairo_set_operator(context, CAIRO_OPERATOR_OVER);
    cairo_set_line_cap(context, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(context, CAIRO_LINE_JOIN_ROUND);

    /* One closed path: tooth, arc, tooth, arc ... around the ring. */
    cairo_new_path(context);
    for (int i = 0; i < teeth; i++) {
        double a = (2.0 * M_PI * i) / teeth;     /* tooth center angle */
        double a0 = a - tooth_w / 2.0;
        double a1 = a + tooth_w / 2.0;
        double sa = (2.0 * M_PI * (i + 0.5)) / teeth - tooth_w / 2.0;
        double sb = (2.0 * M_PI * (i + 0.5)) / teeth + tooth_w / 2.0;

        double x0 = cx + (r_ring + tooth) * cos(a0);
        double y0 = cy + (r_ring + tooth) * sin(a0);
        double x1 = cx + (r_ring + tooth) * cos(a1);
        double y1 = cy + (r_ring + tooth) * sin(a1);
        double xs = cx + r_ring * cos(sb);
        double ys = cy + r_ring * sin(sb);

        if (i == 0)
            cairo_move_to(context, x0, y0);
        cairo_arc(context, cx, cy, r_ring + tooth, a0, a1);  /* tooth outer */
        cairo_line_to(context, xs, ys);
        cairo_arc(context, cx, cy, r_ring, sb, sa + 2.0 * M_PI); /* hub side */
        cairo_line_to(context, x0, y0);
        (void)x1; (void)y1;
    }
    cairo_close_path(context);

    /* the hub hole punches through with EVEN_ODD */
    cairo_new_sub_path(context);
    cairo_arc(context, cx, cy, r_hub, 0.0, 2.0 * M_PI);

    gdraw_source(context, color);
    cairo_fill(context);
    cairo_restore(context);
}
