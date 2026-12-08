/*
 * vector.icon.c — antialiased line primitives for small procedural icons.
 */
#include "icons.h"
#include <math.h>

static XPointFixed vector_point(double x, double y)
{
    return (XPointFixed){ XDoubleToFixed(x), XDoubleToFixed(y) };
}

static int vector_cap(XTriangle *triangles, int index,
                      double x, double y, double radius)
{
    enum { CAP_SEGMENTS = 12 };
    XPointFixed center = vector_point(x, y);
    for (int i = 0; i < CAP_SEGMENTS; i++) {
        double a1 = 2.0 * M_PI * i / CAP_SEGMENTS;
        double a2 = 2.0 * M_PI * (i + 1) / CAP_SEGMENTS;
        XPointFixed p1 = vector_point(x + radius * cos(a1),
                                      y + radius * sin(a1));
        XPointFixed p2 = vector_point(x + radius * cos(a2),
                                      y + radius * sin(a2));
        triangles[index++] = (XTriangle){ center, p1, p2 };
    }
    return index;
}

void icon_strokes_draw(Window w, int x, int y, int size, XRenderColor color,
                       double stroke_width,
                       const IconStrokeSegment *segments, int count)
{
    enum { MAX_STROKES = 32 };
    enum { CAP_SEGMENTS = 12 };
    if (size < 1 || stroke_width <= 0.0 || !segments ||
            count < 1 || count > MAX_STROKES)
        return;

    Picture dst = win_pic(w);
    XRenderPictFormat *mask =
        XRenderFindStandardFormat(dpy, PictStandardARGB32);
    Picture src = XRenderCreateSolidFill(dpy, &color);
    if (!dst || !mask || !src) {
        if (src)
            XRenderFreePicture(dpy, src);
        return;
    }

    XTriangle triangles[MAX_STROKES * (2 + 2 * CAP_SEGMENTS)];
    int triangle_count = 0;
    double scale = (double)size / 16.0;
    double half_width = stroke_width * scale / 2.0;

    for (int i = 0; i < count; i++) {
        double x1 = segments[i].x1 * scale;
        double y1 = segments[i].y1 * scale;
        double x2 = segments[i].x2 * scale;
        double y2 = segments[i].y2 * scale;
        double dx = x2 - x1;
        double dy = y2 - y1;
        double length = hypot(dx, dy);
        if (length < 0.001)
            continue;

        double cap_x1 = x + x1;
        double cap_y1 = y + y1;
        double cap_x2 = x + x2;
        double cap_y2 = y + y2;
        double ux = dx / length;
        double uy = dy / length;
        double nx = -uy * half_width;
        double ny = ux * half_width;
        x1 -= ux * half_width;
        y1 -= uy * half_width;
        x2 += ux * half_width;
        y2 += uy * half_width;

        XPointFixed a = vector_point(x + x1 + nx, y + y1 + ny);
        XPointFixed b = vector_point(x + x2 + nx, y + y2 + ny);
        XPointFixed c = vector_point(x + x2 - nx, y + y2 - ny);
        XPointFixed d = vector_point(x + x1 - nx, y + y1 - ny);
        triangles[triangle_count++] = (XTriangle){ a, b, c };
        triangles[triangle_count++] = (XTriangle){ a, c, d };
        triangle_count = vector_cap(triangles, triangle_count,
                                    cap_x1, cap_y1, half_width);
        triangle_count = vector_cap(triangles, triangle_count,
                                    cap_x2, cap_y2, half_width);
    }

    if (triangle_count)
        XRenderCompositeTriangles(dpy, PictOpOver, src, dst, mask,
                                  0, 0, triangles, triangle_count);
    XRenderFreePicture(dpy, src);
}
