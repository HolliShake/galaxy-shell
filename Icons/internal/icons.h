#ifndef GALAXY_INTERNAL_ICONS_H
#define GALAXY_INTERNAL_ICONS_H

#include "galaxy/galaxy.h"
#include "galaxy/cairo_draw.h"

typedef struct {
    int width;
    int height;
    const unsigned short *rows;
} InternalIconBitmap;

typedef struct {
    double x1;
    double y1;
    double x2;
    double y2;
} IconStrokeSegment;

void icon_bitmap_draw(Window w, int x, int y, int size,
                      const InternalIconBitmap *bitmap, XRenderColor color);
void icon_strokes_draw(Window w, int x, int y, int size, XRenderColor color,
                       double stroke_width,
                       const IconStrokeSegment *segments, int count);
void icon_grid_draw(Window w, int x, int y, int size, XRenderColor color);
void icon_launcher_draw(Window w, int x, int y, int size, int radius);
void icon_speaker_draw(Window w, int x, int y, bool muted);
void icon_battery_draw(Window w, int x, int y, int width, int height,
                       int capacity, XRenderColor outline, XRenderColor fill);
void icon_fallback_draw(Window w, int x, int y, int size, unsigned index,
                        const char *name);
void icon_session_draw(Window w, int x, int y, int size, XRenderColor color);
void icon_sleep_draw(Window w, int x, int y, int size, XRenderColor color);
void icon_logout_draw(Window w, int x, int y, int size, XRenderColor color);
void icon_shutdown_draw(Window w, int x, int y, int size, XRenderColor color);

#endif
