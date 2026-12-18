/*
 * speaker.icon.c — the panel's resizable, antialiased speaker glyphs.
 */
#include "icons.h"

static const unsigned short s_speaker_body_rows[16] = {
    0x0000, 0x0000, 0x0000, 0x0000,
    0x0780, 0x1f80, 0x7f80, 0x7f80,
    0x7f80, 0x7f80, 0x1f80, 0x0780,
    0x0000, 0x0000, 0x0000, 0x0000
};

static const unsigned short s_speaker_wave_rows[16] = {
    0x0000, 0x0000, 0x0000, 0x000c,
    0x0006, 0x0023, 0x0013, 0x000b,
    0x000b, 0x0013, 0x0026, 0x0006,
    0x000c, 0x0000, 0x0000, 0x0000
};

static const unsigned short s_speaker_mute_rows[16] = {
    0x0000, 0x0000, 0x0000, 0x0033,
    0x001e, 0x000c, 0x000c, 0x000c,
    0x000c, 0x001e, 0x0033, 0x0033,
    0x0000, 0x0000, 0x0000, 0x0000
};

/* Draw a softly scaled speaker with either sound waves or a mute cross. */
void icon_speaker_draw(Window w, int x, int y, bool muted)
{
    static const InternalIconBitmap body = {
        16, 16, s_speaker_body_rows
    };
    static const InternalIconBitmap waves = {
        16, 16, s_speaker_wave_rows
    };
    static const InternalIconBitmap mute = {
        16, 16, s_speaker_mute_rows
    };
    GalaxyColor body_color = muted ? theme_color(PAL_TEXT_DIM)
                                   : theme_color(PAL_TEXT);

    icon_bitmap_draw(w, x, y, 14, &body, body_color);
    icon_bitmap_draw(w, x, y, 14, muted ? &mute : &waves,
                     muted ? theme_color(PAL_DANGER) : body_color);
}

void icon_speaker_draw_ink(Window w, int x, int y, bool muted,
                           GalaxyColor color)
{
    static const InternalIconBitmap body = {
        16, 16, s_speaker_body_rows
    };
    static const InternalIconBitmap waves = {
        16, 16, s_speaker_wave_rows
    };
    static const InternalIconBitmap mute = {
        16, 16, s_speaker_mute_rows
    };

    icon_bitmap_draw(w, x, y, 14, &body, color);
    icon_bitmap_draw(w, x, y, 14, muted ? &mute : &waves, color);
}
