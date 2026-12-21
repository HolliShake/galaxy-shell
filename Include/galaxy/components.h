/*
 * components.h — reusable Material controls for GalaxyShell windows.
 *
 * The widgets follow Material 3 (state layers, corner scale, leading
 * checkmarks) rendered on the Gruvbox dark palette, with the shell's
 * macOS/Hyprland aesthetic: square semi-rounded buttons (w = h) and
 * frosted glass callers.  Components draw into a caller-owned X window
 * using the shared semantic palette.  Their geometry and pointer
 * coordinates are local to that window; option arrays and strings are
 * borrowed, and the caller owns widget state, event routing and redraw
 * scheduling.  Draw popup widgets after content they should overlay.
 */
#ifndef GALAXY_COMPONENTS_H
#define GALAXY_COMPONENTS_H

#include "galaxy/galaxy.h"

typedef enum {
    GALAXY_BUTTON_FILLED,
    GALAXY_BUTTON_PRIMARY,
    GALAXY_BUTTON_TONAL,
    GALAXY_BUTTON_OUTLINED,
    GALAXY_BUTTON_TEXT
} GalaxyButtonVariant;

typedef struct {
    int x, y, w, h;
    int radius;
    const char *label;
    GalaxyButtonVariant variant;
    bool disabled;
    bool hovered;
    bool pressed;
} GalaxyButton;

void galaxy_button_draw(Window window, const GalaxyButton *button);
bool galaxy_button_hit(const GalaxyButton *button, int x, int y);
/* Square semi-rounded button (width = height, corner = h/4 clamped to
 * 4..10px — the macOS/Hyprland "squircle" control look): sizes the
 * button for <label>, centered at (cx, cy).  Longer labels grow the
 * square; re-label with galaxy_button_set_label() to keep a footprint
 * laid out for the original text.  Meant for icon-style controls
 * (steppers, small actions); text action buttons stay RECTANGULAR —
 * fixed height, label-width, and get the same semi-rounded corner
 * by default from galaxy_button_draw(). */
bool galaxy_button_init_square(GalaxyButton *button, int cx, int cy,
                               const char *label,
                               GalaxyButtonVariant variant);
/* Re-label a button without changing its geometry. */
void galaxy_button_set_label(GalaxyButton *button, const char *label);

typedef struct {
    int x, y, w, h;
    bool active;
} GalaxyToggle;

void galaxy_toggle_draw(Window window, const GalaxyToggle *toggle);
bool galaxy_toggle_hit(const GalaxyToggle *toggle, int x, int y);

#define GALAXY_STEPPER_VALUE_MAX 64

typedef struct {
    int x, y, w, h;
    char value[GALAXY_STEPPER_VALUE_MAX];
} GalaxyStepper;

bool galaxy_stepper_init(GalaxyStepper *stepper, int right, int y, int h,
                         const char *value);
void galaxy_stepper_draw(Window window, const GalaxyStepper *stepper);
/* Returns -1 for decrement, +1 for increment, and 0 outside either button. */
int galaxy_stepper_hit(const GalaxyStepper *stepper, int x, int y);

typedef struct {
    int x, y, w, h;
    const char *const *options;
    size_t option_count;
    size_t selected;
} GalaxyChoiceGroup;

bool galaxy_choice_group_init(GalaxyChoiceGroup *group, int right, int y, int h,
                              const char *const *options, size_t option_count,
                              size_t selected);
/* Total chip width for <options> (pads and gaps included), -1 when it
 * cannot be measured — decide whether a group fits beside its label
 * before laying it out. */
int galaxy_choice_group_measure(const char *const *options,
                                 size_t option_count);
/* The left-anchored variant: the group starts at <x> (a line of its
 * own) instead of ending at <right>. */
bool galaxy_choice_group_init_left(GalaxyChoiceGroup *group, int x, int y,
                                    int h, const char *const *options,
                                    size_t option_count, size_t selected);
void galaxy_choice_group_draw(Window window, const GalaxyChoiceGroup *group);
bool galaxy_choice_group_hit(const GalaxyChoiceGroup *group, int x, int y,
                             size_t *selected);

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
bool galaxy_combobox_key(GalaxyComboBox *combo, const GalaxyKeyEvent *event);

#endif
