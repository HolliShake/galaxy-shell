/*
 * session.c — the panel's session-menu button.
 */
#include "applets.h"
#include "../Icons/internal/icons.h"

static int s_hit_x, s_hit_w;

int applet_session_width(void)
{
    return 34;
}

int applet_session_draw(Window w, int x)
{
    int height = panel_height();
    int button_y = (height - 24) / 2;
    win_panel_module(w, x, button_y, applet_session_width(), 24, PAL_PRIMARY);

    int icon_size = 16;
    icon_session_draw(w, x + (applet_session_width() - icon_size) / 2,
                      (height - icon_size) / 2, icon_size, pal(PAL_TEXT));

    s_hit_x = x - 4;
    s_hit_w = applet_session_width() + 8;
    return x + applet_session_width();
}

bool applet_session_hit(int px)
{
    return px >= s_hit_x && px < s_hit_x + s_hit_w;
}

void applet_session_click(void)
{
    session_menu_toggle(s_hit_x, s_hit_w);
}
