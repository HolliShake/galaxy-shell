/*
 * launcher-test.c — unit checks of the launcher's pure matching maths
 * (Include/galaxy/launcher_match.h — the same inline functions
 * Launcher/launcher.c compiles against).  No display needed:
 *
 *   - app_matches: case-insensitive substring hits on the name, the
 *     generic name and the Exec line; empty query matches everything
 *     (strcasestr with "" returns the haystack)
 *   - frec_score: zero for an unknown id, count/(1+hours)^1.25 decay,
 *     heavier use outranks lighter, fresh use outranks stale
 *   - match_cmp: frecency descending, name ascending as the tie-break
 *
 * A failed check prints FAIL and exits 1.
 */
#include "galaxy/launcher_match.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, what)                                        \
    do {                                                         \
        if (cond)                                                \
            printf("OK   %s\n", what);                           \
        else {                                                   \
            printf("FAIL %s\n", what);                           \
            failures++;                                          \
        }                                                        \
    } while (0)

int main(void)
{
    /* --- app_matches --------------------------------------------- */
    LauncherAppInfo firefox = {
        .name = "Firefox Web Browser",
        .generic = "Web Browser",
        .exec = "/usr/lib/firefox/firefox %u",
        .id = "firefox",
    };
    LauncherAppInfo files = {
        .name = "Files",
        .generic = "File Manager",
        .exec = "nautilus --new-window %U",
        .id = "org.gnome.Nautilus",
    };

    CHECK(launcher_app_matches(&firefox, "firefox"),
          "name substring hit");
    CHECK(launcher_app_matches(&firefox, "FIREFOX"),
          "case-insensitive match");
    CHECK(launcher_app_matches(&firefox, "web"),
          "generic-name hit");
    CHECK(launcher_app_matches(&firefox, "firefox %u") ||
          launcher_app_matches(&firefox, "/usr/lib/firefox"),
          "exec-line hit");
    CHECK(!launcher_app_matches(&firefox, "nautilus"),
          "non-matching query rejected");
    CHECK(launcher_app_matches(&files, "Nautilus") &&
          !launcher_app_matches(&files, "nautilus --new-window") ==
          false,
          "exec match is substring-based (spaces allowed)");
    CHECK(launcher_app_matches(&firefox, ""),
          "the empty query matches everything");
    CHECK(!launcher_app_matches(&files, "zzz"),
          "gibberish matches nothing");

    /* --- frec_score ------------------------------------------------ */
    unsigned long now = 1000000000ul;         /* a fixed clock        */
    LauncherFrec frecs[] = {
        { "firefox", 10, now },                /* used this instant   */
        { "org.gnome.Nautilus", 10, now - 3600000ul },  /* 1 h ago  */
        { "old-app", 99, now - 30ul * 24ul * 3600000ul }, /* a month */
        { "never", 0, now },                   /* zero count          */
    };
    enum { N = (int)(sizeof frecs / sizeof frecs[0]) };

    CHECK(launcher_frec_score(frecs, N, "missing", now) == 0.0,
          "unknown id scores zero");
    CHECK(launcher_frec_score(frecs, N, "never", now) == 0.0,
          "zero count scores zero");
    double fresh = launcher_frec_score(frecs, N, "firefox", now);
    CHECK(fresh == 10.0,
          "used right now scores the raw count (age 0)");
    CHECK(launcher_frec_score(frecs, N, "org.gnome.Nautilus", now) <
          fresh,
          "an hour-old launch scores below a fresh one");
    CHECK(launcher_frec_score(frecs, N, "old-app", now) < fresh,
          "a month-old habit decays below a fresh single use");

    /* heavier fresh use outranks lighter fresh use */
    LauncherFrec heavy[] = { { "a", 50, now }, { "b", 5, now } };
    CHECK(launcher_frec_score(heavy, 2, "a", now) >
          launcher_frec_score(heavy, 2, "b", now),
          "frequency dominates at equal age");

    /* --- match_cmp ------------------------------------------------- */
    CHECK(launcher_match_cmp(10.0, "Zeta", 5.0, "Alpha") < 0,
          "higher frecency sorts first");
    CHECK(launcher_match_cmp(5.0, "Zeta", 10.0, "Alpha") > 0,
          "lower frecency sorts last");
    CHECK(launcher_match_cmp(5.0, "alpha", 5.0, "Beta") < 0,
          "equal frecency falls back to the name");
    CHECK(launcher_match_cmp(5.0, "Beta", 5.0, "alpha") > 0,
          "name tie-break is case-insensitive");
    CHECK(launcher_match_cmp(5.0, "same", 5.0, "same") == 0,
          "identical rows compare equal");

    if (failures) {
        printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    printf("launcher-test: all checks passed\n");
    return 0;
}
