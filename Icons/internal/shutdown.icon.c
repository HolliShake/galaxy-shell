/*
 * shutdown.icon.c — smooth power-symbol line icon for the session menu.
 */
#include "icons.h"

static const IconStrokeSegment s_shutdown_strokes[] = {
    {  8.0,  1.5,  8.0,  7.2 },
    { 11.7,  4.3, 12.5,  5.2 },
    { 12.5,  5.2, 13.0,  6.7 },
    { 13.0,  6.7, 13.0,  8.3 },
    { 13.0,  8.3, 12.4, 10.0 },
    { 12.4, 10.0, 11.2, 11.5 },
    { 11.2, 11.5,  9.7, 12.4 },
    {  9.7, 12.4,  8.0, 12.7 },
    {  8.0, 12.7,  6.3, 12.4 },
    {  6.3, 12.4,  4.8, 11.5 },
    {  4.8, 11.5,  3.6, 10.0 },
    {  3.6, 10.0,  3.0,  8.3 },
    {  3.0,  8.3,  3.0,  6.7 },
    {  3.0,  6.7,  3.5,  5.2 },
    {  3.5,  5.2,  4.3,  4.3 }
};

void icon_shutdown_draw(Window w, int x, int y, int size, XRenderColor color)
{
    icon_strokes_draw(w, x, y, size, color, 2.0,
                      s_shutdown_strokes,
                      sizeof s_shutdown_strokes / sizeof s_shutdown_strokes[0]);
}
