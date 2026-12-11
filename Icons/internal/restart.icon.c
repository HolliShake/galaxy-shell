/*
 * restart.icon.c — circular restart arrow for the session menu.
 */
#include "icons.h"
#include <math.h>

void icon_restart_draw(Window w, int x, int y, int size, GalaxyColor color)
{
    enum { ARC_SEGMENTS = 12 };
    IconStrokeSegment arc[ARC_SEGMENTS + 2];
    for (int i = 0; i < ARC_SEGMENTS; i++) {
        double a1 = (-45.0 + i * 270.0 / ARC_SEGMENTS) *
                    0.017453292519943295;
        double a2 = (-45.0 + (i + 1) * 270.0 / ARC_SEGMENTS) *
                    0.017453292519943295;
        arc[i] = (IconStrokeSegment){
            8.0 + 5.0 * cos(a1), 8.0 + 5.0 * sin(a1),
            8.0 + 5.0 * cos(a2), 8.0 + 5.0 * sin(a2)
        };
    }
    arc[ARC_SEGMENTS] = (IconStrokeSegment){ 8.0, 3.0, 13.0, 3.0 };
    arc[ARC_SEGMENTS + 1] = (IconStrokeSegment){ 13.0, 3.0, 13.0, 8.0 };
    icon_strokes_draw(w, x, y, size, color, 1.8, arc, ARC_SEGMENTS + 2);
}
