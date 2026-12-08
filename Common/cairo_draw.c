/*
 * cairo_draw.c — cached Cairo Xlib surfaces and shared control geometry.
 */
#include "galaxy/cairo_draw.h"
#include <math.h>

enum { CAIRO_SURFACE_CACHE_SIZE = 64 };

typedef struct {
    Window window;
    Visual *visual;
    cairo_surface_t *surface;
    cairo_t *context;
    int width;
    int height;
    unsigned long last_used;
} CairoSurfaceEntry;

static CairoSurfaceEntry s_surfaces[CAIRO_SURFACE_CACHE_SIZE];
static unsigned long s_use_clock;

static void surface_entry_clear(CairoSurfaceEntry *entry)
{
    if (entry->context)
        cairo_destroy(entry->context);
    if (entry->surface)
        cairo_surface_destroy(entry->surface);
    *entry = (CairoSurfaceEntry){0};
}

static CairoSurfaceEntry *surface_entry_find(Window window)
{
    for (int i = 0; i < CAIRO_SURFACE_CACHE_SIZE; i++)
        if (s_surfaces[i].window == window)
            return &s_surfaces[i];
    return nullptr;
}

static CairoSurfaceEntry *surface_entry_create(Window window)
{
    XWindowAttributes attributes;
    if (!XGetWindowAttributes(dpy, window, &attributes)) {
        fprintf(stderr, GALAXY_NAME
                ": Cairo could not query window 0x%lx\n", window);
        return nullptr;
    }

    CairoSurfaceEntry *entry = nullptr;
    for (int i = 0; i < CAIRO_SURFACE_CACHE_SIZE; i++) {
        if (!s_surfaces[i].window) {
            entry = &s_surfaces[i];
            break;
        }
    }
    if (!entry) {
        entry = &s_surfaces[0];
        for (int i = 1; i < CAIRO_SURFACE_CACHE_SIZE; i++)
            if (s_surfaces[i].last_used < entry->last_used)
                entry = &s_surfaces[i];
        surface_entry_clear(entry);
    }

    cairo_surface_t *surface = cairo_xlib_surface_create(
        dpy, window, attributes.visual, attributes.width, attributes.height);
    cairo_status_t status = cairo_surface_status(surface);
    if (status != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, GALAXY_NAME ": Cairo surface creation failed: %s\n",
                cairo_status_to_string(status));
        cairo_surface_destroy(surface);
        return nullptr;
    }

    cairo_t *context = cairo_create(surface);
    status = cairo_status(context);
    if (status != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, GALAXY_NAME ": Cairo context creation failed: %s\n",
                cairo_status_to_string(status));
        cairo_destroy(context);
        cairo_surface_destroy(surface);
        return nullptr;
    }

    *entry = (CairoSurfaceEntry){
        .window = window,
        .visual = attributes.visual,
        .surface = surface,
        .context = context,
        .width = attributes.width,
        .height = attributes.height,
    };
    return entry;
}

bool galaxy_cairo_begin(GalaxyCairo *canvas, Window window)
{
    if (!canvas || !dpy || window == None)
        return false;
    *canvas = (GalaxyCairo){0};

    CairoSurfaceEntry *entry = surface_entry_find(window);
    if (!entry)
        entry = surface_entry_create(window);
    if (!entry)
        return false;

    entry->last_used = ++s_use_clock;
    cairo_surface_mark_dirty(entry->surface);
    cairo_save(entry->context);
    cairo_identity_matrix(entry->context);
    cairo_new_path(entry->context);
    cairo_set_operator(entry->context, CAIRO_OPERATOR_OVER);
    cairo_set_antialias(entry->context, CAIRO_ANTIALIAS_BEST);
    cairo_set_line_cap(entry->context, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(entry->context, CAIRO_LINE_JOIN_ROUND);

    canvas->surface = entry->surface;
    canvas->context = entry->context;
    canvas->window = window;
    return true;
}

void galaxy_cairo_end(GalaxyCairo *canvas)
{
    if (!canvas || !canvas->context || !canvas->surface)
        return;

    cairo_new_path(canvas->context);
    cairo_restore(canvas->context);
    cairo_surface_flush(canvas->surface);
    cairo_status_t status = cairo_status(canvas->context);
    if (status != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, GALAXY_NAME ": Cairo drawing failed: %s\n",
                cairo_status_to_string(status));
        galaxy_cairo_forget(canvas->window);
    }
    *canvas = (GalaxyCairo){0};
}

void galaxy_cairo_resize(Window window, int width, int height)
{
    CairoSurfaceEntry *entry = surface_entry_find(window);
    if (!entry || width < 1 || height < 1 ||
            (entry->width == width && entry->height == height))
        return;

    cairo_xlib_surface_set_size(entry->surface, width, height);
    entry->width = width;
    entry->height = height;
}

void galaxy_cairo_forget(Window window)
{
    CairoSurfaceEntry *entry = surface_entry_find(window);
    if (entry)
        surface_entry_clear(entry);
}

void galaxy_cairo_source(cairo_t *context, XRenderColor color)
{
    double alpha = color.alpha / 65535.0;
    if (alpha <= 0.0) {
        cairo_set_source_rgba(context, 0.0, 0.0, 0.0, 0.0);
        return;
    }

    double red = color.red / (double)color.alpha;
    double green = color.green / (double)color.alpha;
    double blue = color.blue / (double)color.alpha;
    cairo_set_source_rgba(context, fmin(red, 1.0), fmin(green, 1.0),
                          fmin(blue, 1.0), alpha);
}

void galaxy_cairo_rounded_path(cairo_t *context, double x, double y,
                               double width, double height, double radius)
{
    if (width <= 0.0 || height <= 0.0)
        return;
    double max_radius = fmin(width, height) / 2.0;
    if (radius < 0.0)
        radius = 0.0;
    if (radius > max_radius)
        radius = max_radius;
    if (radius == 0.0) {
        cairo_rectangle(context, x, y, width, height);
        return;
    }

    const double half_pi = 1.57079632679489661923;
    cairo_new_sub_path(context);
    cairo_arc(context, x + width - radius, y + radius,
              radius, -half_pi, 0.0);
    cairo_arc(context, x + width - radius, y + height - radius,
              radius, 0.0, half_pi);
    cairo_arc(context, x + radius, y + height - radius,
              radius, half_pi, 2.0 * half_pi);
    cairo_arc(context, x + radius, y + radius,
              radius, 2.0 * half_pi, 3.0 * half_pi);
    cairo_close_path(context);
}

void galaxy_cairo_fill_rounded(cairo_t *context, XRenderColor color,
                               double x, double y, double width, double height,
                               double radius)
{
    if (color.alpha == 0 || width <= 0.0 || height <= 0.0)
        return;
    galaxy_cairo_rounded_path(context, x, y, width, height, radius);
    galaxy_cairo_source(context, color);
    cairo_fill(context);
}

void galaxy_cairo_stroke_rounded(cairo_t *context, XRenderColor color,
                                 double x, double y, double width, double height,
                                 double radius, double line_width)
{
    if (color.alpha == 0 || width <= 0.0 || height <= 0.0 ||
            line_width <= 0.0)
        return;
    double inset = line_width / 2.0;
    galaxy_cairo_rounded_path(context, x + inset, y + inset,
                              width - line_width, height - line_width,
                              radius - inset);
    galaxy_cairo_source(context, color);
    cairo_set_line_width(context, line_width);
    cairo_stroke(context);
}
