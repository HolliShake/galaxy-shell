#include "galaxy/galaxy.h"
#include <cairo/cairo.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Keep the 16:9 artwork authored at 1920x1080, then rasterize it at
 * 2560x1440 (QHD) for a crisp source on 2K displays. */
#define RENDER_SCALE (4.0 / 3.0)
#define WIDTH 1920
#define HEIGHT 1080
#define SURFACE_W ((int)(WIDTH * RENDER_SCALE + 0.5))
#define SURFACE_H ((int)(HEIGHT * RENDER_SCALE + 0.5))
#define TOTAL_FRAMES 60
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---------- The design-sheet palette: dark base + light variant (the
 * uploaded spec).  The getters read [theme] mode per call so a mode
 * flip recolors the wallpaper; the macros keep all 40+ existing call
 * sites (set_rgb(cr, BG), …) compiling unchanged.  Dark surfaces use
 * the sheet's navy ramp (#13132f/#1d1c2e/#252541), light the white
 * ramp (#f5f5f7/#ffffff/#e8e6e7); accents are the sheet's adapted
 * tones (blue replaces the old orange as the headline accent).
 * ---------- */
typedef struct { double r, g, b; } Color;

static bool wp_light_mode(void)
{
    const char *mode = cfg_str("theme.mode", "dark");
    return mode && strcmp(mode, "light") == 0;
}

static Color wp_pick(Color dark, Color light)
{
    return wp_light_mode() ? light : dark;
}

#define BG     wp_pick((Color){0x13/255.0,0x13/255.0,0x2f/255.0}, (Color){0xf5/255.0,0xf5/255.0,0xf7/255.0})
#define FG     wp_pick((Color){0xf5/255.0,0xf5/255.0,0xf5/255.0}, (Color){0x1a/255.0,0x1a/255.0,0x1a/255.0})
#define FG2    wp_pick((Color){0x75/255.0,0x7a/255.0,0x8a/255.0}, (Color){0xa3/255.0,0xa3/255.0,0xa3/255.0})
#define GRAY   wp_pick((Color){0x75/255.0,0x7a/255.0,0x8a/255.0}, (Color){0xa3/255.0,0xa3/255.0,0xa3/255.0})
#define DIM    wp_pick((Color){0x25/255.0,0x25/255.0,0x41/255.0}, (Color){0xe8/255.0,0xe6/255.0,0xe7/255.0})
#define GRIDC  wp_pick((Color){0x1d/255.0,0x1c/255.0,0x2e/255.0}, (Color){0xd4/255.0,0xd4/255.0,0xd8/255.0})
#define RED    ACCENT  /* art slot re-mapped: decorative red left with the gruvbox purge; red is reserved for the warn glyph */
#define DANGER wp_pick((Color){0xf8/255.0,0x71/255.0,0x71/255.0}, (Color){0xef/255.0,0x44/255.0,0x44/255.0})
#define GREEN  wp_pick((Color){0x4a/255.0,0xde/255.0,0x80/255.0}, (Color){0x22/255.0,0xc5/255.0,0x5e/255.0})
#define YELLOW AQUA   /* art slot re-mapped: the cool family only; amber left the artwork with the gruvbox purge */
#define PURPLE wp_pick((Color){0xa7/255.0,0x8b/255.0,0xfa/255.0}, (Color){0x8b/255.0,0x5c/255.0,0xf6/255.0})
#define AQUA   wp_pick((Color){0x22/255.0,0xd3/255.0,0xee/255.0}, (Color){0x06/255.0,0xb6/255.0,0xd4/255.0})
#define ACCENT wp_pick((Color){0x61/255.0,0xa5/255.0,0xfa/255.0}, (Color){0x3b/255.0,0x82/255.0,0xf6/255.0})

/* ---------- tiny helpers ---------- */
static void set_rgb(cairo_t *cr, Color c) { cairo_set_source_rgb(cr, c.r, c.g, c.b); }
static void set_rgba(cairo_t *cr, Color c, double a) { cairo_set_source_rgba(cr, c.r, c.g, c.b, a); }

static void ln(cairo_t *cr, double x1, double y1, double x2, double y2) {
    cairo_move_to(cr, x1, y1); cairo_line_to(cr, x2, y2); cairo_stroke(cr);
}

static void dot(cairo_t *cr, double x, double y, double r, Color c) {
    set_rgb(cr, c); cairo_new_sub_path(cr);
    cairo_arc(cr, x, y, r, 0, 2 * M_PI); cairo_fill(cr);
}

static void ring(cairo_t *cr, double x, double y, double r, Color c, double w) {
    set_rgb(cr, c); cairo_set_line_width(cr, w); cairo_new_sub_path(cr);
    cairo_arc(cr, x, y, r, 0, 2 * M_PI); cairo_stroke(cr);
}

static void halo(cairo_t *cr, double x, double y, double r, Color c, double a) {
    set_rgba(cr, c, a); cairo_new_sub_path(cr);
    cairo_arc(cr, x, y, r, 0, 2 * M_PI); cairo_fill(cr);
}

static void rrect_path(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_move_to(cr, x + r, y);
    cairo_line_to(cr, x + w - r, y);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_line_to(cr, x + w, y + h - r);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_line_to(cr, x + r, y + h);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_line_to(cr, x, y + r);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

static void bez(cairo_t *cr, double x0, double y0, double x1, double y1,
                double x2, double y2, double x3, double y3, Color c, double w) {
    set_rgb(cr, c); cairo_set_line_width(cr, w);
    cairo_move_to(cr, x0, y0);
    cairo_curve_to(cr, x1, y1, x2, y2, x3, y3);
    cairo_stroke(cr);
}

static void bez_point(double t, double x0, double y0, double x1, double y1,
                      double x2, double y2, double x3, double y3, double *px, double *py) {
    double u = 1.0 - t;
    *px = u*u*u*x0 + 3*u*u*t*x1 + 3*u*t*t*x2 + t*t*t*x3;
    *py = u*u*u*y0 + 3*u*u*t*y1 + 3*u*t*t*y2 + t*t*t*y3;
}

static void centered_text(cairo_t *cr, const char *s, double cx, double y) {
    cairo_text_extents_t e; cairo_text_extents(cr, s, &e);
    cairo_move_to(cr, cx - e.width / 2.0 - e.x_bearing, y);
    cairo_show_text(cr, s);
}

static void marching_dash(cairo_t *cr, double phase) {
    double d[2] = {7.0, 7.0};
    cairo_set_dash(cr, d, 2, -phase);
}
static void no_dash(cairo_t *cr) { cairo_set_dash(cr, NULL, 0, 0); }

static void arrowhead(cairo_t *cr, double x, double y, double ang, double s, Color c) {
    set_rgb(cr, c);
    cairo_move_to(cr, x, y);
    cairo_line_to(cr, x - s * cos(ang - 0.42), y - s * sin(ang - 0.42));
    cairo_line_to(cr, x - s * cos(ang + 0.42), y - s * sin(ang + 0.42));
    cairo_close_path(cr); cairo_fill(cr);
}

/* ---------- composite elements ---------- */

static void gear(cairo_t *cr, double cx, double cy, double r, double rot, Color c) {
    int i, n = 8;
    cairo_save(cr);
    cairo_translate(cr, cx, cy); cairo_rotate(cr, rot);
    set_rgb(cr, c); cairo_set_line_width(cr, 2.0);
    for (i = 0; i < n; i++) {
        cairo_save(cr); cairo_rotate(cr, i * 2 * M_PI / n);
        cairo_move_to(cr, r * 0.70, -r * 0.15);
        cairo_line_to(cr, r * 0.70, r * 0.15);
        cairo_line_to(cr, r * 1.00, r * 0.15);
        cairo_line_to(cr, r * 1.00, -r * 0.15);
        cairo_close_path(cr); cairo_stroke(cr);
        cairo_restore(cr);
    }
    cairo_arc(cr, 0, 0, r * 0.70, 0, 2 * M_PI); cairo_stroke(cr);
    cairo_arc(cr, 0, 0, r * 0.16, 0, 2 * M_PI); cairo_stroke(cr);
    cairo_restore(cr);
}

/* isometric outline cube (thin stroke, dark fill) */
static void iso_cube(cairo_t *cr, double x, double y, double s, Color c, double w) {
    double h = s * 0.577;
    set_rgb(cr, c); cairo_set_line_width(cr, w);
    /* top face */
    cairo_move_to(cr, x, y - h); cairo_line_to(cr, x + s, y - h / 2);
    cairo_line_to(cr, x, y); cairo_line_to(cr, x - s, y - h / 2);
    cairo_close_path(cr);
    set_rgba(cr, BG, 0.55); cairo_fill_preserve(cr);
    set_rgb(cr, c); cairo_stroke(cr);
    /* left face */
    cairo_move_to(cr, x - s, y - h / 2); cairo_line_to(cr, x, y);
    cairo_line_to(cr, x, y + h); cairo_line_to(cr, x - s, y + h / 2);
    cairo_close_path(cr);
    set_rgba(cr, BG, 0.55); cairo_fill_preserve(cr);
    set_rgb(cr, c); cairo_stroke(cr);
    /* right face */
    cairo_move_to(cr, x, y); cairo_line_to(cr, x + s, y - h / 2);
    cairo_line_to(cr, x + s, y + h / 2); cairo_line_to(cr, x, y + h);
    cairo_close_path(cr);
    set_rgba(cr, BG, 0.55); cairo_fill_preserve(cr);
    set_rgb(cr, c); cairo_stroke(cr);
}

/* tall isometric server rack with slots + LEDs */
static void iso_rack(cairo_t *cr, double x, double y, double s, double h,
                     Color c, double pulse_a, double pulse_b) {
    double hh = s * 0.29;
    int i;
    set_rgb(cr, c); cairo_set_line_width(cr, 2.0);
    /* top face */
    cairo_move_to(cr, x, y - hh); cairo_line_to(cr, x + s, y);
    cairo_line_to(cr, x, y + hh); cairo_line_to(cr, x - s, y);
    cairo_close_path(cr);
    set_rgb(cr, BG); cairo_fill_preserve(cr);
    set_rgb(cr, c); cairo_stroke(cr);
    /* left face */
    cairo_move_to(cr, x - s, y); cairo_line_to(cr, x, y + hh);
    cairo_line_to(cr, x, y + hh + h); cairo_line_to(cr, x - s, y + h);
    cairo_close_path(cr);
    set_rgb(cr, BG); cairo_fill_preserve(cr);
    set_rgb(cr, c); cairo_stroke(cr);
    /* right face */
    cairo_move_to(cr, x, y + hh); cairo_line_to(cr, x + s, y);
    cairo_line_to(cr, x + s, y + h); cairo_line_to(cr, x, y + hh + h);
    cairo_close_path(cr);
    set_rgb(cr, BG); cairo_fill_preserve(cr);
    set_rgb(cr, c); cairo_stroke(cr);
    /* slots on left face (parallel to top-left edge) */
    cairo_set_line_width(cr, 1.2);
    for (i = 1; i <= 8; i++) {
        double yy = y + h * i / 9.0;
        cairo_move_to(cr, x - s * 0.95, yy); cairo_line_to(cr, x - s * 0.15, yy + hh * 0.8);
    }
    cairo_stroke(cr);
    /* slots on right face */
    for (i = 1; i <= 8; i++) {
        double yy = y + hh + h * i / 9.0;
        cairo_move_to(cr, x + s * 0.15, yy - hh * 0.8); cairo_line_to(cr, x + s * 0.95, yy);
    }
    cairo_stroke(cr);
    /* LED column on left face */
    for (i = 0; i < 5; i++) {
        double la = ((i % 2) == 0) ? pulse_a : pulse_b;
        double ly = y + h * (0.22 + 0.15 * i);
        double lx = x - s * 0.75 + (ly - y) * 0.29 * 0.8; /* follow face slope */
        dot(cr, lx, ly, 2.0, (i % 2 == 0) ? GREEN : RED);
        set_rgba(cr, (i % 2 == 0) ? GREEN : RED, 0.15 + 0.85 * la);
        cairo_new_sub_path(cr); cairo_arc(cr, lx, ly, 2.0, 0, 2 * M_PI); cairo_fill(cr);
    }
    /* LEDs */
    dot(cr, x + s * 0.55, y + h * 0.30, 2.4, GREEN);
    set_rgba(cr, GREEN, 0.15 + 0.85 * pulse_a);
    cairo_new_sub_path(cr); cairo_arc(cr, x + s * 0.55, y + h * 0.30, 2.4, 0, 2 * M_PI); cairo_fill(cr);
    dot(cr, x + s * 0.72, y + h * 0.44, 2.0, ACCENT);
    set_rgba(cr, ACCENT, 0.15 + 0.85 * pulse_b);
    cairo_new_sub_path(cr); cairo_arc(cr, x + s * 0.72, y + h * 0.44, 2.0, 0, 2 * M_PI); cairo_fill(cr);
}

static void cloud(cairo_t *cr, double x, double y, double s, Color c) {
    set_rgb(cr, c); cairo_set_line_width(cr, 2.0);
    /* three symmetric bumps + flat bottom */
    cairo_new_sub_path(cr);
    cairo_move_to(cr, x - s * 0.92, y + s * 0.22);
    cairo_line_to(cr, x + s * 0.92, y + s * 0.22);
    cairo_stroke(cr);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x - s * 0.55, y + s * 0.20, s * 0.34, M_PI, 2 * M_PI);
    cairo_stroke(cr);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x, y + s * 0.10, s * 0.52, M_PI, 2 * M_PI);
    cairo_stroke(cr);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + s * 0.55, y + s * 0.20, s * 0.34, M_PI, 2 * M_PI);
    cairo_stroke(cr);
}

