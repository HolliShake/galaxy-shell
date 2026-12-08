/*
 * logout.icon.c — clean doorway and exiting-arrow line icon.
 */
#include "icons.h"

static const IconStrokeSegment s_logout_strokes[] = {
    {  3.0,  2.5,  3.0, 13.5 },
    {  3.0,  2.5,  9.5,  2.5 },
    {  3.0, 13.5,  9.5, 13.5 },
    {  5.0,  8.0, 13.0,  8.0 },
    { 10.0,  5.0, 13.0,  8.0 },
    { 10.0, 11.0, 13.0,  8.0 }
};

void icon_logout_draw(Window w, int x, int y, int size, XRenderColor color)
{
    icon_strokes_draw(w, x, y, size, color, 1.8,
                      s_logout_strokes,
                      sizeof s_logout_strokes / sizeof s_logout_strokes[0]);
}
