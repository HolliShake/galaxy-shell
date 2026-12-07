/*
 * components.h — reusable Material controls for GalaxyShell windows.
 *
 * Components draw into a caller-owned X window. Their geometry and
 * pointer coordinates are local to that window; option arrays and strings
 * are borrowed, and the caller owns widget state, event routing and redraw
 * scheduling. Draw popup widgets after content they should overlay.
 */
#ifndef GALAXY_COMPONENTS_H
#define GALAXY_COMPONENTS_H

#include "galaxy/galaxy.h"

typedef enum {
    GALAXY_BUTTON_FILLED,
    GALAXY_BUTTON_TONAL,
    GALAXY_BUTTON_OUTLINED,
    GALAXY_BUTTON_TEXT
} GalaxyButtonVariant;

typedef struct {
    int x, y, w, h;
    const char *label;
    GalaxyButtonVariant variant;
    bool disabled;
    bool hovered;
    bool pressed;
} GalaxyButton;

void galaxy_button_draw(Window window, const GalaxyButton *button);
bool galaxy_button_hit(const GalaxyButton *button, int x, int y);

typedef struct {
    int x, y, w, h;
    const char *const *options;
    size_t option_count;
    size_t selected;
    size_t hovered;
    bool open;
} GalaxySelect;

bool galaxy_select_init(GalaxySelect *select, int x, int y, int w, int h,
                        const char *const *options, size_t option_count,
                        size_t selected);
void galaxy_select_draw(Window window, const GalaxySelect *select);
bool galaxy_select_pointer(GalaxySelect *select, int x, int y);

#define GALAXY_COMPONENT_TEXT_MAX 128

typedef struct {
    int x, y, w, h;
    const char *const *options;
    size_t option_count;
    size_t selected;
    size_t hovered;
    bool open;
    char text[GALAXY_COMPONENT_TEXT_MAX];
    char placeholder[GALAXY_COMPONENT_TEXT_MAX];
} GalaxyComboBox;

bool galaxy_combobox_init(GalaxyComboBox *combo, int x, int y, int w, int h,
                          const char *const *options, size_t option_count,
                          const char *placeholder);
void galaxy_combobox_set_text(GalaxyComboBox *combo, const char *text);
void galaxy_combobox_draw(Window window, const GalaxyComboBox *combo);
bool galaxy_combobox_pointer(GalaxyComboBox *combo, int x, int y);
bool galaxy_combobox_key(GalaxyComboBox *combo, XKeyEvent *event);

#endif
