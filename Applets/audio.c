/*
 * audio.c — the volume applet (Applets/).
 *
 * Shows and controls the default sink's volume across every sound
 * stack a Linux desktop realistically has:
 *
 *   PulseAudio / PipeWire   pactl get/set-sink-volume + get/set-sink-mute
 *                            on @DEFAULT_SINK@  (PipeWire speaks the
 *                            PulseAudio protocol through pipewire-pulse)
 *   plain ALSA               amixer sget / sset Master
 *
 * Queries run through Common/syspoll.c — an async child whose stdout
 * is watched by the main select() loop — so a missing or slow helper
 * never blocks an animation frame. Speaker mute changes read their
 * resulting state asynchronously before showing an OSD toast; wheel
 * volume changes are fire-and-forget and refresh on the next poll.
 *
 * The speaker control is drawn geometrically, so it does not depend
 * on font glyph coverage. Pasystray supplies the graphical mixer from
 * its native icon in the XEmbed tray.
 * [applets] audio = false hides the applet; [audio] step sets the
 * wheel step size (1..20, default 5).
 */
#include "applets.h"
#include "../Icons/internal/icons.h"
#include <ctype.h>

#define AUDIO_MUTE_STATUS_MARKER "\n__GALAXY_MUTE_STATUS="

/* Backend selection: cached at first use. */
enum { AUDIO_BACKEND_NONE, AUDIO_BACKEND_PULSE, AUDIO_BACKEND_ALSA };

typedef struct {
    int  backend;
    int  volume;                       /* 0..100, -1 unknown           */
    bool muted;
    char sink[48];                     /* parsed sink name, for the OSD */
    unsigned long taken_ms;            /* last successful parse        */
    bool  query_out;                   /* a query child is running      */
    bool  mute_out;                    /* a mute action is running      */
    unsigned long generation;          /* invalidates pre-action queries */
    unsigned long query_generation;
} Audio;
static Audio audio;

static void query(void);

/*
 * on_path() — is <name> executable in any directory of $PATH?  The
 * launcher-style spawn() below resolves commands through /bin/sh, which
 * searches PATH, so probing PATH (rather than hard-coded dirs) matches
 * exactly what a change command would run.
 */
static bool on_path(const char *name)
{
    const char *path = getenv("PATH");
    if (!path || !*path)
        return false;
    char list[2048];
    snprintf(list, sizeof list, "%s", path);
    char *save = nullptr;
    for (char *d = strtok_r(list, ":", &save); d;
         d = strtok_r(nullptr, ":", &save)) {
        char full[1152];
        snprintf(full, sizeof full, "%s/%s", d, name);
        if (access(full, X_OK) == 0)
            return true;
    }
    return false;
}

/*
 * probe_backend() — pick pactl when it is on PATH (covers PulseAudio
 * and PipeWire through pipewire-pulse), else amixer (plain ALSA), else
 * give up: the applet draws nothing and does nothing.
 */
static int probe_backend(void)
{
    static int backend = -1;
    if (backend >= 0)
        return backend;
    if (on_path("pactl"))
        backend = AUDIO_BACKEND_PULSE;
    else if (on_path("amixer"))
        backend = AUDIO_BACKEND_ALSA;
    else
        backend = AUDIO_BACKEND_NONE;
    return backend;
}

static bool audio_parse_output(const char *out, int *volume, bool *muted,
                               bool *have_mute, char *sink, size_t sink_size)
{
    *volume = -1;
    *muted = false;
    *have_mute = false;
    sink[0] = '\0';

    if (audio.backend == AUDIO_BACKEND_PULSE) {
        const char *v = strstr(out, "Volume:");
        if (v) {
            /* first "nn%" after the Volume: marker */
            const char *p = v + 7;
            while (*p && *p != '%') p++;
            if (*p == '%' && p > v) {
                int n = 0, mult = 1;
                const char *q = p - 1;
                while (q >= v && isdigit((unsigned char)*q)) {
                    n += (*q - '0') * mult;
                    mult *= 10;
                    q--;
                    if (mult > 1000)
                        break;
                }
                if (mult > 1)
                    *volume = n;
            }
        }
        const char *m = strstr(out, "Mute:");
        if (m) {
            *have_mute = true;
            *muted = strncmp(m + 5, " yes", 4) == 0;
        }
        const char *s = strstr(out, "Description:");
        if (s)
            sscanf(s + 12, " %47[^\n]", sink);
    } else if (audio.backend == AUDIO_BACKEND_ALSA) {
        /* "Mono: Playback 64% [-12.00dB] [on]" — take the first % */
        const char *p = strchr(out, '%');
        if (p) {
            int n = 0, mult = 1;
            const char *q = p - 1;
            while (q >= out && isdigit((unsigned char)*q)) {
                n += (*q - '0') * mult;
                mult *= 10;
                q--;
                if (mult > 1000)
                    break;
            }
            if (mult > 1)
                *volume = n;
        }
        const char *on = strstr(out, "[on]");
        const char *off = strstr(out, "[off]");
        if (off && (!on || off < on)) {
            *have_mute = true;
            *muted = true;
        } else if (on) {
            *have_mute = true;
            *muted = false;
        }
    }

    if (sink_size)
        sink[sink_size - 1] = '\0';
    return *volume >= 0;
}