static void cylinder(cairo_t *cr, double x, double y, double w, double h, Color c) {
    double ry = h * 0.14;
    set_rgb(cr, c); cairo_set_line_width(cr, 2.0);
    /* body sides */
    cairo_move_to(cr, x - w / 2, y + ry); cairo_line_to(cr, x - w / 2, y + h - ry);
    cairo_move_to(cr, x + w / 2, y + ry); cairo_line_to(cr, x + w / 2, y + h - ry);
    cairo_stroke(cr);
    /* top ellipse */
    cairo_save(cr); cairo_translate(cr, x, y + ry); cairo_scale(cr, 1.0, ry / (w / 2));
    cairo_arc(cr, 0, 0, w / 2, 0, 2 * M_PI); cairo_restore(cr); cairo_stroke(cr);
    /* bottom arc */
    cairo_save(cr); cairo_translate(cr, x, y + h - ry); cairo_scale(cr, 1.0, ry / (w / 2));
    cairo_new_sub_path(cr); cairo_arc(cr, 0, 0, w / 2, 0, M_PI); cairo_restore(cr); cairo_stroke(cr);
    /* mid rings */
    cairo_save(cr); cairo_translate(cr, x, y + h * 0.42); cairo_scale(cr, 1.0, ry / (w / 2));
    cairo_new_sub_path(cr); cairo_arc(cr, 0, 0, w / 2, 0, 2 * M_PI); cairo_restore(cr);
    cairo_set_line_width(cr, 1.2); cairo_stroke(cr);
    cairo_save(cr); cairo_translate(cr, x, y + h * 0.68); cairo_scale(cr, 1.0, ry / (w / 2));
    cairo_new_sub_path(cr); cairo_arc(cr, 0, 0, w / 2, 0, 2 * M_PI); cairo_restore(cr); cairo_stroke(cr);
}

