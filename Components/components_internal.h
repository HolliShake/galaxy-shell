/*
 * components_internal.h — private shared helpers for Components/.
 */
#ifndef GALAXY_COMPONENTS_INTERNAL_H
#define GALAXY_COMPONENTS_INTERNAL_H

#include "galaxy/components.h"
#include "galaxy/cairo_draw.h"

enum { COMPONENT_MENU_GAP = 4, COMPONENT_MENU_PAD = 4 };

/* Material 3 corner scale (dp): extra-small 4, small 8, medium 12,
 * large 16 — pills use half the height. */
enum {
    COMPONENT_CORNER_XS = 4,
    COMPONENT_CORNER_S  = 8,
    COMPONENT_CORNER_M  = 12,
    COMPONENT_CORNER_L  = 16,
};

bool component_inside(int x, int y, int rx, int ry, int rw, int rh);
int component_shape_radius(int h);
/* The square-control corner: side/4 clamped to 4..10px — the macOS/
 * Hyprland semi-rounded look every square button and icon button
 * uses. */
int component_square_radius(int side);
int component_text_baseline(GFont *font, int y, int h);
/* M3 state layer: <base> surface with an on-color scrim at the given
 * opacity (hover ~8%, press ~12% in M3; biased up for the dark theme).
 * Inputs are premultiplied XRenderColors, so a component-wise max
 * keeps both colors visible without double-darkening. */
XRenderColor component_state_layer(XRenderColor base, XRenderColor on,
                                   int alpha);
/* M3 disabled content opacity: on-colors go to 38%. */
XRenderColor component_disabled(XRenderColor color);
/* A leading M3 checkmark (selected menu rows, filter chips). */
void component_draw_checkmark(cairo_t *context, double cx, double cy,
                              double size, XRenderColor color);
void component_draw_label(Window window, const char *text, int x, int y,
                          int w, int h, XRenderColor color);
void component_draw_label_font(Window window, GFont *font, const char *text,
                               int x, int y, int w, int h, XRenderColor color);
void component_draw_chevron(cairo_t *context, double center_x, double center_y,
                            double size, bool up, XRenderColor color);
bool component_options_valid(const char *const *options, size_t count, int row_h);
bool component_combo_matches(const GalaxyComboBox *combo, size_t index);
size_t component_combo_match_count(const GalaxyComboBox *combo);
size_t component_combo_match_at(const GalaxyComboBox *combo, size_t row);
void component_combo_choose(GalaxyComboBox *combo, size_t index);

#endif