/*
 * audio_on_query_done() — discard snapshots started before a mute
 * action; otherwise update the cached volume and mute state.
 */
static void audio_on_query_done(void *user, const char *out)
{
    (void)user;
    audio.query_out = false;
    if (audio.query_generation != audio.generation) {
        if (!audio.mute_out && !audio.taken_ms)
            query();
        return;
    }

    int volume;
    bool muted, have_mute;
    char sink[64];
    if (!audio_parse_output(out, &volume, &muted, &have_mute,
                            sink, sizeof sink))
        return;

    audio.volume = volume > 100 ? 100 : volume;
    if (have_mute)
        audio.muted = muted;
    audio.taken_ms = now_ms();
    snprintf(audio.sink, sizeof audio.sink, "%.47s", sink);
    panel_update();
}

/*
 * query() — launch one async query if none is in flight and the
 * snapshot is older than the poll interval.
 */
static void query(void)
{
    if (audio.mute_out)
        return;
    unsigned long interval = (unsigned long)
        cfg_int("netpoll.ms", DEFAULT_CONFIG_NETPOLL_MS, 500, 10000);
    unsigned long now = now_ms();
    if (audio.query_out)
        return;                         /* one in flight already */
    if (audio.taken_ms && now - audio.taken_ms < interval)
        return;                         /* snapshot still fresh */

    int backend = probe_backend();
    audio.backend = backend;
    if (backend == AUDIO_BACKEND_NONE)
        return;

    const char *cmd = backend == AUDIO_BACKEND_PULSE
        ? "pactl get-sink-volume @DEFAULT_SINK@; "
          "pactl get-sink-mute @DEFAULT_SINK@; "
          "pactl info 2>/dev/null | grep -m1 Description"
        : "amixer sget Master 2>/dev/null";
    if (syspoll_start(cmd, audio_on_query_done, nullptr)) {
        audio.query_out = true;
        audio.query_generation = audio.generation;
        audio.taken_ms = now;           /* don't relaunch every frame */
    }
}

/*
 * measure() — build the percent label and reserve the speaker/value
 * group width.
 */
static int measure(char *pct, size_t n)
{
    query();
    if (audio.volume < 0)
        snprintf(pct, n, "n/a");
    else if (audio.muted)
        snprintf(pct, n, "muted");
    else
        snprintf(pct, n, "%d%%", audio.volume);
    int text_width = gfont_text_width(gfont_get(FONT_CLOCK), pct);
    if (applet_status_powerline())
        return 2 * applet_status_pad() + 22 + 4 + text_width;
    return applet_status_pad() + 22 + 4 + text_width + 4;
}

int applet_audio_width(void)
{
    if (!cfg_bool("applets.audio", DEFAULT_CONFIG_APPLETS_AUDIO))
        return 0;                             /* hidden by config */
    if (probe_backend() == AUDIO_BACKEND_NONE)
        return 0;                             /* no helper on this machine */
    char pct[24];
    return measure(pct, sizeof pct);
}

/*
 * applet_audio_draw() — glyph + volume percent at the incoming cursor.
 * Unknown state renders "n/a" and keeps the applet silent rather than
 * showing a wrong number.
 */
int applet_audio_draw(Window w, int x)
{
    if (!cfg_bool("applets.audio", DEFAULT_CONFIG_APPLETS_AUDIO))
        return x;                            /* hidden by config */
    if (probe_backend() == AUDIO_BACKEND_NONE)
        return x;                            /* no helper on this machine */

    char pct[24];
    int width = measure(pct, sizeof pct);

    int H = panel_height();
    int y = (H - 13) / 2;
    PalId accent = audio.muted ? PAL_DANGER : PAL_AQUA;
    GFont *font = gfont_get(FONT_CLOCK);
    int text_width = gfont_text_width(font, pct);

    if (applet_status_powerline()) {
        applet_status_chevron(w, x, width, accent, true, true);
        int content_x = x + (width - 22 - 4 - text_width) / 2;
        icon_speaker_draw_ink(w, content_x, y, audio.muted,
                            applet_status_dark());
        gdraw_text(w, font, content_x + 22 + 4,
                   applet_status_baseline(font, 0, H), pct,
                   applet_status_dark());
    } else {
        gdraw_panel_module(w, x, (H - 24) / 2, width, 24, accent);
        icon_speaker_draw(w, x + 10, y, audio.muted);
        gdraw_text(w, font, x + 30, H / 2 + 4, pct,
                   audio.muted ? theme_color(PAL_TEXT_DIM)
                               : theme_color(PAL_TEXT));
    }

    panel_region_add(x, width, 0);
    return x + width;
}

