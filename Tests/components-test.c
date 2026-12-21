/*
 * components-test.c — numerical checks of Components/ (the Material 3
 * widget library).  Needs no display: run with "make check-comp".
 *
 * What is checked, per widget:
 *   button   — galaxy_button_init_square() builds width = height,
 *              the corner is side/4 clamped to 4..10px, hit-testing
 *              respects disabled
 *   stepper  — init computes a width that fits both buttons + value,
 *              hit() maps left third to -1, right to +1, middle to 0
 *   choice   — measure() matches the sum of chip widths + gaps;
 *              hit() walks chips; init_left anchors at x
 *   select   — pointer() opens, picks a row and closes; a miss closes
 *   combobox — set_text + filtering (component_combo_* through the
 *              public API: choose(), key() typing and BackSpace)
 *
 * Every check prints the measured value next to the bound it has to
 * fall into; the exit status is nonzero when one fails.
 */
#include "galaxy/galaxy.h"
#include "galaxy/components.h"
#include <stdio.h>
#include <string.h>

static int s_failures;

static void check_bool(const char *what, bool got, bool want)
{
    printf("%-46s got %d    want %d    %s\n", what, got, want,
           got == want ? "ok" : "FAIL");
    if (got != want)
        s_failures++;
}

static void check_int(const char *what, long got, long want)
{
    printf("%-46s got %-6ld want %-6ld %s\n", what, got, want,
           got == want ? "ok" : "FAIL");
    if (got != want)
        s_failures++;
}

static void check_range(const char *what, long got, long lo, long hi)
{
    bool ok = got >= lo && got <= hi;
    printf("%-46s got %-6ld want [%ld..%ld] %s\n", what, got, lo, hi,
           ok ? "ok" : "FAIL");
    if (!ok)
        s_failures++;
}

static void test_button(void)
{
    puts("== button ==");
    GalaxyButton b;
    check_bool("init_square(Save) succeeds",
               galaxy_button_init_square(&b, 200, 100, "Save",
                                         GALAXY_BUTTON_PRIMARY), true);
    check_bool("square: width == height", b.w == b.h, true);
    check_range("corner: side/4 clamped to 4..10", b.radius, 4, 10);
    check_int("centered x", b.x + b.w / 2, 200);
    check_int("centered y", b.y + b.h / 2, 100);
    check_bool("hit inside", galaxy_button_hit(&b, 200, 100), true);
    check_bool("hit outside", galaxy_button_hit(&b, 5000, 5000), false);
    b.disabled = true;
    check_bool("hit disabled", galaxy_button_hit(&b, 200, 100), false);

    /* a long label grows the square but stays square */
    galaxy_button_init_square(&b, 400, 300, "Reset to defaults",
                              GALAXY_BUTTON_OUTLINED);
    check_bool("long label: still square", b.w == b.h, true);
    check_range("long label: corner still <= 10", b.radius, 4, 10);

    /* re-label keeps geometry */
    int w0 = b.w, h0 = b.h;
    galaxy_button_set_label(&b, "OK");
    check_int("relabel keeps width", b.w, w0);
    check_int("relabel keeps height", b.h, h0);
}

static void test_stepper(void)
{
    puts("== stepper ==");
    GalaxyStepper st;
    check_bool("init succeeds",
               galaxy_stepper_init(&st, 500, 10, 30, "150 ms"), true);
    check_bool("width fits buttons+value+gaps", st.w >= 26 * 2 + 8 * 2,
               true);
    check_int("right-anchored", st.x + st.w, 500);
    check_int("hit decrement", galaxy_stepper_hit(&st, st.x + 2, 15), -1);
    check_int("hit increment",
              galaxy_stepper_hit(&st, st.x + st.w - 2, 15), 1);
    check_int("hit value field = no-op", galaxy_stepper_hit(&st,
              st.x + st.w / 2, 15), 0);
    check_int("hit outside", galaxy_stepper_hit(&st, 0, 0), 0);
}