static void hexagon(cairo_t *cr, double cx, double cy, double r, Color c, double w) {
    int i;
    set_rgb(cr, c); cairo_set_line_width(cr, w); cairo_new_sub_path(cr);
    for (i = 0; i < 6; i++) {
        double a = i * M_PI / 3 + M_PI / 6;
        double px = cx + r * cos(a), py = cy + r * sin(a);
        if (i == 0) cairo_move_to(cr, px, py); else cairo_line_to(cr, px, py);
    }
    cairo_close_path(cr); cairo_stroke(cr);
}

/* circuit trace: polyline with pad circles at both ends */
static void trace(cairo_t *cr, const double *pts, int n, Color c, double w, int pads) {
    int i;
    set_rgb(cr, c); cairo_set_line_width(cr, w);
    cairo_move_to(cr, pts[0], pts[1]);
    for (i = 1; i < n; i++) cairo_line_to(cr, pts[2 * i], pts[2 * i + 1]);
    cairo_stroke(cr);
    if (pads) {
        ring(cr, pts[0], pts[1], 3.2, c, 1.5);
        ring(cr, pts[2 * n - 2], pts[2 * n - 1], 3.2, c, 1.5);
    }
}

static void comb_conn(cairo_t *cr, double x, double y, int fingers, double flen, double dir, Color c) {
    int i;
    double gap = 9.0;
    set_rgb(cr, c); cairo_set_line_width(cr, 2.0);
    ln(cr, x, y, x, y + (fingers - 1) * gap);
    for (i = 0; i < fingers; i++)
        ln(cr, x, y + i * gap, x + dir * flen, y + i * gap);
}

static void dotgrid(cairo_t *cr, double x, double y, int cols, int rows, double gap, Color c) {
    int i, j;
    for (i = 0; i < cols; i++)
        for (j = 0; j < rows; j++)
            dot(cr, x + i * gap, y + j * gap, 1.6, c);
}

static void editor_window(cairo_t *cr, double x, double y, double w, double h) {
    set_rgb(cr, FG); cairo_set_line_width(cr, 2.0);
    rrect_path(cr, x, y, w, h, 6.0); cairo_stroke(cr);
    ln(cr, x, y + 18, x + w, y + 18);
    dot(cr, x + 10, y + 9, 3.0, RED);
    dot(cr, x + 20, y + 9, 3.0, YELLOW);
    dot(cr, x + 30, y + 9, 3.0, GREEN);
    cairo_set_line_width(cr, 1.6); set_rgb(cr, FG2);
    ln(cr, x + 12, y + 36, x + 46, y + 36);
    ln(cr, x + 20, y + 48, x + 60, y + 48);
    ln(cr, x + 20, y + 60, x + 50, y + 60);
    ln(cr, x + 20, y + 72, x + 66, y + 72);
    cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 17.0);
    set_rgb(cr, AQUA);
    cairo_text_extents_t e; cairo_text_extents(cr, "</>", &e);
    cairo_move_to(cr, x + w - e.width - 12, y + 50);
    cairo_show_text(cr, "</>");
}

