/*
 * launcher_match.h — the launcher's pure matching maths, extracted so
 * Tests/launcher-test.c can unit-check it without an X connection
 * (Launcher/launcher.c embeds the same three functions through this
 * header; the linker drops the unused statics per TU).
 *
 *   launcher_app_matches()  case-insensitive substring match against
 *                           an app's name / generic name / exec line
 *   launcher_frec_score()   the classic frecency: count / (1 + age
 *                           in hours)^1.25 — heavy use wins, old
 *                           habits fade
 *   launcher_match_cmp()    row ordering: frecency first, name tie
 */
#ifndef GALAXY_LAUNCHER_MATCH_H
#define GALAXY_LAUNCHER_MATCH_H

/* strcasestr is a GNU extension; galaxy.h defines this too, but this
 * header stays usable standalone (the unit test includes only it). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <strings.h>
#include <string.h>
#include <math.h>
#include <stdbool.h>

/* The subset of Launcher/launcher.c's App the matcher reads. */
typedef struct LauncherAppInfo {
    const char *name;      /* Name=          shown in the row      */
    const char *generic;   /* GenericName=   extra match target    */
    const char *exec;      /* Exec=          command to run        */
    const char *id;        /* desktop-file id (frecency key)       */
} LauncherAppInfo;

/* One frecency record ("id count last_used_ms" from the store). */
typedef struct LauncherFrec {
    const char *id;
    unsigned count;
    unsigned long last_ms;
} LauncherFrec;

static inline bool launcher_app_matches(const LauncherAppInfo *a,
                                        const char *q)
{
    if (strcasestr(a->name, q))
        return true;
    if (a->generic && a->generic[0] && strcasestr(a->generic, q))
        return true;
    if (a->exec && a->exec[0] && strcasestr(a->exec, q))
        return true;
    return false;
}

static inline double launcher_frec_score(const LauncherFrec *frecs,
                                         int n_frecs,
                                         const char *id,
                                         unsigned long now_ms_)
{
    const LauncherFrec *hit = nullptr;
    for (int i = 0; i < n_frecs; i++)
        if (strcmp(frecs[i].id, id) == 0) {
            hit = &frecs[i];
            break;
        }
    if (!hit || !hit->count)
        return 0.0;
    double hours = (double)(now_ms_ - hit->last_ms) / 3600000.0;
    return (double)hit->count / pow(1.0 + hours, 1.25);
}

/* Row ordering for the launcher list: higher frecency first, name as
 * the deterministic tie-break. */
static inline int launcher_match_cmp(double sa, const char *name_a,
                                     double sb, const char *name_b)
{
    if (sa > sb)
        return -1;
    if (sb > sa)
        return 1;
    return strcasecmp(name_a, name_b);
}

#endif