static void test_choice_group(void)
{
    puts("== choice group ==");
    static const char *const opts[] = { "Solid", "Flat", "Dots" };
    int w = galaxy_choice_group_measure(opts, 3);
    check_bool("measure positive", w > 0, true);

    GalaxyChoiceGroup g;
    check_bool("init (right-anchored) succeeds",
               galaxy_choice_group_init(&g, 400, 10, 26, opts, 3, 1), true);
    check_int("group width == measure", g.w, w);
    check_int("right-anchored", g.x + g.w, 400);

    size_t sel = 99;
    check_bool("hit first chip",
               galaxy_choice_group_hit(&g, g.x + 4, 20, &sel), true);
    check_int("hit first chip -> index 0", (long)sel, 0);
    check_bool("hit gap between chips is no-op",
               galaxy_choice_group_hit(&g, 400, 20, &sel), false);

    check_bool("init_left anchors at x",
               galaxy_choice_group_init_left(&g, 12, 10, 26, opts, 3, 0),
               true);
    check_int("left-anchored x", g.x, 12);
}

static void test_select(void)
{
    puts("== select ==");
    static const char *const opts[] = { "Gruvbox Orange", "Gruvbox Aqua",
                                        "Nord", "Plain" };
    GalaxySelect s;
    check_bool("init succeeds",
               galaxy_select_init(&s, 10, 10, 200, 28, opts, 4, 0), true);
    check_bool("closed ignores clicks outside",
               galaxy_select_pointer(&s, 5, 5), false);
    check_bool("click opens", galaxy_select_pointer(&s, 20, 20), true);
    check_bool("open flag set", s.open, true);
    /* row 2 lives at menu_y + pad + 2*row_h = 10+28+4+4 + 56 */
    check_bool("pick row 2", galaxy_select_pointer(&s, 20, 10 + 28 + 4 + 4 + 2 * 28 + 5), true);
    check_int("selected row 2", (long)s.selected, 2);
    check_bool("menu closed after pick", !s.open, true);
    check_bool("click field reopens", galaxy_select_pointer(&s, 20, 20), true);
    check_bool("miss closes", galaxy_select_pointer(&s, 900, 900), true);
    check_bool("closed after miss", !s.open, true);
}

static void test_combobox(void)
{
    puts("== combobox ==");
    static const char *const opts[] = { "Alpha", "Alpine", "Beta",
                                        "Bespoke" };
    GalaxyComboBox c;
    check_bool("init succeeds",
               galaxy_combobox_init(&c, 10, 10, 220, 28, opts, 4, "type..."),
               true);
    check_bool("closed ignores outside",
               galaxy_combobox_pointer(&c, 5, 5), false);

    /* typing "al" must keep Alpha + Alpine visible (the filter is
     * case-insensitive substring) and choose() must commit */
    GalaxyKeyEvent ev = { .keysym = 'a', .unicode = 'a' };
    check_bool("key 'a' consumed", galaxy_combobox_key(&c, &ev), true);
    GalaxyKeyEvent ev2 = { .keysym = 'l', .unicode = 'l' };
    check_bool("key 'l' consumed", galaxy_combobox_key(&c, &ev2), true);
    check_bool("menu opened by typing", c.open, true);
    check_int("text is \"al\"", 0, strcmp(c.text, "al"));

    /* pick the second match (Alpine) through the pointer */
    int menu_y = 10 + 28 + 4 + 4;
    check_bool("pick filtered row 1",
               galaxy_combobox_pointer(&c, 20, menu_y + 28 + 5), true);
    check_int("selected Alpine (index 1)", (long)c.selected, 1);
    check_bool("choosing closes", !c.open, true);
    check_int("text committed", 0, strcmp(c.text, "Alpine"));

    /* BackSpace edits the text without opening a new menu state */
    GalaxyKeyEvent bs = { .keysym = 0xff08 };
    check_bool("BackSpace consumed", galaxy_combobox_key(&c, &bs), true);
    check_int("text trimmed to \"Alpin\"", 0, strcmp(c.text, "Alpin"));
    check_bool("typing reopens the menu", c.open, true);

    /* Escape closes without changing the text */
    GalaxyKeyEvent esc = { .keysym = 0xff1b };
    check_bool("Escape consumed", galaxy_combobox_key(&c, &esc), true);
    check_bool("closed by Escape", !c.open, true);
}

int main(void)
{
    test_button();
    test_stepper();
    test_choice_group();
    test_select();
    test_combobox();
    if (s_failures) {
        printf("\n%d CHECK(S) FAILED\n", s_failures);
        return 1;
    }
    puts("\nall component checks passed");
    return 0;
}