static void terminal_window(cairo_t *cr, double x, double y, double w, double h, double blink) {
    set_rgb(cr, FG); cairo_set_line_width(cr, 2.0);
    rrect_path(cr, x, y, w, h, 6.0); cairo_stroke(cr);
    ln(cr, x, y + 18, x + w, y + 18);
    dot(cr, x + 9, y + 9, 3.0, RED);
    dot(cr, x + 19, y + 9, 3.0, YELLOW);
    dot(cr, x + 29, y + 9, 3.0, GREEN);
    cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 16.0);
    set_rgb(cr, GREEN); cairo_move_to(cr, x + 10, y + 44); cairo_show_text(cr, ">_");
    if (blink > 0) { set_rgb(cr, YELLOW); cairo_rectangle(cr, x + 34, y + 32, 9, 13); cairo_fill(cr); }
}

static void speech_bubble(cairo_t *cr, double x, double y, double w, double h) {
    set_rgb(cr, FG); cairo_set_line_width(cr, 1.8);
    rrect_path(cr, x, y, w, h, 5.0); cairo_stroke(cr);
    cairo_move_to(cr, x + 8, y + h); cairo_line_to(cr, x + 2, y + h + 7); cairo_line_to(cr, x + 16, y + h);
    cairo_stroke(cr);
    cairo_set_line_width(cr, 1.4); set_rgb(cr, FG2);
    ln(cr, x + 8, y + 12, x + w - 8, y + 12);
    ln(cr, x + 8, y + h - 10, x + w * 0.6, y + h - 10);
}

static void wireframe_cube(cairo_t *cr, double x, double y, double s, Color c) {
    double h = s * 0.577;
    set_rgb(cr, c); cairo_set_line_width(cr, 1.8);
    hexagon(cr, x, y, s, c, 1.8);
    ln(cr, x, y - h, x, y + h);
    ln(cr, x - s, y - h / 2, x - s, y + h / 2);
    ln(cr, x + s, y - h / 2, x + s, y + h / 2);
}

static void plus_cluster(cairo_t *cr, double x, double y, Color c) {
    int i;
    double pos[3][2] = {{0, 0}, {46, -22}, {28, 30}};
    set_rgb(cr, c); cairo_set_line_width(cr, 2.0);
    for (i = 0; i < 3; i++) {
        double px = x + pos[i][0], py = y + pos[i][1];
        ln(cr, px - 10, py, px + 10, py);
        ln(cr, px, py - 10, px, py + 10);
    }
}

static void shuffle_icon(cairo_t *cr, double x, double y, Color c) {
    set_rgb(cr, c); cairo_set_line_width(cr, 2.0);
    ln(cr, x - 22, y - 10, x + 22, y + 10);
    ln(cr, x - 22, y + 10, x + 22, y - 10);
    arrowhead(cr, x + 22, y + 10, 0.42, 9, c);
    arrowhead(cr, x + 22, y - 10, -0.42, 9, c);
}

static void diamond_warn(cairo_t *cr, double x, double y, Color c) {
    set_rgb(cr, c); cairo_set_line_width(cr, 2.0);
    cairo_move_to(cr, x, y - 20); cairo_line_to(cr, x + 20, y);
    cairo_line_to(cr, x, y + 20); cairo_line_to(cr, x - 20, y);
    cairo_close_path(cr); cairo_stroke(cr);
    cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 18.0);
    cairo_text_extents_t e; cairo_text_extents(cr, "!", &e);
    cairo_move_to(cr, x - e.width / 2 - e.x_bearing, y + e.height / 2);
    cairo_show_text(cr, "!");
}

static void git_tree_icon(cairo_t *cr, double x, double y, Color c) {
    set_rgb(cr, c); cairo_set_line_width(cr, 1.8);
    ln(cr, x - 20, y + 12, x - 4, y - 4);
    ln(cr, x - 4, y - 4, x + 20, y - 4);
    ln(cr, x - 4, y - 4, x - 4, y + 16);
    ring(cr, x - 20, y + 12, 4, c, 1.8);
    ring(cr, x + 20, y - 4, 4, c, 1.8);
    ring(cr, x - 4, y + 16, 4, c, 1.8);
    dot(cr, x - 4, y - 4, 3.5, c);
}

static void merge_icon(cairo_t *cr, double x, double y, Color c) {
    set_rgb(cr, c); cairo_set_line_width(cr, 1.8);
    cairo_move_to(cr, x - 22, y - 12);
    cairo_curve_to(cr, x - 6, y - 12, x - 2, y, x + 22, y);
    cairo_stroke(cr);
    cairo_move_to(cr, x - 22, y + 12);
    cairo_curve_to(cr, x - 6, y + 12, x - 2, y, x + 22, y);
    cairo_stroke(cr);
    dot(cr, x - 22, y - 12, 3.5, c);
    dot(cr, x - 22, y + 12, 3.5, c);
    arrowhead(cr, x + 22, y, 0.0, 7, c);
}

static void keyboard_icon(cairo_t *cr, double x, double y, Color c) {
    int i, j;
    set_rgb(cr, c); cairo_set_line_width(cr, 1.8);
    rrect_path(cr, x, y, 64, 44, 5.0); cairo_stroke(cr);
    for (j = 0; j < 3; j++)
        for (i = 0; i < 7; i++)
            dot(cr, x + 10 + i * 7.5, y + 10 + j * 8, 1.3, c);
    ln(cr, x + 14, y + 36, x + 50, y + 36);
}

