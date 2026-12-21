/*
 * components-stub.c — display-side stubs for check-comp.  The test
 * exercises the geometry / state logic of Components/, never the
 * painting, so the draw/font/palette seam gets no-op answers here
 * (the same mock approach as mock-polkit.c / mock-networkmanager.c).
 * text_width returns strlen(label)*8: a stable, font-independent
 * metric the tests rely on.
 */
#include "galaxy/galaxy.h"
#include "galaxy/cairo_draw.h"
#include <string.h>

XRenderColor pal(PalId id)
{
    (void)id;
    return (XRenderColor){ .red = 0xffff, .green = 0xffff,
                           .blue = 0xffff, .alpha = 0xffff };
}

XRenderColor pal_alpha(PalId id, int a)
{
    (void)id;
    return (XRenderColor){ .red = 0xffff, .green = 0xffff,
                           .blue = 0xffff, .alpha = (unsigned short)a };
}

XRenderColor pal_icon_fallback(unsigned int index)
{
    (void)index;
    return (XRenderColor){0};
}

GFont *font_get(enum GalaxyFont id)
{
    (void)id;
    return (GFont *)(uintptr_t)1;      /* non-NULL: a "real" font */
}

int font_height(GFont *f)  { (void)f; return 16; }
int font_ascent(GFont *f)  { (void)f; return 13; }

int text_width(GFont *f, const char *s)
{
    (void)f;
    return s ? (int)strlen(s) * 8 : 0;
}

void draw_text(Window w, GFont *f, int x, int y, const char *s,
               XRenderColor c)
{
    (void)w; (void)f; (void)x; (void)y; (void)s; (void)c;
}

bool galaxy_cairo_begin(GalaxyCairo *canvas, GWindow window)
{
    (void)canvas; (void)window;
    return false;                     /* the test never paints */
}

void galaxy_cairo_end(GalaxyCairo *canvas) { (void)canvas; }

void galaxy_cairo_source(cairo_t *context, XRenderColor color)
{
    (void)context; (void)color;
}

void galaxy_cairo_rounded_path(cairo_t *context, double x, double y,
                               double width, double height, double radius)
{
    (void)context; (void)x; (void)y; (void)width; (void)height;
    (void)radius;
}

void galaxy_cairo_fill_rounded(cairo_t *context, XRenderColor color,
                               double x, double y, double width,
                               double height, double radius)
{
    (void)context; (void)color; (void)x; (void)y; (void)width;
    (void)height; (void)radius;
}

void galaxy_cairo_stroke_rounded(cairo_t *context, XRenderColor color,
                                 double x, double y, double width,
                                 double height, double radius,
                                 double line_width)
{
    (void)context; (void)color; (void)x; (void)y; (void)width;
    (void)height; (void)radius; (void)line_width;
}