static void audio_mute_done(void *user, const char *out)
{
    (void)user;
    audio.mute_out = false;

    const char *marker = strstr(out, AUDIO_MUTE_STATUS_MARKER);
    char *end = nullptr;
    long status = marker
        ? strtol(marker + strlen(AUDIO_MUTE_STATUS_MARKER), &end, 10)
        : -1;
    if (!marker || end == marker + strlen(AUDIO_MUTE_STATUS_MARKER) ||
            status != 0) {
        char details[144];
        size_t length = marker ? (size_t)(marker - out) : strlen(out);
        if (length >= sizeof details)
            length = sizeof details - 1;
        memcpy(details, out, length);
        while (length && (details[length - 1] == '\n' ||
                          details[length - 1] == '\r'))
            length--;
        details[length] = '\0';
        if (!details[0])
            snprintf(details, sizeof details, "Could not change mute state");
        osd_message("Audio", details);
        audio.taken_ms = 0;
        if (!audio.query_out)
            query();
        return;
    }

    int volume;
    bool muted, have_mute;
    char sink[64];
    if (!audio_parse_output(out, &volume, &muted, &have_mute,
                            sink, sizeof sink) || !have_mute) {
        osd_message("Audio", "Could not read the mute state");
        audio.taken_ms = 0;
        if (!audio.query_out)
            query();
        return;
    }

    audio.volume = volume > 100 ? 100 : volume;
    audio.muted = muted;
    if (sink[0])
        snprintf(audio.sink, sizeof audio.sink, "%.47s", sink);
    audio.taken_ms = now_ms();
    panel_update();
    osd_message("Audio", audio.muted ? "Muted" : "Unmuted");
}

/*
 * applet_audio_click() — toggle mute and show the actual resulting state;
 * pasystray's native tray icon opens the graphical audio controls.
 */
void applet_audio_click(void)
{
    int backend = probe_backend();
    if (backend == AUDIO_BACKEND_NONE || audio.mute_out)
        return;
    if (audio.volume < 0) {
        osd_message("Audio", "Mute state is not available yet");
        return;
    }

    const char *cmd = backend == AUDIO_BACKEND_PULSE
        ? "pactl set-sink-mute @DEFAULT_SINK@ toggle && "
          "pactl get-sink-volume @DEFAULT_SINK@ && "
          "pactl get-sink-mute @DEFAULT_SINK@"
        : "amixer -q sset Master playback toggle && amixer sget Master";
    char wrapped[320];
    int written = snprintf(wrapped, sizeof wrapped,
            "%s 2>&1; result=$?; printf '\\n__GALAXY_MUTE_STATUS=%%d\\n' "
            "\"$result\"", cmd);
    if (written < 0 || (size_t)written >= sizeof wrapped) {
        osd_message("Audio", "Could not prepare the mute request");
        return;
    }

    audio.mute_out = true;
    audio.generation++;
    audio.taken_ms = 0;
    if (!syspoll_start(wrapped, audio_mute_done, nullptr)) {
        audio.mute_out = false;
        osd_message("Audio", "Could not start the mute request");
        if (!audio.query_out)
            query();
    }
}

/*
 * applet_audio_wheel() — volume ± one step ([audio] step, 1..20).
 * pactl uses set-sink-volume with an explicit percent; amixer takes
 * a relative "5%+" style argument.
 */
void applet_audio_wheel(int up)
{
    int backend = probe_backend();
    if (backend == AUDIO_BACKEND_NONE)
        return;
    int step = cfg_int("audio.step", DEFAULT_CONFIG_AUDIO_STEP, 1, 20);
    char cmd[128];
    if (backend == AUDIO_BACKEND_PULSE) {
        int target = audio.volume + (up ? step : -step);
        if (target < 0) target = 0;
        if (target > 100) target = 100;  /* pactl accepts >100; we don't */
        snprintf(cmd, sizeof cmd,
                 "pactl set-sink-volume @DEFAULT_SINK@ %d%%", target);
    } else {
        snprintf(cmd, sizeof cmd,
                 "amixer -q sset Master playback %d%%%s",
                 step, up ? "+" : "-");
    }
    spawn(cmd);
    audio.taken_ms = 0;                  /* force a refresh */
    query();
}
