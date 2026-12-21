#ifndef GALAXY_INTERNAL_ICONS_H
#define GALAXY_INTERNAL_ICONS_H

#include "galaxy/galaxy.h"
#include "galaxy/draw.h"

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

/* All internal icons are Cairo path renderers (resolution independent:
 * they cairo_scale a 16-unit design grid to the requested size) drawing
 * through the shared panel canvas (Common/draw.c). */
void icon_bitmap_draw(Window w, int x, int y, int size,
                      const InternalIconBitmap *bitmap, GalaxyColor color);
void icon_strokes_draw(Window w, int x, int y, int size, GalaxyColor color,
                       double stroke_width,
                       const IconStrokeSegment *segments, int count);
void icon_grid_draw(Window w, int x, int y, int size, GalaxyColor color);
void icon_launcher_draw(Window w, int x, int y, int size, int radius);
void icon_speaker_draw(Window w, int x, int y, bool muted);
void icon_speaker_draw_ink(Window w, int x, int y, bool muted,
                           GalaxyColor color);
void icon_battery_draw(Window w, int x, int y, int width, int height,
                       int capacity, GalaxyColor outline, GalaxyColor fill);
void icon_fallback_draw(Window w, int x, int y, int size, unsigned index,
                        const char *name);
void icon_gear_draw(Window w, int x, int y, int size, GalaxyColor color);
void icon_session_draw(Window w, int x, int y, int size, GalaxyColor color);
void icon_sleep_draw(Window w, int x, int y, int size, GalaxyColor color);
void icon_logout_draw(Window w, int x, int y, int size, GalaxyColor color);
void icon_shutdown_draw(Window w, int x, int y, int size, GalaxyColor color);
void icon_restart_draw(Window w, int x, int y, int size, GalaxyColor color);

#endif
