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
 * never blocks an animation frame. Changes (speaker click = mute,
 * mixer button = pavucontrol, wheel = volume) are fire-and-forget
 * spawns followed by a requery a quarter second later.
 *
 * The speaker and mixer controls are drawn geometrically, so they do
 * not depend on font glyph coverage.
 * [applets] audio = false hides the applet; [audio] step sets the
 * wheel step size (1..20, default 5).
 */
#include "applets.h"
#include <ctype.h>

/* Backend selection: cached at first use. */
enum { AUDIO_BACKEND_NONE, AUDIO_BACKEND_PULSE, AUDIO_BACKEND_ALSA };

typedef struct {
    int  backend;
    int  volume;                       /* 0..100, -1 unknown           */
    bool muted;
    char sink[48];                     /* parsed sink name, for the OSD */
    unsigned long taken_ms;            /* last successful parse        */
    bool  query_out;                   /* a query child is running      */
} Audio;
static Audio audio;

/* Hit rectangle in panel-local x; refreshed by every draw. */
static int s_hit_x, s_hit_w;
static int s_mixer_start;
static bool s_mixer_hit;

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

/*
 * audio_on_query_done() — syspoll callback: parse the helper output.
 * pactl:  "Volume: 0:  64% 1:  64% ..." and "Mute: yes|no" and the
 * "Sink #n" line's description.  amixer:  "Front Left: Playback 64%"
 * style plus "[on]"/"[off]".
 */
static void audio_on_query_done(void *user, const char *out)
{
    (void)user;
    audio.query_out = false;
    int vol = -1;
    bool muted = false, have_mute = false;
    char sink[64] = "";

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
                    vol = n;
            }
        }
        const char *m = strstr(out, "Mute:");
        if (m) {
            have_mute = true;
            muted = strncmp(m + 5, " yes", 4) == 0;
        }
        const char *s = strstr(out, "Description:");
        if (s)
            sscanf(s + 12, " %63[^\n]", sink);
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
                vol = n;
        }
        const char *on = strstr(out, "[on]");
        const char *off = strstr(out, "[off]");
        if (off && (!on || off < on)) {
            have_mute = true;
            muted = true;
        } else if (on) {
            have_mute = true;
            muted = false;
        }
    }

    if (vol >= 0) {
        audio.volume = vol > 100 ? 100 : vol;
        if (have_mute)
            audio.muted = muted;
        audio.taken_ms = now_ms();
        snprintf(audio.sink, sizeof audio.sink, "%.47s", sink);
        panel_update();
    }
}

/*
 * query() — launch one async query if none is in flight and the
 * snapshot is older than the poll interval.
 */
static void query(void)
{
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
        audio.taken_ms = now;           /* don't relaunch every frame */
    }
}

/*
 * draw_glyph() — a small speaker icon: 5x7 body, then two "wave" bars
 * of increasing height, 1 px wide rounded rects.  In PAL_TEXT when
 * playing, PAL_TEXT_DIM when muted, with a danger X over it when muted.
 */
static void draw_glyph(Window w, int x, int y, bool muted)
{
    XRenderColor body = muted ? pal(PAL_TEXT_DIM) : pal(PAL_TEXT);
    win_rounded(w, body, rc8(0, 0, 0, 0), x, y + 3, 5, 7, 1);      /* box  */
    win_fill(w, body, x + 5, y + 4, 2, 5);                         /* cone base */
    win_fill(w, body, x + 7, y + 5, 1, 3);
    if (!muted) {                         /* the two sound arcs        */
        win_rounded(w, body, rc8(0, 0, 0, 0), x + 9,  y + 5, 1, 3, 1);
        win_rounded(w, body, rc8(0, 0, 0, 0), x + 11, y + 3, 1, 7, 1);
    } else {                              /* muted: strike it out      */
        XRenderColor danger = pal(PAL_DANGER);
        for (int i = 0; i < 3; i++) {
            win_fill(w, danger, x + 8 + i,  y + 1 + i, 1, 1);
            win_fill(w, danger, x + 12 - i, y + 1 + i, 1, 1);
        }
    }
}

/*
 * measure() — build the percent label and reserve the width for the
 * speaker, value and dedicated mixer button.
 */
static void draw_mixer_glyph(Window w, int x, int y)
{
    static const int knob_y[3] = { 2, 8, 5 };
    for (int i = 0; i < 3; i++) {
        int sx = x + i * 4;
        win_fill(w, pal(PAL_TEXT_DIM), sx + 1, y, 1, 14);
        win_rounded(w, pal(PAL_PRIMARY), rc8(0, 0, 0, 0),
                    sx, y + knob_y[i], 3, 3, 1);
    }
}

static int measure(char *pct, size_t n)
{
    query();
    if (audio.volume < 0)
        snprintf(pct, n, "n/a");
    else if (audio.muted)
        snprintf(pct, n, "muted");
    else
        snprintf(pct, n, "%d%%", audio.volume);
    return 64 + text_width(font_get(FONT_CLOCK), pct);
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

    XftFont *f = font_get(FONT_CLOCK);
    int H = panel_height();
    int y = (H - 13) / 2;
    int pct_w = text_width(f, pct);

    win_panel_module(w, x, (H - 24) / 2, width, 24,
                     audio.muted ? PAL_DANGER : PAL_AQUA);
    draw_glyph(w, x + 10, y, audio.muted);
    draw_text(w, f, x + 30, H / 2 + 4, pct,
              audio.muted ? pal(PAL_TEXT_DIM) : pal(PAL_TEXT));
    int mixer_x = x + 42 + pct_w;
    win_fill(w, pal_alpha(PAL_FRAME, 0x90),
             x + 39 + pct_w, (H - 12) / 2, 1, 12);
    win_rounded(w, pal_alpha(PAL_PANEL, 0xc0), pal_alpha(PAL_FRAME, 0x90),
                mixer_x, (H - 18) / 2, 18, 18, 4);
    draw_mixer_glyph(w, mixer_x + 4, (H - 14) / 2);

    s_hit_x = x - 6;
    s_hit_w = width + 12;
    s_mixer_start = mixer_x;
    return x + width;
}

bool applet_audio_hit(int px)
{
    s_mixer_hit = px >= s_mixer_start &&
                  px < s_hit_x + s_hit_w;
    return px >= s_hit_x && px <= s_hit_x + s_hit_w;
}

/*
 * applet_audio_click() — open the graphical mixer from its button, or
 * toggle mute from the speaker/value area.
 */
void applet_audio_click(void)
{
    if (s_mixer_hit) {
        if (on_path("pavucontrol"))
            spawn("pavucontrol");
        else
            osd_message("Volume mixer",
                        "Install pavucontrol to open the graphical mixer");
        return;
    }
    int backend = probe_backend();
    if (backend == AUDIO_BACKEND_NONE || audio.volume < 0)
        return;
    if (backend == AUDIO_BACKEND_PULSE)
        spawn("pactl set-sink-mute @DEFAULT_SINK@ toggle");
    else
        spawn("amixer -q sset Master playback toggle");
    audio.taken_ms = 0;                  /* force a refresh */
    query();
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
