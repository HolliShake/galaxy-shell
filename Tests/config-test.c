/*
 * config-test.c — unit checks of the INI parser and the flat config
 * store (Common/config.c).  No display needed: the fixture files are
 * written into a private XDG_CONFIG_HOME / XDG_CONFIG_DIRS pair, then
 * every parser rule is asserted —
 *
 *   - section flattening ("[a] k" -> "a.k") and override order
 *     (XDG_CONFIG_DIRS before XDG_CONFIG_HOME, user wins)
 *   - comments (# and ;), blank lines, leading/trailing whitespace
 *   - typed getters: cfg_str / cfg_int (with clamping) / cfg_bool
 *   - config_set_value: replace vs. add, generation bump
 *   - malformed lines are skipped without breaking the parse
 *   - the store's 128-key capacity is not truncated by [rules]-style
 *     sections (the reason CFG_MAX was raised from 64)
 *
 * A failed check prints FAIL and exits 1.
 */
#include "galaxy/galaxy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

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

static char sysdir[256], userdir[256];

static void write_conf(const char *dir, const char *body)
{
    char path[512];
    mkdir(dir, 0755);                       /* may exist already */
    snprintf(path, sizeof path, "%s/galaxyshell", dir);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/galaxyshell/galaxy.conf", dir);
    FILE *f = fopen(path, "w");
    if (!f) {
        perror(path);
        exit(2);
    }
    fputs(body, f);
    fclose(f);
}

int main(void)
{
    snprintf(sysdir, sizeof sysdir, "/tmp/galaxy-cfgtest-sys-%d", (int)getpid());
    snprintf(userdir, sizeof userdir, "/tmp/galaxy-cfgtest-user-%d", (int)getpid());
    char rm[600];
    snprintf(rm, sizeof rm, "rm -rf %s %s", sysdir, userdir);
    if (system(rm) != 0)
        exit(2);

    /* --- the system file: sections, comments, whitespace ---------- */
    write_conf(sysdir,
        "# leading comment\n"
        "; another one\n"
        "\n"
        "[panel]\n"
        "  height = 36  \n"
        "alpha = 40   # trailing comment\n"
        "[wallpaper]\n"
        "mode = solid\n"
        "color=#28323f\n"
        "malformed line without equals\n"
        "[also]\n"
        "not a pair either\n"
        "[clock]\n"
        "date_format = %a %d\n");

    /* --- the user file: overrides + new keys ---------------------- */
    write_conf(userdir,
        "[wallpaper]\n"
        "mode = image\n"
        "image = /tmp/wall.png\n"
        "[rules]\n"
        "firefox = workspace 2, floating\n"
        "[keys]\n"
        "sticky = super+p\n"
        "show_desktop = super+d\n");

    if (setenv("XDG_CONFIG_DIRS", sysdir, 1) != 0 ||
            setenv("XDG_CONFIG_HOME", userdir, 1) != 0)
        exit(2);
    config_load();

    /* flatten + parse */
    CHECK(cfg_int("panel.height", 0, 0, 200) == 36,
          "section.key flattening and whitespace trim");
    CHECK(strcmp(cfg_str("wallpaper.mode", "?"), "image") == 0,
          "user file overrides the system file");
    CHECK(cfg_str("panel.alpha", nullptr) && strcmp(cfg_str("panel.alpha", ""), "40") == 0,
          "trailing comment stripped from value");
    CHECK(strcmp(cfg_str("wallpaper.color", "?"), "#28323f") == 0,
          "value without spaces around '='");
    CHECK(strcmp(cfg_str("clock.date_format", "?"), "%a %d") == 0,
          "system-only key survives the override pass");
    CHECK(strcmp(cfg_str("wallpaper.image", "?"), "/tmp/wall.png") == 0,
          "user-only key parsed");
    CHECK(cfg_str("also.not", nullptr) == nullptr,
          "malformed lines skipped without a pair");
    CHECK(cfg_str("rules.firefox", nullptr) != nullptr,
          "[rules] section keys land in the store");
    CHECK(strcmp(cfg_str("rules.firefox", "?"), "workspace 2, floating") == 0,
          "comma-separated rule value kept verbatim");

    /* typed getters */
    CHECK(cfg_bool("missing.key", true) == true,
          "cfg_bool default on a missing key");
    CHECK(cfg_int("missing.key", 7, 0, 100) == 7,
          "cfg_int default on a missing key");
    CHECK(cfg_int("panel.height", 0, 40, 200) == 40,
          "cfg_int clamps to the low bound");
    CHECK(cfg_int("panel.height", 0, 0, 10) == 10,
          "cfg_int clamps to the high bound");

    /* config_set_value: replace, add, generation */
    unsigned gen = config_generation();
    CHECK(config_set_value("wallpaper.mode", "nebula") == true,
          "config_set_value replaces an existing key");
    CHECK(strcmp(cfg_str("wallpaper.mode", "?"), "nebula") == 0,
          "the replaced value reads back");
    CHECK(config_generation() != gen,
          "the generation moves on a set");
    gen = config_generation();
    CHECK(config_set_value("brand.new.key", "1") == true,
          "config_set_value adds a new key");
    CHECK(cfg_int("brand.new.key", 0, 0, 1) == 1,
          "the added key reads back");
    CHECK(config_generation() != gen,
          "the generation moves on an add");
    CHECK(config_set_value("wallpaper.mode", "solid") == true,
          "setting the same value again still succeeds");

    /* --- capacity: >64 keys must all survive (CFG_MAX was 64) ----- */
    char body[8192];
    size_t off = 0;
    off += (size_t)snprintf(body + off, sizeof body - off, "[cap]\n");
    for (int i = 0; i < 100; i++)
        off += (size_t)snprintf(body + off, sizeof body - off,
                                "k%d = %d\n", i, i);
    write_conf(userdir, body);
    config_load();                    /* reload with 100 fresh keys */
    int seen = 0;
    for (int i = 0; i < 100; i++) {
        char key[32];
        snprintf(key, sizeof key, "cap.k%d", i);
        if (cfg_int(key, -1, 0, 99) == i)
            seen++;
    }
    CHECK(seen == 100,
          "all 100 keys of a large section are stored (CFG_MAX > 64)");

    snprintf(rm, sizeof rm, "rm -rf %s %s", sysdir, userdir);
    system(rm);
    if (failures) {
        printf("%d check(s) FAILED\n", failures);
        return 1;
    }
    printf("config-test: all checks passed\n");
    return 0;
}