/* ---------- frame render ---------- */
cairo_surface_t *tech_wallpaper_render(double t)
{
    double pulse_sin = (sin(t * 2.0 * M_PI) + 1.0) / 2.0;
    double pulse_cos = (cos(t * 2.0 * M_PI) + 1.0) / 2.0;
    double rot = t * 2.0 * M_PI;
    double dash_ph = t * 126.0;

    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, SURFACE_W, SURFACE_H);
    cairo_t *cr = cairo_create(surface);
    /* Scale the authored layout uniformly to the 2560x1440 output surface. */
    cairo_scale(cr, RENDER_SCALE, RENDER_SCALE);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_GOOD);

    /* 1. background */
    set_rgb(cr, BG); cairo_paint(cr);

    /* 2. subtle grid */
    cairo_set_line_width(cr, 0.8);
    set_rgba(cr, GRIDC, 0.45 + 0.15 * pulse_sin);
    int gx, gy;
    for (gx = 0; gx < WIDTH; gx += 50) { cairo_move_to(cr, gx, 0); cairo_line_to(cr, gx, HEIGHT); }
    for (gy = 0; gy < HEIGHT; gy += 50) { cairo_move_to(cr, 0, gy); cairo_line_to(cr, WIDTH, gy); }
    cairo_stroke(cr);

    /* 3. header */
    cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 44.0);
    set_rgb(cr, FG);
    centered_text(cr, "SOFTWARE ENGINEER", WIDTH / 2.0, 95.0);
    cairo_set_font_size(cr, 18.0);
    set_rgb(cr, FG2);
    centered_text(cr, "CODE  •  ARCHITECTURE  •  DEPLOY", WIDTH / 2.0, 128.0);

    /* 4. binary block (top-left) — aligned columns, fading rows */
    cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 13.0);
    {
        int i, j;
        const char *bits[10] = {
            "01001100 11010010 10110101",
            "10010110 01101001 01011010",
            "01100101 10010110 10101100",
            "11011010 01011001 01100101",
            "00101101 10100101 11001010",
            "10010110 01101010 10110110",
            "01011010 10011010 01100101",
            "10110100 01100101 10101011",
            "01001011 11010100 10110101",
            "10110010 01011011 10011010"
        };
        for (i = 0; i < 10; i++) {
            for (j = 0; j < 27; j++) {
                char s[2] = {0, 0};
                s[0] = bits[i][j];
                if (s[0] == ' ' || s[0] == '\0') continue;
                if ((i * 31 + j * 17) % 11 == 0) set_rgb(cr, GRAY); else set_rgb(cr, DIM);
                cairo_move_to(cr, 350 + j * 10.8, 180 + i * 17);
                cairo_show_text(cr, s);
            }
        }
    }

    /* 5. big braces + colored dots (left) */
    cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 72.0);
    set_rgb(cr, AQUA);
    cairo_move_to(cr, 186, 225); cairo_show_text(cr, "{");
    cairo_move_to(cr, 262, 225); cairo_show_text(cr, "}");

    /* 6. hexagon pair with stubs (left) */
    hexagon(cr, 300, 355, 16, FG2, 1.6);
    hexagon(cr, 300, 415, 16, FG2, 1.6);
    cairo_set_line_width(cr, 1.6); set_rgb(cr, FG2);
    ln(cr, 300, 371, 300, 399);
    ln(cr, 316, 355, 338, 355); ln(cr, 316, 415, 338, 415);
    dot(cr, 346, 355, 3.0, YELLOW); dot(cr, 346, 415, 3.0, AQUA);

    /* 7. dotted grids */
    dotgrid(cr, 150, 500, 5, 5, 12, GRAY);
    dotgrid(cr, 70, 860, 5, 5, 12, DIM);
    dotgrid(cr, 1770, 430, 6, 6, 12, GRAY);
    dotgrid(cr, 1810, 760, 5, 5, 12, DIM);

    /* 8. cube with code lines + dashed leader */
    iso_cube(cr, 160, 585, 34, FG2, 1.8);
    cairo_set_line_width(cr, 1.6); set_rgb(cr, GRAY);
    ln(cr, 146, 592, 170, 600); ln(cr, 148, 600, 172, 608); ln(cr, 150, 608, 174, 616);
    marching_dash(cr, dash_ph); set_rgb(cr, DIM);
    cairo_move_to(cr, 205, 590); cairo_line_to(cr, 250, 580); cairo_stroke(cr);
    no_dash(cr);

    /* 9. </> symbol */
    cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 34.0);
    set_rgb(cr, AQUA);
    cairo_move_to(cr, 330, 620); cairo_show_text(cr, "</>");

    /* 10. small rect + braces lower-left */
    set_rgb(cr, GRAY); cairo_set_line_width(cr, 1.5);
    cairo_rectangle(cr, 150, 700, 60, 40); cairo_stroke(cr);
    cairo_set_line_width(cr, 1.2);
    ln(cr, 158, 712, 200, 712); ln(cr, 158, 720, 192, 720); ln(cr, 158, 728, 202, 728);
    cairo_set_font_size(cr, 20.0); set_rgb(cr, FG2);
    cairo_move_to(cr, 226, 728); cairo_show_text(cr, "{ }");

    /* 11. editor window + keyboard */
    editor_window(cr, 755, 290, 135, 96);
    keyboard_icon(cr, 668, 312, FG2);

    /* 12. terminal window (right) */
    terminal_window(cr, 1695, 520, 92, 68, pulse_sin > 0.4 ? 1 : 0);

    /* 13. cloud + dashed drop line + small squares */
    cloud(cr, 1400, 190, 44, FG);
    marching_dash(cr, dash_ph); set_rgb(cr, DIM); cairo_set_line_width(cr, 1.5);
    cairo_move_to(cr, 1400, 235); cairo_line_to(cr, 1400, 320); cairo_stroke(cr);
    no_dash(cr);
    {
        int i;
        for (i = 0; i < 3; i++)
            { set_rgb(cr, FG2); cairo_set_line_width(cr, 1.5);
              cairo_rectangle(cr, 1465 + i * 16, 205, 10, 10); cairo_stroke(cr); }
    }

    /* 14. gears (animated) */
    gear(cr, 1725, 300, 24, rot, FG);
    gear(cr, 775, 700, 20, -rot, GRAY);
    gear(cr, 1690, 800, 26, 2.0 * rot, FG2);

    /* 15. speech bubbles */
    speech_bubble(cr, 1560, 140, 80, 28);
    speech_bubble(cr, 1590, 185, 68, 24);

    /* 16. wireframe cube (globe) */
    wireframe_cube(cr, 1790, 220, 24, AQUA);

    /* 17. cube stack (3) */
    iso_cube(cr, 1660, 400, 30, FG, 1.8);
    iso_cube(cr, 1660, 400 + 46, 30, FG, 1.8);
    iso_cube(cr, 1660, 400 + 92, 30, FG, 1.8);

    /* 18. teal cube cluster (hex arrangement) */
    iso_cube(cr, 1660, 620, 24, AQUA, 1.6);
    iso_cube(cr, 1660 - 26, 660, 24, AQUA, 1.6);
    iso_cube(cr, 1660, 660, 24, AQUA, 1.6);
    iso_cube(cr, 1660 + 26, 660, 24, AQUA, 1.6);
    iso_cube(cr, 1660 - 13, 700, 24, AQUA, 1.6);
    iso_cube(cr, 1660 + 13, 700, 24, AQUA, 1.6);

    /* 19. plus cluster */
    plus_cluster(cr, 1580, 900, FG2);

    /* 20. server stack bottom-left (2D) with LEDs */
    {
        int i;
        for (i = 0; i < 3; i++) {
            double sx = 168, sy = 820 + i * 46;
            set_rgb(cr, FG); cairo_set_line_width(cr, 2.0);
            rrect_path(cr, sx, sy, 115, 38, 4.0); cairo_stroke(cr);
            cairo_set_line_width(cr, 1.2); set_rgb(cr, FG2);
            ln(cr, sx + 8, sy + 27, sx + 106, sy + 27);
            ln(cr, sx + 8, sy + 32, sx + 90, sy + 32);
            double a = (i % 2 == 0) ? pulse_sin : pulse_cos;
            dot(cr, sx + 12, sy + 14, 3.2, GREEN);
            set_rgba(cr, GREEN, 0.15 + 0.85 * a);
            cairo_new_sub_path(cr); cairo_arc(cr, sx + 12, sy + 14, 3.2, 0, 2 * M_PI); cairo_fill(cr);
            dot(cr, sx + 26, sy + 14, 3.2, RED);
            set_rgba(cr, RED, 0.15 + 0.85 * (1 - a));
            cairo_new_sub_path(cr); cairo_arc(cr, sx + 26, sy + 14, 3.2, 0, 2 * M_PI); cairo_fill(cr);
            dot(cr, sx + 40, sy + 14, 3.2, YELLOW);
        }
        marching_dash(cr, dash_ph); set_rgb(cr, DIM); cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, 270, 840); cairo_line_to(cr, 350, 790); cairo_stroke(cr);
        no_dash(cr);
    }

    /* 21. database cylinder + small icons bottom */
    cylinder(cr, 500, 930, 60, 78, AQUA);
    git_tree_icon(cr, 660, 950, AQUA);
    merge_icon(cr, 830, 955, AQUA);

    /* 22. shuffle icon (bottom, between merge icon and racks) */
    shuffle_icon(cr, 1010, 945, FG2);

    /* 23. diamond warning */
    diamond_warn(cr, 340, 935, DANGER);

    /* 24. circuit traces (dense PCB texture) */
    {
        /* left IC: comb + traces to pads */
        comb_conn(cr, 600, 460, 12, 14, -1, FG2);
        double t1[] = {586, 478, 500, 478, 500, 530, 445, 530};
        trace(cr, t1, 4, FG2, 1.8, 1);
        double t2[] = {586, 560, 520, 560, 520, 600, 460, 600};
        trace(cr, t2, 4, FG2, 1.8, 1);
        double t1b[] = {586, 500, 470, 500};
        trace(cr, t1b, 2, FG2, 1.6, 1);

        /* right IC: comb + traces to pads */
        comb_conn(cr, 1268, 500, 12, 14, 1, FG2);
        double t3[] = {1282, 518, 1360, 518, 1360, 490, 1418, 490};
        trace(cr, t3, 4, FG2, 1.6, 1);
        double t4[] = {1282, 588, 1340, 588, 1340, 635, 1400, 635};
        trace(cr, t4, 4, FG2, 1.6, 1);
        double t3b[] = {1282, 540, 1380, 540};
        trace(cr, t3b, 2, GRAY, 1.4, 1);
        double t4b[] = {1282, 610, 1320, 610, 1320, 668, 1390, 668};
        trace(cr, t4b, 3, FG2, 1.4, 0);
        dot(cr, 1390, 668, 3.0, GRAY);

        /* center traces + marching dashed */
        double t5[] = {870, 640, 910, 640, 910, 700, 980, 700};
        trace(cr, t5, 4, FG2, 1.6, 1);
        double t6[] = {870, 760, 1000, 760, 1000, 830, 1050, 830};
        trace(cr, t6, 4, FG2, 1.6, 1);
        double t5b[] = {980, 700, 1040, 700, 1040, 660, 1100, 660};
        trace(cr, t5b, 3, GRAY, 1.4, 1);
        double t6b[] = {1050, 830, 1050, 880, 1120, 880};
        trace(cr, t6b, 3, FG2, 1.4, 0);
        dot(cr, 1120, 880, 3.0, GRAY);
        marching_dash(cr, dash_ph); set_rgb(cr, DIM); cairo_set_line_width(cr, 1.4);
        cairo_move_to(cr, 1075, 640); cairo_line_to(cr, 1075, 720); cairo_stroke(cr);
        no_dash(cr);

        /* PCB bus: IC chip with pin stubs and pads */
        {
            int i;
            set_rgb(cr, FG); cairo_set_line_width(cr, 2.0);
            cairo_rectangle(cr, 915, 738, 110, 56); cairo_stroke(cr);
            cairo_set_line_width(cr, 2.2);
            for (i = 0; i < 5; i++) {
                ln(cr, 915, 748 + i * 11, 902, 748 + i * 11);   /* left pins */
                ln(cr, 1025, 748 + i * 11, 1038, 748 + i * 11); /* right pins */
            }
            dot(cr, 930, 752, 3.0, RED);
            set_rgba(cr, RED, 0.15 + 0.85 * pulse_sin);
            cairo_new_sub_path(cr); cairo_arc(cr, 930, 752, 3.0, 0, 2 * M_PI); cairo_fill(cr);
            dot(cr, 944, 752, 3.0, GREEN);
            cairo_set_line_width(cr, 1.4); set_rgb(cr, FG2);
            ln(cr, 928, 776, 1012, 776);
            ln(cr, 928, 786, 990, 786);
            ln(cr, 955, 748, 955, 786);
            ln(cr, 982, 748, 982, 786);
        }
    }

    /* 25. GIT GRAPH — diagonal trunk + branches */
    {
        int i;
        double trunk[6][2] = {
            {245, 800}, {450, 640}, {695, 545}, {1000, 470}, {1410, 380}, {1660, 235}
        };
        int nt = 6;

        /* trunk */
        set_rgb(cr, FG); cairo_set_line_width(cr, 2.5);
        cairo_move_to(cr, trunk[0][0], trunk[0][1]);
        for (i = 1; i < nt; i++) cairo_line_to(cr, trunk[i][0], trunk[i][1]);
        cairo_stroke(cr);
        dot(cr, trunk[0][0], trunk[0][1], 8, FG);
        dot(cr, trunk[nt-1][0], trunk[nt-1][1], 8, FG);
        for (i = 1; i < nt - 1; i++)
            { halo(cr, trunk[i][0], trunk[i][1], 7 + pulse_sin * 5, FG, 0.18);
              dot(cr, trunk[i][0], trunk[i][1], 5, FG); }
        /* extra mid-trunk commit nodes */
        halo(cr, 860, 505, 7 + pulse_cos * 5, FG, 0.18); dot(cr, 860, 505, 5, FG);
        halo(cr, 1200, 425, 7 + pulse_sin * 5, FG, 0.18); dot(cr, 1200, 425, 5, FG);
        /* purple fork: branch out and rejoin the trunk (merge arc) */
        bez(cr, 860, 505, 890, 552, 950, 560, 1000, 470, PURPLE, 2.0);
        halo(cr, 938, 551, 8 + pulse_cos * 5, PURPLE, 0.16); dot(cr, 938, 551, 6, PURPLE);
        /* red fork: branch out and rejoin further up the trunk */
        bez(cr, 1200, 425, 1245, 460, 1340, 462, 1410, 380, RED, 2.0);
        halo(cr, 1305, 460, 8 + pulse_sin * 5, RED, 0.16); dot(cr, 1305, 460, 6, RED);

        /* bottom-left ring cluster (clean 45-degree graph) */
        {
            double rings[4][2] = {{300, 635}, {345, 700}, {330, 770}, {395, 675}};
            set_rgb(cr, FG2); cairo_set_line_width(cr, 1.6);
            ln(cr, 268, 752, rings[0][0], rings[0][1]);
            ln(cr, rings[0][0], rings[0][1], rings[3][0], rings[3][1]);
            ln(cr, rings[0][0], rings[0][1], rings[1][0], rings[1][1]);
            ln(cr, rings[3][0], rings[3][1], rings[1][0], rings[1][1]);
            ln(cr, rings[1][0], rings[1][1], rings[2][0], rings[2][1]);
            ln(cr, rings[2][0], rings[2][1], 350, 812);
            for (i = 0; i < 4; i++) ring(cr, rings[i][0], rings[i][1], 6, FG2, 1.8);
        }

        /* center commit pair */
        set_rgb(cr, FG); cairo_set_line_width(cr, 2.0);
        ln(cr, 585, 545, 695, 545);
        halo(cr, 585, 545, 8 + pulse_cos * 5, FG, 0.20); dot(cr, 585, 545, 6, FG);
        halo(cr, 695, 545, 8 + pulse_sin * 5, FG, 0.20); dot(cr, 695, 545, 6, FG);

        /* yellow branch (rises) */
        bez(cr, 695, 545, 740, 500, 730, 455, 755, 435, YELLOW, 2.2);
        bez(cr, 755, 435, 790, 418, 815, 408, 845, 405, YELLOW, 2.2);
        halo(cr, 755, 435, 8 + pulse_sin * 5, YELLOW, 0.16); dot(cr, 755, 435, 6, YELLOW);
        halo(cr, 845, 405, 8 + pulse_cos * 5, YELLOW, 0.16); dot(cr, 845, 405, 6, YELLOW);

        /* red branch (flat) */
        set_rgb(cr, RED); cairo_set_line_width(cr, 2.2);
        cairo_move_to(cr, 695, 545);
        cairo_curve_to(cr, 720, 520, 740, 490, 765, 478);
        cairo_stroke(cr);
        ln(cr, 765, 478, 855, 480);
        halo(cr, 765, 478, 8 + pulse_cos * 5, RED, 0.16); dot(cr, 765, 478, 6, RED);
        halo(cr, 855, 480, 8 + pulse_sin * 5, RED, 0.16); dot(cr, 855, 480, 6, RED);

        /* teal branch (descends) */
        bez(cr, 695, 545, 735, 570, 760, 580, 795, 585, AQUA, 2.2);
        bez(cr, 795, 585, 820, 589, 840, 590, 865, 590, AQUA, 2.2);
        halo(cr, 795, 585, 8 + pulse_sin * 5, AQUA, 0.16); dot(cr, 795, 585, 6, AQUA);
        halo(cr, 865, 590, 8 + pulse_cos * 5, AQUA, 0.16); dot(cr, 865, 590, 6, AQUA);

        /* top-right git fan */
        bez(cr, 1410, 380, 1440, 350, 1465, 300, 1490, 258, AQUA, 1.8);
        bez(cr, 1410, 380, 1450, 360, 1490, 325, 1520, 292, AQUA, 1.8);
        bez(cr, 1410, 380, 1455, 370, 1500, 345, 1545, 322, AQUA, 1.8);
        bez(cr, 1410, 380, 1470, 375, 1530, 345, 1590, 302, AQUA, 1.8);
        halo(cr, 1490, 258, 7 + pulse_sin * 5, AQUA, 0.22); dot(cr, 1490, 258, 5, AQUA);
        halo(cr, 1520, 292, 7 + pulse_cos * 5, AQUA, 0.22); dot(cr, 1520, 292, 5, AQUA);
        halo(cr, 1545, 322, 7 + pulse_sin * 5, AQUA, 0.22); dot(cr, 1545, 322, 5, AQUA);
        halo(cr, 1590, 302, 7 + pulse_cos * 5, AQUA, 0.22); dot(cr, 1590, 302, 5, AQUA);
        dot(cr, 1560, 232, 5, FG);
        dot(cr, 1424, 342, 5, FG);
        halo(cr, 1640, 330, 7 + pulse_sin * 5, GREEN, 0.24); dot(cr, 1640, 330, 6, GREEN);

        /* moving packets along trunk */
        for (i = 0; i < nt - 1; i++) {
            double seg = fmod(t + (double)i / (nt - 1), 1.0);
            double px = trunk[i][0] + seg * (trunk[i+1][0] - trunk[i][0]);
            double py = trunk[i][1] + seg * (trunk[i+1][1] - trunk[i][1]);
            set_rgba(cr, YELLOW, 0.65 * (1.0 - seg));
            cairo_new_sub_path(cr); cairo_arc(cr, px, py, 5.5, 0, 2 * M_PI); cairo_fill(cr);
        }
        /* packets along branches (bezier) */
        {
            double px, py;
            double s1 = fmod(t * 1.5, 1.0);
            bez_point(s1, 695, 545, 740, 500, 730, 455, 755, 435, &px, &py);
            set_rgba(cr, YELLOW, 0.8); cairo_new_sub_path(cr);
            cairo_arc(cr, px, py, 4.5, 0, 2 * M_PI); cairo_fill(cr);
            double s2 = fmod(t * 1.5 + 0.5, 1.0);
            bez_point(s2, 695, 545, 735, 570, 760, 580, 795, 585, &px, &py);
            set_rgba(cr, AQUA, 0.8); cairo_new_sub_path(cr);
            cairo_arc(cr, px, py, 4.5, 0, 2 * M_PI); cairo_fill(cr);
            double s3 = fmod(t * 1.2 + 0.3, 1.0);
            bez_point(s3, 1410, 380, 1450, 360, 1490, 325, 1520, 292, &px, &py);
            set_rgba(cr, AQUA, 0.8); cairo_new_sub_path(cr);
            cairo_arc(cr, px, py, 4.0, 0, 2 * M_PI); cairo_fill(cr);
        }
    }

    /* 25b. isometric server racks (bottom-right) — rear rack drawn first, opaque fills */
    {
        double pa = pulse_sin, pb = pulse_cos;
        iso_rack(cr, 1300, 612, 40, 128, FG2, pa, 1 - pa);
        iso_rack(cr, 1235, 655, 46, 145, FG, pa, pb);
        iso_rack(cr, 1365, 655, 46, 145, FG, pb, pa);
        /* dashed diamond hub below */
        marching_dash(cr, dash_ph); set_rgb(cr, DIM); cairo_set_line_width(cr, 1.5);
        cairo_move_to(cr, 1300, 880); cairo_line_to(cr, 1330, 910);
        cairo_line_to(cr, 1300, 940); cairo_line_to(cr, 1270, 910);
        cairo_close_path(cr); cairo_stroke(cr);
        no_dash(cr);
        dot(cr, 1300, 910, 3.5, FG2);
        marching_dash(cr, dash_ph); set_rgb(cr, DIM); cairo_set_line_width(cr, 1.3);
        cairo_move_to(cr, 1310, 905); cairo_line_to(cr, 1520, 720); cairo_stroke(cr);
        no_dash(cr);
    }

    /* 26. terminal texts */
    cairo_select_font_face(cr, "Monospace", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 14.0);
    {
        cairo_text_extents_t e;
        /* top-right block */
        set_rgb(cr, GREEN); cairo_move_to(cr, 1035, 265); cairo_show_text(cr, "$");
        cairo_text_extents(cr, "$", &e);
        set_rgb(cr, FG); cairo_move_to(cr, 1035 + e.x_advance + 8, 265);
        cairo_show_text(cr, "cargo build");
        set_rgb(cr, RED); cairo_move_to(cr, 1035, 287); cairo_show_text(cr, ">");
        cairo_text_extents(cr, ">", &e);
        set_rgb(cr, FG); cairo_move_to(cr, 1035 + e.x_advance + 8, 287);
        cairo_show_text(cr, "git commit -m \"feat: architecture\"");
        set_rgb(cr, GREEN); cairo_move_to(cr, 1035, 309); cairo_show_text(cr, "$");
        cairo_text_extents(cr, "$", &e);
        set_rgb(cr, FG); cairo_move_to(cr, 1035 + e.x_advance + 8, 309);
        cairo_show_text(cr, "docker-compose up -d");

        /* bottom block */
        set_rgb(cr, GREEN); cairo_move_to(cr, 645, 770); cairo_show_text(cr, "$");
        cairo_text_extents(cr, "$", &e);
        set_rgb(cr, FG); cairo_move_to(cr, 645 + e.x_advance + 8, 770);
        cairo_show_text(cr, "cargo build");
        set_rgb(cr, RED); cairo_move_to(cr, 645, 794); cairo_show_text(cr, ">");
        cairo_text_extents(cr, ">", &e);
        set_rgb(cr, FG); cairo_move_to(cr, 645 + e.x_advance + 8, 794);
        cairo_show_text(cr, "git push origin main");
        if (pulse_sin > 0.4) {
            set_rgb(cr, FG);
            cairo_rectangle(cr, 830, 783, 8, 13); cairo_fill(cr);
        }
    }

    /* 27. scattered pads */
    dot(cr, 1035, 175, 3, FG2);
    dot(cr, 985, 355, 3, FG2);
    dot(cr, 930, 390, 3, FG2);
    dot(cr, 760, 430, 3, FG2);
    dot(cr, 790, 215, 2.5, FG2); dot(cr, 800, 215, 2.5, DIM); dot(cr, 810, 215, 2.5, FG2);

    /* 28. bottom-right fill: dot grid + trace group */
    dotgrid(cr, 1440, 570, 5, 5, 12, GRAY);
    {
        double ta[] = {1140, 610, 1180, 610, 1180, 640, 1230, 640};
        trace(cr, ta, 4, GRAY, 1.5, 1);
        double tb[] = {1140, 655, 1210, 655, 1210, 685, 1250, 685};
        trace(cr, tb, 4, GRAY, 1.5, 1);
    }
    /* pads chain bottom-right */
    {
        double tp[] = {1460, 930, 1500, 960, 1500, 990, 1560, 990};
        trace(cr, tp, 4, GRAY, 1.4, 1);
    }

    cairo_destroy(cr);
    return surface;
}