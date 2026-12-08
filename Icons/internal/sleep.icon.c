/*
 * sleep.icon.c — smooth crescent-and-sparkle glyph for the session menu.
 */
#include "icons.h"
#include <math.h>

void icon_sleep_draw(Window w, int x, int y, int size, XRenderColor color)
{
    enum { ARC_SEGMENTS = 16 };
    IconStrokeSegment arc[ARC_SEGMENTS];
    for (int i = 0; i < ARC_SEGMENTS; i++) {
        double a1 = (-55.0 - i * 250.0 / ARC_SEGMENTS) *
                    0.017453292519943295;
        double a2 = (-55.0 - (i + 1) * 250.0 / ARC_SEGMENTS) *
                    0.017453292519943295;
        arc[i] = (IconStrokeSegment){
            8.0 + 5.2 * cos(a1), 8.0 + 5.2 * sin(a1),
            8.0 + 5.2 * cos(a2), 8.0 + 5.2 * sin(a2)
        };
    }
    icon_strokes_draw(w, x, y, size, color, 3.2, arc, ARC_SEGMENTS);

    int sparkle_x = x + 14 * size / 16;
    int sparkle_y = y + 6 * size / 16;
    int sparkle_size = size >= 12 ? 2 : 1;
    win_diamond(w, sparkle_x, sparkle_y, sparkle_size, color);
}
