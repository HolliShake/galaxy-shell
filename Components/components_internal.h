/*
 * components_internal.h — private shared helpers for Components/.
 */
#ifndef GALAXY_COMPONENTS_INTERNAL_H
#define GALAXY_COMPONENTS_INTERNAL_H

#include "galaxy/components.h"
#include "galaxy/cairo_draw.h"

enum { COMPONENT_MENU_GAP = 4, COMPONENT_MENU_PAD = 4 };

bool component_inside(int x, int y, int rx, int ry, int rw, int rh);
int component_shape_radius(int h);
int component_text_baseline(XftFont *font, int y, int h);
void component_draw_label(Window window, const char *text, int x, int y,
                          int w, int h, XRenderColor color);
void component_draw_label_font(Window window, XftFont *font, const char *text,
                               int x, int y, int w, int h, XRenderColor color);
void component_draw_chevron(cairo_t *context, double center_x, double center_y,
                            double size, bool up, XRenderColor color);
bool component_options_valid(const char *const *options, size_t count, int row_h);
bool component_combo_matches(const GalaxyComboBox *combo, size_t index);
size_t component_combo_match_count(const GalaxyComboBox *combo);
size_t component_combo_match_at(const GalaxyComboBox *combo, size_t row);
void component_combo_choose(GalaxyComboBox *combo, size_t index);

#endif
